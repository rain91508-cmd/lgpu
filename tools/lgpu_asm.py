#!/usr/bin/env python3
"""lgpu_asm.py — tiny assembler for LGPU shader binaries.

Assembles the RV64 base subset + Xlgpu custom instructions used by the
LGPU FL/interpreter shaders into a C header of uint32_t words. Encodings
for Xlgpu instructions and CSR addresses come from isa/lgpu_isa.py (the
single source of truth); base-RV encodings follow the RISC-V spec and
are cross-checked against llvm-mc in the milestone reports.

Usage: lgpu_asm.py input.asm -o out.h --name SYMBOL
Emits: static const uint32_t SYMBOL[] = { ... }; and SYMBOL_LEN.
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "..", "isa"))
import lgpu_isa  # noqa: E402

# ---------------------------------------------------------------------------
# Register maps
# ---------------------------------------------------------------------------

XREG = {"zero": 0, "ra": 1, "sp": 2, "gp": 3, "tp": 4,
        "t0": 5, "t1": 6, "t2": 7, "s0": 8, "fp": 8, "s1": 9,
        "a0": 10, "a1": 11, "a2": 12, "a3": 13, "a4": 14, "a5": 15,
        "a6": 16, "a7": 17, "s2": 18, "s3": 19, "s4": 20, "s5": 21,
        "s6": 22, "s7": 23, "s8": 24, "s9": 25, "s10": 26, "s11": 27,
        "t3": 28, "t4": 29, "t5": 30, "t6": 31}
XREG.update({"x%d" % i: i for i in range(32)})

FREG = {"ft0": 0, "ft1": 1, "ft2": 2, "ft3": 3, "ft4": 4, "ft5": 5,
        "ft6": 6, "ft7": 7, "fs0": 8, "fs1": 9, "fa0": 10, "fa1": 11,
        "fa2": 12, "fa3": 13, "fa4": 14, "fa5": 15, "fa6": 16, "fa7": 17,
        "fs2": 18, "fs3": 19, "fs4": 20, "fs5": 21, "fs6": 22, "fs7": 23,
        "fs8": 24, "fs9": 25, "fs10": 26, "fs11": 27, "ft8": 28,
        "ft9": 29, "ft10": 30, "ft11": 31}
FREG.update({"f%d" % i: i for i in range(32)})

# Landing 1 (Zfinx): FP operand positions name x registers — there
# is one register file. FREG spellings still resolve (same numbers)
# so older sources assemble, but new sources should name x regs.
def FOPERAND(name):
    if name in XREG:
        return XREG[name]
    return FREG[name]


def BANK(name):
    # SPR bank operand (Landing 2): b0..b31.
    if len(name) < 2 or name[0] != "b" or not name[1:].isdigit():
        raise ValueError("bad SPR bank operand: %r" % name)
    v = int(name[1:])
    if not 0 <= v <= 31:
        raise ValueError("SPR bank out of range: %r" % name)
    return v

CSR_BY_NAME = {name: addr for addr, name in lgpu_isa.CSRS.items()}

# ---------------------------------------------------------------------------
# Encoding tables (mnemonic -> (funct7, funct3) etc.)
# ---------------------------------------------------------------------------

R_TYPE = {  # opcode 0x33
    "add": (0x00, 0), "sub": (0x20, 0), "sll": (0x00, 1), "slt": (0x00, 2),
    "sltu": (0x00, 3), "xor": (0x00, 4), "srl": (0x00, 5), "sra": (0x20, 5),
    "or": (0x00, 6), "and": (0x00, 7), "mul": (0x01, 0), "mulh": (0x01, 1),
    "mulhsu": (0x01, 2), "mulhu": (0x01, 3), "div": (0x01, 4),
    "divu": (0x01, 5), "rem": (0x01, 6), "remu": (0x01, 7),
}
R32_TYPE = {  # opcode 0x3B
    "addw": (0x00, 0), "subw": (0x20, 0), "sllw": (0x00, 1),
    "srlw": (0x00, 5), "sraw": (0x20, 5), "mulw": (0x01, 0),
    "divw": (0x01, 4), "divuw": (0x01, 5), "remw": (0x01, 6),
    "remuw": (0x01, 7),
}
I_ALU = {"addi": 0, "slti": 2, "sltiu": 3, "xori": 4, "ori": 6, "andi": 7}
I_SHIFT = {"slli": (1, 0x00), "srli": (5, 0x00), "srai": (5, 0x20)}
I32_ALU = {"addiw": 0}
I32_SHIFT = {"slliw": (1, 0x00), "srliw": (5, 0x00), "sraiw": (5, 0x20)}
LOADS = {"lb": 0, "lh": 1, "lw": 2, "ld": 3, "lbu": 4, "lhu": 5, "lwu": 6}
FLOADS = {"flw": 2, "fld": 3}
STORES = {"sb": 0, "sh": 1, "sw": 2, "sd": 3}
FSTORES = {"fsw": 2, "fsd": 3}
BRANCHES = {"beq": 0, "bne": 1, "blt": 4, "bge": 5, "bltu": 6, "bgeu": 7}

MEM_RE = re.compile(r"^([+-]?(?:0x[0-9a-fA-F]+|\d+))\((\w+)\)$")


def parse_int(s):
    return int(s, 0)


def enc_r(opcode, f7, f3, rd, rs1, rs2):
    return ((f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12)
            | (rd << 7) | opcode)


def enc_i(opcode, f3, rd, rs1, imm):
    if not -2048 <= imm <= 2047:
        raise ValueError("I-immediate out of range: %d" % imm)
    return (((imm & 0xFFF) << 20) | (rs1 << 15) | (f3 << 12)
            | (rd << 7) | opcode)


def enc_s(opcode, f3, rs1, rs2, imm):
    if not -2048 <= imm <= 2047:
        raise ValueError("S-immediate out of range: %d" % imm)
    imm &= 0xFFF
    return (((imm >> 5) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12)
            | ((imm & 0x1F) << 7) | opcode)


def enc_b(f3, rs1, rs2, offset):
    if offset % 2 or not -4096 <= offset <= 4094:
        raise ValueError("branch offset out of range: %d" % offset)
    imm = offset & 0x1FFF
    return ((((imm >> 12) & 1) << 31) | (((imm >> 5) & 0x3F) << 25)
            | (rs2 << 20) | (rs1 << 15) | (f3 << 12)
            | (((imm >> 1) & 0xF) << 8) | (((imm >> 11) & 1) << 7) | 0x63)


def enc_u(opcode, rd, imm20):
    return ((imm20 & 0xFFFFF) << 12) | (rd << 7) | opcode


def enc_j(rd, offset):
    if offset % 2 or not -(1 << 20) <= offset < (1 << 20):
        raise ValueError("jal offset out of range: %d" % offset)
    imm = offset & 0x1FFFFF
    return ((((imm >> 20) & 1) << 31) | (((imm >> 1) & 0x3FF) << 21)
            | (((imm >> 11) & 1) << 20) | (((imm >> 12) & 0xFF) << 12)
            | (rd << 7) | 0x6F)


def enc_csr(f3, rd, rs1, csr):
    if not 0 <= csr <= 0xFFF:
        raise ValueError("CSR address out of range: %#x" % csr)
    return (csr << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | 0x73


def parse_mem(s):
    m = MEM_RE.match(s.strip())
    if not m:
        raise ValueError("bad memory operand: %r" % s)
    return parse_int(m.group(1)), XREG[m.group(2)]


def parse_csr(s):
    s = s.strip()
    if s in CSR_BY_NAME:
        return CSR_BY_NAME[s]
    return parse_int(s)


def encode(mn, ops, pc, labels):
    """Encode one instruction. ops = list of operand strings."""
    def target(s):
        s = s.strip()
        if s in labels:
            return labels[s] - pc
        return parse_int(s)

    if mn in R_TYPE:
        f7, f3 = R_TYPE[mn]
        return enc_r(0x33, f7, f3, XREG[ops[0]], XREG[ops[1]], XREG[ops[2]])
    if mn in R32_TYPE:
        f7, f3 = R32_TYPE[mn]
        return enc_r(0x3B, f7, f3, XREG[ops[0]], XREG[ops[1]], XREG[ops[2]])
    if mn in I_ALU:
        return enc_i(0x13, I_ALU[mn], XREG[ops[0]], XREG[ops[1]],
                     parse_int(ops[2]))
    if mn in I_SHIFT:
        f3, hi = I_SHIFT[mn]
        shamt = parse_int(ops[2])
        if not 0 <= shamt <= 63:
            raise ValueError("shift amount out of range")
        return enc_i(0x13, f3, XREG[ops[0]], XREG[ops[1]], (hi << 6) | shamt)
    if mn in I32_ALU:
        return enc_i(0x1B, I32_ALU[mn], XREG[ops[0]], XREG[ops[1]],
                     parse_int(ops[2]))
    if mn in I32_SHIFT:
        f3, hi = I32_SHIFT[mn]
        shamt = parse_int(ops[2])
        if not 0 <= shamt <= 31:
            raise ValueError("shift amount out of range")
        return enc_i(0x1B, f3, XREG[ops[0]], XREG[ops[1]], (hi << 5) | shamt)
    if mn in LOADS:
        imm, rs1 = parse_mem(ops[1])
        return enc_i(0x03, LOADS[mn], XREG[ops[0]], rs1, imm)
    if mn in FLOADS:
        imm, rs1 = parse_mem(ops[1])
        return enc_i(0x07, FLOADS[mn], FOPERAND(ops[0]), rs1, imm)
    if mn in STORES:
        imm, rs1 = parse_mem(ops[1])
        return enc_s(0x23, STORES[mn], rs1, XREG[ops[0]], imm)
    if mn in FSTORES:
        imm, rs1 = parse_mem(ops[1])
        return enc_s(0x27, FSTORES[mn], rs1, FOPERAND(ops[0]), imm)
    if mn in BRANCHES:
        return enc_b(BRANCHES[mn], XREG[ops[0]], XREG[ops[1]], target(ops[2]))
    if mn == "jal":
        if len(ops) == 1:
            return enc_j(0, target(ops[0]))
        return enc_j(XREG[ops[0]], target(ops[1]))
    if mn == "jalr":
        imm, rs1 = parse_mem(ops[1]) if "(" in ops[1] else (parse_int(ops[2]), XREG[ops[1]])
        return enc_i(0x67, 0, XREG[ops[0]], rs1, imm)
    if mn == "lui":
        return enc_u(0x37, XREG[ops[0]], parse_int(ops[1]))
    if mn == "auipc":
        return enc_u(0x17, XREG[ops[0]], parse_int(ops[1]))
    if mn == "csrrs":
        return enc_csr(2, XREG[ops[0]], XREG[ops[2]], parse_csr(ops[1]))
    if mn == "csrrw":
        return enc_csr(1, XREG[ops[0]], XREG[ops[2]], parse_csr(ops[1]))
    if mn == "csrrc":
        return enc_csr(3, XREG[ops[0]], XREG[ops[2]], parse_csr(ops[1]))
    if mn == "csrr":  # pseudo: csrrs rd, csr, x0
        return enc_csr(2, XREG[ops[0]], 0, parse_csr(ops[1]))
    if mn == "csrw":  # pseudo: csrrw x0, csr, rs
        return enc_csr(1, 0, XREG[ops[1]], parse_csr(ops[0]))
    # fmv cross-file moves do not exist under Zfinx (Landing 1):
    # a bitcast between the "files" is a plain mv, so the fmv.w.x /
    # fmv.x.w mnemonics are gone rather than silently re-encoded.
    if mn == "fence":
        return 0x0FF0000F
    if mn == "fence.i":
        return 0x0000100F
    if mn == "nop":
        return enc_i(0x13, 0, 0, 0, 0)
    if mn == "mv":
        return enc_i(0x13, 0, XREG[ops[0]], XREG[ops[1]], 0)
    if mn == "ret":
        return enc_i(0x67, 0, 0, 1, 0)
    if mn == "j":
        return enc_j(0, target(ops[0]))
    # Xlgpu custom instructions (encodings from lgpu_isa).
    if mn == "setrecon":
        return lgpu_isa.enc_setrecon(target(ops[0]))
    if mn == "setrecon.far":
        return lgpu_isa.enc_setrecon_far(target(ops[0]))
    if mn == "syncwarp":
        return lgpu_isa.enc_syncwarp(XREG[ops[0]])
    if mn == "bar.wg":
        return lgpu_isa.enc_barwg()
    if mn.startswith("fence."):
        # fence.<acq|rel|acqrel>.<wg|gpu|sys>
        parts = mn.split(".")
        return lgpu_isa.enc_fence(parts[1], parts[2])
    if mn == "kill":
        return lgpu_isa.enc_kill()
    if mn == "endpgm":
        return lgpu_isa.enc_endpgm()
    if mn == "interp":
        # interp xdst, attr, mode  (attr/mode are immediates, lgpu_isa)
        return lgpu_isa.enc_interp(parse_int(ops[1]), parse_int(ops[2]),
                                   FOPERAND(ops[0]))
    if mn == "rtwrite":
        return lgpu_isa.enc_rtwrite(XREG[ops[0]], FOPERAND(ops[1]))
    if mn == "zwrite":
        return lgpu_isa.enc_zwrite(FOPERAND(ops[0]))
    # tex group (custom-1; encodings from lgpu_isa.enc_tex), Landing 2
    # bank operand model: tex.<op> bD, xI, bS [, flags] -- bD is the
    # destination SPR bank, xI the x-register holding the image
    # handle, bS the source SPR bank; the optional flags operand is
    # the aux flags (bit0 source-second-bank; bit1 min-lod-staged
    # for the sampled forms). tex.store
    # names no destination (bD ignored, use b0) and takes no flags.
    if mn in ("tex.sample", "tex.sample.lod", "tex.sample.bias",
              "tex.fetch", "tex.load", "tex.store"):
        f3 = {"tex.sample": lgpu_isa.TEX_F3_SAMPLE,
              "tex.sample.lod": lgpu_isa.TEX_F3_SAMPLE_LOD,
              "tex.sample.bias": lgpu_isa.TEX_F3_SAMPLE_BIAS,
              "tex.fetch": lgpu_isa.TEX_F3_FETCH,
              "tex.load": lgpu_isa.TEX_F3_LOAD,
              "tex.store": lgpu_isa.TEX_F3_STORE}[mn]
        aux = parse_int(ops[3]) if len(ops) > 3 else 0
        return lgpu_isa.enc_tex(f3, BANK(ops[0]), XREG[ops[1]],
                                BANK(ops[2]), aux=aux)
    if mn == "tex.gather":
        # tex.gather bD, xI, bS, comp   (comp = aux, 0..3)
        return lgpu_isa.enc_tex(lgpu_isa.TEX_F3_GATHER, BANK(ops[0]),
                                XREG[ops[1]], BANK(ops[2]),
                                aux=parse_int(ops[3]))
    if mn in ("stex.sample", "stex.sample.lod", "stex.sample.bias",
              "stex.fetch", "stex.load"):
        f3 = {"stex.sample": lgpu_isa.STEX_F3_SAMPLE,
              "stex.sample.lod": lgpu_isa.STEX_F3_SAMPLE_LOD,
              "stex.sample.bias": lgpu_isa.STEX_F3_SAMPLE_BIAS,
              "stex.fetch": lgpu_isa.STEX_F3_FETCH,
              "stex.load": lgpu_isa.STEX_F3_LOAD}[mn]
        aux = parse_int(ops[3]) if len(ops) > 3 else 0
        return lgpu_isa.enc_stex(f3, BANK(ops[0]), XREG[ops[1]],
                                 BANK(ops[2]), aux=aux)
    if mn == "stex.gather":
        return lgpu_isa.enc_stex(lgpu_isa.STEX_F3_GATHER, BANK(ops[0]),
                                 XREG[ops[1]], BANK(ops[2]),
                                 aux=parse_int(ops[3]))
    # spr window switch group (Landing 3): spr.map[.sync] bK --
    # map the window (x8..x31) onto banks bK..bK+2. The transfer
    # mnemonics (spr.st/spr.ld[.sync]) are retired with the
    # transfer group and no longer assemble.
    if mn in ("spr.map", "spr.map.sync"):
        return lgpu_isa.enc_sprmap(BANK(ops[0]),
                                   wait=(mn == "spr.map.sync"))
    # spr push/pop group: spr.push/spr.pop bK, banks (banks = 1 or 2).
    if mn in ("spr.push", "spr.pop"):
        f3 = {"spr.push": lgpu_isa.SPRPP_F3_PUSH,
              "spr.pop": lgpu_isa.SPRPP_F3_POP}[mn]
        return lgpu_isa.enc_sprpp(f3, BANK(ops[0]), parse_int(ops[1]))
    # dquery group: dquery.size xD, xI, xL (xL = integer LOD
    # register); dquery.size32 xD, xI, xL, comp (comp = aux
    # dimension selector 0..3); dquery.levels / dquery.samples
    # xD, xI; dquery.lodq xD, xI, bK (bK = source SPR bank,
    # B-LODQ).
    if mn == "dquery.size":
        return lgpu_isa.enc_dquery(lgpu_isa.DQUERY_F3_SIZE, XREG[ops[0]],
                                   XREG[ops[1]], XREG[ops[2]])
    if mn == "dquery.size32":
        return lgpu_isa.enc_dquery(lgpu_isa.DQUERY_F3_SIZE32,
                                   XREG[ops[0]], XREG[ops[1]],
                                   XREG[ops[2]],
                                   aux=parse_int(ops[3]))
    if mn == "dquery.levels":
        return lgpu_isa.enc_dquery(lgpu_isa.DQUERY_F3_LEVELS,
                                   XREG[ops[0]], XREG[ops[1]], 0)
    if mn == "dquery.samples":
        return lgpu_isa.enc_dquery(lgpu_isa.DQUERY_F3_SAMPLES,
                                   XREG[ops[0]], XREG[ops[1]], 0)
    if mn == "dquery.lodq":
        return lgpu_isa.enc_dquery(lgpu_isa.DQUERY_F3_LODQ,
                                   XREG[ops[0]], XREG[ops[1]],
                                   BANK(ops[2]))
    if mn == ".word":
        return parse_int(ops[0]) & 0xFFFFFFFF
    raise ValueError("unknown mnemonic: %r" % mn)


def assemble(text):
    labels = {}
    stmts = []  # (addr, mnemonic, operands, lineno)
    addr = 0
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        while True:
            m = re.match(r"^([A-Za-z_.$][\w.$]*):\s*(.*)$", line)
            if not m:
                break
            labels[m.group(1)] = addr
            line = m.group(2).strip()
            if not line:
                break
        if not line:
            continue
        parts = line.split(None, 1)
        mn = parts[0]
        ops = [o.strip() for o in parts[1].split(",")] if len(parts) > 1 else []
        stmts.append((addr, mn, ops, lineno))
        addr += 4
    words = []
    for addr, mn, ops, lineno in stmts:
        try:
            words.append(encode(mn, ops, addr, labels))
        except Exception as e:
            raise ValueError("line %d: %s" % (lineno, e))
    return words


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--name", required=True)
    args = ap.parse_args()
    with open(args.input) as f:
        words = assemble(f.read())
    lines = ["/* Generated by tools/lgpu_asm.py from %s — do not edit. */"
             % os.path.basename(args.input),
             "#include <stdint.h>",
             "",
             "static const uint32_t %s[] = {" % args.name]
    for i in range(0, len(words), 4):
        lines.append("   " + " ".join("0x%08xu," % w
                                      for w in words[i:i + 4]))
    lines.append("};")
    lines.append("#define %s_LEN %d" % (args.name.upper(), len(words)))
    lines.append("")
    with open(args.output, "w") as f:
        f.write("\n".join(lines))
    print("%s: %d words -> %s" % (args.input, len(words), args.output))


if __name__ == "__main__":
    main()


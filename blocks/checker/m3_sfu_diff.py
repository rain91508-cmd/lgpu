#!/usr/bin/env python3
"""m3_sfu_diff.py — M3 checker: the S5 SFU differential re-run
against the SH BLOCK's execution of the same instruction streams.

The 29,775-case suite (sfu_cases.h, seed 20261129 — the exact S5
inputs and op words) is executed by the real lgpu_sh block binary:
each op becomes a 5-instruction VS-stage bundle (flw, <sfu op>,
fmv.x.w, sw, endpgm) run as directed VS_DISPATCH2 tunnel
dispatches, 32 cases per warp. Results are compared bit-for-bit against the D-ISA-12
reference (tools/sfu_ref.py) with sfu_diff.py's exact grouping:
in-domain, OUT-OF-DOMAIN (sin/cos |x| > pi, still compared), and
REF-UNDEFINED (sfu_ref.py raises; tallied apart, excluded from
the bit-exact total — 4 cases at S5).

S5's verdict for the Spike extlib was 29,771/29,771 bit-exact;
the SH block must match it.

Usage: m3_sfu_diff.py <run_dir> <blocks_dir>
Exit 0 iff every compared case is bit-exact.
"""
import mmap
import os
import re
import struct
import subprocess
import sys
import time

GPU_SIZE = 64 << 20
REG_SIZE = 4096
R_MAGIC, R_VERSION, R_BLOCK_DB = 0x000, 0x004, 0x040
BLK_SH = 4
OFF_STATS = 0x2200000
OFF_BUNDLE = 0x800000
OFF_DSTATE = 0x900000
OFF_IN = 0xA00000
OFF_OUT = 0xC00000
RING_MAGIC = 0x52494E47
VERSION = 0x00010000
BUNDLE_MAGIC = 0x424E444C
CASES_H = "/Local/chenpeng/riscv-isa-sim/xlgpu/sfu_cases.h"

sys.path.insert(0, "/Local/chenpeng/lgpu/tools")
import sfu_ref  # noqa: E402
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "..", "..", "isa"))
import lgpu_isa as isa  # noqa: E402

# Fabric stream tunnels (lgpu_stream.h; fabric stage 1): the
# checker drives the VS_DISPATCH2 tunnel through the fabric
# backing file directly (layout pinned in lgpu_stream.h) and
# plays the firmware's configuration role — bindings programmed
# into the GPU image, committed via TUN_COMMIT before the block
# launches.
FAB_HDR_SIZE = 4096
FAB_STATE_OFF = 64
FAB_TUN_STRIDE = 64 * 1408
FAB_SIZE = FAB_HDR_SIZE + 24 * FAB_TUN_STRIDE
OFF_TUNTAB = 0x3FF3000
OFF_TUNSTAT = 0x3FF4000
REG_TUN_COMMIT = 0x114
TUN_VS_DISPATCH2 = 3
BLK_GEOM, BLK_SH = 2, 4


def fab_push(fab, gmem, tun, depth, rec):
    head, tail = struct.unpack_from("<II", fab, FAB_STATE_OFF + tun * 16)
    assert head - tail < depth, "tunnel full"
    off = FAB_HDR_SIZE + tun * FAB_TUN_STRIDE + (head % depth) * len(rec)
    fab[off:off + len(rec)] = rec
    fab.flush()
    struct.pack_into("<I", fab, FAB_STATE_OFF + tun * 16, head + 1)
    fab.flush()
    struct.pack_into("<Q", gmem, OFF_TUNSTAT + tun * 32, head + 1)
    gmem.flush()


REF_FN = {
    "rcp": sfu_ref.rcp, "rsqrt": sfu_ref.rsqrt,
    "sqrt.approx": sfu_ref.sqrt_approx, "sin": sfu_ref.sin,
    "cos": sfu_ref.cos, "exp2": sfu_ref.exp2, "log2": sfu_ref.log2,
}
PI_BITS = 0x40490FDB


def load_cases():
    text = open(CASES_H).read()
    ops = []
    for m in re.finditer(
            r"\{\s*(0x[0-9A-Fa-f]+)u,\s*(\d+)u,\s*(\d+)u\s*\},"
            r"\s*//\s*sfu\.(\S+)", text):
        ops.append((m.group(4), int(m.group(1), 16), int(m.group(2)),
                    int(m.group(3))))
    body = text.split("sfu_inputs[SFU_TOTAL_CASES] = {", 1)[1]
    body = body.split("};", 1)[0]
    inputs = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]+)u", body)]
    return ops, inputs


def i_type(op, f3, rd, rs1, imm):
    return ((imm & 0xFFF) << 20) | (rs1 << 15) | (f3 << 12) | \
        (rd << 7) | op


def r_type(op, f3, f7, rd, rs1, rs2):
    return (f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | \
        (rd << 7) | op


def s_type(op, f3, rs1, rs2, imm):
    return (((imm >> 5) & 0x7F) << 25) | (rs2 << 20) | (rs1 << 15) | \
        (f3 << 12) | ((imm & 0x1F) << 7) | op


def main():
    run_dir, blocks = sys.argv[1], sys.argv[2]
    bin_dir = os.path.join(blocks, "bin")
    os.makedirs(run_dir, exist_ok=True)
    gpu_path = os.path.join(run_dir, "gpu_space.bin")
    reg_path = os.path.join(run_dir, "regfile.bin")
    with open(gpu_path, "wb") as f:
        f.truncate(GPU_SIZE)
    with open(reg_path, "wb") as f:
        f.truncate(REG_SIZE)
    gf = open(gpu_path, "r+b")
    gpu = mmap.mmap(gf.fileno(), GPU_SIZE)
    rf = open(reg_path, "r+b")
    reg = mmap.mmap(rf.fileno(), REG_SIZE)
    struct.pack_into("<II", reg, R_MAGIC, 0x4C475055, VERSION)
    # VS_DISPATCH2 binding (type at its own table index), committed.
    struct.pack_into("<8I", gpu, OFF_TUNTAB + TUN_VS_DISPATCH2 * 32,
                     TUN_VS_DISPATCH2, BLK_GEOM, BLK_SH, 1, 16, 0, 0, 0)
    struct.pack_into("<I", reg, REG_TUN_COMMIT, 1)
    with open(gpu_path + ".fab", "wb") as f:
        f.truncate(FAB_SIZE)
    fabf = open(gpu_path + ".fab", "r+b")
    fab = mmap.mmap(fabf.fileno(), FAB_SIZE)

    ops, inputs = load_cases()
    total_cases = sum(c for _, _, _, c in ops)
    print("sfu cases: %d ops, %d inputs parsed (header total %d)" %
          (len(ops), len(inputs), total_cases))
    if len(inputs) != total_cases:
        print("CHECK FAIL: input count mismatch")
        return 1

    # one VS bundle per op
    for oi, (name, word, off, cnt) in enumerate(ops):
        boff = OFF_BUNDLE + oi * 0x10000
        prog = [i_type(0x07, 2, 8, 11, 0),          # flw f8, 0(a1)
                word,                                # sfu op f8 <- f8
                r_type(0x53, 0, 0x70, 14, 8, 0),     # fmv.x.w a4, f8
                s_type(0x23, 2, 12, 14, 0),          # sw a4, 0(a2)
                isa.enc_endpgm()]
        struct.pack_into("<IIIIIIIIII", gpu, boff, BUNDLE_MAGIC, VERSION,
                         64, len(prog), 64, 0, 0, 1, 1, 0)
        for j, w in enumerate(prog):
            struct.pack_into("<I", gpu, boff + 64 + 4 * j, w)

    lf = open(os.path.join(run_dir, "sh.log"), "w")
    proc = subprocess.Popen([os.path.join(bin_dir, "lgpu_sh"), gpu_path,
                             reg_path],
                            stdout=lf, stderr=subprocess.STDOUT, text=True)
    ok = True
    try:
        ready = False
        for _ in range(200):
            if struct.unpack_from("<I", reg,
                                  R_BLOCK_DB + 8 * BLK_SH + 4)[0] == 1:
                ready = True
                break
            time.sleep(0.05)
        if not ready:
            print("CHECK FAIL: sh block never ready")
            return 1

        def stat(i):
            return struct.unpack_from("<Q", gpu,
                                      OFF_STATS + 128 * BLK_SH + 8 * i)[0]

        def post_warp(oi, count, seq):
            rec = bytearray(320)
            struct.pack_into("<IIQQQIII", rec, 0, 0, seq,
                             OFF_BUNDLE + oi * 0x10000, OFF_IN, OFF_OUT,
                             count, 0, 0)
            struct.pack_into("<Q", rec, 144, OFF_DSTATE)
            fab_push(fab, gpu, TUN_VS_DISPATCH2, 16, bytes(rec))

        counts = {}
        mismatches = []
        seq = 5000
        committed = stat(0)
        for oi, (name, word, off, cnt) in enumerate(ops):
            done = 0
            while done < cnt:
                chunk = min(32, cnt - done)
                for l in range(32):
                    struct.pack_into("<I", gpu, OFF_IN + l * 32, 0)
                    struct.pack_into("<I", gpu, OFF_OUT + l * 32,
                                     0xDEADBEEF)
                for l in range(chunk):
                    struct.pack_into("<I", gpu, OFF_IN + l * 32,
                                     inputs[off + done + l])
                gpu.flush()
                post_warp(oi, chunk, seq)
                seq += 1
                t0 = time.time()
                while stat(0) == committed:
                    if time.time() - t0 > 60:
                        print("CHECK FAIL: warp commit timeout (%s @%d)"
                              % (name, done))
                        return 1
                    time.sleep(0.002)
                committed = stat(0)
                for l in range(chunk):
                    inb = inputs[off + done + l]
                    outb = struct.unpack_from("<I", gpu,
                                              OFF_OUT + l * 32)[0]
                    group = "in-domain"
                    if name in ("sin", "cos") and \
                            (inb & 0x7FFFFFFF) > PI_BITS:
                        group = "OUT-OF-DOMAIN"
                    try:
                        ref = REF_FN[name](inb)
                    except ValueError:
                        c = counts.setdefault((name, "REF-UNDEFINED"),
                                              [0, 0])
                        c[1] += 1
                        print("REF-UNDEFINED sfu.%s in=0x%08x sh=0x%08x"
                              % (name, inb, outb))
                        continue
                    c = counts.setdefault((name, group), [0, 0])
                    c[1] += 1
                    if ref == outb:
                        c[0] += 1
                    else:
                        mismatches.append((name, group, inb, outb, ref))
                done += chunk
            print("sfu.%s: %d cases executed by the SH block" %
                  (name, cnt))
        if stat(4) != 0:
            print("CHECK FAIL: SH hard error counter = %d" % stat(4))
            ok = False
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
        lf.close()

    total_exact = total_all = 0
    for (name, group) in sorted(counts):
        e, t = counts[(name, group)]
        if group == "REF-UNDEFINED":
            print("sfu.%s [%s]: %d cases, no reference value" %
                  (name, group, t))
            continue
        total_exact += e
        total_all += t
        print("sfu.%s [%s]: %d/%d bit-exact" % (name, group, e, t))
    print("TOTAL: %d/%d bit-exact" % (total_exact, total_all))
    for name, group, inb, outb, ref in mismatches[:50]:
        print("MISMATCH sfu.%s [%s] in=0x%08x sh=0x%08x ref=0x%08x" %
              (name, group, inb, outb, ref))
    if len(mismatches) > 50:
        print("... and %d more mismatches" % (len(mismatches) - 50))
    if mismatches or total_all == 0:
        ok = False
    print("M3 SFU DIFFERENTIAL: %s" %
          ("ALL BIT-EXACT" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

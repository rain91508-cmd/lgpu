#!/usr/bin/env python3
"""tex_block_diff.py -- M2 checker: the S3 directed tex case set
re-run with sampling executed by the TEX BLOCK through
the pinned M2 interface, compared bit-exactly against the sim
phase's sampling service invoked in-process by an independent
reference driver (tex_refd.c: descriptor translation re-derived
from the pinned formats, gallium constructors for the states).

The S3 Python oracle is reported as a cross-check only: it encodes
the S3 extlib's float semantics, while gallivm's sampler is a
fixed-point s8 design — the two differ by construction on blend
cases and on some unorm conversions (Block_M2_report.md F-TEX).

The driver builds a fresh GPU space: the pattern texture in the
block pipeline's own tightly-packed layout, the pinned descriptor
tables (D-ISA-13 forms), and the TEX tunnel bindings; launches
the TEX block
binary standalone; and posts one lgpu_tex_req per case with all 32
lanes at the case coordinates (identical lane coordinates give
rho = 0, the oracle's is_lod=0 magnification semantics; SAMPLE_LOD
carries the case lod). Negative cases check the D-ISA-13 handle
bounds rules.

M3 update: tex.load is implemented by the TEX block (the direct
texel path, G7 scope), so the M2 "tex.load unimplemented"
negative is replaced by a positive LOAD case checked against the
pattern data itself (byte/255 per channel) plus a LOAD
bad-handle negative. The M2 result stands for M2; this checker
now gates the M3 form.

Usage: tex_block_diff.py <blocks_dir> <work_dir>
Exit 0 iff every case matches and every negative faults.
"""
import os
import struct
import subprocess
import sys
import time

sys.path.insert(0, "/Local/chenpeng/riscv-isa-sim/xlgpu")
from tex_oracle import expected, level_data, level_dim, LEVELS, f32  # noqa: E402
from tex_cases_def import CASES, SAMPLERS  # noqa: E402

GPU_SIZE = 64 << 20
REG_SIZE = 4096

# Fabric stream tunnels (lgpu_stream.h; fabric stage 1): the
# checker drives the TEX_REQ / TEX_RESP tunnels through the
# fabric backing file directly, as it drove the memory rings —
# the layout is pinned in lgpu_stream.h. It also plays the
# firmware's configuration role: bindings are programmed into
# the GPU image and committed (TUN_COMMIT) before the block
# launches, and the block's stream layer activates the set.
FAB_HDR_SIZE = 4096
FAB_STATE_OFF = 64
FAB_TUN_STRIDE = 64 * 1408
FAB_SIZE = FAB_HDR_SIZE + 24 * FAB_TUN_STRIDE
OFF_TUNTAB = 0x3FF3000
OFF_TUNSTAT = 0x3FF4000
REG_TUN_COMMIT = 0x114
TUN_TEX_REQ, TUN_TEX_RESP = 6, 7
BLK_SH, BLK_TEX = 4, 5

OFF_TEXIMG = 0x2E00000
OFF_IMGTAB = 0x2F00000
OFF_SAMPTAB = 0x2F10000
REG_BLOCK_DB = 0x040
BLK_TEX = 5

REQ_SIZE = 1408
RESP_SIZE = 1024
F3_SAMPLE, F3_SAMPLE_LOD, F3_LOAD = 0, 2, 5
# Landing 2: the size/levels query is the dquery group now
# (group tag 8 in the record's group field; funct3 selects).
DQ_SIZE, DQ_LEVELS = 0, 1
DQ_SAMPLES = 2  # gates item 7: the samples form (side table)
GROUP_DQUERY = 8


def fbits(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def write_bindings(gpu, reg, bindings):
    for tun, (prod, cons, depth) in bindings.items():
        struct.pack_into("<8I", gpu, OFF_TUNTAB + tun * 32,
                         tun, prod, cons, 1, depth, 0, 0, 0)
    struct.pack_into("<I", reg, REG_TUN_COMMIT, 1)


def fab_push(fabf, gmf, tun, depth, rec):
    fabf.seek(FAB_STATE_OFF + tun * 16)
    head, tail = struct.unpack("<II", fabf.read(8))
    assert head - tail < depth, "tunnel full"
    fabf.seek(FAB_HDR_SIZE + tun * FAB_TUN_STRIDE +
              (head % depth) * len(rec))
    fabf.write(rec)
    fabf.flush()
    fabf.seek(FAB_STATE_OFF + tun * 16)
    fabf.write(struct.pack("<I", head + 1))
    fabf.flush()
    gmf.seek(OFF_TUNSTAT + tun * 32)
    gmf.write(struct.pack("<Q", head + 1))
    gmf.flush()


def fab_pop(fabf, gmf, tun, depth, rec_size):
    fabf.seek(FAB_STATE_OFF + tun * 16)
    head, tail = struct.unpack("<II", fabf.read(8))
    if head == tail:
        return None
    fabf.seek(FAB_HDR_SIZE + tun * FAB_TUN_STRIDE +
              (tail % depth) * rec_size)
    rec = fabf.read(rec_size)
    fabf.seek(FAB_STATE_OFF + tun * 16 + 4)
    fabf.write(struct.pack("<I", tail + 1))
    fabf.flush()
    gmf.seek(OFF_TUNSTAT + tun * 32 + 8)
    gmf.write(struct.pack("<Q", tail + 1))
    gmf.flush()
    return rec


def build_req(rid, funct3, aux, active, img_h, samp_h, coords, lod,
              level=0, group=0):
    b = bytearray(REQ_SIZE)
    struct.pack_into("<IIII", b, 0, 1, funct3, aux, group)
    struct.pack_into("<Q", b, 16, rid)
    struct.pack_into("<QQ", b, 24, OFF_IMGTAB, OFF_SAMPTAB)
    struct.pack_into("<II", b, 40, LEVELS * 32, len(SAMPLERS) * 16)
    struct.pack_into("<II", b, 48, active, 0)
    for l in range(32):
        struct.pack_into("<Q", b, 56 + 8 * l, img_h)
        struct.pack_into("<Q", b, 312 + 8 * l, samp_h)
        u, v = coords
        struct.pack_into("<ffff", b, 568 + 16 * l, u, v, 0.0, 0.0)
        struct.pack_into("<f", b, 1080 + 4 * l, lod)
        struct.pack_into("<I", b, 1208 + 4 * l, level)
    return bytes(b)


def main():
    blocks_dir, work = sys.argv[1], sys.argv[2]
    os.makedirs(work, exist_ok=True)
    gpu_path = os.path.join(work, "gpu.bin")
    reg_path = os.path.join(work, "reg.bin")
    gpu = bytearray(GPU_SIZE)
    reg = bytearray(REG_SIZE)

    # texture: levels tightly packed in our layout
    off = OFF_TEXIMG
    level_off = []
    for l in range(LEVELS):
        data = level_data(l)
        level_off.append(off)
        gpu[off:off + len(data)] = data
        off += len(data)
    # image descriptor table: one 32B entry per mip level
    for l in range(LEVELS):
        d = level_dim(l)
        struct.pack_into("<QIIIII4B", gpu, OFF_IMGTAB + 32 * l,
                         level_off[l], d * 4, d * d * 4, d, d, 1,
                         1, 2, 0, LEVELS)
    # gates item 7: the per-entry samples side table (lgpu_m2.h
    # position convention: after the descriptor table, the
    # sample-stride table and the sparse side table; those two
    # regions stay zero here -- single-sample addressing / dense,
    # as the builders publish for block scenes). The samples
    # values are deliberately mixed so an entry mix-up in either
    # consumer cannot pass silently.
    ENTRY_SAMPLES = [1, 2, 4, 8] + [1] * (LEVELS - 4)
    off_samples = OFF_IMGTAB + LEVELS * (32 + 4 + 32)
    for l in range(LEVELS):
        struct.pack_into("<I", gpu, off_samples + 4 * l,
                         ENTRY_SAMPLES[l])
    # sampler descriptor table: the S3 sampler set, pinned form
    for i, s in enumerate(SAMPLERS):
        struct.pack_into("<BBBBBBBBfBBBB", gpu, OFF_SAMPTAB + 16 * i,
                         s["wrap_s"], s["wrap_t"], s["wrap_r"],
                         s["min_filter"], s["mag_filter"],
                         s["mip_filter"], 0, 0,
                         s["lod_bias"], s["min_lod_x16"],
                         s["max_lod_x16"], 0, 0)
    # gates item 8: a second descriptor table + texel region for
    # the DESC_FMT 64-bit storage cases. 4x2 texels of 8 bytes,
    # row_stride 32, one entry per format; the pattern gives every
    # texel distinct low/high halves and makes adjacent texels
    # differ in both halves, so a 4-byte texel assumption (in
    # addressing or in the move) cannot pass silently.
    OFF_STODATA = 0x3100000
    OFF_STOTAB = 0x3180000
    STO_FMTS = [9, 13, 14, 15, 16, 17, 7, 8]

    def sto_lo(t):
        return 0xA5000000 | (t << 12) | 0x03C

    def sto_hi(t):
        return 0x5A000000 | ((7 - t) << 12) | 0xC30

    for e, fmt in enumerate(STO_FMTS):
        base = OFF_STODATA + e * 64
        for t in range(8):
            struct.pack_into("<II", gpu, base + t * 8,
                             sto_lo(t), sto_hi(t))
        struct.pack_into("<QIIIII4B", gpu, OFF_STOTAB + 32 * e,
                         base, 32, 64, 4, 2, 1, fmt, 2, 0, 1)
    # tunnel bindings (committed before the block launches)
    write_bindings(gpu, reg, {TUN_TEX_REQ: (BLK_SH, BLK_TEX, 16),
                              TUN_TEX_RESP: (BLK_TEX, BLK_SH, 16)})
    with open(gpu_path, "wb") as f:
        f.write(gpu)
    with open(reg_path, "wb") as f:
        f.write(reg)
    with open(gpu_path + ".fab", "wb") as f:
        f.truncate(FAB_SIZE)

    tex_bin = os.path.join(blocks_dir, "bin", "lgpu_tex")
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = (
        "/Local/chenpeng/lavapipe-demo/deps/llvm/lib/"
        "x86_64-unknown-linux-gnu:" + env.get("LD_LIBRARY_PATH", ""))
    proc = subprocess.Popen([tex_bin, gpu_path, reg_path],
                            stderr=subprocess.PIPE, text=True, env=env)
    try:
        # wait for the block's status word (doorbell pair status = 1)
        deadline = time.time() + 30
        while time.time() < deadline:
            with open(reg_path, "rb") as f:
                f.seek(REG_BLOCK_DB + 8 * BLK_TEX + 4)
                if struct.unpack("<I", f.read(4))[0] == 1:
                    break
            if proc.poll() is not None:
                raise RuntimeError("lgpu_tex exited early: " +
                                   proc.stderr.read())
            time.sleep(0.05)
        else:
            raise RuntimeError("lgpu_tex did not come up")

        # buffering=0 is load-bearing: a buffered reader can serve
        # stale bytes for a file another process updates via mmap.
        gm = open(gpu_path, "r+b", buffering=0)
        fabf = open(gpu_path + ".fab", "r+b", buffering=0)

        def post(req_bytes):
            fab_push(fabf, gm, TUN_TEX_REQ, 16, req_bytes)
            # wait for a response
            deadline = time.time() + 20
            while time.time() < deadline:
                resp = fab_pop(fabf, gm, TUN_TEX_RESP, 16, RESP_SIZE)
                if resp is not None:
                    return resp
                if proc.poll() is not None:
                    raise RuntimeError("lgpu_tex died mid-run")
                time.sleep(0.002)
            raise RuntimeError("response timeout")

        # cases.bin for the reference driver: the sample cases
        # plus the two dquery cases, as lgpu_tex_req records.
        # Cases carrying a min-lod operand (7th field, 2026-12-14)
        # are skipped: the pinned fabric tex record carries no
        # min-lod (block-side carriage deferred with the section-6
        # record, the comparator/offsets class); their coverage is
        # the Spike directed suite's. The skip is printed per case.
        sample_cases = []
        for case in CASES:
            case = tuple(case) + (None,) * (7 - len(case))
            if case[6] is not None:
                print(f"SKIP (min-lod operand, no block carriage): "
                      f"{case[0]}")
            else:
                sample_cases.append(case[:6])
        case_reqs = []
        rid = 1
        for (name, is_lod, samp_idx, u, v, lod) in sample_cases:
            f3 = F3_SAMPLE_LOD if is_lod else F3_SAMPLE
            case_reqs.append((name, build_req(
                rid, f3, 0, 0xFFFFFFFF, 0, samp_idx * 16,
                (f32(u), f32(v)), f32(lod))))
            rid += 1
        case_reqs.append(("dquery.levels", build_req(
            rid, DQ_LEVELS, 0, 0xFFFFFFFF, 0, 0, (0.0, 0.0), 0.0,
            group=GROUP_DQUERY)))
        rid += 1
        case_reqs.append(("dquery.size L2", build_req(
            rid, DQ_SIZE, 0, 0xFFFFFFFF, 0, 0, (0.0, 0.0), 0.0,
            level=2, group=GROUP_DQUERY)))
        rid += 1
        # gates item 7: dquery.samples per entry (the published
        # counts are 1/2/4/8 for entries 0..3) plus a mixed-lane
        # case whose lanes address different entries, so a wrong
        # entry index in either consumer shows.
        for e in range(4):
            case_reqs.append((f"dquery.samples E{e}", build_req(
                rid, DQ_SAMPLES, 0, 0xFFFFFFFF, e * 32, 0,
                (0.0, 0.0), 0.0, group=GROUP_DQUERY)))
            rid += 1
        mixed = bytearray(build_req(
            rid, DQ_SAMPLES, 0, 0xFFFFFFFF, 0, 0, (0.0, 0.0), 0.0,
            group=GROUP_DQUERY))
        for l in range(32):
            struct.pack_into("<Q", mixed, 56 + 8 * l, (l % 4) * 32)
        case_reqs.append(("dquery.samples mixed", bytes(mixed)))
        rid += 1
        cases_path = os.path.join(work, "cases.bin")
        with open(cases_path, "wb") as f:
            for _, req in case_reqs:
                f.write(req)
        exp_path = os.path.join(work, "expected.bin")
        refd = os.path.join(blocks_dir, "bin", "lgpu_tex_refd")
        env = dict(os.environ)
        env["LD_LIBRARY_PATH"] = (
            "/Local/chenpeng/lavapipe-demo/deps/llvm/lib/"
            "x86_64-unknown-linux-gnu:" + env.get("LD_LIBRARY_PATH", ""))
        subprocess.run([refd, gpu_path, cases_path, exp_path],
                       check=True, env=env, capture_output=True,
                       text=True)
        with open(exp_path, "rb") as f:
            exp_blob = f.read()
        assert len(exp_blob) == len(case_reqs) * RESP_SIZE

        fails = 0
        oracle_agree = 0
        samples_resp = {}
        for i, (name, req) in enumerate(case_reqs):
            resp = post(req)
            if name.startswith("dquery.samples"):
                samples_resp[name] = resp
            exp_resp = exp_blob[i * RESP_SIZE:(i + 1) * RESP_SIZE]
            if resp != exp_resp:
                fails += 1
                gst = struct.unpack_from("<I", resp, 8)[0]
                est = struct.unpack_from("<I", exp_resp, 8)[0]
                got = [struct.unpack_from("<I", resp, 16 + 4 * c)[0]
                       for c in range(4)]
                expv = [struct.unpack_from("<I", exp_resp, 16 + 4 * c)[0]
                        for c in range(4)]
                print(f"FAIL {name}: status {gst} vs {est}, lane0 "
                      f"{[hex(x) for x in got]} vs "
                      f"{[hex(x) for x in expv]}")
            # informational: float-oracle agreement (sample cases)
            if i < len(sample_cases):
                _, is_lod, samp_idx, u, v, lod = sample_cases[i]
                got = [struct.unpack_from("<I", resp, 16 + 4 * c)[0]
                       for c in range(4)]
                if got == expected(SAMPLERS[samp_idx], f32(u), f32(v),
                                   f32(lod), is_lod):
                    oracle_agree += 1
        # gates item 7: driver-side expectations for the samples
        # cases -- checked against the values this driver
        # published per entry, so a position-convention misread
        # shared by block and reference cannot pass silently.
        # lgpu_tex_resp.size_result sits at byte 528 (after the
        # 16-byte header and rgba[32][4]).
        SZR = 528
        for e in range(4):
            resp = samples_resp[f"dquery.samples E{e}"]
            st = struct.unpack_from("<I", resp, 8)[0]
            vals = [struct.unpack_from("<Q", resp, SZR + 8 * l)[0]
                    for l in range(32)]
            ok = st == 0 and all(v == ENTRY_SAMPLES[e] for v in vals)
            print(f"dquery.samples E{e}: status={st} expect "
                  f"{ENTRY_SAMPLES[e]} "
                  f"{'OK' if ok else 'FAIL ' + str(vals[:4])}")
            if not ok:
                fails += 1
        resp = samples_resp["dquery.samples mixed"]
        st = struct.unpack_from("<I", resp, 8)[0]
        vals = [struct.unpack_from("<Q", resp, SZR + 8 * l)[0]
                for l in range(32)]
        ok = st == 0 and all(vals[l] == ENTRY_SAMPLES[l % 4]
                             for l in range(32))
        print(f"dquery.samples mixed: status={st} "
              f"{'OK' if ok else 'FAIL ' + str(vals[:8])}")
        if not ok:
            fails += 1
        print(f"cases: {len(case_reqs) - fails}/{len(case_reqs)} "
              f"bit-exact vs sim service")
        print(f"float-oracle agreement (informational): "
              f"{oracle_agree}/{len(sample_cases)}")

        # negatives: each must FAULT (status 1)
        negs = [
            ("img handle past table", build_req(
                rid, F3_SAMPLE, 0, 0xFFFFFFFF, LEVELS * 32, 0,
                (0.5, 0.5), 0.0)),
            ("img handle misaligned", build_req(
                rid + 1, F3_SAMPLE, 0, 0xFFFFFFFF, 16, 0,
                (0.5, 0.5), 0.0)),
            ("samp handle past table", build_req(
                rid + 2, F3_SAMPLE, 0, 0xFFFFFFFF, 0,
                len(SAMPLERS) * 16, (0.5, 0.5), 0.0)),
            ("tex.load bad handle (M3)", build_req(
                rid + 3, F3_LOAD, 0, 0xFFFFFFFF, LEVELS * 32, 0,
                (0.5, 0.5), 0.0)),
        ]
        for name, req in negs:
            resp = post(req)
            status = struct.unpack_from("<I", resp, 8)[0]
            print(f"negative {name}: status={status} "
                  f"{'OK' if status == 1 else 'FAIL'}")
            if status != 1:
                fails += 1
        # M3 positive: tex.load reads the level-0 texel directly.
        # Coords travel as integer bit patterns in the coord slots.
        def int_as_float(i):
            return struct.unpack("<f", struct.pack("<i", i))[0]

        lx, ly = 37, 91
        ldata = level_data(0)
        lw = level_dim(0)
        loff = (ly * lw + lx) * 4
        exp_load = [fbits(ldata[loff + c] / 255.0) for c in range(4)]
        resp = post(build_req(
            rid + 4, F3_LOAD, 0, 0xFFFFFFFF, 0, 0,
            (int_as_float(lx), int_as_float(ly)), 0.0))
        status = struct.unpack_from("<I", resp, 8)[0]
        got_load = [struct.unpack_from("<I", resp, 16 + 4 * c)[0]
                    for c in range(4)]
        load_ok = status == 0 and got_load == exp_load
        print(f"tex.load positive (M3): status={status} lane0="
              f"{[hex(x) for x in got_load]} "
              f"{'OK' if load_ok else 'FAIL vs ' + str([hex(x) for x in exp_load])}")
        if not load_ok:
            fails += 1
        # ---- gates item 8: DESC_FMT 64-bit storage coverage ----
        # Expectations are computed here from the pattern this
        # driver published (the reference driver faults LOAD/STORE
        # by design -- the direct texel path is not its scope).
        F3_STORE = 6
        GROUP_IATOM = 4
        IA_ADD, IA_SUB, IA_MIN, IA_XCHG = 0, 1, 2, 7

        def build_sreq(rid_, funct3, aux, group, entry, c, lodv,
                       levelv, active=0xFFFFFFFF):
            b = bytearray(REQ_SIZE)
            struct.pack_into("<IIII", b, 0, 1, funct3, aux, group)
            struct.pack_into("<Q", b, 16, rid_)
            struct.pack_into("<QQ", b, 24, OFF_STOTAB, OFF_SAMPTAB)
            struct.pack_into("<II", b, 40, len(STO_FMTS) * 32,
                             len(SAMPLERS) * 16)
            struct.pack_into("<II", b, 48, active, 0)
            for l in range(32):
                struct.pack_into("<Q", b, 56 + 8 * l, entry * 32)
                struct.pack_into("<IIII", b, 568 + 16 * l,
                                 c[0] & 0xFFFFFFFF, c[1] & 0xFFFFFFFF,
                                 c[2], c[3])
                struct.pack_into("<I", b, 1080 + 4 * l, lodv)
                struct.pack_into("<I", b, 1208 + 4 * l, levelv)
            return bytes(b)

        def rstat(resp):
            return struct.unpack_from("<I", resp, 8)[0]

        def rrgba(resp, l=0):
            return [struct.unpack_from("<I", resp,
                                       16 + 16 * l + 4 * cc)[0]
                    for cc in range(4)]

        def sto_texel(e, t):
            gm.seek(OFF_STODATA + e * 64 + t * 8)
            return struct.unpack("<II", gm.read(8))

        def sto_image(e):
            gm.seek(OFF_STODATA + e * 64)
            return gm.read(64)

        srid = [9000]

        def sreq(*a):
            srid[0] += 1
            return post(build_sreq(srid[0], *a))

        def check(name, ok, extra=""):
            print(f"item8 {name}: {'OK' if ok else 'FAIL ' + extra}")
            if not ok:
                fails_inc[0] += 1

        fails_inc = [0]
        # load/store on the raw-move formats {9, 13, 14, 15, 16}
        for e in range(5):
            fmt = STO_FMTS[e]
            r = sreq(F3_LOAD, 0, 0, e, (3, 1, 0, 0), 0, 0)
            check(f"fmt{fmt} load (3,1)",
                  rstat(r) == 0 and
                  rrgba(r) == [sto_lo(7), sto_hi(7), 0, 0],
                  str([hex(x) for x in rrgba(r)]))
            r = sreq(F3_LOAD, 0, 0, e, (0, 0, 0, 0), 0, 0)
            check(f"fmt{fmt} load (0,0)",
                  rstat(r) == 0 and
                  rrgba(r) == [sto_lo(0), sto_hi(0), 0, 0])
            before = sto_image(e)
            r = sreq(F3_STORE, 0, 0, e,
                     (1, 0, 0xDEADBEEF, 0x12345678),
                     0xFFFFFFFF, 0xEEEEEEEE)
            check(f"fmt{fmt} store (1,0)",
                  rstat(r) == 0 and
                  sto_texel(e, 1) == (0xDEADBEEF, 0x12345678) and
                  sto_texel(e, 0) == (sto_lo(0), sto_hi(0)) and
                  sto_texel(e, 2) == (sto_lo(2), sto_hi(2)))
            r = sreq(F3_LOAD, 0, 0, e, (1, 0, 0, 0), 0, 0)
            check(f"fmt{fmt} load-back (1,0)",
                  rstat(r) == 0 and
                  rrgba(r) == [0xDEADBEEF, 0x12345678, 0, 0])
            img_now = sto_image(e)
            r = sreq(F3_STORE, 0, 0, e,
                     (4, 0, 0x11111111, 0x22222222), 0, 0)
            check(f"fmt{fmt} store OOB dropped",
                  rstat(r) == 0 and sto_image(e) == img_now)
            r = sreq(F3_LOAD, 0, 0, e, (4, 0, 0, 0), 0, 0)
            check(f"fmt{fmt} load OOB zero",
                  rstat(r) == 0 and rrgba(r) == [0, 0, 0, 0])
            _ = before
        # iatom: 64-bit forms (entries 3/4), 32-bit control
        # (entry 7). The RMW is per-lane in the record model, so
        # the iatom cases run with a single active lane -- a full
        # mask would apply the RMW 32 times at the same texel.
        r = sreq(F3_STORE, 0, 0, 3, (2, 0, 0xFFFFFFFF, 0x00000002),
                 0, 0)
        r = sreq(IA_ADD, 0, GROUP_IATOM, 3, (2, 0, 0, 0), 2, 0, 1)
        check("iatom64 add carry", rstat(r) == 0 and
              rrgba(r)[:2] == [0xFFFFFFFF, 0x00000002] and
              sto_texel(3, 2) == (0x00000001, 0x00000003),
              str([hex(x) for x in rrgba(r)]))
        r = sreq(IA_XCHG, 0, GROUP_IATOM, 3, (2, 0, 0, 0),
                 0xAAAAAAAA, 0xBBBBBBBB, 1)
        check("iatom64 xchg", rstat(r) == 0 and
              rrgba(r)[:2] == [0x00000001, 0x00000003] and
              sto_texel(3, 2) == (0xAAAAAAAA, 0xBBBBBBBB))
        r = sreq(F3_STORE, 0, 0, 4, (0, 1, 0xFFFFFFFB, 0xFFFFFFFF),
                 0, 0)
        r = sreq(IA_MIN, 0, GROUP_IATOM, 4, (0, 1, 0, 0), 3, 0, 1)
        check("iatom64 smin keep", rstat(r) == 0 and
              rrgba(r)[:2] == [0xFFFFFFFB, 0xFFFFFFFF] and
              sto_texel(4, 4) == (0xFFFFFFFB, 0xFFFFFFFF))
        r = sreq(IA_MIN, 0, GROUP_IATOM, 4, (0, 1, 0, 0),
                 0xFFFFFFF7, 0xFFFFFFFF, 1)
        check("iatom64 smin take", rstat(r) == 0 and
              rrgba(r)[:2] == [0xFFFFFFFB, 0xFFFFFFFF] and
              sto_texel(4, 4) == (0xFFFFFFF7, 0xFFFFFFFF))
        r = sreq(F3_STORE, 0, 0, 3, (1, 1, 5, 0), 0, 0)
        r = sreq(IA_SUB, 0, GROUP_IATOM, 3, (1, 1, 0, 0), 7, 0, 1)
        check("iatom64 sub borrow", rstat(r) == 0 and
              rrgba(r)[:2] == [5, 0] and
              sto_texel(3, 5) == (0xFFFFFFFE, 0xFFFFFFFF))
        r = sreq(IA_ADD, 0, GROUP_IATOM, 7, (0, 0, 0, 0),
                 0x11111111, 0x99999999, 1)
        check("iatom32 control", rstat(r) == 0 and
              rrgba(r)[0] == sto_lo(0) and
              sto_texel(7, 0) == ((sto_lo(0) + 0x11111111) &
                                  0xFFFFFFFF, sto_hi(0)))
        img3 = sto_image(3)
        r = sreq(IA_ADD, 0, GROUP_IATOM, 3, (4, 0, 0, 0), 1, 0, 1)
        check("iatom64 OOB dropped", rstat(r) == 0 and
              rrgba(r)[:2] == [0, 0] and sto_image(3) == img3)
        # negatives: each must FAULT (status 1)
        for name, rq in [
            ("load fmt17", (F3_LOAD, 0, 0, 5, (0, 0, 0, 0), 0, 0)),
            ("store fmt7", (F3_STORE, 0, 0, 6, (0, 0, 1, 2), 3, 4)),
            ("load fmt8", (F3_LOAD, 0, 0, 7, (0, 0, 0, 0), 0, 0)),
            ("iatom fmt9", (IA_ADD, 0, GROUP_IATOM, 0,
                            (0, 0, 0, 0), 1, 0)),
            ("iatom fmt13", (IA_ADD, 0, GROUP_IATOM, 1,
                             (0, 0, 0, 0), 1, 0)),
            ("iatom fmt17", (IA_ADD, 0, GROUP_IATOM, 5,
                             (0, 0, 0, 0), 1, 0)),
        ]:
            r = sreq(*rq)
            check(f"negative {name}", rstat(r) == 1,
                  f"status={rstat(r)}")
        fails += fails_inc[0]
        print("CHECKER:", "PASS" if fails == 0 else f"FAIL ({fails})")
        return 1 if fails else 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()


if __name__ == "__main__":
    sys.exit(main())

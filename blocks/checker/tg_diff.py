#!/usr/bin/env python3
"""tg_diff.py -- TG gate (ADR-0016): the lgpu_tg block vs the
host generator, bit-exact, through the real block interface.

The checker plays the firmware's producer role (the
m5_ray_diff precedent): it creates the GPU-space and register
images, programs the Q_TG ring header, launches bin/lgpu_tg,
and per job posts the request on the ring, rings the TG
doorbell, and polls the TG status word for the job seq --
exactly tg_dispatch's form in the firmware. Points/indices
are read back from the job's GPU-memory buffers and compared
bit-exact against the oracle: the host CHWTessellator
(mesa auxiliary/tessellator) compiled at gate time
(tg_refd.cpp), driven over the same job list.

Coverage: 3 domains x 4 spacings (equal/pow2/fractional-odd/
fractional-even) x 4 output primitives (point/line/cw/ccw) x
directed factor sets -- minimum, L=64 quad (4225 points +
24576 indices), L=64 tri/isoline, fractional and asymmetric
factors, picture-frame epsilon, culled patches (outer 0 /
negative / NaN), clamped over-range factors. Plus protocol
checks: bad domain -> BAD_REQ with completion posted, output
capacity below generation -> OVERFLOW with no write past the
capacity (sentinel), and the stats request counter.

Usage: tg_diff.py <run_dir> <blocks_dir>
Exit 0 iff every check passes.
"""
import math
import mmap
import os
import struct
import subprocess
import sys
import time

GPU_SIZE = 64 << 20
REG_SIZE = 4096
R_BLOCK_DB = 0x040
BLK_TG = 8
OFF_Q_TG = 0x3FF5000
RING_N = 16
OFF_POINTS = 0x2A00000   # arena2 region, checker-placed buffers
OFF_INDICES = 0x2A10000
OFF_RESULT = 0x2A20000
OFF_STATS = 0x2200000
MAX_POINTS = 4225
MAX_INDICES = 24576
MESA_TESS = "/Local/chenpeng/mesa-lgpu/src/gallium/auxiliary/tessellator"

fails = []


def check(name, cond, extra=""):
    print(("check ok: " if cond else "GATE FAIL: ") + name +
          ((" (%s)" % extra) if extra else ""))
    if not cond:
        fails.append(name)


def fb(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


FACTOR_SETS = [
    (1, 1, 1, 1, 1, 1),
    (2, 2, 2, 2, 2, 2),
    (4, 3, 5, 2, 6, 3),
    (16, 16, 16, 16, 16, 16),
    (64, 64, 64, 64, 64, 64),
    (63, 63, 63, 63, 63, 63),
    (2.5, 3.7, 1.5, 63.5, 5.25, 0.5),
    (1.0000153, 4, 4, 4, 1, 1),
    (0, 4, 4, 4, 4, 4),          # culled
    (-1, 4, 4, 4, 4, 4),         # culled
    (math.nan, 4, 4, 4, 4, 4),   # culled
    (4, 4, 4, 4, 0, 0),          # inner clamped
    (100, 0.5, 65, 2, 1, 64),    # clamped over-range
    (7, 1, 7, 1, 7, 1),
]


def jobs():
    out = []
    for dom in range(3):
        for spacing in range(4):
            for outp in range(4):
                for f in FACTOR_SETS:
                    out.append((dom, spacing, outp, [fb(x) for x in f]))
    return out


def run_oracle(run_dir, job_list):
    os.makedirs(run_dir, exist_ok=True)
    refd = os.path.join(run_dir, "tg_refd")
    subprocess.run(
        ["g++", "-O2", "-I" + MESA_TESS, "-I/Local/chenpeng/mesa-lgpu/src",
         os.path.join(os.path.dirname(os.path.abspath(__file__)),
                      "tg_refd.cpp"),
         os.path.join(MESA_TESS, "tessellator.cpp"), "-o", refd],
        check=True, capture_output=True, text=True)
    inp = "".join("%d %d %d %s\n" % (d, s, o, " ".join("%08x" % x for x in f))
                  for d, s, o, f in job_list)
    r = subprocess.run([refd], input=inp, capture_output=True, text=True,
                       check=True, timeout=300)
    lines = r.stdout.splitlines()
    assert len(lines) == 2 * len(job_list), (len(lines), len(job_list))
    oracle = []
    for i in range(len(job_list)):
        npts, nidx = (int(x) for x in lines[2 * i].split())
        words = [int(x, 16) for x in lines[2 * i + 1].split()]
        assert len(words) == 2 * npts + nidx, (i, len(words), npts, nidx)
        oracle.append((npts, nidx, words[:2 * npts], words[2 * npts:]))
    return oracle


class Tg:
    def __init__(self, run_dir, blocks):
        os.makedirs(run_dir, exist_ok=True)
        self.gpu_path = os.path.join(run_dir, "gpu_space.bin")
        self.reg_path = os.path.join(run_dir, "regfile.bin")
        for p, s in ((self.gpu_path, GPU_SIZE), (self.reg_path, REG_SIZE)):
            with open(p, "wb") as f:
                f.truncate(s)
        self.regf = open(self.reg_path, "r+b")
        self.reg = mmap.mmap(self.regf.fileno(), REG_SIZE)
        struct.pack_into("<II", self.reg, 0, 0x4C475055, 0x00010000)
        self.gpuf = open(self.gpu_path, "r+b")
        self.gpu = mmap.mmap(self.gpuf.fileno(), GPU_SIZE)
        # Q_TG ring header: magic, version, n_entries, entry_size,
        # head, tail.
        struct.pack_into("<IIIIII", self.gpu, OFF_Q_TG, 0x52494E47,
                         0x00010000, RING_N, 128, 0, 0)
        self.gpu.flush()
        self.head = 0
        self.proc = subprocess.Popen(
            [os.path.join(blocks, "bin/lgpu_tg"), self.gpu_path,
             self.reg_path, "0"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.wait_status(1)

    def status(self):
        return struct.unpack_from("<I", self.reg,
                                  R_BLOCK_DB + 8 * BLK_TG + 4)[0]

    def wait_status(self, seq, timeout=60):
        t0 = time.time()
        while time.time() - t0 < timeout:
            if self.status() == seq:
                return
            if self.proc.poll() is not None:
                raise SystemExit("GATE FAIL: lgpu_tg exited %d, status "
                                 "0x%x waiting seq %d" %
                                 (self.proc.returncode, self.status(), seq))
            time.sleep(0.001)
        raise SystemExit("GATE FAIL: timeout waiting TG status %d (at %d)"
                         % (seq, self.status()))

    def post(self, seq, dom, spacing, outp, factors,
             points_cap=MAX_POINTS, indices_cap=MAX_INDICES):
        req = struct.pack(
            "<IIIIII6IQIIQIIQ10I", 1, seq, dom, spacing, outp, 0,
            *factors, OFF_POINTS, points_cap, 0,
            OFF_INDICES, indices_cap, 0, OFF_RESULT, *([0] * 10))
        assert len(req) == 128
        slot = OFF_Q_TG + 64 + (self.head % RING_N) * 128
        self.gpu[slot:slot + 128] = req
        self.gpu.flush()
        self.head += 1
        struct.pack_into("<I", self.gpu, OFF_Q_TG + 16, self.head)
        self.gpu.flush()
        struct.pack_into("<I", self.reg, R_BLOCK_DB + 8 * BLK_TG, seq)
        self.reg.flush()
        self.wait_status(seq)
        magic, rseq, status, npts, nidx = struct.unpack_from(
            "<IIIII", self.gpu, OFF_RESULT)
        return magic, rseq, status, npts, nidx

    def read_points(self, n):
        return list(struct.unpack_from("<%dI" % (2 * n), self.gpu,
                                       OFF_POINTS))

    def read_indices(self, n):
        return list(struct.unpack_from("<%dH" % n, self.gpu, OFF_INDICES))

    def close(self):
        self.proc.terminate()
        try:
            out, _ = self.proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            out, _ = self.proc.communicate()
        print(out, end="")


def main():
    run_dir, blocks = sys.argv[1], sys.argv[2]
    job_list = jobs()
    oracle = run_oracle(run_dir, job_list)
    tg = Tg(run_dir, blocks)
    seq = 100
    bad = 0
    maxpts = maxidx = 0
    for (dom, spacing, outp, factors), (npts, nidx, pts, idx) in \
            zip(job_list, oracle):
        seq += 1
        magic, rseq, status, rnpts, rnidx = tg.post(
            seq, dom, spacing, outp, factors)
        ok = (magic == 0x54475231 and rseq == seq and status == 0 and
              rnpts == npts and rnidx == nidx and
              tg.read_points(npts) == pts and
              tg.read_indices(nidx) == idx)
        maxpts = max(maxpts, npts)
        maxidx = max(maxidx, nidx)
        if not ok:
            bad += 1
            if bad <= 5:
                print("job mismatch dom=%d spacing=%d out=%d factors=%s "
                      "status=%d counts %d/%d vs oracle %d/%d" %
                      (dom, spacing, outp,
                       ["%08x" % x for x in factors], status, rnpts,
                       rnidx, npts, nidx))
    check("tg differential vs host generator bit-exact",
          bad == 0, "%d jobs, max %d points / %d indices, %d bad" %
          (len(job_list), maxpts, maxidx, bad))

    # Protocol: bad domain completes with BAD_REQ.
    seq += 1
    _, _, status, _, _ = tg.post(seq, 7, 0, 3, [fb(4)] * 6)
    check("bad domain -> BAD_REQ, completion posted", status == 1,
          "status=%d" % status)

    # Protocol: capacity below generation -> OVERFLOW, sentinel
    # past the capacity untouched.
    sentinel = b"\xa5" * 64
    tg.gpu[OFF_POINTS + 10 * 8:OFF_POINTS + 10 * 8 + 64] = sentinel
    tg.gpu[OFF_INDICES + 10 * 2:OFF_INDICES + 10 * 2 + 64] = sentinel
    tg.gpu.flush()
    seq += 1
    _, _, status, npts, nidx = tg.post(seq, 0, 0, 3, [fb(16)] * 6,
                                       points_cap=10, indices_cap=10)
    check("small capacity -> OVERFLOW with full counts",
          status == 2 and npts == 289 and nidx == 1536,
          "status=%d counts=%d/%d" % (status, npts, nidx))
    check("no write past capacity (sentinel)",
          bytes(tg.gpu[OFF_POINTS + 80:OFF_POINTS + 144]) == sentinel and
          bytes(tg.gpu[OFF_INDICES + 20:OFF_INDICES + 84]) == sentinel)

    # Stats: requests consumed = differential jobs + overflow job
    # (the BAD_REQ job is an error, not a consumed request).
    reqs = struct.unpack_from("<Q", tg.gpu,
                              OFF_STATS + 128 * BLK_TG)[0]
    check("stats request counter", reqs == len(job_list) + 1,
          "reqs=%d" % reqs)
    tg.close()
    if fails:
        print("TG GATE FAILED:", fails)
        return 1
    print("TG GATE PASSED (%d jobs)" % len(job_list))
    return 0


if __name__ == "__main__":
    sys.exit(main())

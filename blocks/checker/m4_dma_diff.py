#!/usr/bin/env python3
"""m4_dma_diff.py — directed checker for the M4-completed DMA job
set: LGPU_DMA_COPY_PITCH (the buffer<->image form with
pitch/layout conversion, plan §5's full descriptor form).

Drives the REAL lgpu_dma block binary over fresh space files:
  job 1: host (rows of 64 B at pitch 96) -> GPU (pitch 128)
  job 2: GPU (pitch 128) -> host (pitch 80)
and verifies both layouts byte-exactly, the untouched pitch
gaps, and the audit lines (op 5, result done).

Usage: m4_dma_diff.py <workdir> <blocks_dir>
"""
import mmap
import os
import struct
import subprocess
import sys
import time

HOST_SIZE = 16 << 20
GPU_SIZE = 64 << 20
REG_SIZE = 4096
DMA_MAGIC = 0x444D4152
VERSION = 0x00010000
JOB_SZ = 192
HDR_SZ = 64

SRC_HOST = 0x200000
DST_GPU = 0x1000000
DST_HOST = 0x300000
ROW_BYTES, ROWS = 64, 8
PITCH1, PITCH2, PITCH3 = 96, 128, 80

REG_DMA_DOORBELL = 0x02C
REG_BLOCK_DB = 0x040
BLK_DMA = 1


def row_bytes(r):
    return bytes(((r * 7 + i) & 0xFF) for i in range(ROW_BYTES))


class Dma:
    def __init__(self, workdir, blocks):
        os.makedirs(workdir, exist_ok=True)
        self.host_path = os.path.join(workdir, "host_space.bin")
        self.gpu_path = os.path.join(workdir, "gpu_space.bin")
        self.reg_path = os.path.join(workdir, "regfile.bin")
        self.audit_path = os.path.join(workdir, "dma_audit.log")
        for p, s in ((self.host_path, HOST_SIZE), (self.gpu_path, GPU_SIZE),
                     (self.reg_path, REG_SIZE)):
            with open(p, "wb") as f:
                f.truncate(s)
        if os.path.exists(self.audit_path):
            os.unlink(self.audit_path)
        self.hf = open(self.host_path, "r+b")
        self.host = mmap.mmap(self.hf.fileno(), HOST_SIZE)
        struct.pack_into("<IIIIII", self.host, 0, DMA_MAGIC, VERSION,
                         64, JOB_SZ, 0, 0)
        self.gf = open(self.gpu_path, "r+b")
        self.gpu = mmap.mmap(self.gf.fileno(), GPU_SIZE)
        self.rf = open(self.reg_path, "r+b")
        self.reg = mmap.mmap(self.rf.fileno(), REG_SIZE)
        self.proc = subprocess.Popen(
            [os.path.join(blocks, "bin", "lgpu_dma"), self.host_path,
             self.gpu_path, self.reg_path, self.audit_path],
            stdout=open(os.path.join(workdir, "dma.log"), "w"),
            stderr=subprocess.STDOUT)
        for _ in range(200):
            if struct.unpack_from("<I", self.reg,
                                  REG_BLOCK_DB + 8 * BLK_DMA + 4)[0] == 1:
                break
            time.sleep(0.05)
        else:
            raise RuntimeError("dma block never ready")
        self.seq = 0

    def post_pitch(self, src_space, src_off, dst_space, dst_off,
                   src_pitch, dst_pitch):
        self.seq += 1
        head = struct.unpack_from("<I", self.host, 16)[0]
        base = HDR_SZ + (head % 64) * JOB_SZ
        job = bytearray(JOB_SZ)
        struct.pack_into("<IIII", job, 0, 5, self.seq, src_space, dst_space)
        struct.pack_into("<QQQ", job, 16, src_off, dst_off,
                         ROWS * ROW_BYTES)
        struct.pack_into("<I", job, 40, 2)  # requester MEM
        # pitch params in the extended block (ct_msg area, +56)
        struct.pack_into("<IIII", job, 56, ROW_BYTES, ROWS,
                         src_pitch, dst_pitch)
        self.host[base:base + JOB_SZ] = job
        self.host.flush()
        struct.pack_into("<I", self.host, 16, head + 1)
        self.host.flush()
        struct.pack_into("<I", self.reg, REG_DMA_DOORBELL, self.seq)
        self.reg.flush()
        for _ in range(2000):
            st = struct.unpack_from("<I", self.host, base + 44)[0]
            if st == 1:
                return
            if st == 2:
                raise RuntimeError("COPY_PITCH job -> ERROR")
            time.sleep(0.005)
        raise RuntimeError("COPY_PITCH job timeout")

    def stop(self):
        self.proc.terminate()
        self.proc.wait(timeout=5)


def main():
    workdir, blocks = sys.argv[1], sys.argv[2]
    d = Dma(workdir, blocks)
    ok = True

    def check(name, cond):
        nonlocal ok
        print(("check ok: " if cond else "FAIL: ") + name)
        ok = ok and cond

    try:
        # Source layout: rows at pitch 96, gap bytes 0xEE.
        for r in range(ROWS):
            base = SRC_HOST + r * PITCH1
            d.host[base:base + ROW_BYTES] = row_bytes(r)
            for i in range(ROW_BYTES, PITCH1):
                d.host[base + i] = 0xEE
        d.host.flush()

        d.post_pitch(0, SRC_HOST, 1, DST_GPU, PITCH1, PITCH2)
        for r in range(ROWS):
            base = DST_GPU + r * PITCH2
            got = bytes(d.gpu[base:base + ROW_BYTES])
            check("gpu row %d payload exact" % r, got == row_bytes(r))
            gap = bytes(d.gpu[base + ROW_BYTES:base + PITCH2])
            check("gpu row %d pitch gap untouched (zeros)" % r,
                  gap == bytes(PITCH2 - ROW_BYTES))

        d.post_pitch(1, DST_GPU, 0, DST_HOST, PITCH2, PITCH3)
        for r in range(ROWS):
            base = DST_HOST + r * PITCH3
            got = bytes(d.host[base:base + ROW_BYTES])
            check("host row %d payload exact after round trip" % r,
                  got == row_bytes(r))
            gap = bytes(d.host[base + ROW_BYTES:base + PITCH3])
            check("host row %d pitch gap untouched (zeros)" % r,
                  gap == bytes(PITCH3 - ROW_BYTES))
    finally:
        d.stop()

    audit = open(d.audit_path).read()
    lines = [l for l in audit.splitlines() if l.startswith("job ")]
    check("audit has exactly the 2 COPY_PITCH jobs", len(lines) == 2)
    check("audit jobs are op=5 result=done",
          all("op=5" in l and "result=done" in l for l in lines))
    print("audit lines:")
    for l in lines:
        print("  " + l)
    if not ok:
        print("M4 DMA COPY_PITCH CHECK FAIL")
        return 1
    print("M4 DMA COPY_PITCH CHECK PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())

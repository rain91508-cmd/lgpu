#!/usr/bin/env python3
"""harness_m1.py — M1 supervisor for the LGPU block-validation phase.

Wires the full block pipeline for the triangle gate (plan S6 M1):

  host:  lgpu_fe -> lgpu_comp -> lgpu_mem -> lgpu_submit_draw -> lgpu_wsi
         (each maps host space + register page only; MEM/SUBMISSION
         self-audit that GPU space is not mapped)
  dma:   lgpu_dma (both spaces; every cross-space byte is its job)
  fw:    Spike + EXEC firmware (GPU space as DRAM, register page)
  gpu:   lgpu_geom, lgpu_rast, lgpu_sh, lgpu_be (GPU space + regfile)

Gate: completion verified by SUBMISSION; readback PNG pixel-exact
vs the contract golden (md5 + pngcmp vs tests/goldens/triangle.png);
every block on the path shows traffic in the stats region; the DMA
audit log holds only logged jobs; covered-lane count from the
backends equals the sim phase's known coverage (153,000 px).
"""
import hashlib
import mmap
import os
import struct
import subprocess
import sys
import time

NUM_SLICES = 5
CORES_PER_SLICE = 4

HOST_SIZE = 16 << 20
FAB_SIZE = 4096 + 24 * 64 * 1408  # fabric backing (lgpu_stream.h LGPU_FAB_SIZE)
GPU_SIZE = 64 << 20
REG_SIZE = 4096

R_MAGIC, R_VERSION, R_BOOT_GO, R_BOOT_ACK = 0x000, 0x004, 0x008, 0x00C
R_FW_CONSUMED, R_FW_COMPLETED = 0x108, 0x10C
R_BLOCK_DB = 0x040
BLK_DMA, BLK_GEOM, BLK_RAST, BLK_SH, BLK_BE = 1, 2, 3, 4, 6

GPU_OFF_CT_H2G = 0x1000000
GPU_OFF_CT_G2H = 0x1010000
HOST_OFF_DMA_RING = 0x000000
OFF_ARENA = 0x1300000
OFF_Q_GEOM = 0x1C00000
OFF_Q_RAST = 0x1C10000
OFF_Q_SH = 0x1C20000
OFF_Q_BE = 0x1E40000
OFF_STATS = 0x2200000
OFF_TILEINFO = 0x2208000
ARENA_TILES_OFF = 4096

CT_MAGIC = 0x43544C47
DMA_MAGIC = 0x444D4152
RING_MAGIC = 0x52494E47
VERSION = 0x00010000
GOLDEN_MD5 = "c04b34ff919861e468cd9fe3f76f9df9"
EXPECTED_COVERED = 153000


def make_file(path, size):
    with open(path, "wb") as f:
        f.truncate(size)


def u32(buf, off):
    return struct.unpack_from("<I", buf, off)[0]


def u64(buf, off):
    return struct.unpack_from("<Q", buf, off)[0]


def init_ring(buf, off, n, entry_size):
    struct.pack_into("<IIIIII", buf, off, RING_MAGIC, VERSION, n,
                     entry_size, 0, 0)


def main():
    run_dir, token = sys.argv[1], int(sys.argv[2], 0)
    blocks = sys.argv[3]           # blocks/ dir (repo)
    spike = sys.argv[4]
    fw_elf = sys.argv[5]
    bin_dir = os.path.join(blocks, "bin")
    os.makedirs(run_dir, exist_ok=True)
    host_path = os.path.join(run_dir, "host_space.bin")
    gpu_path = os.path.join(run_dir, "gpu_space.bin")
    reg_path = os.path.join(run_dir, "regfile.bin")
    audit_path = os.path.join(run_dir, "dma_audit.log")
    out_png = os.path.join(run_dir, "triangle_out.png")
    scratch = os.path.join(run_dir, "comp_scratch")
    os.makedirs(scratch, exist_ok=True)
    for p, s in ((host_path, HOST_SIZE), (gpu_path, GPU_SIZE),
                 (reg_path, REG_SIZE), (gpu_path + ".fab", FAB_SIZE)):
        make_file(p, s)
    if os.path.exists(audit_path):
        os.unlink(audit_path)

    regf = open(reg_path, "r+b")
    reg = mmap.mmap(regf.fileno(), REG_SIZE)
    struct.pack_into("<II", reg, R_MAGIC, 0x4C475055, VERSION)

    gpuf = open(gpu_path, "r+b")
    gpu = mmap.mmap(gpuf.fileno(), GPU_SIZE)
    for base in (GPU_OFF_CT_H2G, GPU_OFF_CT_G2H):
        struct.pack_into("<IIIIII", gpu, base, CT_MAGIC, VERSION, 64, 128, 0, 0)
    init_ring(gpu, OFF_Q_GEOM, 16, 128)
    init_ring(gpu, OFF_Q_RAST, 256, 128)
    init_ring(gpu, OFF_Q_BE, 8192, 384)

    hostf = open(host_path, "r+b")
    host = mmap.mmap(hostf.fileno(), HOST_SIZE)
    struct.pack_into("<IIIIII", host, HOST_OFF_DMA_RING,
                     DMA_MAGIC, VERSION, 64, 192, 0, 0)

    procs = []
    logs = {}

    def launch(name, argv):
        lf = open(os.path.join(run_dir, name + ".log"), "w")
        p = subprocess.Popen(argv, stdout=lf, stderr=subprocess.STDOUT,
                             text=True)
        procs.append(p)
        logs[name] = lf
        return p

    def wait_status(blk, want=1, what=""):
        for _ in range(200):
            if u32(reg, R_BLOCK_DB + 8 * blk + 4) == want:
                return True
            time.sleep(0.05)
        print("GATE FAIL: block %s never became ready" % what)
        return False

    ok = True

    def check(name, cond):
        nonlocal ok
        print(("check ok: " if cond else "GATE FAIL: ") + name)
        ok = ok and cond

    try:
        launch("dma", [os.path.join(bin_dir, "lgpu_dma"), host_path,
                       gpu_path, reg_path, audit_path])
        if not wait_status(BLK_DMA, 1, "dma"):
            return 1
        print("harness: DMA block ready")

        spike_p = launch("spike", [spike,
                                   "--lgpu-gpu-space=" + gpu_path,
                                   "--lgpu-regfile=" + reg_path,
                                   "--lgpu-boot-hold",
                                   "--isa=rv64imafd_zicsr", fw_elf])
        time.sleep(0.5)
        if spike_p.poll() is not None:
            print("GATE FAIL: spike exited during boot hold")
            return 1

        for name, blk in (("geom", BLK_GEOM), ("rast", BLK_RAST),
                          ("sh", BLK_SH), ("be", BLK_BE)):
            launch(name, [os.path.join(bin_dir, "lgpu_" + name),
                          gpu_path, reg_path])
            if not wait_status(blk, 1, name):
                return 1
            print("harness: %s block ready" % name)

        struct.pack_into("<I", reg, R_BOOT_GO, 1)
        reg.flush()
        print("harness: BOOT_GO written; firmware released")

        def run_host(name, argv):
            r = subprocess.run(argv, capture_output=True, text=True,
                               timeout=600)
            print(r.stdout, end="")
            if r.returncode != 0:
                print(r.stderr)
                print("GATE FAIL: host step %s exited %d" %
                      (name, r.returncode))
                return False
            return True

        if not run_host("fe", [os.path.join(bin_dir, "lgpu_fe"), host_path]):
            return 1
        if not run_host("comp", [os.path.join(bin_dir, "lgpu_comp"),
                                 host_path, scratch]):
            return 1
        if not run_host("mem", [os.path.join(bin_dir, "lgpu_mem"),
                                host_path, reg_path]):
            return 1
        if not run_host("submit", [os.path.join(bin_dir, "lgpu_submit_draw"),
                                   host_path, reg_path, hex(token)]):
            return 1
        if not run_host("wsi", [os.path.join(bin_dir, "lgpu_wsi"),
                                host_path, reg_path, out_png]):
            return 1
    finally:
        for p in procs:
            p.terminate()
        for p in procs:
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
        for lf in logs.values():
            lf.close()

    # ---- gate checks -------------------------------------------------
    md5 = hashlib.md5(open(out_png, "rb").read()).hexdigest()
    check("readback PNG md5 == contract golden (%s)" % md5, md5 == GOLDEN_MD5)
    r = subprocess.run(["python3", os.path.join(blocks, "..", "tools",
                                                "pngcmp.py"),
                        out_png,
                        os.path.join(blocks, "..", "tests", "goldens",
                                     "triangle.png")],
                       capture_output=True, text=True)
    print(r.stdout, end="")
    check("pngcmp vs tests/goldens/triangle.png: 0 mismatched",
          r.returncode == 0)

    check("firmware consumed 1 submission", u32(reg, R_FW_CONSUMED) == 1)
    check("firmware wrote 1 completion", u32(reg, R_FW_COMPLETED) == 1)

    def stat(blk, i):
        return u64(gpu, OFF_STATS + 128 * blk + 8 * i)

    n_tiles = u32(gpu, OFF_ARENA + 188)  # lgpu_setup_rec.n_tiles offset
    tiles_with_stamps = 0
    total_stamps = 0
    for i in range(n_tiles):
        tx = struct.unpack_from("<H", gpu, OFF_ARENA + ARENA_TILES_OFF + 16 * i)[0]
        ty = struct.unpack_from("<H", gpu, OFF_ARENA + ARENA_TILES_OFF + 16 * i + 2)[0]
        tid = ty * 13 + tx
        ns = u32(gpu, OFF_TILEINFO + 64 * tid + 12)
        total_stamps += ns
        if ns > 0:
            tiles_with_stamps += 1
    print("traffic: tiles dispatched=%d (with stamps=%d), stamps=%d" %
          (n_tiles, tiles_with_stamps, total_stamps))
    print("traffic: GEOM req=%d draws=%d tiles=%d | RAST req=%d stamps=%d | "
          "SH req=%d frag-warps=%d warps=%d | BE clear/frag-req=%d frags=%d "
          "lanes=%d tiles-done=%d" %
          (stat(BLK_GEOM, 0), stat(BLK_GEOM, 1), stat(BLK_GEOM, 3),
           stat(BLK_RAST, 0), stat(BLK_RAST, 5),
           stat(BLK_SH, 0), stat(BLK_SH, 1), stat(BLK_SH, 2),
           stat(BLK_BE, 0) + stat(BLK_BE, 1), stat(BLK_BE, 1),
           stat(BLK_BE, 5), stat(BLK_BE, 3)))
    check("GEOM traffic: 1 request, 1 draw, tiles > 0",
          stat(BLK_GEOM, 0) == 1 and stat(BLK_GEOM, 1) == 1 and n_tiles > 0)
    check("RAST traffic: one dispatch per tile, stamps > 0",
          stat(BLK_RAST, 0) == n_tiles and total_stamps > 0)
    check("SH traffic: VS warp + one FS warp per stamp",
          stat(BLK_SH, 2) == 1 + total_stamps and
          stat(BLK_SH, 1) == total_stamps)
    check("BE traffic: every stamp committed, all stamped tiles flushed",
          stat(BLK_BE, 1) == total_stamps and
          stat(BLK_BE, 3) == tiles_with_stamps)
    check("BE lanes committed == known coverage 153000",
          stat(BLK_BE, 5) == EXPECTED_COVERED)
    check("no block raised a hard error",
          all(stat(b, 4) == 0 for b in (BLK_GEOM, BLK_RAST, BLK_SH, BLK_BE)))

    jobs = []
    with open(audit_path) as f:
        for line in f:
            kv = dict(t.split("=", 1) for t in line.split()[1:])
            jobs.append(kv)
    cross = [j for j in jobs if j["src_space"] != j["dst_space"]]
    print("dma audit: %d jobs, %d cross-space, requesters=%s" %
          (len(jobs), len(cross),
           sorted(set(j["requester"] for j in jobs))))
    check("DMA audit: all jobs done, cross-space only inside jobs",
          len(jobs) >= 6 and all(j["result"] == "done" for j in jobs) and
          len(cross) >= 5)

    print("M1 GATE PASS" if ok else "M1 GATE FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

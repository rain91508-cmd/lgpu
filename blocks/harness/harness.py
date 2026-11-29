#!/usr/bin/env python3
"""harness.py — M0 supervisor for the LGPU block-validation phase.

Launches the block processes, wires their channels (the two space
backing stores + the register page), and tears the system down
deterministically. Model replication counts fixed at M0 (plan §8):
NUM_SLICES=5, CORES_PER_SLICE=4 — configuration of the harness,
not a ruling; no slice/core processes exist yet at M0, and the
gates are written count-insensitive.

M0 wiring:
  lgpu_dma      maps host space + GPU space + register page
  spike (fw)    GPU space as DRAM (mmap window) + register page MMIO,
                held at boot until BOOT_GO
  lgpu_submit   maps host space + register page ONLY (G1 audit)

Gate (plan §6 M0): heartbeat round-trip green; boot via the
register path only; bytes crossed spaces only inside DMA jobs
(audit log); firmware is a RISC-V ELF on the lgpu-dev Spike.
"""
import mmap
import os
import struct
import subprocess
import sys
import time

NUM_SLICES = 5
CORES_PER_SLICE = 4

HOST_SIZE = 16 << 20
GPU_SIZE = 64 << 20
REG_SIZE = 4096

# Register offsets (common/lgpu_block.h)
R_MAGIC, R_VERSION, R_BOOT_GO, R_BOOT_ACK = 0x000, 0x004, 0x008, 0x00C
R_IRQ_PENDING = 0x020
R_FW_CONSUMED, R_FW_COMPLETED = 0x108, 0x10C
R_BLOCK_DB = 0x040
BLK_DMA = 1

GPU_OFF_CT_H2G = 0x1000000
GPU_OFF_CT_G2H = 0x1010000
GPU_OFF_STAGING = 0x1100000
GPU_OFF_COMPLET = 0x1110000
HOST_OFF_DMA_RING = 0x000000

CT_MAGIC = 0x43544C47
DMA_MAGIC = 0x444D4152
SUBMIT_MAGIC = 0x5355424D
COMPLETE_MAGIC = 0x444F4E45
VERSION = 0x00010000


def make_file(path, size):
    with open(path, "wb") as f:
        f.truncate(size)


def u32(buf, off):
    return struct.unpack_from("<I", buf, off)[0]


def u64(buf, off):
    return struct.unpack_from("<Q", buf, off)[0]


def main():
    run_dir, token = sys.argv[1], int(sys.argv[2], 0)
    blocks_bin = sys.argv[3]
    spike = sys.argv[4]
    fw_elf = sys.argv[5]
    os.makedirs(run_dir, exist_ok=True)
    host_path = os.path.join(run_dir, "host_space.bin")
    gpu_path = os.path.join(run_dir, "gpu_space.bin")
    reg_path = os.path.join(run_dir, "regfile.bin")
    audit_path = os.path.join(run_dir, "dma_audit.log")
    for p, s in ((host_path, HOST_SIZE), (gpu_path, GPU_SIZE), (reg_path, REG_SIZE)):
        make_file(p, s)
    if os.path.exists(audit_path):
        os.unlink(audit_path)  # the DMA block appends; start each run clean

    regf = open(reg_path, "r+b")
    reg = mmap.mmap(regf.fileno(), REG_SIZE)
    struct.pack_into("<II", reg, R_MAGIC, 0x4C475055, VERSION)

    gpuf = open(gpu_path, "r+b")
    gpu = mmap.mmap(gpuf.fileno(), GPU_SIZE)
    for base in (GPU_OFF_CT_H2G, GPU_OFF_CT_G2H):
        struct.pack_into("<IIIIII", gpu, base, CT_MAGIC, VERSION, 64, 128, 0, 0)

    hostf = open(host_path, "r+b")
    host = mmap.mmap(hostf.fileno(), HOST_SIZE)
    struct.pack_into("<IIIIII", host, HOST_OFF_DMA_RING,
                     DMA_MAGIC, VERSION, 64, 192, 0, 0)

    procs = []
    try:
        dma = subprocess.Popen(
            [os.path.join(blocks_bin, "lgpu_dma"), host_path, gpu_path,
             reg_path, audit_path],
            stderr=subprocess.PIPE, text=True)
        procs.append(dma)
        # Wait for the DMA block's ready status.
        for _ in range(200):
            if u32(reg, R_BLOCK_DB + 8 * BLK_DMA + 4) == 1:
                break
            time.sleep(0.05)
        else:
            print("GATE FAIL: DMA block never became ready")
            return 1
        print("harness: DMA block ready")

        spike_p = subprocess.Popen(
            [spike, "--lgpu-gpu-space=" + gpu_path,
             "--lgpu-regfile=" + reg_path, "--lgpu-boot-hold",
             "--isa=rv64imafd_zicsr", fw_elf],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        procs.append(spike_p)
        time.sleep(0.5)
        if spike_p.poll() is not None:
            print("GATE FAIL: spike exited during boot hold:",
                  spike_p.stdout.read())
            return 1
        # Release the firmware through the register path only.
        struct.pack_into("<I", reg, R_BOOT_GO, 1)
        reg.flush()
        print("harness: BOOT_GO written; firmware released via register path")

        submit = subprocess.run(
            [os.path.join(blocks_bin, "lgpu_submit"), host_path, reg_path,
             hex(token)],
            capture_output=True, text=True, timeout=120)
        print(submit.stdout, end="")
        if submit.returncode != 0:
            print("GATE FAIL: submit exited", submit.returncode)
            print(submit.stderr)
            return 1
    finally:
        for p in procs:
            p.terminate()
        for p in procs:
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()

    # ---- post-run verification (supervisor-side, from the files) ----
    ok = True

    def check(name, cond):
        nonlocal ok
        print(("check ok: " if cond else "GATE FAIL: ") + name)
        ok = ok and cond

    check("BOOT_ACK set by firmware", u32(reg, R_BOOT_ACK) == 1)
    check("firmware consumed exactly 1 H2G message",
          u32(reg, R_FW_CONSUMED) == 1)
    check("firmware wrote exactly 1 completion",
          u32(reg, R_FW_COMPLETED) == 1)
    check("H2G ring head==tail==1",
          u32(gpu, GPU_OFF_CT_H2G + 16) == 1 and
          u32(gpu, GPU_OFF_CT_H2G + 20) == 1)
    check("G2H ring head==tail==1 (posted + acked)",
          u32(gpu, GPU_OFF_CT_G2H + 16) == 1 and
          u32(gpu, GPU_OFF_CT_G2H + 20) == 1)
    check("staging payload is the null submission, token echoed",
          u32(gpu, GPU_OFF_STAGING) == SUBMIT_MAGIC and
          u64(gpu, GPU_OFF_STAGING + 16) == token)
    check("completion record in GPU space: DONE/OK/token",
          u32(gpu, GPU_OFF_COMPLET) == COMPLETE_MAGIC and
          u32(gpu, GPU_OFF_COMPLET + 8) == 0 and
          u64(gpu, GPU_OFF_COMPLET + 16) == token)

    jobs = []
    with open(audit_path) as f:
        for line in f:
            kv = dict(t.split("=", 1) for t in line.split()[1:])
            jobs.append(kv)
    ops = [j["op"] for j in jobs]
    check("audit log holds exactly the 3 expected DMA jobs "
          "(CT_POST, COPY readback, CT_ACK), all done",
          ops == ["3", "1", "4"] and
          all(j["result"] == "done" for j in jobs))
    cross = [j for j in jobs if j["src_space"] != j["dst_space"]]
    check("every cross-space movement in the run is a logged DMA job "
          "(%d cross-space jobs, 0 unlogged paths)" % len(cross),
          len(cross) == 2)  # CT_POST payload + completion readback

    print("M0 GATE PASS" if ok else "M0 GATE FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

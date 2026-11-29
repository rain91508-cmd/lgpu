#!/usr/bin/env python3
"""harness_m2.py — M2 supervisor for the LGPU block-validation phase.

Wires the v2 block pipeline for the M2 gates (plan S6 M2):

  host:  lgpu_fe2 -> lgpu_comp2 -> lgpu_mem2 -> lgpu_submit2 -> lgpu_wsi
  dma:   lgpu_dma (both spaces; every cross-space byte is its job)
  fw:    Spike + EXEC firmware v2 (GPU space as DRAM, register page)
  gpu:   lgpu_geom2, lgpu_rast2, lgpu_sh (v2 records), lgpu_be2,
         lgpu_tex (gallivm sampling service behind the pinned
         D-ISA-13 descriptor tables)

Workloads:
  texquad  — the M2 gate: pixel-exact vs the contract golden
             0904bd97...; TEX traffic audited against SH tex sends.
  depthtri — the F3 gate: pixel-exact vs tests/goldens/depthtri.png;
             ZS counters must show real test rejections, and GEOM
             must report the clipped prim (the near triangle crosses
             the left frustum edge).

The workload demo binaries COMP2 runs are built into the comp
scratch dir from tests/workloads sources at harness start.
"""
import hashlib
import mmap
import os
import struct
import subprocess
import sys
import time

HOST_SIZE = 16 << 20
GPU_SIZE = 64 << 20
REG_SIZE = 4096

R_MAGIC, R_VERSION, R_BOOT_GO, R_BOOT_ACK = 0x000, 0x004, 0x008, 0x00C
R_FW_CONSUMED, R_FW_COMPLETED = 0x108, 0x10C
R_BLOCK_DB = 0x040
BLK_DMA, BLK_GEOM, BLK_RAST, BLK_SH, BLK_TEX, BLK_BE = 1, 2, 3, 4, 5, 6

GPU_OFF_CT_H2G = 0x1000000
GPU_OFF_CT_G2H = 0x1010000
HOST_OFF_DMA_RING = 0x000000
OFF_Q2_GEOM = 0x2300000
OFF_Q2_RAST = 0x2310000
OFF_Q2_SH = 0x2320000
OFF_Q2_BE = 0x25C0000
OFF_Q2_TEXREQ = 0x29C1000
OFF_Q2_TEXRESP = 0x29D9000
OFF_STATS = 0x2200000

CT_MAGIC = 0x43544C47
DMA_MAGIC = 0x444D4152
RING_MAGIC = 0x52494E47
VERSION = 0x00010000

GOLDENS = {
    "texquad": ("0904bd97202d8cf4efd65d78a6eb52ac", "texquad.png"),
    "depthtri": ("54487caa4c26eb1a28d2b3f70169a158", "depthtri.png"),
}
LLVM_LIB = "/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu"
GLSLANG = "/Local/chenpeng/lavapipe-demo/deps/glslang/bin/glslangValidator"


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


def build_workload(blocks, scratch, workload):
    """Compile the workload demo + SPVs into the comp scratch dir."""
    wl_dir = os.path.join(blocks, "..", "tests", "workloads")
    demo = "/Local/chenpeng/lavapipe-demo/demo"
    srcs = {
        "texquad": ("texquad.c", "texquad.vert", "texquad.frag",
                    ["tex_pattern.h"]),
        "depthtri": ("depthtri.c", "depth.vert", "depth.frag", []),
    }
    c_src, v_src, f_src, extra = srcs[workload]
    for f in [c_src, v_src, f_src] + extra + ["stb_image_write.h"]:
        src = os.path.join(wl_dir, f)
        if not os.path.exists(src):
            src = os.path.join(demo, f)
        subprocess.run(["cp", src, os.path.join(scratch, f)], check=True)
    env = dict(os.environ)
    subprocess.run([GLSLANG, "-V", v_src, "-o", "vert.spv"],
                   cwd=scratch, check=True, capture_output=True)
    subprocess.run([GLSLANG, "-V", f_src, "-o", "frag.spv"],
                   cwd=scratch, check=True, capture_output=True)
    subprocess.run(["gcc", "-O2", "-I/Local/chenpeng/mesa-lgpu/include",
                    c_src, "-o", workload, "-l:libvulkan.so.1", "-lm"],
                   cwd=scratch, check=True, capture_output=True)
    print("harness: workload %s built in scratch" % workload)


def main():
    run_dir, token = sys.argv[1], int(sys.argv[2], 0)
    blocks = sys.argv[3]           # blocks/ dir (repo)
    spike = sys.argv[4]
    fw_elf = sys.argv[5]
    workload = sys.argv[6]
    golden_md5, golden_png = GOLDENS[workload]
    bin_dir = os.path.join(blocks, "bin")
    os.makedirs(run_dir, exist_ok=True)
    host_path = os.path.join(run_dir, "host_space.bin")
    gpu_path = os.path.join(run_dir, "gpu_space.bin")
    reg_path = os.path.join(run_dir, "regfile.bin")
    audit_path = os.path.join(run_dir, "dma_audit.log")
    out_png = os.path.join(run_dir, workload + "_out.png")
    scratch = os.path.join(run_dir, "comp_scratch")
    os.makedirs(scratch, exist_ok=True)
    for p, s in ((host_path, HOST_SIZE), (gpu_path, GPU_SIZE),
                 (reg_path, REG_SIZE)):
        make_file(p, s)
    if os.path.exists(audit_path):
        os.unlink(audit_path)

    build_workload(blocks, scratch, workload)

    regf = open(reg_path, "r+b")
    reg = mmap.mmap(regf.fileno(), REG_SIZE)
    struct.pack_into("<II", reg, R_MAGIC, 0x4C475055, VERSION)

    gpuf = open(gpu_path, "r+b")
    gpu = mmap.mmap(gpuf.fileno(), GPU_SIZE)
    for base in (GPU_OFF_CT_H2G, GPU_OFF_CT_G2H):
        struct.pack_into("<IIIIII", gpu, base, CT_MAGIC, VERSION, 64, 128, 0, 0)
    init_ring(gpu, OFF_Q2_GEOM, 16, 128)
    init_ring(gpu, OFF_Q2_RAST, 256, 128)
    init_ring(gpu, OFF_Q2_SH, 8192, 320)
    init_ring(gpu, OFF_Q2_BE, 8192, 512)
    init_ring(gpu, OFF_Q2_TEXREQ, 64, 1408)
    init_ring(gpu, OFF_Q2_TEXRESP, 64, 1024)

    hostf = open(host_path, "r+b")
    host = mmap.mmap(hostf.fileno(), HOST_SIZE)
    struct.pack_into("<IIIIII", host, HOST_OFF_DMA_RING,
                     DMA_MAGIC, VERSION, 64, 192, 0, 0)

    procs = []
    logs = {}

    def launch(name, argv, env_extra=None):
        lf = open(os.path.join(run_dir, name + ".log"), "w")
        env = dict(os.environ)
        if env_extra:
            env.update(env_extra)
        p = subprocess.Popen(argv, stdout=lf, stderr=subprocess.STDOUT,
                             text=True, env=env)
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

        for name, blk, binn in (("geom2", BLK_GEOM, "lgpu_geom2"),
                                ("rast2", BLK_RAST, "lgpu_rast2"),
                                ("sh", BLK_SH, "lgpu_sh"),
                                ("be2", BLK_BE, "lgpu_be2")):
            launch(name, [os.path.join(bin_dir, binn), gpu_path, reg_path])
            if not wait_status(blk, 1, name):
                return 1
            print("harness: %s block ready" % name)
        launch("tex", [os.path.join(bin_dir, "lgpu_tex"), gpu_path, reg_path],
               env_extra={"LD_LIBRARY_PATH": LLVM_LIB})
        if not wait_status(BLK_TEX, 1, "tex"):
            return 1
        print("harness: tex block ready")

        struct.pack_into("<I", reg, R_BOOT_GO, 1)
        reg.flush()
        print("harness: BOOT_GO written; firmware released")

        def run_host(name, argv):
            r = subprocess.run(argv, capture_output=True, text=True,
                               timeout=900)
            print(r.stdout, end="")
            if r.returncode != 0:
                print(r.stderr)
                print("GATE FAIL: host step %s exited %d" %
                      (name, r.returncode))
                return False
            return True

        if not run_host("fe2", [os.path.join(bin_dir, "lgpu_fe2"),
                                host_path, workload]):
            return 1
        if not run_host("comp2", [os.path.join(bin_dir, "lgpu_comp2"),
                                  host_path, scratch, workload]):
            return 1
        if not run_host("mem2", [os.path.join(bin_dir, "lgpu_mem2"),
                                 host_path, reg_path]):
            return 1
        if not run_host("submit2", [os.path.join(bin_dir, "lgpu_submit2"),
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
    check("readback PNG md5 == golden (%s)" % md5, md5 == golden_md5)
    r = subprocess.run(["python3", os.path.join(blocks, "..", "tools",
                                                "pngcmp.py"),
                        out_png,
                        os.path.join(blocks, "..", "tests", "goldens",
                                     golden_png)],
                       capture_output=True, text=True)
    print(r.stdout, end="")
    check("pngcmp vs tests/goldens/%s: 0 mismatched" % golden_png,
          r.returncode == 0)

    check("firmware consumed 1 submission", u32(reg, R_FW_CONSUMED) == 1)
    check("firmware wrote 1 completion", u32(reg, R_FW_COMPLETED) == 1)

    def stat(blk, i):
        return u64(gpu, OFF_STATS + 128 * blk + 8 * i)

    print("traffic: GEOM req=%d prims=%d clipped=%d | RAST req=%d "
          "stamps=%d | SH req=%d warps=%d tex-sends=%d | TEX req=%d "
          "resp=%d sample=%d err=%d | BE req=%d frags=%d lanes=%d "
          "tiles-done=%d depth-tested=%d depth-passed=%d" %
          (stat(BLK_GEOM, 0), stat(BLK_GEOM, 1), stat(BLK_GEOM, 9),
           stat(BLK_RAST, 0), stat(BLK_RAST, 5),
           stat(BLK_SH, 0), stat(BLK_SH, 2), stat(BLK_SH, 8),
           stat(BLK_TEX, 0), stat(BLK_TEX, 1), stat(BLK_TEX, 8),
           stat(BLK_TEX, 4),
           stat(BLK_BE, 0), stat(BLK_BE, 1), stat(BLK_BE, 5),
           stat(BLK_BE, 3), stat(BLK_BE, 8), stat(BLK_BE, 9)))
    check("GEOM traffic: 2 draw requests", stat(BLK_GEOM, 0) == 2)
    check("no block raised a hard error",
          all(stat(b, 4) == 0
              for b in (BLK_GEOM, BLK_RAST, BLK_SH, BLK_TEX, BLK_BE)))
    if workload == "texquad":
        check("GEOM prims == 4 (2 draws x 2 triangles)",
              stat(BLK_GEOM, 1) == 4)
        check("TEX audit: SH tex sends > 0 and == TEX requests == "
              "TEX responses == TEX SAMPLE count",
              stat(BLK_SH, 8) > 0 and
              stat(BLK_TEX, 0) == stat(BLK_SH, 8) and
              stat(BLK_TEX, 1) == stat(BLK_TEX, 0) and
              stat(BLK_TEX, 8) == stat(BLK_TEX, 0))
        check("BE committed fragments and flushed tiles",
              stat(BLK_BE, 1) > 0 and stat(BLK_BE, 3) > 0)
    else:
        check("GEOM prims == 3 (1 + clipped quad as 2)",
              stat(BLK_GEOM, 1) == 3)
        check("GEOM clipped prims == 1 (left-edge frustum clip)",
              stat(BLK_GEOM, 9) == 1)
        check("ZS: depth-tested lanes > depth-passed lanes > 0 "
              "(far draw's overlap lanes rejected)",
              stat(BLK_BE, 8) > stat(BLK_BE, 9) > 0)
        check("TEX idle on the depth workload",
              stat(BLK_TEX, 0) == 0 and stat(BLK_SH, 8) == 0)

    jobs = []
    with open(audit_path) as f:
        for line in f:
            kv = dict(t.split("=", 1) for t in line.split()[1:])
            jobs.append(kv)
    print("dma audit: %d jobs, requesters=%s" %
          (len(jobs), sorted(set(j["requester"] for j in jobs))))
    # Audit log requester field is the lgpu_requester enum value:
    # 1 = SUBMISSION, 2 = MEM.
    check("DMA audit: all jobs done, requesters MEM + SUBMISSION only",
          len(jobs) >= 6 and all(j["result"] == "done" for j in jobs) and
          set(j["requester"] for j in jobs) <= {"1", "2"})

    print("M2 %s GATE %s" % (workload.upper(),
                             "PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

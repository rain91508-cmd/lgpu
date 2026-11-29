#!/usr/bin/env python3
"""harness_m3.py — M3 supervisor for the LGPU block-validation phase.

Wires the block pipeline for the M3 fractal gate (plan S6 M3):

  host:  lgpu_fe3 -> lgpu_comp3 -> lgpu_mem3 -> lgpu_submit3 -> lgpu_wsi
  dma:   lgpu_dma (both spaces; every cross-space byte is its job)
  fw:    Spike + EXEC firmware v2 (GPU space as DRAM, register page)
  gpu:   lgpu_geom2, lgpu_rast2, lgpu_sh (M3 scheduler), lgpu_be2,
         lgpu_tex (M3 async service; the fractal draw binds no
         textures, so TEX must stay idle — its async form is gated
         by checker/m3_async_diff.py)

Workload:
  fractal — the Mandelbulb demo (tests/workloads/fractal): a
  fullscreen triangle from gl_VertexIndex (no vertex buffer), the
  ~19.6k-word FS through COMP3 (BUNDLE3 sizing), push constants
  via the M3 draw-state extension. Gate: pixel-exact vs the
  LGPU-contract golden e05bda4d... (tests/goldens/
  fractal_contract.png, the LGPU_REF_SFU=1 reference build's
  output); the stock-golden delta (1,524 px) is reported and
  checked alongside, as in S5.

COMP3 runs the ICD with a cold Mesa shader cache (fresh
MESA_SHADER_CACHE_DIR in the run dir): the disk cache is not
keyed by the LGPU mode switches, and the reference renders the
golden policy cites are all cold-cache (docs/
LGPU_Reference_Build.md).
"""
import hashlib
import mmap
import os
import re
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

CONTRACT_MD5 = "e05bda4d9a7a777bad0faebfe7f19f98"
STOCK_MD5 = "4ba353e090034ecea91fe9e5d6c15a22"
STOCK_DELTA_PX = 1524
LLVM_LIB = "/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu"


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


GLSLANG = "/Local/chenpeng/lavapipe-demo/deps/glslang/bin/glslangValidator"


def build_workload(blocks, scratch):
    """Copy the fractal demo into the comp scratch dir, compile its
    GLSL (tests/workloads/fractal/scene.{vert,frag}) to the SPV
    names the demo reads, and build the demo binary. The SPVs
    compiled this way are the same inputs whose sim and reference
    renders are the contract golden (md5s checked in the log)."""
    wl_dir = os.path.join(blocks, "..", "tests", "workloads", "fractal")
    demo = "/Local/chenpeng/lavapipe-demo/demo"
    for f in ["scene.c", "scene.vert", "scene.frag"]:
        subprocess.run(["cp", os.path.join(wl_dir, f),
                        os.path.join(scratch, f)], check=True)
    for src, out in (("scene.vert", "scene_vert.spv"),
                     ("scene.frag", "scene_frag.spv")):
        subprocess.run([GLSLANG, "-V", src, "-o", out],
                       cwd=scratch, check=True, capture_output=True)
        with open(os.path.join(scratch, out), "rb") as fh:
            print("harness: %s md5 %s" %
                  (out, hashlib.md5(fh.read()).hexdigest()))
    subprocess.run(["cp", os.path.join(demo, "stb_image_write.h"),
                    os.path.join(scratch, "stb_image_write.h")],
                   check=True)
    subprocess.run(["gcc", "-O2", "-I/Local/chenpeng/mesa-lgpu/include",
                    "scene.c", "-o", "fractal", "-l:libvulkan.so.1",
                    "-lm"],
                   cwd=scratch, check=True, capture_output=True)
    print("harness: fractal workload built in scratch")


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
    out_png = os.path.join(run_dir, "fractal_out.png")
    scratch = os.path.join(run_dir, "comp_scratch")
    os.makedirs(scratch, exist_ok=True)
    cache_dir = os.path.join(run_dir, "shader_cache")
    os.makedirs(cache_dir, exist_ok=True)
    for p, s in ((host_path, HOST_SIZE), (gpu_path, GPU_SIZE),
                 (reg_path, REG_SIZE)):
        make_file(p, s)
    if os.path.exists(audit_path):
        os.unlink(audit_path)

    build_workload(blocks, scratch)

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

        def run_host(name, argv, env_extra=None, timeout=1200):
            env = dict(os.environ)
            if env_extra:
                env.update(env_extra)
            r = subprocess.run(argv, capture_output=True, text=True,
                               timeout=timeout, env=env)
            print(r.stdout, end="")
            if r.returncode != 0:
                print(r.stderr)
                print("GATE FAIL: host step %s exited %d" %
                      (name, r.returncode))
                return False
            return True

        if not run_host("fe3", [os.path.join(bin_dir, "lgpu_fe3"),
                                host_path, "fractal"]):
            return 1
        if not run_host("comp3", [os.path.join(bin_dir, "lgpu_comp3"),
                                  host_path, scratch, "fractal",
                                  "800 600"],
                        env_extra={"MESA_SHADER_CACHE_DIR": cache_dir}):
            return 1
        if not run_host("mem3", [os.path.join(bin_dir, "lgpu_mem3"),
                                 host_path, reg_path]):
            return 1
        if not run_host("submit3", [os.path.join(bin_dir, "lgpu_submit3"),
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
    check("readback PNG md5 == contract golden (%s)" % md5,
          md5 == CONTRACT_MD5)
    r = subprocess.run(["python3", os.path.join(blocks, "..", "tools",
                                                "pngcmp.py"),
                        out_png,
                        os.path.join(blocks, "..", "tests", "goldens",
                                     "fractal_contract.png")],
                       capture_output=True, text=True)
    print(r.stdout, end="")
    check("pngcmp vs tests/goldens/fractal_contract.png: 0 mismatched",
          r.returncode == 0)
    # Stock-golden delta, reported as in S5 and checked against
    # the sanctioned S5 numbers (1,524 px, max delta 81).
    r = subprocess.run(["python3", os.path.join(blocks, "..", "tools",
                                                "pngcmp.py"),
                        out_png,
                        os.path.join(blocks, "..", "tests", "goldens",
                                     "fractal.png")],
                       capture_output=True, text=True)
    print(r.stdout, end="")
    m = re.search(r"mismatched pixels: (\d+)", r.stdout)
    d = re.search(r"max per-channel delta: (\d+)", r.stdout)
    delta_px = int(m.group(1)) if m else -1
    delta_max = int(d.group(1)) if d else -1
    print("stock delta: %d px mismatched, max channel delta %d "
          "(S5 sanctioned: %d px, max 81)" %
          (delta_px, delta_max, STOCK_DELTA_PX))
    check("stock delta == S5 sanctioned delta (1524 px, max 81)",
          delta_px == STOCK_DELTA_PX and delta_max == 81)

    check("firmware consumed 1 submission", u32(reg, R_FW_CONSUMED) == 1)
    check("firmware wrote 1 completion", u32(reg, R_FW_COMPLETED) == 1)

    def stat(blk, i):
        return u64(gpu, OFF_STATS + 128 * blk + 8 * i)

    print("traffic: GEOM req=%d prims=%d clipped=%d | RAST req=%d "
          "stamps=%d | SH req=%d warps=%d tex-sends=%d slices=%d "
          "score-parks=%d peak-out=%d drain-parks=%d full-parks=%d "
          "interleave=%d dropped=%d | TEX req=%d resp=%d err=%d | "
          "BE req=%d frags=%d tiles-done=%d" %
          (stat(BLK_GEOM, 0), stat(BLK_GEOM, 1), stat(BLK_GEOM, 9),
           stat(BLK_RAST, 0), stat(BLK_RAST, 5),
           stat(BLK_SH, 0), stat(BLK_SH, 2), stat(BLK_SH, 8),
           stat(BLK_SH, 13), stat(BLK_SH, 9), stat(BLK_SH, 10),
           stat(BLK_SH, 11), stat(BLK_SH, 12), stat(BLK_SH, 14),
           stat(BLK_SH, 15),
           stat(BLK_TEX, 0), stat(BLK_TEX, 7), stat(BLK_TEX, 4),
           stat(BLK_BE, 0), stat(BLK_BE, 1), stat(BLK_BE, 3)))
    check("GEOM traffic: 1 draw request", stat(BLK_GEOM, 0) == 1)
    # The fullscreen triangle hypotenuse (x + y = 2 in NDC) passes
    # exactly through the (1, 1) clip corner; the two clip-plane
    # intersections round to distinct vertices, so the clipped
    # polygon is a pentagon and the fan emits 3 prims (one a
    # hairline sliver; its pixels get the same FragCoord-exact
    # color, so it is invisible in the output).
    check("GEOM prims == 3 (fullscreen tri clipped to a pentagon, "
          "fanned)", stat(BLK_GEOM, 1) == 3)
    check("GEOM clipped prims == 1", stat(BLK_GEOM, 9) == 1)
    check("SH warps == 1 VS + RAST stamps, all committed",
          stat(BLK_SH, 2) == 1 + stat(BLK_RAST, 5) and
          stat(BLK_SH, 0) == stat(BLK_SH, 2))
    check("TEX idle on the fractal workload (no tex ops in the FS)",
          stat(BLK_TEX, 0) == 0 and stat(BLK_SH, 8) == 0)
    check("no block raised a hard error",
          all(stat(b, 4) == 0
              for b in (BLK_GEOM, BLK_RAST, BLK_SH, BLK_TEX, BLK_BE)))

    jobs = []
    with open(audit_path) as f:
        for line in f:
            kv = dict(t.split("=", 1) for t in line.split()[1:])
            jobs.append(kv)
    print("dma audit: %d jobs, requesters=%s" %
          (len(jobs), sorted(set(j["requester"] for j in jobs))))
    check("DMA audit: all jobs done, requesters MEM + SUBMISSION only",
          len(jobs) >= 6 and all(j["result"] == "done" for j in jobs) and
          set(j["requester"] for j in jobs) <= {"1", "2"})

    print("M3 FRACTAL GATE %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""harness_m4.py — M4 supervisor for the LGPU block-validation phase.

Modes: saxpy | reduce | mixed. One run wires the full block
pipeline (harness_m3's wiring, plus the Q4_SH ring):

  host:  FE4 -> COMP4 -> MEM4 stage -> SUBMISSION4 (background)
         -> MEM4 migrate1 -> [FE4 y -> MEM4 migrate2] -> WSI /
         readback4
  dma:   lgpu_dma (both spaces; every cross-space byte is a job)
  fw:    Spike + EXEC firmware (M4: DISPATCH submissions, the DMA
         watermark, D3 workgroup batches over Q4_SH)
  gpu:   lgpu_geom2, lgpu_rast2, lgpu_sh (M3 scheduler + M4 CS
         workgroup executor), lgpu_be2, lgpu_tex

The compute flows exercise the G2 placement policy end-to-end:
the workloads' bulk buffers start in host space (FE4 fills the
staging area with the compute_pattern streams), SUBMISSION4
posts first, MEM4 migrates the buffers in afterwards, and the
firmware — the ordering authority — holds the first DISPATCH
until the Copy Engine's completed-job count reaches the
watermark MEM4 published in the submission. The gate evidence
is threefold: bit-exact outputs vs the S4 goldens, the DMA audit
log (migrations present, requester MEM, ordered after the
submission's CT_POST, no other requesters), and the firmware's
own watermark record in lgpu_cs_stat (consumed < watermark <=
dispatch).

The mixed flow runs ONE submission whose stream interleaves the
depthtri v2 packets with DISPATCH(saxpy) after the first CLEAR
and DISPATCH(reduce) before END (D3 at packet granularity), and
checks all three outputs bit-exact.

Usage: harness_m4.py <saxpy|reduce|mixed> <run_dir> <token>
       <blocks_dir> <spike> <fw_elf>
"""
import hashlib
import mmap
import os
import struct
import subprocess
import sys
import time

LGPU = "/Local/chenpeng/lgpu"
HOST_SIZE = 16 << 20
GPU_SIZE = 64 << 20
REG_SIZE = 4096

R_MAGIC, R_VERSION, R_BOOT_GO = 0x000, 0x004, 0x008
R_BLOCK_DB = 0x040
BLK_DMA, BLK_GEOM, BLK_RAST, BLK_SH, BLK_TEX, BLK_BE = 1, 2, 3, 4, 5, 6

GPU_OFF_CT_H2G = 0x1000000
GPU_OFF_CT_G2H = 0x1010000
HOST_OFF_DMA_RING = 0x000000
HOST_OFF_ALLOC4 = 0x830000
OFF_Q2_GEOM = 0x2300000
OFF_Q2_RAST = 0x2310000
OFF_Q2_SH = 0x2320000
OFF_Q2_BE = 0x25C0000
OFF_Q2_TEXREQ = 0x29C1000
OFF_Q2_TEXRESP = 0x29D9000
OFF_Q4_SH = 0x3610000
OFF_CS_IN = 0x3700000
OFF_CS_Y = 0x3B00000
OFF_CS_STAT = 0x3F30000
OFF_STATS = 0x2200000
STAT_REQ, STAT_WARPS, STAT_ERR = 0, 2, 4

CT_MAGIC = 0x43544C47
DMA_MAGIC = 0x444D4152
RING_MAGIC = 0x52494E47
VERSION = 0x00010000

SAXPY_MD5 = "9b86fc537969567a8d61a55fa7b00633"
REDUCE_MD5 = "62778836f7f40cf0cc601b0327130c1c"
DEPTHTRI_MD5 = "54487caa4c26eb1a28d2b3f70169a158"

GLSLANG = "/Local/chenpeng/lavapipe-demo/deps/glslang/bin/glslangValidator"
LLVM_LIB = "/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu"
DEMO_DIR = "/Local/chenpeng/lavapipe-demo/demo"


def md5_file(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        h.update(f.read())
    return h.hexdigest()


def exact_count(path, golden_path):
    a = open(path, "rb").read()
    b = open(golden_path, "rb").read()
    assert len(a) == len(b), (len(a), len(b))
    n = len(a) // 4
    exact = sum(1 for i in range(n)
                if a[4 * i:4 * i + 4] == b[4 * i:4 * i + 4])
    return exact, n


class Run:
    def __init__(self, mode, run_dir, token, blocks, spike, fw_elf):
        self.mode = mode
        self.dir = run_dir
        self.token = token
        self.blocks = blocks
        self.bin = os.path.join(blocks, "bin")
        os.makedirs(run_dir, exist_ok=True)
        self.host_path = os.path.join(run_dir, "host_space.bin")
        self.gpu_path = os.path.join(run_dir, "gpu_space.bin")
        self.reg_path = os.path.join(run_dir, "regfile.bin")
        self.audit_path = os.path.join(run_dir, "dma_audit.log")
        self.scratch = os.path.join(run_dir, "comp_scratch")
        self.cache = os.path.join(run_dir, "shader_cache")
        os.makedirs(self.scratch, exist_ok=True)
        os.makedirs(self.cache, exist_ok=True)
        for p, s in ((self.host_path, HOST_SIZE), (self.gpu_path, GPU_SIZE),
                     (self.reg_path, REG_SIZE)):
            with open(p, "wb") as f:
                f.truncate(s)
        if os.path.exists(self.audit_path):
            os.unlink(self.audit_path)
        self.regf = open(self.reg_path, "r+b")
        self.reg = mmap.mmap(self.regf.fileno(), REG_SIZE)
        struct.pack_into("<II", self.reg, R_MAGIC, 0x4C475055, VERSION)
        self.gpuf = open(self.gpu_path, "r+b")
        self.gpu = mmap.mmap(self.gpuf.fileno(), GPU_SIZE)
        for base in (GPU_OFF_CT_H2G, GPU_OFF_CT_G2H):
            struct.pack_into("<IIIIII", self.gpu, base, CT_MAGIC, VERSION,
                             64, 128, 0, 0)
        self.init_ring(OFF_Q2_GEOM, 16, 128)
        self.init_ring(OFF_Q2_RAST, 256, 128)
        self.init_ring(OFF_Q2_SH, 8192, 320)
        self.init_ring(OFF_Q2_BE, 8192, 512)
        self.init_ring(OFF_Q2_TEXREQ, 64, 1408)
        self.init_ring(OFF_Q2_TEXRESP, 64, 1024)
        self.init_ring(OFF_Q4_SH, 1024, 256)
        self.hostf = open(self.host_path, "r+b")
        self.host = mmap.mmap(self.hostf.fileno(), HOST_SIZE)
        struct.pack_into("<IIIIII", self.host, HOST_OFF_DMA_RING,
                         DMA_MAGIC, VERSION, 64, 192, 0, 0)
        self.procs = []
        self.logs = {}
        self.ok = True

    def init_ring(self, off, n, entry_size):
        struct.pack_into("<IIIIII", self.gpu, off, RING_MAGIC, VERSION, n,
                         entry_size, 0, 0)

    def u32(self, buf, off):
        return struct.unpack_from("<I", buf, off)[0]

    def stat(self, blk, i):
        return struct.unpack_from("<Q", self.gpu,
                                  OFF_STATS + 128 * blk + 8 * i)[0]

    def cs_stat(self):
        v = struct.unpack_from("<QQQQIIII", self.gpu, OFF_CS_STAT)
        return {"wg_done": v[0], "warps": v[1], "barriers": v[2],
                "slices": v[3], "fw_watermark": v[4],
                "fw_status_consume": v[5], "fw_status_dispatch": v[6],
                "fw_wait_polls": v[7]}

    def alloc4(self):
        v = struct.unpack_from("<QIIII", self.host, HOST_OFF_ALLOC4)
        return {"cmd_off": v[0], "cmd_len": v[1], "watermark": v[2],
                "n_items": v[3], "n_migrate": v[4]}

    def check(self, name, cond):
        print(("check ok: " if cond else "GATE FAIL: ") + name)
        self.ok = self.ok and cond

    # ------------------------------------------------------------ blocks
    def launch(self, name, argv, env_extra=None):
        lf = open(os.path.join(self.dir, name + ".log"), "w")
        env = dict(os.environ)
        if env_extra:
            env.update(env_extra)
        p = subprocess.Popen(argv, stdout=lf, stderr=subprocess.STDOUT,
                             text=True, env=env)
        self.procs.append(p)
        self.logs[name] = lf
        return p

    def wait_status(self, blk, want=1, what=""):
        for _ in range(400):
            if self.u32(self.reg, R_BLOCK_DB + 8 * blk + 4) == want:
                return True
            time.sleep(0.05)
        print("GATE FAIL: block %s never became ready" % what)
        return False

    def start_blocks(self, spike, fw_elf):
        self.launch("dma", [os.path.join(self.bin, "lgpu_dma"),
                            self.host_path, self.gpu_path, self.reg_path,
                            self.audit_path])
        if not self.wait_status(BLK_DMA, 1, "dma"):
            return False
        print("harness: DMA block ready")
        spike_p = self.launch("spike", [
            spike, "--lgpu-gpu-space=" + self.gpu_path,
            "--lgpu-regfile=" + self.reg_path, "--lgpu-boot-hold",
            "--isa=rv64imafd_zicsr", fw_elf])
        time.sleep(0.5)
        if spike_p.poll() is not None:
            print("GATE FAIL: spike exited during boot hold")
            return False
        for name, blk, binn in (("geom2", BLK_GEOM, "lgpu_geom2"),
                                ("rast2", BLK_RAST, "lgpu_rast2"),
                                ("sh", BLK_SH, "lgpu_sh"),
                                ("be2", BLK_BE, "lgpu_be2")):
            self.launch(name, [os.path.join(self.bin, binn),
                               self.gpu_path, self.reg_path])
            if not self.wait_status(blk, 1, name):
                return False
            print("harness: %s block ready" % name)
        self.launch("tex", [os.path.join(self.bin, "lgpu_tex"),
                            self.gpu_path, self.reg_path],
                    env_extra={"LD_LIBRARY_PATH": LLVM_LIB})
        if not self.wait_status(BLK_TEX, 1, "tex"):
            return False
        print("harness: tex block ready")
        struct.pack_into("<I", self.reg, R_BOOT_GO, 1)
        self.reg.flush()
        print("harness: BOOT_GO written; firmware released")
        return True

    def stop_blocks(self):
        for p in self.procs:
            p.terminate()
        for p in self.procs:
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
        for lf in self.logs.values():
            lf.close()

    def run_host(self, name, argv, env_extra=None, timeout=1800):
        env = dict(os.environ)
        if env_extra:
            env.update(env_extra)
        r = subprocess.run(argv, capture_output=True, text=True,
                           timeout=timeout, env=env)
        print(r.stdout, end="")
        if r.returncode != 0:
            print(r.stderr)
            print("GATE FAIL: host step %s exited %d" % (name, r.returncode))
            return False
        return True

    # ------------------------------------------------------------ scratch
    def build_compute(self, kernels):
        wl = os.path.join(LGPU, "tests/workloads")
        for k in kernels:
            for f in (k + ".c", k + ".comp", "compute_pattern.h"):
                subprocess.run(["cp", os.path.join(wl, f),
                                os.path.join(self.scratch, f)], check=True)
            subprocess.run([GLSLANG, "-V", k + ".comp", "-o", k + ".spv"],
                           cwd=self.scratch, check=True, capture_output=True)
            subprocess.run(["gcc", "-O2", "-I/Local/chenpeng/mesa-lgpu/include",
                            k + ".c", "-o", k, "-l:libvulkan.so.1", "-lm"],
                           cwd=self.scratch, check=True, capture_output=True)
        print("harness: compute workloads built: %s" % ", ".join(kernels))

    def build_depthtri(self):
        wl = os.path.join(LGPU, "tests/workloads")
        for f in ("depthtri.c", "depth.vert", "depth.frag"):
            subprocess.run(["cp", os.path.join(wl, f),
                            os.path.join(self.scratch, f)], check=True)
        subprocess.run(["cp", os.path.join(DEMO_DIR, "stb_image_write.h"),
                        os.path.join(self.scratch, "stb_image_write.h")],
                       check=True)
        subprocess.run([GLSLANG, "-V", "depth.vert", "-o", "vert.spv"],
                       cwd=self.scratch, check=True, capture_output=True)
        subprocess.run([GLSLANG, "-V", "depth.frag", "-o", "frag.spv"],
                       cwd=self.scratch, check=True, capture_output=True)
        subprocess.run(["gcc", "-O2", "-I/Local/chenpeng/mesa-lgpu/include",
                        "depthtri.c", "-o", "depthtri",
                        "-l:libvulkan.so.1", "-lm"],
                       cwd=self.scratch, check=True, capture_output=True)
        print("harness: depthtri built in scratch")

    # ------------------------------------------------------------ flows
    def submit_async(self):
        lf = open(os.path.join(self.dir, "submit4.log"), "w")
        p = subprocess.Popen(
            [os.path.join(self.bin, "lgpu_submit4"), self.host_path,
             self.reg_path, hex(self.token)],
            stdout=lf, stderr=subprocess.STDOUT, text=True)
        self.logs["submit4"] = lf
        return p

    def flow_pure(self, mode):
        B = self.bin
        self.build_compute([mode])
        if not self.run_host("fe4", [os.path.join(B, "lgpu_fe4"),
                                     self.host_path, mode]):
            return False
        if not self.run_host("comp4", [os.path.join(B, "lgpu_comp4"),
                                       self.host_path, self.scratch, mode],
                             env_extra={"MESA_SHADER_CACHE_DIR": self.cache}):
            return False
        if not self.run_host("mem4_stage", [os.path.join(B, "lgpu_mem4"),
                                            self.host_path, self.reg_path,
                                            "stage", "pure"]):
            return False
        sub = self.submit_async()
        if not self.run_host("mem4_migrate1",
                             [os.path.join(B, "lgpu_mem4"), self.host_path,
                              self.reg_path, "migrate1"]):
            return False
        if mode == "saxpy":
            if not self.run_host("fe4_y", [os.path.join(B, "lgpu_fe4"),
                                           self.host_path, "y"]):
                return False
            if not self.run_host("mem4_migrate2",
                                 [os.path.join(B, "lgpu_mem4"),
                                  self.host_path, self.reg_path, "migrate2"]):
                return False
        rc = sub.wait(timeout=1800)
        if rc != 0:
            print("GATE FAIL: submit4 exited %d (see submit4.log)" % rc)
            return False
        print(open(os.path.join(self.dir, "submit4.log")).read(), end="")
        outname = "y" if mode == "saxpy" else "out"
        outfile = os.path.join(self.dir, mode + "_block.bin")
        if not self.run_host("readback4",
                             [os.path.join(B, "lgpu_readback4"),
                              self.host_path, self.reg_path, outname,
                              outfile]):
            return False
        self.outfile = outfile
        return True

    def flow_mixed(self):
        B = self.bin
        self.build_compute(["saxpy", "reduce"])
        self.build_depthtri()
        if not self.run_host("fe2", [os.path.join(B, "lgpu_fe2"),
                                     self.host_path, "depthtri"]):
            return False
        if not self.run_host("comp2", [os.path.join(B, "lgpu_comp2"),
                                       self.host_path, self.scratch,
                                       "depthtri"]):
            return False
        if not self.run_host("fe4", [os.path.join(B, "lgpu_fe4"),
                                     self.host_path, "both"]):
            return False
        for k in ("saxpy", "reduce"):
            if not self.run_host("comp4_" + k,
                                 [os.path.join(B, "lgpu_comp4"),
                                  self.host_path, self.scratch, k],
                                 env_extra={"MESA_SHADER_CACHE_DIR":
                                            self.cache}):
                return False
        if not self.run_host("mem4_stage", [os.path.join(B, "lgpu_mem4"),
                                            self.host_path, self.reg_path,
                                            "stage", "mixed"]):
            return False
        sub = self.submit_async()
        if not self.run_host("mem4_migrate1",
                             [os.path.join(B, "lgpu_mem4"), self.host_path,
                              self.reg_path, "migrate1"]):
            return False
        if not self.run_host("fe4_y", [os.path.join(B, "lgpu_fe4"),
                                       self.host_path, "y"]):
            return False
        if not self.run_host("mem4_migrate2",
                             [os.path.join(B, "lgpu_mem4"), self.host_path,
                              self.reg_path, "migrate2"]):
            return False
        rc = sub.wait(timeout=1800)
        if rc != 0:
            print("GATE FAIL: submit4 (mixed) exited %d" % rc)
            return False
        print(open(os.path.join(self.dir, "submit4.log")).read(), end="")
        self.fb_png = os.path.join(self.dir, "mixed_fb.png")
        if not self.run_host("wsi", [os.path.join(B, "lgpu_wsi"),
                                     self.host_path, self.reg_path,
                                     self.fb_png]):
            return False
        self.yfile = os.path.join(self.dir, "saxpy_block.bin")
        self.ofile = os.path.join(self.dir, "reduce_block.bin")
        if not self.run_host("readback4_y",
                             [os.path.join(B, "lgpu_readback4"),
                              self.host_path, self.reg_path, "y", self.yfile]):
            return False
        if not self.run_host("readback4_out",
                             [os.path.join(B, "lgpu_readback4"),
                              self.host_path, self.reg_path, "out",
                              self.ofile]):
            return False
        return True

    # ------------------------------------------------------------ checks
    def audit_jobs(self):
        jobs = []
        with open(self.audit_path) as f:
            for line in f:
                if not line.startswith("job "):
                    continue
                kv = {}
                for tok in line.split()[1:]:
                    if "=" in tok:
                        k, v = tok.split("=", 1)
                        kv[k] = v
                jobs.append(kv)
        return jobs

    def check_audit(self, expect_migrations, expect_watermark):
        jobs = self.audit_jobs()
        self.check("DMA audit log non-empty", len(jobs) > 0)
        self.check("every DMA job done",
                   all(j["result"] == "done" for j in jobs))
        self.check("DMA requesters are SUBMISSION(1)/MEM(2) only",
                   all(j["requester"] in ("1", "2") for j in jobs))
        ct_idx = next((i for i, j in enumerate(jobs) if j["op"] == "3"),
                      -1)
        self.check("submission CT_POST present in audit", ct_idx >= 0)
        migs = [(i, j) for i, j in enumerate(jobs)
                if j["op"] == "1" and j["requester"] == "2"
                and j["src_space"] == "0" and j["dst_space"] == "1"
                and int(j["len"]) == 4 * 1024 * 1024
                and int(j["dst_off"], 0) in (OFF_CS_IN, OFF_CS_Y)]
        self.check("bulk migrations present (%d expected)" %
                   expect_migrations, len(migs) == expect_migrations)
        self.check("migrations ordered after the CT_POST",
                   all(i > ct_idx for i, _ in migs))
        dsts = sorted(int(j["dst_off"], 0) for _, j in migs)
        want = sorted([OFF_CS_IN] +
                      ([OFF_CS_Y] if expect_migrations == 2 else []))
        self.check("migration destinations are the CS buffers",
                   dsts == want)
        cs = self.cs_stat()
        self.check("firmware watermark == MEM4's published watermark",
                   cs["fw_watermark"] == expect_watermark)
        self.check("firmware consumed before the watermark was reached "
                   "(%d < %d)" % (cs["fw_status_consume"],
                                  cs["fw_watermark"]),
                   cs["fw_status_consume"] < cs["fw_watermark"])
        self.check("first DISPATCH executed at/after the watermark "
                   "(%d >= %d)" % (cs["fw_status_dispatch"],
                                   cs["fw_watermark"]),
                   cs["fw_status_dispatch"] >= cs["fw_watermark"])
        print("audit: %d jobs; CT_POST at index %d; migrations at %s; "
              "watermark evidence: consume=%d watermark=%d dispatch=%d "
              "wait_polls=%d" %
              (len(jobs), ct_idx, [i for i, _ in migs],
               cs["fw_status_consume"], cs["fw_watermark"],
               cs["fw_status_dispatch"], cs["fw_wait_polls"]))

    def check_cs(self, wg_done, warps, barriers=None):
        cs = self.cs_stat()
        self.check("CS workgroups done == %d (got %d)" % (wg_done,
                   cs["wg_done"]), cs["wg_done"] == wg_done)
        self.check("CS warps == %d (got %d)" % (warps, cs["warps"]),
                   cs["warps"] == warps)
        if barriers is not None:
            self.check("bar.wg generation releases == %d (got %d)" %
                       (barriers, cs["barriers"]),
                       cs["barriers"] == barriers)
        self.check("SH error counter == 0", self.stat(BLK_SH, STAT_ERR) == 0)
        print("cs_stat: wg_done=%d warps=%d barriers=%d slices=%d" %
              (cs["wg_done"], cs["warps"], cs["barriers"], cs["slices"]))


def main():
    mode, run_dir = sys.argv[1], sys.argv[2]
    token = int(sys.argv[3], 0)
    blocks, spike, fw_elf = sys.argv[4], sys.argv[5], sys.argv[6]
    r = Run(mode, run_dir, token, blocks, spike, fw_elf)
    goldens = os.path.join(LGPU, "tests/workloads")
    try:
        if not r.start_blocks(spike, fw_elf):
            return 1
        if mode == "saxpy":
            if not r.flow_pure("saxpy"):
                return 1
            m = md5_file(r.outfile)
            ex, n = exact_count(r.outfile,
                                os.path.join(goldens, "saxpy_out.bin"))
            print("SAXPY block output md5 %s (golden %s); exact %d/%d" %
                  (m, SAXPY_MD5, ex, n))
            r.check("SAXPY md5 == S4 golden", m == SAXPY_MD5)
            r.check("SAXPY exact 1048576/1048576", ex == n == 1048576)
            r.check_cs(wg_done=4096, warps=32768)
            r.check_audit(2, r.alloc4()["watermark"])
        elif mode == "reduce":
            if not r.flow_pure("reduce"):
                return 1
            m = md5_file(r.outfile)
            ex, n = exact_count(r.outfile,
                                os.path.join(goldens, "reduce_out.bin"))
            print("REDUCE block output md5 %s (golden %s); exact %d/%d" %
                  (m, REDUCE_MD5, ex, n))
            r.check("reduction md5 == S4 golden", m == REDUCE_MD5)
            r.check("reduction exact 4096/4096", ex == n == 4096)
            r.check_cs(wg_done=4096, warps=32768, barriers=36864)
            r.check_audit(1, r.alloc4()["watermark"])
        elif mode == "mixed":
            if not r.flow_mixed():
                return 1
            fb = md5_file(r.fb_png)
            ym = md5_file(r.yfile)
            om = md5_file(r.ofile)
            print("MIXED: depthtri FB md5 %s; saxpy %s; reduce %s" %
                  (fb, ym, om))
            r.check("mixed depthtri FB == golden", fb == DEPTHTRI_MD5)
            r.check("mixed saxpy == S4 golden", ym == SAXPY_MD5)
            r.check("mixed reduction == S4 golden", om == REDUCE_MD5)
            r.check_cs(wg_done=8192, warps=65536, barriers=36864)
            r.check("graphics traffic in mixed run (SH REQ > 0)",
                    r.stat(BLK_SH, STAT_REQ) > 0)
            r.check_audit(2, r.alloc4()["watermark"])
        else:
            print("unknown mode %s" % mode)
            return 2
    finally:
        r.stop_blocks()
    if not r.ok:
        print("M4 %s GATE FAIL" % mode)
        return 1
    print("M4 %s GATE PASS" % mode)
    return 0


if __name__ == "__main__":
    sys.exit(main())

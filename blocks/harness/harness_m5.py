#!/usr/bin/env python3
"""harness_m5.py — M5 supervisor for the LGPU block-validation phase.

Mode: render. Wires the full block pipeline (harness_m4's wiring
plus the RT block on its pinned M5 rings) and runs the rtquery
sign-off flow:

  host:  FE5 (scene + build inputs) -> COMP5 kernels (fresh cache;
         the 4 LBVH build kernels from the rtbuild capture) ->
         MEM5 stage (descs, push blocks, scratch images, draw
         state, placements, build stream) -> SUBMISSION5 #1 (the
         12 AS-build DISPATCHes as SH-C compute) -> MEM5 encode
         (IR readback, host encode/flatten, AS placement, draw
         stream) -> COMP5 gfx (fresh cache; VS/FS + slot records;
         its kernel dumps must match COMP5 kernels word-for-word)
         -> SUBMISSION5 #2 (the draw) -> WSI readback.

Gate evidence assembled here:
  (a) framebuffer PNG md5 == the rtquery golden and pngcmp
      480000/480000 exact;
  (b) firmware m5_stat build_dispatches == 12 and cs wg_done ==
      12 (the LBVH kernels ran as SH-C DISPATCHes), the DMA audit
      (requesters subset of {SUBMISSION, MEM}, AS placements and
      scratch readbacks present as Copy Engine jobs), and the AS
      images verified resident in the AS5 slots in GPU space
      (header + TLAS instance records checked in place);
  plus SH/RT error counters zero and both hit and miss lane
  populations present in the RT block's stats.

Usage: harness_m5.py render <run_dir> <token> <blocks_dir>
       <spike> <fw_elf>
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
BLK_DMA, BLK_GEOM, BLK_RAST, BLK_SH, BLK_TEX, BLK_BE, BLK_RT = \
    1, 2, 3, 4, 5, 6, 7

GPU_OFF_CT_H2G = 0x1000000
GPU_OFF_CT_G2H = 0x1010000
HOST_OFF_DMA_RING = 0x000000
HOST_OFF_ALLOC5 = 0xD10000
OFF_Q2_GEOM = 0x2300000
OFF_Q2_RAST = 0x2310000
OFF_Q2_SH = 0x2320000
OFF_Q2_BE = 0x25C0000
OFF_Q2_TEXREQ = 0x29C1000
OFF_Q2_TEXRESP = 0x29D9000
OFF_Q4_SH = 0x3610000
OFF_CS_STAT = 0x3F30000
OFF_RTREQ = 0x3F50000
OFF_RTRESP = 0x3F70000
OFF_AS5 = 0x3FC0000
AS5_SLOT = 0x10000
OFF_M5STAT = 0x3FF0000
OFF_STATS = 0x2200000
STAT_ERR = 4

CT_MAGIC = 0x43544C47
DMA_MAGIC = 0x444D4152
RING_MAGIC = 0x52494E47
VERSION = 0x00010000

RTQUERY_MD5 = "dd9cc4b60f89f4252fea3680d620ca70"

GLSLANG = "/Local/chenpeng/lavapipe-demo/deps/glslang/bin/glslangValidator"
LLVM_LIB = "/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu"
DEMO_DIR = "/Local/chenpeng/lavapipe-demo/demo"


def md5_file(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        h.update(f.read())
    return h.hexdigest()


class Run:
    def __init__(self, run_dir, token, blocks, spike, fw_elf):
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
        self.cache_k = os.path.join(run_dir, "shader_cache_kernels")
        self.cache_g = os.path.join(run_dir, "shader_cache_gfx")
        # Cold state is part of the gate contract (Mesa's disk
        # cache is not keyed by the LGPU switches; a warm cache
        # has produced false declines): wipe any prior scratch.
        import shutil
        for d in (self.scratch, self.cache_k, self.cache_g):
            if os.path.exists(d):
                shutil.rmtree(d)
            os.makedirs(d)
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
        self.init_ring(OFF_RTREQ, 64, 1088)
        self.init_ring(OFF_RTRESP, 64, 1088)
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

    def m5_stat(self):
        v = struct.unpack_from("<6Q", self.gpu, OFF_M5STAT)
        return {"trace_sends": v[0], "trace_parks": v[1],
                "trace_hwm": v[2], "trace_full_parks": v[3],
                "slices_while_parked": v[4], "build_dispatches": v[5]}

    def cs_stat(self):
        v = struct.unpack_from("<QQQQIIII", self.gpu, OFF_CS_STAT)
        return {"wg_done": v[0], "warps": v[1], "barriers": v[2],
                "slices": v[3], "fw_watermark": v[4],
                "fw_status_consume": v[5], "fw_status_dispatch": v[6],
                "fw_wait_polls": v[7]}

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
        self.launch("rt", [os.path.join(self.bin, "lgpu_rt"),
                           self.gpu_path, self.reg_path])
        if not self.wait_status(BLK_RT, 1, "rt"):
            return False
        print("harness: rt block ready")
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
    def build_workloads(self):
        wl = os.path.join(LGPU, "tests/workloads")
        for f in ("rtquery.c", "rtbuild.c", "rtquery_vert.spv",
                  "rtquery_frag.spv"):
            subprocess.run(["cp", os.path.join(wl, f),
                            os.path.join(self.scratch, f)], check=True)
        subprocess.run(["cp", os.path.join(DEMO_DIR, "stb_image_write.h"),
                        os.path.join(self.scratch, "stb_image_write.h")],
                       check=True)
        for k in ("rtquery", "rtbuild"):
            subprocess.run(["gcc", "-O2",
                            "-I/Local/chenpeng/mesa-lgpu/include",
                            k + ".c", "-o", k, "-l:libvulkan.so.1", "-lm"],
                           cwd=self.scratch, check=True, capture_output=True)
        print("harness: rtquery + rtbuild built in scratch")

    # ------------------------------------------------------------ flow
    def flow_render(self):
        B = self.bin
        self.build_workloads()
        if not self.run_host("fe5", [os.path.join(B, "lgpu_fe5"),
                                     self.host_path]):
            return False
        if not self.run_host("comp5_kernels",
                             [os.path.join(B, "lgpu_comp5"),
                              self.host_path, self.scratch, "kernels"],
                             env_extra={"MESA_SHADER_CACHE_DIR":
                                        self.cache_k}):
            return False
        if not self.run_host("comp5_gfx",
                             [os.path.join(B, "lgpu_comp5"),
                              self.host_path, self.scratch, "gfx"],
                             env_extra={"MESA_SHADER_CACHE_DIR":
                                        self.cache_g}):
            return False
        if not self.run_host("mem5_stage",
                             [os.path.join(B, "lgpu_mem5"),
                              self.host_path, self.reg_path, "stage"]):
            return False
        # Builds and encodes interleave per AS (lvp's order):
        # the TLAS leaf kernel reads each BLAS's bounds from its
        # encoded header, so BLAS b is encoded + placed before
        # build b+1 dispatches. Four submissions in all.
        for b in range(3):
            if not self.run_host("submit5_build%d" % b,
                                 [os.path.join(B, "lgpu_submit5"),
                                  self.host_path, self.reg_path,
                                  hex(self.token + b)]):
                return False
            if not self.run_host("mem5_encode%d" % b,
                                 [os.path.join(B, "lgpu_mem5"),
                                  self.host_path, self.reg_path,
                                  "encode", str(b)]):
                return False
        if not self.run_host("submit5_draw",
                             [os.path.join(B, "lgpu_submit5"),
                              self.host_path, self.reg_path,
                              hex(self.token + 3)]):
            return False
        self.fb_png = os.path.join(self.dir, "rtquery_block.png")
        if not self.run_host("wsi", [os.path.join(B, "lgpu_wsi"),
                                     self.host_path, self.reg_path,
                                     self.fb_png]):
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

    def check_audit(self):
        jobs = self.audit_jobs()
        self.check("DMA audit log non-empty", len(jobs) > 0)
        self.check("every DMA job done",
                   all(j["result"] == "done" for j in jobs))
        self.check("DMA requesters are SUBMISSION(1)/MEM(2) only",
                   all(j["requester"] in ("1", "2") for j in jobs))
        posts = [j for j in jobs if j["op"] == "3"]
        self.check("four submission CT_POSTs in audit (3 builds "
                   "+ draw)", len(posts) == 4)
        as_places = [j for j in jobs if j["op"] == "1"
                     and j["requester"] == "2" and j["dst_space"] == "1"
                     and OFF_AS5 <= int(j["dst_off"], 0) <
                     OFF_AS5 + 3 * AS5_SLOT]
        self.check("AS placements into AS5 slots via DMA (%d >= 3)"
                   % len(as_places), len(as_places) >= 3)
        readbacks = [j for j in jobs if j["op"] == "1"
                     and j["requester"] == "2" and j["src_space"] == "1"
                     and j["dst_space"] == "0"]
        self.check("encode scratch readbacks via DMA (%d >= 3)"
                   % len(readbacks), len(readbacks) >= 3)
        print("audit: %d jobs total; %d CT_POSTs; %d AS placements; "
              "%d GPU->host readbacks" %
              (len(jobs), len(posts), len(as_places), len(readbacks)))

    def check_as_resident(self):
        for slot, want_inst in ((0, 0), (1, 0), (2, 4)):
            base = OFF_AS5 + slot * AS5_SLOT
            bmin = struct.unpack_from("<6f", self.gpu, base)
            compacted, serial, inst_count, leaf_off = \
                struct.unpack_from("<IIII", self.gpu, base + 24)
            self.check("AS slot %d header sane (compacted %d, leaves "
                       "at %d)" % (slot, compacted, leaf_off),
                       0 < compacted <= AS5_SLOT and leaf_off > 40)
            self.check("AS slot %d instance_count == %d" %
                       (slot, want_inst), inst_count == want_inst)
            print("as slot %d: bounds (%g..%g, %g..%g, %g..%g) "
                  "compacted %d bytes" %
                  (slot, bmin[0], bmin[3], bmin[1], bmin[4],
                   bmin[2], bmin[5], compacted))
        # TLAS instance 0: custom index 0, bvh_ptr -> BLAS0 slot.
        tlas = OFF_AS5 + 2 * AS5_SLOT
        leaf_off = struct.unpack_from("<I", self.gpu, tlas + 36)[0]
        node = tlas + leaf_off
        bvh_ptr, custom = struct.unpack_from("<QI", self.gpu, node)
        self.check("TLAS instance 0 references BLAS0 slot",
                   bvh_ptr == OFF_AS5 + 0 * AS5_SLOT)
        # custom_instance_and_mask: low 24 = custom index (0),
        # high 8 = visibility mask (0xFF in rtquery).
        self.check("TLAS instance 0 custom index == 0, mask == 0xFF",
                   (custom & 0xFFFFFF) == 0 and (custom >> 24) == 0xFF)

    def check_stats(self):
        m5 = self.m5_stat()
        cs = self.cs_stat()
        print("m5_stat: trace_sends=%d trace_parks=%d trace_hwm=%d "
              "full_parks=%d slices_while_parked=%d build_dispatches=%d"
              % (m5["trace_sends"], m5["trace_parks"], m5["trace_hwm"],
                 m5["trace_full_parks"], m5["slices_while_parked"],
                 m5["build_dispatches"]))
        print("cs_stat: wg_done=%d warps=%d" % (cs["wg_done"],
                                                cs["warps"]))
        self.check("firmware DISPATCH count == 12 (3 builds x 4 "
                   "LBVH kernels)", m5["build_dispatches"] == 12)
        self.check("CS workgroups done == 12", cs["wg_done"] == 12)
        # Trace sends are data-dependent: the shadow query issues
        # only on a primary hit, so there is no fixed send count.
        # The invariant is SH sends == RT requests, 16 lanes each.
        self.check("trace sends > 0", m5["trace_sends"] > 0)
        rt_req = self.stat(BLK_RT, 0)
        rt_lanes = self.stat(BLK_RT, 1)
        rt_hits = self.stat(BLK_RT, 2)
        rt_miss = self.stat(BLK_RT, 3)
        rt_fault = self.stat(BLK_RT, 4)
        print("rt stats: requests=%d lanes=%d hits=%d misses=%d "
              "faults=%d box=%d tri=%d inst=%d" %
              (rt_req, rt_lanes, rt_hits, rt_miss, rt_fault,
               self.stat(BLK_RT, 7), self.stat(BLK_RT, 8),
               self.stat(BLK_RT, 9)))
        self.check("RT requests == trace sends",
                   rt_req == m5["trace_sends"])
        # A stamp carries at most 16 active lanes; edge stamps of
        # the fullscreen triangle carry fewer, so lanes <= 16/req.
        self.check("RT lanes <= 16 per request (one 4x4 stamp)",
                   0 < rt_lanes <= 16 * rt_req)
        self.check("RT hits + misses == lanes",
                   rt_hits + rt_miss == rt_lanes)
        self.check("hit population present", rt_hits > 0)
        self.check("miss population present", rt_miss > 0)
        self.check("RT fault responses == 0", rt_fault == 0)
        self.check("SH error counter == 0", self.stat(BLK_SH, STAT_ERR) == 0)
        self.check("RT error counter == 0", self.stat(BLK_RT, STAT_ERR) == 0)


def main():
    run_dir = sys.argv[1]
    token = int(sys.argv[2], 0)
    blocks, spike, fw_elf = sys.argv[3], sys.argv[4], sys.argv[5]
    r = Run(run_dir, token, blocks, spike, fw_elf)
    try:
        if not r.start_blocks(spike, fw_elf):
            return 1
        if not r.flow_render():
            return 1
        m = md5_file(r.fb_png)
        print("rtquery block render md5 %s (golden %s)" % (m, RTQUERY_MD5))
        r.check("rtquery readback md5 == golden", m == RTQUERY_MD5)
        golden = os.path.join(LGPU, "tests/goldens/rtquery.png")
        pc = subprocess.run(["python3",
                             os.path.join(LGPU, "tools/pngcmp.py"),
                             r.fb_png, golden],
                            capture_output=True, text=True)
        print(pc.stdout, end="")
        r.check("pngcmp pixel-exact 480000/480000", pc.returncode == 0)
        r.check_stats()
        r.check_as_resident()
        r.check_audit()
    finally:
        r.stop_blocks()
    if not r.ok:
        print("M5 render GATE FAIL")
        return 1
    print("M5 render GATE PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""m5_ray_diff.py — M5 directed gate (d): the RT block's traversal
vs an independent reference, bit-exact, over directed rays.

The reference is the STOCK lavapipe reference build (never the
fork, never LGPU_SIM): tests/workloads/rtrays.c + rtrays.frag run
there, building the rtquery scene AS with lavapipe's own build
path and issuing one ray query per directed ray from a fragment
shader — lavapipe's own compiled traversal produces the oracle
hit records, and the AS buffer bytes are dumped. This checker
relocates those exact bytes into the block pipeline's AS5 slots
(patching only the instance nodes' bvh_ptr fields from reference
VAs to slot offsets — the same relocation MEM5's flow gets from
FE5's block-form instance array), starts the real lgpu_rt block
binary on them, and posts the same rays over the RT_REQ /
RT_RESP stream tunnels (fabric stage 1).

Coverage (14 rays): a clean miss; a camera-center ray; closest-hit
ordering with two instances along one ray (5 vs 7, TOF variant);
each of the 4 instance transforms (rays 4, 2/3, 5, 6); both of
the quad's two triangles (2, 3) plus the shared-diagonal
watertight case (12); TerminateOnFirstHit shadow semantics (7,
13); a back-face hit under the instance's cull-disable (8, 11);
a tmax-range miss (9); a cull-mask visibility miss (10).
Plus protocol checks: a bad TLAS offset yields BAD_TLAS, and an
all-inactive request yields OK with zeroed records.

Comparison is bit-exact on: hit type, t (raw bits), barycentrics
(raw bits), primitive id, geometry id, instance custom index,
instance id (resolved through the response's instance_node_off),
and the front-face bit. On misses only type + t are compared:
the payload fields are defined to be zero in the block format
and are never consumed on a miss (the FS gates them on type).

What this checker does NOT cover: AABB/procedural geometry (the
scene has none; the block reports CANDIDATE for it — the M5
opaque-subset boundary), non-opaque any-hit flows, and multi-
level TLAS nesting. Those are stated limits of the milestone's
subset, not silent gaps.

Usage: m5_ray_diff.py <run_dir> <blocks_dir>
Exit 0 iff every check passes.
"""
import mmap
import os
import re
import struct
import subprocess
import sys
import time

LGPU = "/Local/chenpeng/lgpu"
GPU_SIZE = 64 << 20
REG_SIZE = 4096
R_MAGIC, R_VERSION, R_BLOCK_DB = 0x000, 0x004, 0x040
BLK_RT = 7

OFF_AS5 = 0x3FC0000
AS5_SLOT = 0x10000
OFF_STATS = 0x2200000
RING_MAGIC = 0x52494E47
VERSION = 0x00010000

# Fabric stream tunnels (lgpu_stream.h; fabric stage 1): the
# checker drives the RT tunnels through the fabric backing file
# directly (layout pinned in lgpu_stream.h) and plays the
# firmware's configuration role — bindings programmed into the
# GPU image, committed via TUN_COMMIT before the block launches.
FAB_HDR_SIZE = 4096
FAB_STATE_OFF = 64
FAB_TUN_STRIDE = 64 * 1408
FAB_SIZE = FAB_HDR_SIZE + 24 * FAB_TUN_STRIDE
OFF_TUNTAB = 0x3FF3000
OFF_TUNSTAT = 0x3FF4000
REG_TUN_COMMIT = 0x114
TUN_RT_REQ, TUN_RT_RESP = 8, 9
BLK_SH, BLK_RT_ID = 4, 7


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


def fab_pop(fab, gmem, tun, depth, rec_size):
    head, tail = struct.unpack_from("<II", fab, FAB_STATE_OFF + tun * 16)
    if head == tail:
        return None
    off = FAB_HDR_SIZE + tun * FAB_TUN_STRIDE + (tail % depth) * rec_size
    rec = bytes(fab[off:off + rec_size])
    struct.pack_into("<I", fab, FAB_STATE_OFF + tun * 16 + 4, tail + 1)
    fab.flush()
    struct.pack_into("<Q", gmem, OFF_TUNSTAT + tun * 32 + 8, tail + 1)
    gmem.flush()
    return rec


RT_REQ_MAGIC = 0x52545135
RT_RESP_MAGIC = 0x52545235
RT_STATUS_OK, RT_STATUS_BAD_TLAS = 0, 2

REF_ICD = "/Local/chenpeng/lavapipe-demo/prefix/share/vulkan/icd.d/lvp_icd.x86_64.json"
REF_ENV = {
    "VK_ICD_FILENAMES": REF_ICD,
    "LD_LIBRARY_PATH":
        "/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu:"
        "/Local/chenpeng/lavapipe-demo/prefix/lib/x86_64-linux-gnu",
}
GLSLANG = "/Local/chenpeng/lavapipe-demo/deps/glslang/bin/glslangValidator"

fails = []


def check(name, cond, extra=""):
    print(("check ok: " if cond else "GATE FAIL: ") + name +
          ((" (%s)" % extra) if extra else ""))
    if not cond:
        fails.append(name)


def parse_rays():
    """Extract the directed ray table from rtrays.c (single source)."""
    src = open(os.path.join(LGPU, "tests/workloads/rtrays.c")).read()
    body = src.split("static const RayIn rays[] = {", 1)[1].split("};", 1)[0]
    def fnum(s):
        return float(s.strip().rstrip("f"))

    rays = []
    for m in re.finditer(
            r"\{\s*\{([^}]*)\},\s*([-\d.eEf]+),\s*\{([^}]*)\},\s*"
            r"([-\d.eEf]+),\s*0x([0-9A-Fa-f]+)u,\s*0x([0-9A-Fa-f]+)u", body):
        o = [fnum(x) for x in m.group(1).split(",")]
        d = [fnum(x) for x in m.group(3).split(",")]
        rays.append((o, fnum(m.group(2)), d, fnum(m.group(4)),
                     int(m.group(5), 16), int(m.group(6), 16)))
    return rays


def run_oracle(run_dir):
    scratch = os.path.join(run_dir, "oracle")
    os.makedirs(scratch, exist_ok=True)
    wl = os.path.join(LGPU, "tests/workloads")
    for f in ("rtrays.c", "rtrays.frag", "rtquery_vert.spv"):
        subprocess.run(["cp", os.path.join(wl, f),
                        os.path.join(scratch, f)], check=True)
    subprocess.run(["cp", "/Local/chenpeng/lavapipe-demo/demo/"
                    "stb_image_write.h",
                    os.path.join(scratch, "stb_image_write.h")],
                   check=True)
    subprocess.run([GLSLANG, "-V", "rtrays.frag", "-o", "rtrays_frag.spv"],
                   cwd=scratch, check=True, capture_output=True)
    subprocess.run(["gcc", "-O2", "-I/Local/chenpeng/mesa-lgpu/include",
                    "rtrays.c", "-o", "rtrays", "-l:libvulkan.so.1", "-lm"],
                   cwd=scratch, check=True, capture_output=True)
    env = dict(os.environ)
    env.update(REF_ENV)
    r = subprocess.run(["./rtrays"], cwd=scratch, env=env,
                       capture_output=True, text=True, timeout=600)
    if r.returncode != 0:
        print(r.stdout)
        print(r.stderr)
        raise SystemExit("GATE FAIL: oracle rtrays exited %d" %
                         r.returncode)
    print(r.stdout, end="")
    addrs = {}
    for line in r.stdout.splitlines():
        p = line.split()
        if len(p) == 4 and p[0] == "ASADDR":
            addrs[int(p[1])] = (int(p[2], 16), int(p[3]))
    recs = []
    data = open(os.path.join(scratch, "records.bin"), "rb").read()
    for i in range(len(data) // 32):
        recs.append(struct.unpack_from("<8I", data, i * 32))
    blobs = {}
    for slot, name in ((0, "blas0.bin"), (1, "blas1.bin"), (2, "tlas.bin")):
        blobs[slot] = open(os.path.join(scratch, name), "rb").read()
    return addrs, recs, blobs


class Rt:
    def __init__(self, run_dir, blocks):
        self.dir = run_dir
        os.makedirs(run_dir, exist_ok=True)
        self.gpu_path = os.path.join(run_dir, "gpu_space.bin")
        self.reg_path = os.path.join(run_dir, "regfile.bin")
        for p, s in ((self.gpu_path, GPU_SIZE), (self.reg_path, REG_SIZE)):
            with open(p, "wb") as f:
                f.truncate(s)
        self.regf = open(self.reg_path, "r+b")
        self.reg = mmap.mmap(self.regf.fileno(), REG_SIZE)
        struct.pack_into("<II", self.reg, R_MAGIC, 0x4C475055, VERSION)
        self.gpuf = open(self.gpu_path, "r+b")
        self.gpu = mmap.mmap(self.gpuf.fileno(), GPU_SIZE)
        # RT tunnel bindings (types at their own table indices),
        # committed before the block launches.
        for tun, (prod, cons) in ((TUN_RT_REQ, (BLK_SH, BLK_RT_ID)),
                                  (TUN_RT_RESP, (BLK_RT_ID, BLK_SH))):
            struct.pack_into("<8I", self.gpu, OFF_TUNTAB + tun * 32,
                             tun, prod, cons, 1, 16, 0, 0, 0)
        struct.pack_into("<I", self.reg, REG_TUN_COMMIT, 1)
        with open(self.gpu_path + ".fab", "wb") as f:
            f.truncate(FAB_SIZE)
        self.fabf = open(self.gpu_path + ".fab", "r+b")
        self.fab = mmap.mmap(self.fabf.fileno(), FAB_SIZE)
        self.blocks = blocks
        self.proc = None
        self.next_id = 100

    def start(self):
        lf = open(os.path.join(self.dir, "rt.log"), "w")
        self.logf = lf
        self.proc = subprocess.Popen(
            [os.path.join(self.blocks, "bin", "lgpu_rt"),
             self.gpu_path, self.reg_path],
            stdout=lf, stderr=subprocess.STDOUT, text=True)
        for _ in range(400):
            if struct.unpack_from("<I", self.reg,
                                  R_BLOCK_DB + 8 * BLK_RT + 4)[0] == 1:
                print("checker: rt block ready")
                return True
            time.sleep(0.05)
        print("GATE FAIL: rt block never became ready")
        return False

    def stop(self):
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.logf.close()

    def stat(self, i):
        return struct.unpack_from("<Q", self.gpu,
                                  OFF_STATS + 128 * BLK_RT + 8 * i)[0]

    def post(self, tlas_off, flags, mask, lanes):
        """lanes: list of (origin, tmin, dir, tmax); returns resp dict."""
        rid = self.next_id
        self.next_id += 1
        req = bytearray(1088)
        active = 0
        struct.pack_into("<IIQIII", req, 0, RT_REQ_MAGIC, rid, tlas_off,
                         flags, mask, 0)
        for i, (o, tmin, d, tmax) in enumerate(lanes):
            struct.pack_into("<6f", req, 32 + i * 32,
                             o[0], o[1], o[2], d[0], d[1], d[2])
            struct.pack_into("<ff", req, 32 + i * 32 + 24, tmin, tmax)
            active |= 1 << i
        struct.pack_into("<I", req, 24, active)
        fab_push(self.fab, self.gpu, TUN_RT_REQ, 16, bytes(req))
        # Wait for the response with this request_id. Posts are
        # strictly one at a time, so the next response on the
        # tunnel is this request's (the pre-tunnel form scanned
        # the ring without consuming; popping is equivalent here).
        for _ in range(2000):
            resp = fab_pop(self.fab, self.gpu, TUN_RT_RESP, 16, 1088)
            if resp is not None:
                magic, rrid, status = struct.unpack_from("<III", resp, 0)
                if magic == RT_RESP_MAGIC and rrid == rid:
                    hits = []
                    for ln in range(32):
                        hits.append(struct.unpack_from(
                            "<IfffIIII", resp, 16 + ln * 32))
                    return {"status": status, "hits": hits}
                raise SystemExit(
                    "GATE FAIL: RT response id mismatch (%d vs %d)"
                    % (rrid, rid))
            time.sleep(0.005)
        raise SystemExit("GATE FAIL: no RT response for request %d" % rid)


def main():
    run_dir, blocks = sys.argv[1], sys.argv[2]
    rays = parse_rays()
    check("ray table parsed from rtrays.c (14 rays)", len(rays) == 14,
          "got %d" % len(rays))
    addrs, recs, blobs = run_oracle(run_dir)
    check("oracle produced 14 records", len(recs) == 14)
    hits = sum(1 for r in recs if r[0] == 1)
    print("oracle: %d hits, %d misses over 14 rays" %
          (hits, 14 - hits))
    check("oracle hit population >= 8", hits >= 8)
    check("oracle miss population >= 3", 14 - hits >= 3)

    rt = Rt(os.path.join(run_dir, "block"), blocks)
    # Relocate the oracle's AS bytes into the AS5 slots.
    va2slot = {addrs[0][0]: 0, addrs[1][0]: 1}
    for slot in (0, 1, 2):
        img = bytearray(blobs[slot])
        if slot == 2:
            leaf_off = struct.unpack_from("<I", img, 36)[0]
            n_inst = struct.unpack_from("<I", img, 32)[0]
            for i in range(n_inst):
                noff = leaf_off + i * 120
                va = struct.unpack_from("<Q", img, noff)[0]
                check("TLAS instance %d VA maps to a BLAS slot" % i,
                      va in va2slot, "va 0x%x" % va)
                struct.pack_into("<Q", img, noff,
                                 OFF_AS5 + va2slot[va] * AS5_SLOT)
        base = OFF_AS5 + slot * AS5_SLOT
        rt.gpu[base:base + len(img)] = img
    rt.gpu.flush()
    tlas_img = bytes(rt.gpu[OFF_AS5 + 2 * AS5_SLOT:
                            OFF_AS5 + 3 * AS5_SLOT])
    if not rt.start():
        return 1
    try:
        tlas_off = OFF_AS5 + 2 * AS5_SLOT
        for i, (o, tmin, d, tmax, flags, mask) in enumerate(rays):
            resp = rt.post(tlas_off, flags, mask, [(o, tmin, d, tmax)])
            h = resp["hits"][0]
            r = recs[i]
            tag = "ray %d" % i
            check(tag + " status OK", resp["status"] == RT_STATUS_OK)
            check(tag + " type == oracle (%d)" % r[0],
                  (h[0] & 3) == r[0], "block %d" % (h[0] & 3))
            check(tag + " t bit-exact", h[1] == struct.unpack(
                "<f", struct.pack("<I", r[1]))[0],
                "block %r oracle %r" %
                (h[1], struct.unpack("<f", struct.pack("<I", r[1]))[0]))
            if r[0] == 1:
                check(tag + " bary.u bit-exact",
                      struct.pack("<f", h[2]) == struct.pack("<I", r[2]))
                check(tag + " bary.v bit-exact",
                      struct.pack("<f", h[3]) == struct.pack("<I", r[3]))
                check(tag + " primitive id", h[4] == r[4],
                      "block %d oracle %d" % (h[4], r[4]))
                check(tag + " geometry id", h[5] == (r[5] & 0xFFFFFF))
                check(tag + " custom index", h[6] == (r[6] & 0xFFFFFF))
                node = h[7]
                check(tag + " instance node offset in TLAS leaf area",
                      node >= struct.unpack_from("<I", tlas_img, 36)[0])
                iid = struct.unpack_from("<I", tlas_img, node + 68)[0]
                check(tag + " instance id", iid == (r[7] & 0xFFFFFF),
                      "block %d oracle %d" % (iid, r[7] & 0xFFFFFF))
                check(tag + " front-face bit",
                      ((h[0] >> 8) & 1) == (r[7] >> 24))
        # protocol: bad TLAS offset
        resp = rt.post(0x1000, 0x1, 0xFF,
                       [([0.0, 0.0, 5.0], 0.01, [0.0, 0.0, -1.0], 100.0)])
        check("bad TLAS -> BAD_TLAS status",
              resp["status"] == RT_STATUS_BAD_TLAS,
              "got %d" % resp["status"])
        # protocol: all-inactive request
        rid = rt.next_id
        resp = rt.post(tlas_off, 0x1, 0xFF, [])
        check("empty request -> OK + zeroed lane 0",
              resp["status"] == RT_STATUS_OK and
              resp["hits"][0][0] == 0)
        print("rt stats: requests=%d lanes=%d hits=%d misses=%d "
              "faults=%d" % (rt.stat(0), rt.stat(1), rt.stat(2),
                             rt.stat(3), rt.stat(4)))
    finally:
        rt.stop()
    if fails:
        print("M5 ray checker GATE FAIL (%d checks)" % len(fails))
        return 1
    print("M5 ray checker GATE PASS (14/14 directed rays bit-exact)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

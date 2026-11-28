#!/usr/bin/env python3
"""Generate the three vendor architecture diagrams (SVG), styled by the
Lavapipe partition classes: S = shader array (blue), A = ASIC (green),
C = control (amber), MEM = memory (violet)."""
import cairosvg, pathlib

OUT = pathlib.Path(__file__).parent

CLS = {
    "S":   ("#dbeafe", "#2563eb"),
    "A":   ("#d1fae5", "#059669"),
    "C":   ("#fef3c7", "#d97706"),
    "MEM": ("#ede9fe", "#7c3aed"),
    "GRP": ("#f8fafc", "#64748b"),
    "CHIP":("#ffffff", "#0f172a"),
}

class SVG:
    def __init__(self, w, h):
        self.w, self.h = w, h
        self.parts = []
    def esc(self, s):
        return s.replace("&", "&amp;").replace("<", "&lt;")
    def rect(self, x, y, w, h, cls, dash=False, lw=1.6, fill_override=None, rx=10):
        fill, stroke = CLS[cls]
        if fill_override: fill = fill_override
        d = ' stroke-dasharray="7 5"' if dash else ""
        self.parts.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" fill="{fill}" stroke="{stroke}" stroke-width="{lw}"{d}/>')
    def text(self, x, y, s, size=15, bold=False, color="#0f172a", anchor="start", italic=False):
        w = ' font-weight="700"' if bold else ""
        i = ' font-style="italic"' if italic else ""
        self.parts.append(f'<text x="{x}" y="{y}" font-size="{size}"{w}{i} fill="{color}" text-anchor="{anchor}">{self.esc(s)}</text>')
    def box(self, x, y, w, h, cls, title, code=None, note=None, tsize=16.5):
        self.rect(x, y, w, h, cls, rx=9)
        lines = [(title, tsize, True, "#0f172a")]
        if code: lines.append((code, 12.5, False, "#475569"))
        if note: lines.append((note, 12, False, "#475569"))
        total = len(lines)
        y0 = y + h/2 - (total-1)*10 + 5
        for i, (s, sz, b, c) in enumerate(lines):
            self.text(x + w/2, y0 + i*20, s, size=sz, bold=b, color=c, anchor="middle")
    def group(self, x, y, w, h, label, cls="GRP", note=None):
        self.rect(x, y, w, h, cls, dash=True, lw=1.4, rx=12)
        self.text(x + 14, y + 24, label, size=16.5, bold=True, color="#334155")
        if note: self.text(x + w - 14, y + 24, note, size=12.5, color="#64748b", anchor="end")
    def arrow(self, x1, y1, x2, y2, color="#334155"):
        self.parts.append(f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{color}" stroke-width="2.2" marker-end="url(#arr)"/>')
    def legend(self, x, y):
        items = [("S", "Shader array — programmable"), ("A", "ASIC — fixed / configurable"),
                 ("C", "Control — host / command CPU"), ("MEM", "Memory")]
        for i, (k, label) in enumerate(items):
            yy = y + i*26
            self.rect(x, yy-13, 18, 18, k, rx=4)
            self.text(x + 26, yy+2, label, size=13, color="#334155")
    def render(self, path):
        svg = (f'<svg xmlns="http://www.w3.org/2000/svg" width="{self.w}" height="{self.h}" '
               f'font-family="DejaVu Sans, sans-serif">'
               f'<defs><marker id="arr" markerWidth="9" markerHeight="9" refX="7" refY="3" orient="auto">'
               f'<path d="M0,0 L8,3 L0,6 Z" fill="#334155"/></marker></defs>'
               f'<rect width="{self.w}" height="{self.h}" fill="white"/>'
               + "".join(self.parts) + "</svg>")
        (OUT / (path + ".svg")).write_text(svg)
        cairosvg.svg2png(bytestring=svg.encode(), write_to=str(OUT / (path + ".png")), scale=1.6)
        print("wrote", path)

def sm_box(s, x, y, w, h, condensed=False):
    s.rect(x, y, w, h, "GRP", rx=9)
    s.text(x + w/2, y + 24, "SM — Streaming Multiprocessor", size=15.5, bold=True, anchor="middle")
    rows = [("Shader cores — VS / FS / CS / mesh", "SH · S", "S"),
            ("Texture units ×4", "TEX · A", "A"),
            ("Tensor cores ×4  +  RT core ×1", "S  +  RT · A", "S")]
    if condensed:
        rows = rows[:2]
    rh = 44 if not condensed else 40
    for i, (t, c, k) in enumerate(rows):
        yy = y + 40 + i*(rh+6)
        s.rect(x + 12, yy, w - 24, rh, k, rx=7)
        s.text(x + w/2, yy + 20, t, size=13.5, bold=True, anchor="middle")
        s.text(x + w/2, yy + 37, c, size=11.5, color="#475569", anchor="middle")

# ---------------------------------------------------------------- NVIDIA
def nvidia():
    s = SVG(1680, 1200)
    s.text(40, 44, "NVIDIA Blackwell — GB202 (RTX 5090)", size=27, bold=True)
    s.text(40, 72, "Blocks labeled in Lavapipe terms:  [code · class]     Full chip: 12 GPC / 192 SM (RTX 5090: 11 GPC / 170 SM)", size=14.5, color="#475569")
    s.legend(1300, 40)
    s.box(40, 96, 700, 62, "C", "HOST CPU — Vulkan driver", "FE · REC · COMP · MEM  ·  C", None)
    s.rect(40, 186, 1600, 880, "CHIP", lw=2.4, rx=14)
    s.text(60, 216, "GB202 GPU", size=18, bold=True)
    s.arrow(390, 158, 390, 240)
    s.box(120, 240, 1000, 62, "C", "GigaThread Engine  +  AI Management Processor (AMP)", "EXEC · C — global work distribution, queues, AI/graphics scheduling", None)
    s.box(1150, 240, 460, 62, "A", "Copy Engines", "DMA · A", None)
    s.arrow(690, 302, 690, 348)
    # GPC group
    s.group(70, 348, 1540, 470, "GPC — Graphics Processing Cluster", note="× 12 on GB202")
    s.box(95, 386, 700, 66, "A", "Raster Engine", "PA · SETUP · BIN · RAST · A — clip/cull, setup, tile rasterization, hier-Z", None)
    s.box(820, 386, 765, 66, "A", "ROP Partitions  2 × 8", "ZS · ROP · A — depth/stencil, blend, MSAA (attached via L2)", None)
    # TPC 1 (detailed)
    s.group(95, 472, 880, 322, "TPC — Texture Processing Cluster", note="× 8 per GPC")
    s.box(115, 506, 840, 52, "A", "PolyMorph Engine", "VF · TG · A — vertex fetch, tessellation distribution", None)
    sm_box(s, 115, 574, 405, 200)
    sm_box(s, 545, 574, 405, 200)
    # TPC 2..8 condensed
    s.rect(1000, 472, 585, 322, "GRP", dash=True, rx=12)
    s.text(1292, 560, "TPC × 7 more", size=19, bold=True, anchor="middle", color="#334155")
    s.text(1292, 592, "each: PolyMorph Engine [VF · TG · A]", size=14, anchor="middle", color="#475569")
    s.text(1292, 618, "+ 2 × SM [SH · S]", size=14, anchor="middle", color="#475569")
    s.arrow(690, 818, 690, 862)
    s.box(70, 862, 1540, 66, "MEM", "L2 Cache — 128 MB unified (96 MB on RTX 5090)", "rendezvous for vertices, textures, RT structures, ROP traffic · WB path", None)
    s.arrow(690, 928, 690, 968)
    s.box(70, 968, 1540, 62, "MEM", "GDDR7 Memory — 512-bit, 16 controllers, 1,792 GB/s (RTX 5090)", "MEM", None)
    s.text(40, 1090, "Flow: host commands → GigaThread → GPC (PolyMorph fetch → SM shading → Raster Engine → ROP via L2).   Pixel quads are dispatched from the Raster Engine to the SMs; ROP output returns through L2.", size=13.5, color="#475569")
    s.text(40, 1118, "Lavapipe analog: one GPC ≈ one llvmpipe rasterizer-thread group, except ROPs are shared chip-side through L2 instead of tile-local.", size=13.5, color="#475569", italic=True)
    s.render("nvidia_blackwell")

# ---------------------------------------------------------------- AMD
def amd():
    s = SVG(1680, 1200)
    s.text(40, 44, "AMD RDNA 4 — Navi 48 (RX 9070 XT)", size=27, bold=True)
    s.text(40, 72, "Blocks labeled in Lavapipe terms:  [code · class]     Chip: 4 Shader Engines / 64 CUs / 128 ROPs", size=14.5, color="#475569")
    s.legend(1300, 40)
    s.box(40, 96, 700, 62, "C", "HOST CPU — Vulkan driver (PAL / ICD)", "FE · REC · COMP · MEM  ·  C", None)
    s.rect(40, 186, 1600, 880, "CHIP", lw=2.4, rx=14)
    s.text(60, 216, "Navi 48 GPU", size=18, bold=True)
    s.arrow(390, 158, 390, 240)
    s.box(120, 240, 540, 62, "C", "Command Processor  +  ACEs / HWS", "EXEC · C — PM4 packets, graphics + compute queues", None)
    s.box(680, 240, 540, 62, "A", "Geometry Processor", "VF · TG · A — vertex fetch, tessellation, distribution", None)
    s.box(1240, 240, 370, 62, "A", "SDMA Engines", "DMA · A", None)
    s.arrow(390, 302, 390, 348); s.arrow(950, 302, 950, 348)
    # Shader Engine group
    s.group(70, 348, 1540, 470, "Shader Engine", note="× 4 on Navi 48")
    s.box(95, 386, 470, 62, "A", "Primitive Unit", "PA · SETUP · A", None)
    s.box(585, 386, 470, 62, "A", "Rasterizer", "BIN · RAST · A — tile binning, hier-Z", None)
    s.box(1075, 386, 510, 62, "A", "RB+ Render Backends ×4", "ZS · ROP · A — depth, blend, MSAA", None)
    # WGP group
    s.group(95, 468, 1490, 322, "WGP — Workgroup Processor (Dual Compute Unit)", note="× 8 per Shader Engine")
    for i, xx in enumerate([115, 855]):
        s.rect(xx, 502, 710, 262, "GRP", rx=10)
        s.text(xx + 355, 528, "Compute Unit" if i == 0 else "Compute Unit 2 (identical)", size=15.5, bold=True, anchor="middle")
        rows = [("Dual SIMD32 vector units — all shader stages, wave32", "SH · S", "S"),
                ("Texture units ×4  +  L1 / CU cache", "TEX · A", "A"),
                ("Ray accelerator (3rd gen)   ·   Matrix accelerator (WMMA)", "RT · A   ·   S", "A")]
        for j, (t, c, k) in enumerate(rows):
            yy = 544 + j*66
            if yy + 56 > 764: break
            s.rect(xx + 12, yy, 686, 56, k, rx=7)
            s.text(xx + 355, yy + 24, t, size=13.5, bold=True, anchor="middle")
            s.text(xx + 355, yy + 45, c, size=11.5, color="#475569", anchor="middle")
    s.arrow(445, 818, 445, 856)
    s.box(70, 856, 740, 60, "MEM", "L2 Cache — 8 MB", "shared by all Shader Engines", None)
    s.box(830, 856, 780, 60, "MEM", "Infinity Cache — 64 MB (3rd gen)", "bandwidth amplifier in front of GDDR6", None)
    s.arrow(810, 886, 828, 886)
    s.arrow(1210, 916, 1210, 952)
    s.box(70, 952, 1540, 62, "MEM", "GDDR6 Memory — 256-bit @ 20 Gbps, 16 GB (RX 9070 XT)", "MEM", None)
    s.text(40, 1090, "Flow: CP packets → Geometry Processor fetch → CUs shade vertices → Primitive Unit/Rasterizer per SE → CUs shade fragments → RB+ output.   Compute dispatches bypass geometry via the ACEs.", size=13.5, color="#475569")
    s.text(40, 1118, "Lavapipe analog: a Shader Engine ≈ one llvmpipe rasterizer-thread group with its ROPs kept local — RB+ never crosses the chip per fragment.", size=13.5, color="#475569", italic=True)
    s.render("amd_rdna4")

# ---------------------------------------------------------------- Intel
def intel():
    s = SVG(1680, 1200)
    s.text(40, 44, "Intel Xe2 “Battlemage” — BMG-G21 (Arc B580)", size=27, bold=True)
    s.text(40, 72, "Blocks labeled in Lavapipe terms:  [code · class]     Chip: 5 Render Slices / 20 Xe-cores / 18 MB L2", size=14.5, color="#475569")
    s.legend(1300, 40)
    s.box(40, 96, 700, 62, "C", "HOST CPU — Vulkan driver (ICD / IGC compiler)", "FE · REC · COMP · MEM  ·  C", None)
    s.rect(40, 186, 1600, 880, "CHIP", lw=2.4, rx=14)
    s.text(60, 216, "BMG-G21 GPU", size=18, bold=True)
    s.arrow(390, 158, 390, 240)
    s.box(170, 240, 1000, 62, "C", "Command Streamer", "EXEC · C — batch-buffer fetch/decode, state programming, dispatch, sync", None)
    s.box(1200, 240, 410, 62, "A", "Copy / Blitter Engine", "DMA · A", None)
    s.arrow(840, 302, 840, 348)
    # Render Slice group
    s.group(70, 348, 1540, 470, "Render Slice", note="× 5 on BMG-G21")
    s.box(95, 386, 470, 62, "A", "Geometry Front-End (fixed function)", "VF · TG · PA · SETUP · A", None)
    s.box(585, 386, 470, 62, "A", "Rasterizer", "BIN · RAST · A — tiled RT mode, HiZ", None)
    s.box(1075, 386, 510, 62, "A", "Render Backends", "ZS · ROP · A — depth, blend, MSAA", None)
    # Xe-core group
    s.group(95, 468, 1490, 322, "Xe-core", note="× 4 per Render Slice")
    for i, xx in enumerate([115, 855]):
        s.rect(xx, 502, 710, 262, "GRP", rx=10)
        s.text(xx + 355, 528, "Xe-core detail" if i == 0 else "Xe-cores 2–4 (identical)", size=15.5, bold=True, anchor="middle")
        rows = [("Xe Vector Engines ×8 — SIMD16, all shader stages", "SH · S", "S"),
                ("Texture samplers ×8  +  32 KB texture cache", "TEX · A", "A"),
                ("Ray Tracing Unit   ·   XMX matrix engines ×8", "RT · A   ·   S", "A")]
        for j, (t, c, k) in enumerate(rows):
            yy = 544 + j*66
            if yy + 56 > 764: break
            s.rect(xx + 12, yy, 686, 56, k, rx=7)
            s.text(xx + 355, yy + 24, t, size=13.5, bold=True, anchor="middle")
            s.text(xx + 355, yy + 45, c, size=11.5, color="#475569", anchor="middle")
    s.arrow(840, 818, 840, 862)
    s.box(70, 862, 1540, 66, "MEM", "Shared L2 Cache — 18 MB (only cache tier above the slices)", "all slices, all traffic · WB path", None)
    s.arrow(840, 928, 840, 968)
    s.box(70, 968, 1540, 62, "MEM", "GDDR6 Memory — 192-bit @ 19 Gbps, 456 GB/s, 12 GB (Arc B580)", "MEM", None)
    s.text(40, 1090, "Flow: Command Streamer → slice geometry front-end → Xe-cores shade vertices → rasterizer → Xe-cores shade fragments → render backends.   Memory/sampler ops leave the XVE as messages via its send port.", size=13.5, color="#475569")
    s.text(40, 1118, "Lavapipe analog: the Render Slice is the most self-contained of the three — one slice ≈ one complete llvmpipe pipeline (fetch → shade → raster → output).", size=13.5, color="#475569", italic=True)
    s.render("intel_xe2")

# ---------------------------------------------------------------- LAVA-GPU
def lava_gpu():
    s = SVG(1680, 1246)
    s.text(40, 44, "LAVA-GPU (LGPU) — Hardware Architecture", size=27, bold=True)
    s.text(40, 72, "Silicon only · software stack above the interface line · all D1–D5 rulings applied · defaults: 5 slices / 20 Xe-cores / 18 MB L2", size=14.5, color="#475569")
    s.legend(1300, 40)
    # --- SW strip (not hardware) ---
    s.rect(40, 128, 1600, 96, "GRP", dash=True, rx=12)
    s.text(54, 152, "SOFTWARE — host driver stack (not hardware)", size=14.5, bold=True, color="#334155")
    sw = [("FE", "Vulkan frontend"), ("REC", "recorder"), ("COMP", "shader compiler"),
          ("MEM", "allocator · page tables"), ("SUBMISSION", "queues · fences"), ("WSI", "present")]
    for i, (a, b) in enumerate(sw):
        xx = 60 + i*258
        s.rect(xx, 162, 246, 46, "C", rx=8)
        s.text(xx + 123, 182, a, size=13.5, bold=True, anchor="middle")
        s.text(xx + 123, 200, b, size=11.5, color="#475569", anchor="middle")
    # --- interface line ---
    s.parts.append('<line x1="40" y1="250" x2="560" y2="250" stroke="#0f172a" stroke-width="2"/>')
    s.parts.append('<line x1="1120" y1="250" x2="1640" y2="250" stroke="#0f172a" stroke-width="2"/>')
    s.text(840, 255, "HW / SW INTERFACE — everything crossing it is a format in DRAM", size=13.5, bold=True, anchor="middle")
    s.arrow(390, 226, 390, 320)
    # --- chip ---
    s.rect(40, 272, 1600, 764, "CHIP", lw=2.4, rx=14)
    s.text(60, 302, "LAVA-GPU HARDWARE", size=18, bold=True)
    s.box(120, 322, 1000, 62, "C", "Command Streamer + Tile Scheduler", "EXEC — single context, no preemption (D4) · pull queue, cost-ordered (D2)", None)
    s.box(1150, 322, 460, 62, "A", "Copy Engine", "DMA · A", None)
    s.arrow(620, 384, 620, 434)
    # Render Slice group
    s.group(70, 436, 1540, 470, "Render Slice", note="× NUM_SLICES (default 5)")
    s.box(95, 474, 470, 62, "A", "Geometry Front-End", "VF · TG · PA · SETUP · A", None)
    s.box(585, 474, 470, 62, "A", "Binning + Rasterizer", "BIN · RAST · INTERP · A — explicit binning", None)
    s.box(1075, 474, 510, 62, "A", "Render Backends", "ZS · ROP · WB · A", None)
    s.group(95, 556, 1010, 322, "Xe-core", note="× 4 per Render Slice")
    for i, xx in enumerate([115, 605]):
        s.rect(xx, 590, 470, 262, "GRP", rx=10)
        s.text(xx + 235, 616, "Xe-core detail" if i == 0 else "Xe-cores 2–4 (identical)", size=15, bold=True, anchor="middle")
        rows = [("Xe Vector Engines ×8 — SIMD16", "SH · S — VS / FS / CS", "S"),
                ("Texture samplers ×8 + 32 KB cache", "TEX · A", "A"),
                ("Ray Tracing Unit · XMX ×8", "RT · A · S", "A")]
        for j, (t, c, k) in enumerate(rows):
            yy = 632 + j*66
            s.rect(xx + 12, yy, 446, 56, k, rx=7)
            s.text(xx + 235, yy + 24, t, size=13.5, bold=True, anchor="middle")
            s.text(xx + 235, yy + 45, c, size=11.5, color="#475569", anchor="middle")
    s.text(600, 870, "compute interleaves at tile / batch granularity (D3)", size=12, color="#475569", anchor="middle")
    # Tile buffers box
    s.rect(1125, 556, 460, 322, "MEM", rx=12)
    s.text(1355, 588, "Tile Buffers — slice SRAM", size=16, bold=True, anchor="middle")
    tl = ["Color 512 KB · Depth/Stencil 128 KB",
          "one worst-case tile resident per slice",
          "4× MSAA × 4 RGBA16F attachments (D5)",
          "ZS + ROP read-modify-write here only",
          "flushed by WB through L2 at tile end"]
    for i, t in enumerate(tl):
        s.text(1355, 636 + i*34, t, size=13.5, anchor="middle", color="#1e293b")
    s.text(1355, 836, "depth/color traffic never leaves the slice", size=12.5, anchor="middle", color="#475569", italic=True)
    # Memory system: MMU -> L2 -> GDDR (with SW-built structures as DRAM content)
    s.arrow(300, 906, 300, 928)
    s.arrow(1080, 906, 1080, 928)
    s.box(70, 930, 460, 60, "A", "MMU / TLB", "VA→PA translation · page-table walker", None)
    s.arrow(530, 960, 548, 960)
    s.box(550, 930, 1060, 60, "MEM", "Shared L2 Cache — 18 MB · point of coherence", "all inter-block traffic · barrier-scoped cache maintenance driven by the Command Streamer", None)
    s.rect(70, 998, 1540, 30, "A", rx=6)
    s.text(840, 1018, "Memory Controllers — GDDR6 interface at the die edge", size=13, bold=True, anchor="middle")
    s.arrow(840, 1028, 840, 1050)
    s.rect(70, 1054, 1540, 86, "MEM", rx=10)
    s.text(840, 1086, "GDDR6 Memory (off-chip) — 192-bit, 456 GB/s (≈ 90 GB/s per slice)", size=16.5, bold=True, anchor="middle")
    s.text(840, 1114, "DRAM content (SW-built, HW-format):  command buffers · bin arena (per-pass scratch) · descriptor tables · page tables · shader bundles · textures / render targets", size=12.5, color="#475569", anchor="middle")
    s.text(40, 1172, "Flow (D1): geometry phase bins the whole pass into the arena → tile phase renders tiles pulled from the scheduler's queue (D2) → writeback through L2. Compute interleaves per Xe-core at tile/batch granularity (D3).", size=13.5, color="#475569")
    s.text(40, 1200, "Bin Arena: off-chip DRAM content, below the die boundary — a SW allocation with a HW-fixed format, not a block. Rulings: D1 phase-separated · D2 pull queue · D3 Xe-core interleave · D4 single context · D5 4× MSAA SRAM.", size=13.5, color="#475569", italic=True)
    s.render("lava_gpu")

nvidia(); amd(); intel(); lava_gpu()

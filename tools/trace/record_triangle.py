#!/usr/bin/env python3
"""v0 shakedown recorder: triangle trace at the app boundary.

Runs the existing offscreen triangle demo on the unmodified Lavapipe
build (/Local/chenpeng/lavapipe-demo/run_demo.sh), then packages the
run as tests/traces/triangle_v0.lgpu:

  packets  the demo's app-boundary submission sequence as debug-superset
           records (every packet carries "layer": "app-boundary")
  regions  "shader_inputs" (the 60-byte vertex upload from triangle.c)
           and "framebuffer_readback" (the rendered image decoded to
           raw RGBA, 800x600, at addr 0)
  shaders  vert.spv / frag.spv from the demo directory

Recorded at the app boundary from the unmodified lvp path: the
in-driver recorder lands with REC in Stage 1, and the packet set then
converges to the HW doc section 6.1 packets. The v0 packet ops below
mirror triangle.c call-for-call.
"""

import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(REPO_ROOT, "tools"))

import lgpu_trace          # noqa: E402
import pngcmp              # noqa: E402

DEMO_DIR = "/Local/chenpeng/lavapipe-demo"
RUN_DEMO = os.path.join(DEMO_DIR, "run_demo.sh")
W, H = 800, 600

# triangle.c: struct Vertex { float pos[2]; float color[3]; } verts[3],
# uploaded verbatim into the vertex buffer (60 bytes).
VERTS = [
    (0.0, -0.8, 1.0, 0.25, 0.2),
    (0.85, 0.7, 0.25, 1.0, 0.35),
    (-0.85, 0.7, 0.25, 0.45, 1.0),
]
VERTEX_BYTES = b"".join(struct.pack("<5f", *v) for v in VERTS)


def pkt(op, **fields):
    record = {"op": op, "layer": "app-boundary"}
    record.update(fields)
    return record


def app_boundary_packets():
    """The demo's submission sequence, mirroring triangle.c."""
    return [
        pkt("instance_create", app="lavapipe-offscreen-demo",
            api_version="1.3"),
        pkt("physical_device_select", index=0),
        pkt("device_create", queue_family="graphics"),
        pkt("image_create", name="color", format="VK_FORMAT_R8G8B8A8_UNORM",
            width=W, height=H, tiling="OPTIMAL",
            usage=["COLOR_ATTACHMENT", "TRANSFER_SRC"]),
        pkt("memory_allocate", name="color_mem", props=["DEVICE_LOCAL"]),
        pkt("memory_bind", memory="color_mem", target="color"),
        pkt("image_view_create", image="color"),
        pkt("buffer_create", name="readback", size=W * H * 4,
            usage=["TRANSFER_DST"]),
        pkt("memory_allocate", name="readback_mem",
            props=["HOST_VISIBLE", "HOST_COHERENT"]),
        pkt("memory_bind", memory="readback_mem", target="readback"),
        pkt("buffer_create", name="vertex", size=len(VERTEX_BYTES),
            usage=["VERTEX_BUFFER"]),
        pkt("memory_allocate", name="vertex_mem",
            props=["HOST_VISIBLE", "HOST_COHERENT"]),
        pkt("memory_bind", memory="vertex_mem", target="vertex"),
        pkt("memory_upload", buffer="vertex", bytes=len(VERTEX_BYTES),
            region="shader_inputs"),
        pkt("renderpass_create", attachments=1,
            final_layout="TRANSFER_SRC_OPTIMAL"),
        pkt("framebuffer_create", width=W, height=H),
        pkt("shader_module_create", stage="vertex", shader="vert.spv"),
        pkt("shader_module_create", stage="fragment", shader="frag.spv"),
        pkt("pipeline_layout_create"),
        pkt("pipeline_create", type="graphics",
            topology="TRIANGLE_LIST", cull_mode="NONE",
            vertex_binding={"stride": 20, "attributes": [
                {"location": 0, "format": "R32G32_SFLOAT", "offset": 0},
                {"location": 1, "format": "R32G32B32_SFLOAT", "offset": 8},
            ]}),
        pkt("command_pool_create"),
        pkt("command_buffer_allocate", count=1),
        pkt("cmd_begin"),
        pkt("cmd_begin_renderpass", clear=[0.05, 0.07, 0.12, 1.0]),
        pkt("cmd_bind_pipeline", bind_point="graphics"),
        pkt("cmd_bind_vertex_buffers", buffer="vertex", offset=0),
        pkt("cmd_draw", vertex_count=3, instance_count=1),
        pkt("cmd_end_renderpass"),
        pkt("cmd_copy_image_to_buffer", image="color", buffer="readback",
            width=W, height=H),
        pkt("cmd_end"),
        pkt("queue_submit"),
        pkt("queue_wait_idle"),
        pkt("memory_readback", buffer="readback", bytes=W * H * 4,
            region="framebuffer_readback"),
    ]


def main():
    traces_dir = os.path.join(REPO_ROOT, "tests", "traces")
    fresh_png = os.path.join(traces_dir, "triangle_fresh.png")
    trace_path = os.path.join(traces_dir, "triangle_v0.lgpu")

    print(f"running demo: {RUN_DEMO} {fresh_png}")
    r = subprocess.run([RUN_DEMO, fresh_png],
                       capture_output=True, text=True)
    sys.stdout.write(r.stdout)
    if r.returncode != 0:
        sys.stderr.write(r.stderr)
        print("demo run FAILED")
        return 1

    with open(fresh_png, "rb") as f:
        width, height, rgba = pngcmp.decode_png(f.read())
    if (width, height) != (W, H):
        print(f"unexpected demo output size {width}x{height}")
        return 1

    shaders = {}
    for name in ("vert.spv", "frag.spv"):
        spv_path = os.path.join(DEMO_DIR, "demo", name)
        if os.path.exists(spv_path):
            with open(spv_path, "rb") as f:
                shaders[name] = f.read()

    lgpu_trace.write_trace(
        trace_path,
        manifest_extra={
            "created_by": "record_triangle.py",
            "recorded_at": "app-boundary",
            "notes": [
                "v0 shakedown trace: recorded at the app boundary from "
                "the unmodified lvp execute path (the demo's Vulkan "
                "submission sequence, debug-superset packets).",
                "The in-driver recorder lands with REC in Stage 1; "
                "packets then converge to HW doc section 6.1.",
                f"Source run: {RUN_DEMO} -> {os.path.basename(fresh_png)} "
                f"(llvmpipe, Mesa 26.3.1).",
            ],
        },
        regions=[
            {"name": "shader_inputs", "addr": 0, "data": VERTEX_BYTES},
            {"name": "framebuffer_readback", "addr": 0, "data": rgba},
        ],
        packets=app_boundary_packets(),
        shaders=shaders,
    )
    print(f"wrote {trace_path}")

    trace = lgpu_trace.read_trace(trace_path)
    problems = trace.validate()
    if problems:
        print("validate: INVALID: " + "; ".join(problems))
        return 1
    print("validate: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

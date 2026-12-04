#!/usr/bin/env python3
"""Build the TEX block process (bin/lgpu_tex).

Plain C since the calculating-sampler landing: the block's sampler
is LGPU-owned code (lgpu_tex_sample.c) that computes from the
descriptor pair — no gallivm JIT, so no fork-derived compile flags
and no lavapipe link line. -ffp-contract=off keeps every float
operation in the sampler a single IEEE op, matching the JIT'd
code's semantics (no FMA contraction).
"""
import os
import subprocess

BLOCKS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(BLOCKS, "build")
BIN = os.path.join(BLOCKS, "bin")
os.makedirs(OUT, exist_ok=True)
os.makedirs(BIN, exist_ok=True)

CC = os.environ.get("CC", "gcc")
CFLAGS = ["-O2", "-Wall", "-Wextra", "-ffp-contract=off",
          "-I" + os.path.join(BLOCKS, "common")]

objs = []
for src, obj in (("tex/lgpu_tex.c", "lgpu_tex_main.o"),
                 ("tex/lgpu_tex_sample.c", "lgpu_tex_sample.o")):
    o = os.path.join(OUT, obj)
    subprocess.run([CC] + CFLAGS + ["-c", os.path.join(BLOCKS, src),
                                    "-o", o], check=True)
    objs.append(o)
subprocess.run([CC] + objs + ["-o", os.path.join(BIN, "lgpu_tex"), "-lm"],
               check=True)
print("built", os.path.join(BIN, "lgpu_tex"))

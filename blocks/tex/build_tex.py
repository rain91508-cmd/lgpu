#!/usr/bin/env python3
"""Build the TEX block process (bin/lgpu_tex).

Plain C since the calculating-sampler landing: the block's sampler
is LGPU-owned code (lgpu_tex_sample.c) that computes from the
descriptor pair — no gallivm JIT, so no fork-derived compile flags
and no lavapipe link line. All float arithmetic in the block is
soft-FP (Berkeley SoftFloat via common/lgpu_sfp.h); the link uses
the blocks Makefile's build/liblgpu_softfloat.a, built through
make first when missing.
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

SOFTFLOAT_DIR = os.environ.get(
    "SOFTFLOAT_DIR", "/Local/chenpeng/berkeley-softfloat-3")
SF_INC = ["-I" + os.path.join(SOFTFLOAT_DIR, "build/Linux-x86_64-GCC"),
          "-I" + os.path.join(SOFTFLOAT_DIR, "source/8086"),
          "-I" + os.path.join(SOFTFLOAT_DIR, "source/include")]
SF_LIB = os.path.join(OUT, "liblgpu_softfloat.a")
if not os.path.exists(SF_LIB):
    subprocess.run(["make", "-C", BLOCKS, "build/liblgpu_softfloat.a"],
                   check=True)
CFLAGS = CFLAGS + SF_INC

objs = []
for src, obj in (("tex/lgpu_tex.c", "lgpu_tex_main.o"),
                 ("tex/lgpu_tex_sample.c", "lgpu_tex_sample.o")):
    o = os.path.join(OUT, obj)
    subprocess.run([CC] + CFLAGS + ["-c", os.path.join(BLOCKS, src),
                                    "-o", o], check=True)
    objs.append(o)
subprocess.run([CC] + objs + ["-o", os.path.join(BIN, "lgpu_tex"),
                              SF_LIB, "-lm"], check=True)
print("built", os.path.join(BIN, "lgpu_tex"))

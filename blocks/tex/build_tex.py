#!/usr/bin/env python3
"""Build the TEX block: derive compile flags + link line from the
llvmpipe fork build (see build_tex.sh for the rationale)."""
import os
import shlex
import subprocess

# The fork build's link line carries -lxml2; the system libxml2
# dev symlink lives in the s5 libfix dir on this host.
if os.path.isdir("/Local/chenpeng/s5/libfix"):
    os.environ["LIBRARY_PATH"] = ("/Local/chenpeng/s5/libfix:" +
                                  os.environ.get("LIBRARY_PATH", ""))
import sys

MESABUILD = os.environ.get("MESABUILD", "/Local/chenpeng/mesa-lgpu-build/build")
BLOCKS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(BLOCKS, "build")
os.makedirs(OUT, exist_ok=True)


def ninja_commands(target):
    out = subprocess.run(
        ["ninja", "-t", "commands", target],
        cwd=MESABUILD, capture_output=True, text=True, check=True).stdout
    return out.strip().splitlines()[-1]


def run(cmd):
    print("+", " ".join(shlex.quote(c) for c in cmd)[:200])
    subprocess.run(cmd, cwd=MESABUILD, check=True)


# --- compile flags from the lp_lgpu_tex.c object rule
toks = shlex.split(ninja_commands(
    "src/gallium/drivers/llvmpipe/libllvmpipe.a.p/lp_lgpu_tex.c.o"))
cc = toks[0]
flags = []
i = 1
while i < len(toks):
    t = toks[i]
    if t in ("-o", "-MQ", "-MF"):
        i += 2
        continue
    if t in ("-c", "-MD") or t.endswith(".c"):
        i += 1
        continue
    flags.append(t)
    i += 1

for src, obj in (("tex/lp_lgpu_tex.c", "lgpu_tex_service.o"),
                 ("tex/lgpu_tex.c", "lgpu_tex_main.o")):
    run([cc] + flags + ["-ffp-contract=off", "-c",
                        os.path.join(BLOCKS, src),
                        "-o", os.path.join(OUT, obj)])

# --- link line from the lavapipe target, transformed to an executable
toks = shlex.split(ninja_commands(
    "src/gallium/targets/lavapipe/libvulkan_lvp.so"))
linkcc = toks[0]
args = []
i = 1
while i < len(toks):
    t = toks[i]
    if t == "-o" or t == "-Wl,--version-script":
        i += 2
        continue
    if t == "-shared" or t.startswith("-Wl,-soname"):
        i += 1
        continue
    args.append(t)
    i += 1

bin_dir = os.path.join(BLOCKS, "bin")
os.makedirs(bin_dir, exist_ok=True)
run([linkcc, os.path.join(OUT, "lgpu_tex_main.o"),
     os.path.join(OUT, "lgpu_tex_service.o")] + args +
    ["-o", os.path.join(bin_dir, "lgpu_tex")])
print("built", os.path.join(bin_dir, "lgpu_tex"))

#!/usr/bin/env python3
"""Build the M2 checker reference driver (bin/lgpu_tex_refd):
same derived-flags/link approach as tex/build_tex.py."""
import os
import shlex
import subprocess

# The fork build's link line carries -lxml2; the system libxml2
# dev symlink lives in the s5 libfix dir on this host.
if os.path.isdir("/Local/chenpeng/s5/libfix"):
    os.environ["LIBRARY_PATH"] = ("/Local/chenpeng/s5/libfix:" +
                                  os.environ.get("LIBRARY_PATH", ""))

MESABUILD = os.environ.get("MESABUILD", "/Local/chenpeng/mesa-lgpu-build/build")
MESASRC = os.environ.get("MESASRC", "/Local/chenpeng/mesa-lgpu")
BLOCKS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(BLOCKS, "build")
os.makedirs(OUT, exist_ok=True)


def ninja_commands(target):
    out = subprocess.run(
        ["ninja", "-t", "commands", target],
        cwd=MESABUILD, capture_output=True, text=True, check=True).stdout
    return out.strip().splitlines()[-1]


def run(cmd):
    print("+", " ".join(shlex.quote(c) for c in cmd)[:160])
    subprocess.run(cmd, cwd=MESABUILD, check=True)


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

# The reference service is the fork's own (untouched) JIT sampler:
# since the calculating-sampler landing the block no longer carries
# a copy, so the checker compiles the fork's file directly and the
# reference stays an independent gallivm oracle for the block.
for src, obj in ((os.path.join(MESASRC,
                               "src/gallium/drivers/llvmpipe/lp_lgpu_tex.c"),
                  "refd_service.o"),
                 (os.path.join(BLOCKS, "checker/tex_refd.c"),
                  "refd_main.o")):
    run([cc] + flags + ["-ffp-contract=off", "-c", src,
                        "-o", os.path.join(OUT, obj)])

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
run([linkcc, os.path.join(OUT, "refd_main.o"),
     os.path.join(OUT, "refd_service.o")] + args +
    ["-o", os.path.join(bin_dir, "lgpu_tex_refd")])
print("built", os.path.join(bin_dir, "lgpu_tex_refd"))

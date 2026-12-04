#!/usr/bin/env bash
# Build the Mesa fork's Lavapipe ICD (with the LGPU sim path and the
# LGPU_REF_SFU reference math) and install it into a prefix:
#
#   build_mesa.sh <mesa-src> <build-dir> <prefix>
#
# Requires: LLVM_HOME pointing at an LLVM 20 tree whose
# llvm-config is used for gallivm (in CI: the apt.llvm.org
# llvm-20-dev package, /usr/lib/llvm-20 — it is also the tree
# the LGPU translator's RISC-V code generation links against;
# the RISC-V target must be present, which is asserted below.
# The GitHub release tarball is NOT used in CI: GNU ld
# rejects its static archives at the ICD link). CC/CXX may
# carry ccache wrappers; the workflow sets them, this script
# does not.
#
# The meson option set replicates the whss5 reference build
# (/Local/chenpeng/mesa-lgpu-build/build, meson-info): llvmpipe
# gallium + swrast (lavapipe) Vulkan only, no GL/EGL/GBM, static
# LLVM, release. Both CTS arms come from this one build — LGPU_SIM
# and LGPU_REF_SFU are runtime env switches in the fork.
set -euo pipefail

SRC="$(cd "$1" && pwd)"
BUILD="$2"
PREFIX="$3"
: "${LLVM_HOME:?set LLVM_HOME to the LLVM 20 tree}"
export PATH="$LLVM_HOME/bin:$PATH"

llvm-config --version
llvm-config --targets-built | tr ' ' '\n' | grep -qx RISCV || {
    echo "LLVM at $LLVM_HOME has no RISC-V target" >&2; exit 1; }

meson setup "$BUILD" "$SRC" \
    --prefix="$PREFIX" \
    --buildtype=release \
    -Dgallium-drivers=llvmpipe \
    -Dvulkan-drivers=swrast \
    -Dplatforms= \
    -Dopengl=false \
    -Dgles1=disabled \
    -Dgles2=disabled \
    -Degl=disabled \
    -Dglx=disabled \
    -Dgbm=disabled \
    -Dllvm=enabled \
    -Dshared-llvm=disabled \
    -Dcpp_rtti=false \
    -Dzlib=enabled \
    -Dzstd=disabled \
    -Dbuild-tests=false \
    -Dvalgrind=disabled \
    -Dlibunwind=disabled \
    -Dlmsensors=disabled \
    -Dallow-fallback-for=libdrm

ninja -C "$BUILD" install
echo "ICD: $PREFIX/share/vulkan/icd.d/lvp_icd.x86_64.json"
ls -la "$PREFIX/lib/x86_64-linux-gnu/libvulkan_lvp.so" 2>/dev/null || \
    ls -la "$PREFIX/lib/libvulkan_lvp.so"

#!/usr/bin/env bash
# Build deqp-vk (only) from a VK-GL-CTS checkout and assemble the
# runtime tree the harness runs against:
#
#   build_cts.sh <cts-src> <build-dir>
#
# Produces in <build-dir>:
#   external/vulkancts/modules/vulkan/deqp-vk   (stripped)
#   mustpass/vk-main.txt                        (full mustpass list)
# plus the CTS data files deqp-vk loads at runtime. Build
# intermediates (*.o, *.a, cmake/ninja files) are pruned afterwards,
# following Mesa's container build (.gitlab-ci/container/
# build-deqp.sh), which ships the same pruned tree to its runners.
#
# DEQP_TARGET defaults to "vulkan_headless". This matters: with
# the "default" target, the CTS Linux platform only compiles in
# its Vulkan platform when X11, Wayland, or headless support is
# detected — and the detection keys off the X11/Wayland
# *development* packages. On a machine without them (whss5, stock
# CI runners) CMake silently falls back to the "vanilla"
# platform, whose getVulkanPlatform() throws "Vulkan is not
# supported" and every case dies at startup. The headless target
# sets DEQP_USE_HEADLESS, selecting the Linux platform with a
# headless Vulkan WSI. Mesa's own CI uses the default target
# inside a container that carries the dev packages; the headless
# target is the equivalent for headless machines. WSI cases are
# outside the Phase-1 tranche, and both arms share this one
# deqp-vk build, so the A/B differential is unaffected. The same
# value is used for the whss5 build and the CI build so verdicts
# are comparable.
#
# External sources (glslang, SPIRV-Tools, amber, ...) are fetched by
# the CTS's own external/fetch_sources.py at the revisions the CTS
# pins — this is the slow, network-heavy step (~minutes).
set -euo pipefail

SRC="$(cd "$1" && pwd)"
BUILD="$2"
mkdir -p "$BUILD"

echo "== fetching CTS external sources =="
(cd "$SRC" && python3 external/fetch_sources.py)

echo "== configuring deqp-vk =="
cmake -S "$SRC" -B "$BUILD" -G Ninja \
    -DDEQP_TARGET="${DEQP_TARGET:-vulkan_headless}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DSELECTED_BUILD_TARGETS="deqp-vk"

echo "== building deqp-vk =="
ninja -C "$BUILD" deqp-vk

echo "== assembling mustpass/vk-main.txt (Mesa's recipe) =="
mkdir -p "$BUILD/mustpass"
MAIN_DIR="$SRC/external/vulkancts/mustpass/main"
: > "$BUILD/mustpass/vk-main.txt"
for f in $(cat "$MAIN_DIR/vk-default.txt"); do
    cat "$MAIN_DIR/$f" >> "$BUILD/mustpass/vk-main.txt"
done
wc -l "$BUILD/mustpass/vk-main.txt"

echo "== pruning build intermediates =="
strip "$BUILD/external/vulkancts/modules/vulkan/deqp-vk"
find "$BUILD" -depth \( -name '*.o' -o -name '*.a' \) -delete
rm -rf "$BUILD/CMakeFiles" "$BUILD/CMakeCache.txt" \
       "$BUILD/external/vulkancts/modules/vulkan/CMakeFiles"
du -sh "$BUILD"
echo "deqp-vk: $BUILD/external/vulkancts/modules/vulkan/deqp-vk"

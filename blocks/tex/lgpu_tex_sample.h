// lgpu_tex_sample.h — the TEX block's calculating sampler.
//
// Hardware cannot JIT, so sampling here is a calculation, not a
// compilation: the (texture state, sampler state) pair arrives as
// data (the pinned D-ISA-13 descriptors, decoded by the shell) and
// this file computes texel values from it directly, in plain C.
// It replaces the sim phase's gallivm JIT service (lp_lgpu_tex.c),
// which remains in the Mesa fork for the sim phase only; this file
// is LGPU-owned and deliberately diverges from that mirror.
//
// The arithmetic is a bit-exact transcription of what the JIT'd
// code computed for the covered set (gallivm lp_build_sample_soa_
// code's AoS path for 8-bit unorm formats, lp_bld_sample_aos.c +
// the LOD machinery of lp_bld_sample.c, with gallivm_perf == 0):
// fixed-point s8 coordinates (8 fractional bits), byte-domain lerp
// with the prescaled-weight rounding of lp_build_lerp, unorm via
// x * (1/255), fast_log2 for the implicit LOD. Anything outside
// the covered set is rejected (the caller faults the request):
//
//   - format 1 (R8G8B8A8_UNORM), target 2 (2D), linear tiling
//   - power-of-two level-0 dimensions
//   - wrap REPEAT or CLAMP_TO_EDGE on s/t
//   - min/mag filters NEAREST or LINEAR, mip NEAREST/LINEAR/NONE
//   - no compare mode, no anisotropy (max_aniso <= 1)
//   - ops SAMPLE, SAMPLE_LOD, SAMPLE_BIAS (not GATHER, not FETCH)
//
// Texel data is read through the bus (lgpu_bus_read) from the GPU-
// space offsets in the image descriptors — no window grant.

#ifndef LGPU_TEX_SAMPLE_H
#define LGPU_TEX_SAMPLE_H

#include <stdint.h>

#include "../common/lgpu_m2.h"  // struct lgpu_samp_desc

#define LGPU_TEX_SAMPLE_MAX_LEVELS 16

struct lgpu_tex_level {
  uint64_t base_off;    // GPU-space offset of this level's texels
  uint32_t row_stride;  // bytes per row
  uint32_t img_stride;  // bytes per layer (unused for 2D)
};

struct lgpu_tex_image {
  uint8_t format;  // descriptor format code (1 = R8G8B8A8_UNORM)
  uint8_t target;  // pipe target (2 = PIPE_TEXTURE_2D)
  uint8_t tiling;  // 0 = linear
  uint32_t width, height, depth;  // level-0 dimensions
  uint32_t levels;                // 1..16
  struct lgpu_tex_level level[LGPU_TEX_SAMPLE_MAX_LEVELS];
};

/* Sample one 8-lane block (two consecutive 2x2 quads, interpreter
 * lane order) of one (image, sampler) group.
 *   coords: SoA [4][8] floats (s, t in [0][i], [1][i])
 *   lod:    [8] floats — the bias/explicit operand (SAMPLE_BIAS /
 *           SAMPLE_LOD); ignored for SAMPLE
 *   out:    SoA [4][8] floats
 * Returns 0 on success, -1 if the request is outside the covered
 * set (the caller faults it). */
int lgpu_tex_sample(const struct lgpu_tex_image *img,
                    const struct lgpu_samp_desc *samp,
                    unsigned funct3, unsigned aux,
                    const float *coords, const float *lod, float *out);

/* dquery.lodq (B-LODQ): one 8-lane block of textureQueryLod.
 * coords as above; out SoA [2][8]: row 0 the clamped lod, row 1
 * the computed lod (gallivm lp_build_sample_common is_lodq
 * texel_out[0]/[1]). Same covered set as lgpu_tex_sample,
 * minus the texel-format requirements the query never reads
 * (format/tiling/wrap are not consulted); anisotropy and
 * compare mode fault, as there. The descriptor min/max lod are
 * the x16-quantized publication, so the block clamp is the
 * descriptor-precision form of the service's full-precision
 * clamp -- the same precision boundary every block sampler
 * state read already has. */
int lgpu_tex_lodq(const struct lgpu_tex_image *img,
                  const struct lgpu_samp_desc *samp,
                  const float *coords, float *out);

#endif

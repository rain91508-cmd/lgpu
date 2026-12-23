// lgpu_tex_sample.c — the TEX block's calculating sampler.
// See lgpu_tex_sample.h for the covered set and the rationale.
// The function-by-function correspondence with the gallivm code it
// transcribes is noted at each step; the fork tree's gallivm
// sources are the specification.

#include "lgpu_tex_sample.h"

#include <string.h>

#include "../common/lgpu_bus.h"
#include "../common/lgpu_sfp.h"
#include "../sh/lgpu_enc.h"  // LGPU_TEX_F3_*

/* Descriptor bytes already carry pipe enum values (E-S3-1). */
enum { WRAP_REPEAT = 0, WRAP_CLAMP_TO_EDGE = 2 };
enum { FILT_NEAREST = 0, FILT_LINEAR = 1 };
enum { MIP_NEAREST = 0, MIP_LINEAR = 1, MIP_NONE = 2 };

#define PIPE_MAX_TEXTURE_LEVELS 16

/* ------------------------------------------------------------------ */
/* gallivm scalar helpers (lp_bld_arit.c)                              */

/* cvtps2dq / FPToSI: round-to-nearest-even (lp_build_iround) resp.
 * floor (lp_build_ifloor), converting to int32; out-of-range or NaN
 * yields the SSE integer-indefinite value 0x80000000. All float
 * arithmetic in this file is soft-FP (lgpu_sfp.h): the TEX block
 * has no FPU. Float values are data; operations route through
 * the SoftFloat seam on bit patterns. */
static int32_t f2i_rint(float x) {
  const uint32_t xb = lgpu_sfp_bits(x);
  uint32_t r;
  if (lgpu_sf_isnan(xb)) return INT32_MIN;
  r = lgpu_sf_rint(xb);
  if (!lgpu_sf_lt(r, LGPU_SF_2P31) || lgpu_sf_lt(r, LGPU_SF_NEG_2P31))
    return INT32_MIN;
  return lgpu_sf_cvt_i32(r);
}
static int32_t f2i_floor(float x) {
  const uint32_t xb = lgpu_sfp_bits(x);
  uint32_t r;
  if (lgpu_sf_isnan(xb)) return INT32_MIN;
  r = lgpu_sf_floor(xb);
  if (!lgpu_sf_lt(r, LGPU_SF_2P31) || lgpu_sf_lt(r, LGPU_SF_NEG_2P31))
    return INT32_MIN;
  return lgpu_sf_cvt_i32(r);
}

/* lp_build_extract_exponent: unbiased exponent field + bias. */
static int32_t extract_exponent(float x, int bias) {
  uint32_t bits;
  memcpy(&bits, &x, sizeof bits);
  return (int32_t)((bits >> 23) & 0xffu) - (127 - bias);
}

/* lp_build_fast_log2: exponent-1 as the integer part, the mantissa
 * (as a float in [1,2)) as the fractional part; exact at powers of
 * two, piecewise-linear between them. */
static float fast_log2(float x) {
  uint32_t bits, mbits;
  memcpy(&bits, &x, sizeof bits);
  mbits = (bits & 0x7fffffu) | 0x3f800000u;
  return lgpu_sfp_float(lgpu_sf_add(
      lgpu_sf_from_i32(extract_exponent(x, -1)), mbits));
}

/* lp_build_lerp on the u8n type with PRESCALED_WEIGHTS and
 * WIDE_NORMALIZED arithmetic (lp_bld_arit.c): the weight is 0..255,
 * the delta/product arithmetic is u16, and the rounding adds 0x7f
 * plus the product's bit 8 (round-half-to-even at the dropped bit). */
static uint8_t lerp8(unsigned w, uint8_t v0, uint8_t v1) {
  uint16_t delta = (uint16_t)(v1 - v0);
  uint16_t m = (uint16_t)(w * delta);
  uint16_t is_odd = (uint16_t)((m & 0x100u) >> 8);
  uint16_t r = (uint16_t)((m + 0x7fu + is_odd) >> 8);
  return (uint8_t)(v0 + r);
}

/* ------------------------------------------------------------------ */
/* texel access (lp_bld_sample_aos.c fetch paths, via the bus)         */

static void fetch_texel(const struct lgpu_tex_image *img, uint32_t level,
                        int32_t x, int32_t y, uint8_t rgba[4]) {
  uint64_t off = img->level[level].base_off +
                 (uint64_t)(uint32_t)y * img->level[level].row_stride +
                 (uint64_t)(uint32_t)x * 4u;
  lgpu_bus_read(LGPU_BUS_GPU, off, rgba, 4);
}

/* lp_build_minify: max(1, base >> level). */
static uint32_t minify(uint32_t base, uint32_t level) {
  uint32_t v = base >> level;
  return v ? v : 1;
}

/* NEAREST wrap (lp_build_wrap_int, block_length 1): REPEAT on a
 * power-of-two length is a mask; CLAMP_TO_EDGE clamps. */
static int32_t wrap_nearest(int32_t c, int32_t len, uint8_t wrap) {
  if (wrap == WRAP_REPEAT) return c & (len - 1);
  return c < 0 ? 0 : (c > len - 1 ? len - 1 : c);
}

/* LINEAR wrap (lp_build_wrap_linear_int, block_length 1): produce
 * the two neighbor indices. REPEAT wraps the second index to texel
 * 0 at the edge; CLAMP_TO_EDGE makes it equal the first. */
static void wrap_linear(int32_t c0, int32_t len, uint8_t wrap,
                        int32_t *i0, int32_t *i1) {
  if (wrap == WRAP_REPEAT) {
    *i0 = c0 & (len - 1);
    *i1 = (c0 + 1) & (len - 1);
  } else {
    int32_t c = c0 < 0 ? 0 : (c0 > len - 1 ? len - 1 : c0);
    *i0 = c;
    *i1 = (c0 >= 0 && c0 < len - 1) ? c + 1 : c;
  }
}

struct samp_state {
  uint8_t wrap_s, wrap_t;
  uint8_t min_filter, mag_filter, mip_filter;  // mip_filter: derived
  int min_max_lod_equal, apply_min_lod, apply_max_lod;
  int lod_bias_non_zero;
  float lod_bias, min_lod, max_lod;
};

/* Sample one level of one lane with the given image filter
 * (lp_build_sample_image_linear / _nearest, AoS variants). */
static void sample_image(const struct lgpu_tex_image *img,
                         const struct samp_state *ss, uint8_t filter,
                         uint32_t level, float s, float t,
                         uint8_t rgba[4]) {
  uint32_t w = minify(img->width, level);
  uint32_t h = minify(img->height, level);
  if (filter == FILT_NEAREST) {
    /* unnormalize by the level size, floor to int */
    int32_t x = f2i_floor(lgpu_sfp_float(lgpu_sf_mul(
        lgpu_sfp_bits(s), lgpu_sf_from_ui32(w))));
    int32_t y = f2i_floor(lgpu_sfp_float(lgpu_sf_mul(
        lgpu_sfp_bits(t), lgpu_sf_from_ui32(h))));
    x = wrap_nearest(x, (int32_t)w, ss->wrap_s);
    y = wrap_nearest(y, (int32_t)h, ss->wrap_t);
    fetch_texel(img, level, x, y, rgba);
  } else {
    /* fixed point with 8 fractional bits: scale, round-to-nearest-
     * even, recentre by half a texel (128), split int/frac */
    int32_t fx = f2i_rint(lgpu_sfp_float(lgpu_sf_mul(
        lgpu_sfp_bits(s), lgpu_sf_from_ui32(w << 8)))) - 128;
    int32_t fy = f2i_rint(lgpu_sfp_float(lgpu_sf_mul(
        lgpu_sfp_bits(t), lgpu_sf_from_ui32(h << 8)))) - 128;
    int32_t x0 = fx >> 8, y0 = fy >> 8;
    unsigned wx = (unsigned)fx & 0xffu, wy = (unsigned)fy & 0xffu;
    int32_t xa, xb, ya, yb;
    uint8_t c00[4], c10[4], c01[4], c11[4];
    int ch;
    wrap_linear(x0, (int32_t)w, ss->wrap_s, &xa, &xb);
    wrap_linear(y0, (int32_t)h, ss->wrap_t, &ya, &yb);
    fetch_texel(img, level, xa, ya, c00);
    fetch_texel(img, level, xb, ya, c10);
    fetch_texel(img, level, xa, yb, c01);
    fetch_texel(img, level, xb, yb, c11);
    /* lp_build_lerp_2d over the byte domain */
    for (ch = 0; ch < 4; ch++) {
      uint8_t v0 = lerp8(wx, c00[ch], c10[ch]);
      uint8_t v1 = lerp8(wx, c01[ch], c11[ch]);
      rgba[ch] = lerp8(wy, v0, v1);
    }
  }
}

/* lp_build_sample_mipmap: two levels blended by the lod fraction
 * when the mip filter is LINEAR (weight = trunc(fpart * 256); a
 * zero weight is the identity lerp, so the gallivm need_lerp gate
 * needs no separate branch here). */
static void sample_mipmap(const struct lgpu_tex_image *img,
                          const struct samp_state *ss, uint8_t filter,
                          uint8_t mip_filter, uint32_t level0,
                          uint32_t level1, float fpart, float s, float t,
                          uint8_t rgba[4]) {
  sample_image(img, ss, filter, level0, s, t, rgba);
  if (mip_filter == MIP_LINEAR) {
    int32_t w = lgpu_sf_cvt_i32(lgpu_sf_mul(lgpu_sfp_bits(fpart),
                                            LGPU_SF_256));  // FPToSI: truncates
    uint8_t c1[4];
    int ch;
    if (w < 0) w = 0;
    sample_image(img, ss, filter, level1, s, t, c1);
    for (ch = 0; ch < 4; ch++) rgba[ch] = lerp8((unsigned)w, rgba[ch], c1[ch]);
  }
}


/* ------------------------------------------------------------------ */
/* The SoA (float) path of lp_build_sample_soa_code, taken when the
 * AoS byte path is not selected: for 8-bit unorm that is exactly
 * min_filter != mag_filter with a per-element LOD (SAMPLE_LOD /
 * SAMPLE_BIAS with a mip filter, or with min != mag and no mip
 * filter), where num_lods == vector length defeats use_aos.
 * Filtering is done in float (lp_build_sample_general): texels are
 * converted with the same x(1/255) and combined with lp_build_lerp
 * (an FMA: lp_build_mad). The min/mag split is per element, via
 * lp_build_sample_mipmap_both: one float-linear pass over all
 * lanes, with the weights of lanes that need NEAREST snapped to
 * 0/1 by the (fpart > 0.5) rule; if no lane needs LINEAR, a plain
 * float mipmap-nearest pass runs instead. */

static uint32_t texel_float(const struct lgpu_tex_image *img, uint32_t level,
                            int32_t x, int32_t y, int ch) {
  uint8_t rgba[4];
  fetch_texel(img, level, x, y, rgba);
  return lgpu_sf_mul(lgpu_sf_from_ui32(rgba[ch]), LGPU_SF_INV_255);
}

/* lp_build_sample_wrap_linear (float coords); the weight is
 * returned as a bit pattern. */
static void soa_wrap_linear(float u, int32_t len, uint8_t wrap,
                            int32_t *i0, int32_t *i1, uint32_t *w) {
  const uint32_t len_b = lgpu_sf_from_i32(len);
  uint32_t c, fl;
  if (wrap == WRAP_REPEAT) {
    c = lgpu_sf_sub(lgpu_sf_mul(lgpu_sfp_bits(u), len_b), LGPU_SF_HALF);
    fl = lgpu_sf_floor(c);
    *i0 = f2i_floor(lgpu_sfp_float(c));
    *w = lgpu_sf_sub(c, fl);
    *i1 = *i0 + 1;
    *i0 &= len - 1;
    *i1 &= len - 1;
  } else {  // CLAMP_TO_EDGE
    c = lgpu_sf_mul(lgpu_sfp_bits(u), len_b);
    if (lgpu_sf_lt(len_b, c)) c = len_b;  // lp_build_min_ext
    c = lgpu_sf_sub(c, LGPU_SF_HALF);
    if (lgpu_sf_lt(c, LGPU_SF_0)) c = LGPU_SF_0;    // lp_build_max
    fl = lgpu_sf_floor(c);
    *i0 = f2i_floor(lgpu_sfp_float(c));
    *w = lgpu_sf_sub(c, fl);
    *i1 = *i0 + 1;
    if (*i1 > len - 1) *i1 = len - 1;
  }
}

/* lp_build_sample_wrap_nearest (float coords) */
static int32_t soa_wrap_nearest(float u, int32_t len, uint8_t wrap) {
  const uint32_t c = lgpu_sf_mul(lgpu_sfp_bits(u), lgpu_sf_from_i32(len));
  if (wrap == WRAP_REPEAT) return f2i_floor(lgpu_sfp_float(c)) & (len - 1);
  // CLAMP_TO_EDGE: itrunc (toward zero), then clamp
  {
    int32_t i;
    if (lgpu_sf_isnan(c)) i = INT32_MIN;
    else {
      const uint32_t r = lgpu_sf_trunc(c);
      i = (!lgpu_sf_lt(r, LGPU_SF_2P31) || lgpu_sf_lt(r, LGPU_SF_NEG_2P31))
              ? INT32_MIN
              : lgpu_sf_cvt_i32(r);
    }
    return i < 0 ? 0 : (i > len - 1 ? len - 1 : i);
  }
}

/* lp_build_sample_image_linear (2D, float), with the mipmap_both
 * weight snap applied for lanes that need NEAREST. */
static void soa_sample_linear(const struct lgpu_tex_image *img,
                              const struct samp_state *ss, uint32_t level,
                              float s, float t, int linear_lane,
                              float out[4]) {
  uint32_t w = minify(img->width, level);
  uint32_t h = minify(img->height, level);
  int32_t x0, x1, y0, y1;
  uint32_t wx, wy;
  int ch;
  soa_wrap_linear(s, (int32_t)w, ss->wrap_s, &x0, &x1, &wx);
  soa_wrap_linear(t, (int32_t)h, ss->wrap_t, &y0, &y1, &wy);
  if (!linear_lane) {
    wx = lgpu_sf_lt(LGPU_SF_HALF, wx) ? LGPU_SF_1 : LGPU_SF_0;
    wy = lgpu_sf_lt(LGPU_SF_HALF, wy) ? LGPU_SF_1 : LGPU_SF_0;
  }
  for (ch = 0; ch < 4; ch++) {
    uint32_t c00 = texel_float(img, level, x0, y0, ch);
    uint32_t c10 = texel_float(img, level, x1, y0, ch);
    uint32_t c01 = texel_float(img, level, x0, y1, ch);
    uint32_t c11 = texel_float(img, level, x1, y1, ch);
    uint32_t v0 = lgpu_sf_muladd(wx, lgpu_sf_sub(c10, c00), c00);  // lp_build_mad
    uint32_t v1 = lgpu_sf_muladd(wx, lgpu_sf_sub(c11, c01), c01);
    out[ch] = lgpu_sfp_float(lgpu_sf_muladd(wy, lgpu_sf_sub(v1, v0), v0));
  }
}

/* lp_build_sample_image_nearest (float) */
static void soa_sample_nearest(const struct lgpu_tex_image *img,
                               const struct samp_state *ss, uint32_t level,
                               float s, float t, float out[4]) {
  uint32_t w = minify(img->width, level);
  uint32_t h = minify(img->height, level);
  int32_t x = soa_wrap_nearest(s, (int32_t)w, ss->wrap_s);
  int32_t y = soa_wrap_nearest(t, (int32_t)h, ss->wrap_t);
  int ch;
  for (ch = 0; ch < 4; ch++)
    out[ch] = lgpu_sfp_float(texel_float(img, level, x, y, ch));
}

/* ------------------------------------------------------------------ */

int lgpu_tex_sample(const struct lgpu_tex_image *img,
                    const struct lgpu_samp_desc *sd, unsigned funct3,
                    unsigned aux, const float *coords, const float *lod,
                    float *out) {
  struct samp_state ss;
  float min_lod, max_lod;
  uint8_t mip_static;
  int last_level;
  int need_lod, per_element;
  float lodv[8], fpart[8];
  int32_t ilevel0[8], ilevel1[8], lodpos[8];
  int i;
  (void)aux;  // the gather component select: GATHER faults below

  /* ---- covered-set validation (anything else faults) ---- */
  if (!img || img->format != 1 || img->target != 2 || img->tiling != 0)
    return -1;
  if (img->levels < 1 || img->levels > LGPU_TEX_SAMPLE_MAX_LEVELS)
    return -1;
  if (!img->width || (img->width & (img->width - 1)) || !img->height ||
      (img->height & (img->height - 1)))
    return -1;  // power-of-two level-0 dimensions only
  if (funct3 != LGPU_TEX_F3_SAMPLE && funct3 != LGPU_TEX_F3_SAMPLE_LOD &&
      funct3 != LGPU_TEX_F3_SAMPLE_BIAS)
    return -1;  // GATHER / FETCH / anything else: out of set
  if (!sd) return -1;
  if (sd->compare_func != 0) return -1;   // no compare mode
  if (sd->max_aniso > 1) return -1;       // no anisotropy
  if (sd->wrap_s != WRAP_REPEAT && sd->wrap_s != WRAP_CLAMP_TO_EDGE)
    return -1;
  if (sd->wrap_t != WRAP_REPEAT && sd->wrap_t != WRAP_CLAMP_TO_EDGE)
    return -1;
  if (sd->min_filter != FILT_NEAREST && sd->min_filter != FILT_LINEAR)
    return -1;
  if (sd->mag_filter != FILT_NEAREST && sd->mag_filter != FILT_LINEAR)
    return -1;
  if (sd->mip_filter != MIP_NEAREST && sd->mip_filter != MIP_LINEAR &&
      sd->mip_filter != MIP_NONE)
    return -1;

  /* ---- static sampler state (lp_sampler_static_sampler_state) ---- */
  min_lod = lgpu_sfp_float(lgpu_sf_div(lgpu_sf_from_ui32(sd->min_lod_x16),
                                       LGPU_SF_16));
  max_lod = lgpu_sfp_float(lgpu_sf_div(lgpu_sf_from_ui32(sd->max_lod_x16),
                                       LGPU_SF_16));
  ss.min_filter = sd->min_filter;
  ss.mag_filter = sd->mag_filter;
  mip_static = sd->mip_filter;
  ss.wrap_s = sd->wrap_s;
  ss.wrap_t = sd->wrap_t;
  ss.lod_bias = sd->lod_bias;
  ss.min_lod = min_lod;
  ss.max_lod = max_lod;
  ss.lod_bias_non_zero = !lgpu_sf_eq(lgpu_sfp_bits(sd->lod_bias), LGPU_SF_0);
  ss.min_max_lod_equal = 0;
  ss.apply_min_lod = 0;
  ss.apply_max_lod = 0;
  if (mip_static != MIP_NONE || ss.min_filter != ss.mag_filter) {
    if (lgpu_sf_eq(lgpu_sfp_bits(min_lod), lgpu_sfp_bits(max_lod))) {
      ss.min_max_lod_equal = 1;
    } else {
      ss.apply_min_lod = lgpu_sf_lt(LGPU_SF_0, lgpu_sfp_bits(min_lod));
      ss.apply_max_lod = lgpu_sf_lt(
          lgpu_sfp_bits(max_lod),
          lgpu_sf_from_i32(PIPE_MAX_TEXTURE_LEVELS - 1));
    }
  }
  /* derived state (lp_build_sample_soa_code): a single-level view
   * with a positive max_lod collapses the mip filter to NONE */
  ss.mip_filter = (img->levels == 1 &&
                   lgpu_sf_lt(LGPU_SF_0, lgpu_sfp_bits(max_lod)))
                      ? MIP_NONE
                      : mip_static;
  last_level = (int)img->levels - 1;

  /* ---- LOD (lp_build_sample_common + lp_build_lod_selector) ---- */
  need_lod = (ss.min_filter != ss.mag_filter) || (ss.mip_filter != MIP_NONE);
  if (!need_lod) {
    /* magnification/minification coincide; level is first_level */
    for (i = 0; i < 8; i++) {
      uint8_t rgba[4];
      int ch;
      sample_image(img, &ss, ss.min_filter, 0, coords[i], coords[8 + i],
                   rgba);
      for (ch = 0; ch < 4; ch++)
        out[ch * 8 + i] = lgpu_sfp_float(lgpu_sf_mul(
            lgpu_sf_from_ui32(rgba[ch]), LGPU_SF_INV_255));
    }
    return 0;
  }

  /* LOD granularity (lp_build_sample_soa_code): explicit/bias ops
   * are per-element when a mip filter or a min/mag split applies;
   * implicit ops are per-quad (quad values replicated per lane). */
  per_element = (funct3 != LGPU_TEX_F3_SAMPLE) &&
                (ss.mip_filter != MIP_NONE ||
                 ss.min_filter != ss.mag_filter);

  if (ss.min_max_lod_equal) {
    for (i = 0; i < 8; i++) lodv[i] = min_lod;
  } else if (funct3 == LGPU_TEX_F3_SAMPLE_LOD) {
    for (i = 0; i < 8; i++) lodv[i] = lod[i];
  } else {
    /* rho from the packed quad derivatives (lp_build_rho with
     * no_rho_approx: exact, returned squared). Quad lanes are
     * (TL, TR, BL, BR) = block lanes (0, 1, 2, 3) of each quad. */
    float rho2[2];
    int q;
    for (q = 0; q < 2; q++) {
      const float *sv = coords + 4 * q;
      const float *tv = coords + 8 + 4 * q;
      const uint32_t dsdx = lgpu_sf_sub(lgpu_sfp_bits(sv[1]),
                                        lgpu_sfp_bits(sv[0]));
      const uint32_t dsdy = lgpu_sf_sub(lgpu_sfp_bits(sv[2]),
                                        lgpu_sfp_bits(sv[0]));
      const uint32_t dtdx = lgpu_sf_sub(lgpu_sfp_bits(tv[1]),
                                        lgpu_sfp_bits(tv[0]));
      const uint32_t dtdy = lgpu_sf_sub(lgpu_sfp_bits(tv[2]),
                                        lgpu_sfp_bits(tv[0]));
      const uint32_t wb = lgpu_sf_from_ui32(img->width);
      const uint32_t hb = lgpu_sf_from_ui32(img->height);
      const uint32_t ax = lgpu_sf_mul(dsdx, wb);
      const uint32_t ay = lgpu_sf_mul(dsdy, wb);
      const uint32_t bx = lgpu_sf_mul(dtdx, hb);
      const uint32_t by = lgpu_sf_mul(dtdy, hb);
      const uint32_t rx = lgpu_sf_add(lgpu_sf_mul(ax, ax),
                                      lgpu_sf_mul(bx, bx));
      const uint32_t ry = lgpu_sf_add(lgpu_sf_mul(ay, ay),
                                      lgpu_sf_mul(by, by));
      rho2[q] = lgpu_sfp_float(lgpu_sf_lt(ry, rx) ? rx : ry);
    }
    if (funct3 == LGPU_TEX_F3_SAMPLE && !ss.lod_bias_non_zero &&
        !ss.apply_min_lod && !ss.apply_max_lod &&
        ss.mip_filter != MIP_LINEAR) {
      /* the selector's no-adjustment shortcut: ilog2_sqrt of the
       * squared rho is the integer lod directly */
      for (i = 0; i < 8; i++) {
        int32_t ip = extract_exponent(rho2[i / 4], 1) >> 1;
        lodpos[i] = lgpu_sf_lt(LGPU_SF_1, lgpu_sfp_bits(rho2[i / 4]));
        ilevel0[i] = ss.mip_filter == MIP_NEAREST
                         ? (ip < 0 ? 0 : (ip > last_level ? last_level : ip))
                         : 0;
        ilevel1[i] = ilevel0[i];
        fpart[i] = 0.0f;
      }
      goto sample_lanes;
    }
    /* general path: lod = fast_log2(rho^2) / 2 (+ the bias op's
     * per-element operand) */
    for (i = 0; i < 8; i++) {
      uint32_t lb = lgpu_sf_mul(lgpu_sfp_bits(fast_log2(rho2[i / 4])),
                                LGPU_SF_HALF);
      if (funct3 == LGPU_TEX_F3_SAMPLE_BIAS)
        lb = lgpu_sf_add(lb, lgpu_sfp_bits(lod[i]));
      lodv[i] = lgpu_sfp_float(lb);
    }
  }
  /* sampler lod bias, then the lod clamps (the min_max_lod_equal
   * branch above takes neither, as in the selector) */
  if (!ss.min_max_lod_equal) {
    for (i = 0; i < 8; i++) {
      if (ss.lod_bias_non_zero)
        lodv[i] = lgpu_sfp_float(lgpu_sf_add(lgpu_sfp_bits(lodv[i]),
                                             lgpu_sfp_bits(ss.lod_bias)));
      if (ss.apply_max_lod &&
          lgpu_sf_lt(lgpu_sfp_bits(ss.max_lod), lgpu_sfp_bits(lodv[i])))
        lodv[i] = ss.max_lod;
      if (ss.apply_min_lod &&
          lgpu_sf_lt(lgpu_sfp_bits(lodv[i]), lgpu_sfp_bits(ss.min_lod)))
        lodv[i] = ss.min_lod;
    }
  }
  for (i = 0; i < 8; i++) {
    lodpos[i] = lgpu_sf_lt(LGPU_SF_0, lgpu_sfp_bits(lodv[i]));
    if (ss.mip_filter == MIP_LINEAR) {
      /* lp_build_ifloor_fract + lp_build_linear_mip_levels */
      const uint32_t lb = lgpu_sfp_bits(lodv[i]);
      const uint32_t fl = lgpu_sf_floor(lb);
      int32_t ip = f2i_floor(lodv[i]);
      uint32_t fp = lgpu_sf_sub(lb, fl);
      int32_t l0 = ip, l1 = ip + 1;
      if (l0 < 0) { l0 = 0; l1 = 0; fp = LGPU_SF_0; }
      if (l0 >= last_level) { l0 = last_level; l1 = last_level; fp = LGPU_SF_0; }
      ilevel0[i] = l0;
      ilevel1[i] = l1;
      fpart[i] = lgpu_sfp_float(fp);
    } else {
      int32_t ip = f2i_rint(lodv[i]);  // lp_build_iround
      ilevel0[i] = ss.mip_filter == MIP_NEAREST
                       ? (ip < 0 ? 0 : (ip > last_level ? last_level : ip))
                       : 0;
      ilevel1[i] = ilevel0[i];
      fpart[i] = 0.0f;
    }
  }

  /* ---- SoA (float) path: min != mag with per-element LOD ---- */
  if (ss.min_filter != ss.mag_filter &&
      (funct3 == LGPU_TEX_F3_SAMPLE_LOD ||
       funct3 == LGPU_TEX_F3_SAMPLE_BIAS)) {
    int min_is_linear = ss.min_filter == FILT_LINEAR;
    int need_linear = 0;
    for (i = 0; i < 8; i++) {
      int lane_linear = min_is_linear ? lodpos[i] : !lodpos[i];
      if (lane_linear) need_linear = 1;
    }
    for (i = 0; i < 8; i++) {
      float rgba[4];
      int lane_linear = min_is_linear ? lodpos[i] : !lodpos[i];
      int ch;
      if (need_linear) {
        /* lp_build_sample_mipmap_both */
        soa_sample_linear(img, &ss, (uint32_t)ilevel0[i], coords[i],
                          coords[8 + i], lane_linear, rgba);
        if (ss.mip_filter == MIP_LINEAR) {
          float c1[4];
          const uint32_t wgt = lgpu_sf_lt(lgpu_sfp_bits(fpart[i]), LGPU_SF_0)
                                   ? LGPU_SF_0
                                   : lgpu_sfp_bits(fpart[i]);
          soa_sample_linear(img, &ss, (uint32_t)ilevel1[i], coords[i],
                            coords[8 + i], lane_linear, c1);
          for (ch = 0; ch < 4; ch++)
            rgba[ch] = lgpu_sfp_float(lgpu_sf_muladd(
                wgt, lgpu_sf_sub(lgpu_sfp_bits(c1[ch]),
                                 lgpu_sfp_bits(rgba[ch])),
                lgpu_sfp_bits(rgba[ch])));
        }
      } else {
        /* lp_build_sample_mipmap with the NEAREST image filter */
        soa_sample_nearest(img, &ss, (uint32_t)ilevel0[i], coords[i],
                           coords[8 + i], rgba);
        if (ss.mip_filter == MIP_LINEAR) {
          float c1[4];
          const uint32_t wgt = lgpu_sf_lt(lgpu_sfp_bits(fpart[i]), LGPU_SF_0)
                                   ? LGPU_SF_0
                                   : lgpu_sfp_bits(fpart[i]);
          soa_sample_nearest(img, &ss, (uint32_t)ilevel1[i], coords[i],
                             coords[8 + i], c1);
          for (ch = 0; ch < 4; ch++)
            rgba[ch] = lgpu_sfp_float(lgpu_sf_muladd(
                wgt, lgpu_sf_sub(lgpu_sfp_bits(c1[ch]),
                                 lgpu_sfp_bits(rgba[ch])),
                lgpu_sfp_bits(rgba[ch])));
        }
      }
      for (ch = 0; ch < 4; ch++) out[ch * 8 + i] = rgba[ch];
    }
    return 0;
  }

sample_lanes:
  /* ---- sampling (lp_build_sample_aos + the rgba8 conversion) ---- */
  for (i = 0; i < 8; i++) {
    uint8_t rgba[4];
    int ch;
    if (ss.min_filter == ss.mag_filter) {
      sample_mipmap(img, &ss, ss.min_filter, ss.mip_filter,
                    (uint32_t)ilevel0[i], (uint32_t)ilevel1[i], fpart[i],
                    coords[i], coords[8 + i], rgba);
    } else if (lodpos[0]) {
      /* the AoS code branches the whole call on quad 0's lod sign */
      sample_mipmap(img, &ss, ss.min_filter, ss.mip_filter,
                    (uint32_t)ilevel0[i], (uint32_t)ilevel1[i], fpart[i],
                    coords[i], coords[8 + i], rgba);
    } else {
      sample_mipmap(img, &ss, ss.mag_filter, MIP_NONE,
                    (uint32_t)ilevel0[i], (uint32_t)ilevel0[i], 0.0f,
                    coords[i], coords[8 + i], rgba);
    }
    /* lp_build_unsigned_norm_to_float: byte * (1/255) */
    for (ch = 0; ch < 4; ch++)
      out[ch * 8 + i] = lgpu_sfp_float(lgpu_sf_mul(
          lgpu_sf_from_ui32(rgba[ch]), LGPU_SF_INV_255));
  }
  (void)per_element;  // granularity is encoded in lodv/ilevel layout
  return 0;
}

/* lp_build_log2 (lp_bld_arit.c, LOG_POLY_DEGREE 4, no edge-case
 * handling): exponent/mantissa split, y = (mant-1)/(mant+1),
 * z = y^2, res = mad(y, P(z), logexp) with P the even/odd
 * polynomial form. Coefficients are the f32 roundings of the
 * double table. */
static uint32_t log2_poly(uint32_t xb) {
  static const uint32_t coef[5] = {
    0x4038aa3bu, 0x3f7637f9u, 0x3f13d321u, 0x3ece8316u, 0x3ed03d59u
  };
  const int32_t logexp_i = (int32_t)((xb >> 23) & 0xffu) - 127;
  const uint32_t logexp = lgpu_sf_from_i32(logexp_i);
  const uint32_t mant = (xb & 0x7fffffu) | 0x3f800000u;
  const uint32_t y = lgpu_sf_div(lgpu_sf_sub(mant, LGPU_SF_1),
                                 lgpu_sf_add(mant, LGPU_SF_1));
  const uint32_t z = lgpu_sf_mul(y, y);
  uint32_t even = 0, odd = 0;
  int have_even = 0, have_odd = 0;
  for (int i = 5; i-- > 0;) {
    if (i % 2 == 0) {
      even = have_even ? lgpu_sf_muladd(z, even, coef[i]) : coef[i];
      have_even = 1;
    } else {
      odd = have_odd ? lgpu_sf_muladd(z, odd, coef[i]) : coef[i];
      have_odd = 1;
    }
  }
  const uint32_t pz = lgpu_sf_muladd(odd, z, even);
  return lgpu_sf_muladd(y, pz, logexp);
}

int lgpu_tex_lodq(const struct lgpu_tex_image *img,
                  const struct lgpu_samp_desc *sd,
                  const float *coords, float *out) {
  if (!img || img->target != 2) return -1;
  if (img->levels < 1 || img->levels > LGPU_TEX_SAMPLE_MAX_LEVELS)
    return -1;
  if (!sd) return -1;
  if (sd->compare_func != 0) return -1;
  if (sd->max_aniso > 1) return -1;
  if (sd->min_filter != FILT_NEAREST && sd->min_filter != FILT_LINEAR)
    return -1;
  if (sd->mag_filter != FILT_NEAREST && sd->mag_filter != FILT_LINEAR)
    return -1;
  if (sd->mip_filter != MIP_NEAREST && sd->mip_filter != MIP_LINEAR &&
      sd->mip_filter != MIP_NONE)
    return -1;

  const float min_lod = lgpu_sfp_float(lgpu_sf_div(
      lgpu_sf_from_ui32(sd->min_lod_x16), LGPU_SF_16));
  const float max_lod = lgpu_sfp_float(lgpu_sf_div(
      lgpu_sf_from_ui32(sd->max_lod_x16), LGPU_SF_16));
  /* Static-state apply flags, as in lgpu_tex_sample; the mip
   * filter is NOT collapsed for a single-level view here:
   * lp_build_sample_soa_code keeps it for op_is_lodq. */
  int apply_min_lod = 0, apply_max_lod = 0;
  if (sd->mip_filter != MIP_NONE || sd->min_filter != sd->mag_filter) {
    if (!lgpu_sf_eq(lgpu_sfp_bits(min_lod), lgpu_sfp_bits(max_lod))) {
      apply_min_lod = lgpu_sf_lt(LGPU_SF_0, lgpu_sfp_bits(min_lod));
      apply_max_lod = lgpu_sf_lt(
          lgpu_sfp_bits(max_lod),
          lgpu_sf_from_i32(PIPE_MAX_TEXTURE_LEVELS - 1));
    }
  }
  const int lod_bias_non_zero =
      !lgpu_sf_eq(lgpu_sfp_bits(sd->lod_bias), LGPU_SF_0);
  const uint32_t last = lgpu_sf_from_i32((int32_t)img->levels - 1);

  for (int q = 0; q < 2; q++) {
    /* Per-quad rho from the top-left lane's derivatives
     * (lp_build_packed_ddx_ddy_twocoord + lp_build_rho
     * no_rho_approx), broadcast to the quad's lanes. */
    const float *sv = coords + 4 * q;
    const float *tv = coords + 8 + 4 * q;
    const uint32_t dsdx = lgpu_sf_sub(lgpu_sfp_bits(sv[1]),
                                      lgpu_sfp_bits(sv[0]));
    const uint32_t dsdy = lgpu_sf_sub(lgpu_sfp_bits(sv[2]),
                                      lgpu_sfp_bits(sv[0]));
    const uint32_t dtdx = lgpu_sf_sub(lgpu_sfp_bits(tv[1]),
                                      lgpu_sfp_bits(tv[0]));
    const uint32_t dtdy = lgpu_sf_sub(lgpu_sfp_bits(tv[2]),
                                      lgpu_sfp_bits(tv[0]));
    const uint32_t wb = lgpu_sf_from_ui32(img->width);
    const uint32_t hb = lgpu_sf_from_ui32(img->height);
    const uint32_t ax = lgpu_sf_mul(dsdx, wb);
    const uint32_t ay = lgpu_sf_mul(dsdy, wb);
    const uint32_t bx = lgpu_sf_mul(dtdx, hb);
    const uint32_t by = lgpu_sf_mul(dtdy, hb);
    const uint32_t rx = lgpu_sf_add(lgpu_sf_mul(ax, ax),
                                    lgpu_sf_mul(bx, bx));
    const uint32_t ry = lgpu_sf_add(lgpu_sf_mul(ay, ay),
                                    lgpu_sf_mul(by, by));
    const uint32_t rho2 = lgpu_sf_lt(ry, rx) ? rx : ry;
    /* lod = 0.5 * lp_build_log2(rho^2) + sampler lod bias is
     * the computed lod (out_lod); the apply clamps and then
     * the mip-filter clamp produce the clamped lod. */
    uint32_t lod = lgpu_sf_mul(log2_poly(rho2), LGPU_SF_HALF);
    if (lod_bias_non_zero)
      lod = lgpu_sf_add(lod, lgpu_sfp_bits(sd->lod_bias));
    const uint32_t computed = lod;
    if (apply_max_lod && lgpu_sf_lt(lgpu_sfp_bits(max_lod), lod))
      lod = lgpu_sfp_bits(max_lod);
    if (apply_min_lod && lgpu_sf_lt(lod, lgpu_sfp_bits(min_lod)))
      lod = lgpu_sfp_bits(min_lod);
    uint32_t clamped;
    if (sd->mip_filter == MIP_NONE) {
      clamped = LGPU_SF_0;
    } else {
      if (sd->mip_filter == MIP_NEAREST)
        lod = lgpu_sf_rint(lod);
      /* lp_build_clamp(lod, 0, last_level) */
      clamped = lod;
      if (lgpu_sf_lt(last, clamped)) clamped = last;
      if (lgpu_sf_lt(clamped, LGPU_SF_0)) clamped = LGPU_SF_0;
    }
    for (int i = 0; i < 4; i++) {
      out[4 * q + i] = lgpu_sfp_float(clamped);
      out[8 + 4 * q + i] = lgpu_sfp_float(computed);
    }
  }
  return 0;
}

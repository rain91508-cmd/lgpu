// lgpu_sfp.h — the fixed-function blocks' floating-point seam.
//
// The fixed-function HW has no FPU (the user's position): every
// binary32 operation in GEOM, TEX, RT, and BE is computed by
// Berkeley SoftFloat (Release 3e, pinned in third_party/PINS.yaml
// as berkeley-softfloat-3) from integer ops, never by the host
// FPU. The core is IEEE-exact — correctly rounded, subnormals
// included — so this seam changes provenance only, never results.
// (That exactness is the model's position for now; a future HW
// implementation stage may trim it for area.)
//
// This header is the one place the blocks name SoftFloat: it
// presents the used op set on raw uint32_t bit patterns, so block
// sources hold float values as data (format fields, bus-marshaled
// records) and route every arithmetic operation, comparison, and
// conversion through here. Classification (isnan/isinf/finite)
// and sign manipulation are bit operations by construction.
// fminf/fmaxf have no SoftFloat entry point; lgpu_sf_minnum /
// lgpu_sf_maxnum compose them from f32_lt + classification with
// the C Annex F semantics (a NaN operand yields the other
// operand; -0 orders below +0).
//
// Rounding: SoftFloat's default mode is already nearest-even;
// lgpu_sfp_init() pins it explicitly at block startup anyway.
// Exception flags are unread by design (the blocks consume
// result values and booleans only).

#ifndef LGPU_SFP_H
#define LGPU_SFP_H

#include <stdint.h>
#include <string.h>

#include "softfloat.h"

/* Bit patterns of the constants the converted sites name. */
#define LGPU_SF_0        0x00000000u  /*  0.0f          */
#define LGPU_SF_1        0x3F800000u  /*  1.0f          */
#define LGPU_SF_NEG_1    0xBF800000u  /* -1.0f          */
#define LGPU_SF_HALF     0x3F000000u  /*  0.5f          */
#define LGPU_SF_16       0x41800000u  /*  16.0f         */
#define LGPU_SF_255      0x437F0000u  /*  255.0f        */
#define LGPU_SF_256      0x43800000u  /*  256.0f        */
#define LGPU_SF_INV_255  0x3B808081u  /*  1.0f / 255.0f */
#define LGPU_SF_2P31     0x4F000000u  /*  2147483648.0f */
#define LGPU_SF_NEG_2P31 0xCF000000u  /* -2147483648.0f */
#define LGPU_SF_INF      0x7F800000u  /*  INFINITY      */
#define LGPU_SF_FLT_MAX  0x7F7FFFFFu  /*  FLT_MAX       */

/* Bit casts: data movement only, no arithmetic. */
static inline uint32_t lgpu_sfp_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, sizeof(b));
  return b;
}
static inline float lgpu_sfp_float(uint32_t b) {
  float f;
  memcpy(&f, &b, sizeof(f));
  return f;
}

static inline void lgpu_sfp_init(void) {
  softfloat_roundingMode = softfloat_round_near_even;
}

static inline float32_t lgpu_sf32(uint32_t b) {
  float32_t v;
  v.v = b;
  return v;
}

/* Arithmetic (IEEE-exact, nearest-even). */
static inline uint32_t lgpu_sf_add(uint32_t a, uint32_t b) {
  return f32_add(lgpu_sf32(a), lgpu_sf32(b)).v;
}
static inline uint32_t lgpu_sf_sub(uint32_t a, uint32_t b) {
  return f32_sub(lgpu_sf32(a), lgpu_sf32(b)).v;
}
static inline uint32_t lgpu_sf_mul(uint32_t a, uint32_t b) {
  return f32_mul(lgpu_sf32(a), lgpu_sf32(b)).v;
}
static inline uint32_t lgpu_sf_div(uint32_t a, uint32_t b) {
  return f32_div(lgpu_sf32(a), lgpu_sf32(b)).v;
}
/* The one fused op: a * b + c with a single rounding (C fmaf). */
static inline uint32_t lgpu_sf_muladd(uint32_t a, uint32_t b, uint32_t c) {
  return f32_mulAdd(lgpu_sf32(a), lgpu_sf32(b), lgpu_sf32(c)).v;
}

/* Comparisons: result booleans only (exception flags unread). */
static inline int lgpu_sf_eq(uint32_t a, uint32_t b) {
  return f32_eq(lgpu_sf32(a), lgpu_sf32(b)) != 0;
}
static inline int lgpu_sf_le(uint32_t a, uint32_t b) {
  return f32_le(lgpu_sf32(a), lgpu_sf32(b)) != 0;
}
static inline int lgpu_sf_lt(uint32_t a, uint32_t b) {
  return f32_lt(lgpu_sf32(a), lgpu_sf32(b)) != 0;
}

/* Classification and sign: bit operations. */
static inline int lgpu_sf_isnan(uint32_t a) {
  return ((a >> 23) & 0xffu) == 0xffu && (a & 0x7fffffu) != 0;
}
static inline int lgpu_sf_isinf(uint32_t a) {
  return (a & 0x7fffffffu) == LGPU_SF_INF;
}
static inline int lgpu_sf_isfinite(uint32_t a) {
  return ((a >> 23) & 0xffu) != 0xffu;
}
static inline uint32_t lgpu_sf_fabs(uint32_t a) { return a & 0x7fffffffu; }
static inline uint32_t lgpu_sf_neg(uint32_t a) { return a ^ 0x80000000u; }

/* C fminf / fmaxf (IEEE minNum / maxNum). */
static inline uint32_t lgpu_sf_minnum(uint32_t a, uint32_t b) {
  if (lgpu_sf_isnan(a)) return b;
  if (lgpu_sf_isnan(b)) return a;
  if (lgpu_sf_eq(a, b)) return a | b;  /* ±0 pair: -0 is smaller */
  return lgpu_sf_lt(a, b) ? a : b;
}
static inline uint32_t lgpu_sf_maxnum(uint32_t a, uint32_t b) {
  if (lgpu_sf_isnan(a)) return b;
  if (lgpu_sf_isnan(b)) return a;
  if (lgpu_sf_eq(a, b)) return a & b;  /* ±0 pair: +0 is larger */
  return lgpu_sf_lt(a, b) ? b : a;
}

/* Round to integral value (still float): floorf / truncf / rintf. */
static inline uint32_t lgpu_sf_floor(uint32_t a) {
  return f32_roundToInt(lgpu_sf32(a), softfloat_round_min, false).v;
}
static inline uint32_t lgpu_sf_trunc(uint32_t a) {
  return f32_roundToInt(lgpu_sf32(a), softfloat_round_minMag, false).v;
}
static inline uint32_t lgpu_sf_rint(uint32_t a) {
  return f32_roundToInt(lgpu_sf32(a), softfloat_round_near_even, false).v;
}

/* Conversions. lgpu_sf_cvt_i32 is the C cast (truncation toward
 * zero); callers reproduce the source's own range guards, so the
 * out-of-range behavior is never exercised. lgpu_sf_rint_i32 is
 * lrintf: round to nearest-even, then convert. */
static inline int32_t lgpu_sf_cvt_i32(uint32_t a) {
  return f32_to_i32_r_minMag(lgpu_sf32(a), false);
}
static inline int32_t lgpu_sf_rint_i32(uint32_t a) {
  return f32_to_i32_r_minMag(lgpu_sf32(lgpu_sf_rint(a)), false);
}
static inline uint32_t lgpu_sf_from_i32(int32_t x) {
  return i32_to_f32(x).v;
}
static inline uint32_t lgpu_sf_from_ui32(uint32_t x) {
  return ui32_to_f32(x).v;
}

#endif

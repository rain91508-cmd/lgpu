#!/usr/bin/env python3
"""Generate lgpu_tg_core.h: C transcription of CHWTessellator
(mesa auxiliary/tessellator, Microsoft D3D11 reference) for the LGPU
TG block (ADR-0016). Mechanical transform of the CHW part only
(CHLSLTessellator is unused by p_tessellator and is not transcribed):
class -> struct lgpu_tg, methods -> tg_* functions, float factors ->
uint32_t bit patterns with integer-only edge ops (no native FP),
materialized point/index buffers -> sequential emit sink (streaming),
width-parameterized beat emit (Q8.4/ADR-0018).
Usage: gen_core.py <tessellator.cpp> <out.h>"""
import re, sys

src = open(sys.argv[1], encoding="utf-8", errors="replace").read()
lines = src.split("\n")

def find(pat, start=0):
    for i in range(start, len(lines)):
        if re.search(pat, lines[i]):
            return i
    raise SystemExit(f"not found: {pat}")

# FXP defines + reciprocal table + fxpCeil/fxpFloor (verbatim region)
fxp_start = find(r"^#define FXP_INTEGER_BITS")
fxp_end = find(r"^#define FLOAT_THREE")
ceil_start = find(r"^static FXP fxpCeil")
ceil_end = find(r"^//=+$", ceil_start)
fxp_region = "\n".join(lines[fxp_start:fxp_end] + [""] + lines[ceil_start:ceil_end])

# Method bodies: Init is replaced; take TessellateQuadDomain..PatchIndexValue end,
# minus Get* and DefinePoint/DefineIndex (hand-written sink forms).
body_start = find(r"^void CHWTessellator::TessellateQuadDomain")
body_end = find(r"^// CHLSLTessellator$") - 2  # banner above
body = "\n".join(lines[body_start:body_end])

# Cut GetPointCount..GetIndices and DefinePoint/DefineIndex definitions.
def cut(text, start_pat, end_pat):
    s = re.search(start_pat, text, re.M)
    e = re.search(end_pat, text, re.M)
    assert s and e and s.start() < e.start(), (start_pat, end_pat)
    return text[:s.start()] + text[e.start():]

body = cut(body, r"^int CHWTessellator::GetPointCount",
           r"^int CHWTessellator::DefinePoint")
body = cut(body, r"^int CHWTessellator::DefinePoint",
           r"^void CHWTessellator::DefineClockwiseTriangle")
# Cut GetMSB + CleanseParameter comment (unused / commented out).
body = cut(body, r"^//-+\n// GetMSB", r"^//-+\n// CHWTessellator::NumPointsForTessFactor")

t = body
# Non-ASCII (mojibake in comments) -> plain.
t = t.replace("\ufffd", "'")
assert all(ord(c) < 128 for c in t), [c for c in t if ord(c) >= 128][:5]

# --- signatures: definitions
sig_map = [
 (r"void CHWTessellator::TessellateQuadDomain\( float ([^)]*)\)",
  r"static void lgpu_tg_tessellate_quad(struct lgpu_tg *tg, uint32_t \1)"),
 (r"void CHWTessellator::TessellateTriDomain\( float ([^)]*)\)",
  r"static void lgpu_tg_tessellate_tri(struct lgpu_tg *tg, uint32_t \1)"),
 (r"void CHWTessellator::TessellateIsoLineDomain\( float ([^)]*)\)",
  r"static void lgpu_tg_tessellate_isoline(struct lgpu_tg *tg, uint32_t \1)"),
]
for pat, rep in sig_map:
    t2 = re.sub(pat, rep, t, flags=re.S)
    assert t2 != t, pat
    t = t2
# Remaining definitions: (void|int) CHWTessellator::Name( args )
def defn(m):
    ret, name, args = m.group(1), m.group(2), m.group(3).strip()
    args = re.sub(r"PROCESSED_TESS_FACTORS_(QUAD|TRI|ISOLINE)& processedTessFactors",
                  lambda mm: f"struct lgpu_tg_processed_{mm.group(1).lower()} *ptf", args)
    args = args.replace("const TESS_FACTOR_CONTEXT& TessFactorCtx",
                        "const struct lgpu_tg_factor_ctx *ctx")
    args = args.replace("TESS_FACTOR_CONTEXT& TessFactorCtx",
                        "struct lgpu_tg_factor_ctx *ctx")
    args = args.replace("FXP& fxpLocation", "lgpu_tg_fxp *fxpLocation")
    args = re.sub(r"\bfloat\b", "uint32_t", args)
    args = re.sub(r"\bbool\b", "int", args)
    sep = ", " if args else ""
    return f"static {ret} tg_{name}(struct lgpu_tg *tg{sep}{args})"
t = re.sub(r"^(void|int) CHWTessellator::(\w+)\(([^)]*)\)", defn, t, flags=re.M | re.S)
assert "CHWTessellator::" not in t.replace("// CHWTessellator::", ""), \
    [l for l in t.split("\n") if "CHWTessellator::" in l and not l.strip().startswith("//")]

# Param-pointer member access.
t = re.sub(r"\bprocessedTessFactors\.", "ptf->", t)
t = re.sub(r"\bTessFactorCtx\.", "ctx->", t)
# PlacePointIn1D out-param assignments.
t = re.sub(r"(?m)^(\s*)fxpLocation =", r"\1*fxpLocation =", t)
t = t.replace("= FXP_ONE - fxpLocation;", "= FXP_ONE - *fxpLocation;")
t = t.replace("(fxpLocation + FXP_ONE_HALF", "(*fxpLocation + FXP_ONE_HALF")

# --- call sites
# PlacePointIn1D(ctxExpr, point, var) -> tg_PlacePointIn1D(tg, &(ctxExpr), point, &var)
t = re.sub(r"(?<!::)\bPlacePointIn1D\(([^,]+),([^,]+),(\w+)\)",
           r"tg_PlacePointIn1D(tg, &(\1),\2, &\3)", t)
# ComputeTessFactorContext(fxp, ctxExpr)
t = re.sub(r"(?<!::)\bComputeTessFactorContext\(([^,]+),\s*([^)]+)\)",
           r"tg_ComputeTessFactorContext(tg, \1, &(\2))", t)
# Process/Generate with local processedTessFactors
t = re.sub(r"(?<!::)\b(Quad|Tri|IsoLine)(ProcessTessFactors|GeneratePoints|GenerateConnectivity)\(([^;]*?)processedTessFactors\)",
           r"tg_\1\2(tg, \3&processedTessFactors)", t)
# Other methods with args / no args.
methods = ["DefinePoint", "DefineIndex", "DefineClockwiseTriangle",
           "DumpAllPointsAsInOrderLineList", "DumpAllPoints",
           "NumPointsForTessFactor", "StitchRegular", "StitchTransition",
           "PatchIndexValue", "SetTessellationParity",
           "SetUsingPatchedIndices2", "SetUsingPatchedIndices",
           "OverridePartitioning", "RestorePartitioning",
           "HWIntegerPartitioning", "Odd"]
for name in methods:
    t = re.sub(rf"(?<!::)\b{name}\(\)", f"tg_{name}(tg)", t)
    t = re.sub(rf"(?<!::)\b{name}\((?=[^)])", f"tg_{name}(tg, ", t)
# RemoveMSB stays a plain static helper.
t = t.replace("static int RemoveMSB", "static int tg_RemoveMSB")
t = re.sub(r"\bRemoveMSB\(", "tg_RemoveMSB(", t)
t = t.replace("check = 0x80000000", "check = (int)0x80000000u")
t = t.replace("0x80000000;", "(int)0x80000000u;")

# Members.
t = re.sub(r"\bm_(\w+)", r"tg->m_\1", t)

# --- types / constants
t = re.sub(r"\bPROCESSED_TESS_FACTORS_QUAD\b", "struct lgpu_tg_processed_quad", t)
t = re.sub(r"\bPROCESSED_TESS_FACTORS_TRI\b", "struct lgpu_tg_processed_tri", t)
t = re.sub(r"\bPROCESSED_TESS_FACTORS_ISOLINE\b", "struct lgpu_tg_processed_isoline", t)
t = re.sub(r"\bTESS_FACTOR_CONTEXT\b", "struct lgpu_tg_factor_ctx", t)
t = re.sub(r"\bTESSELLATOR_PARITY\b", "enum lgpu_tg_parity", t)
t = re.sub(r"\bDIAGONALS\b", "enum lgpu_tg_diagonals", t)
t = re.sub(r"\bPIPE_TESSELLATOR_PARTITIONING_INTEGER\b", "LGPU_TG_PART_INTEGER", t)
t = re.sub(r"\bPIPE_TESSELLATOR_PARTITIONING_POW2\b", "LGPU_TG_PART_POW2", t)
t = re.sub(r"\bPIPE_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD\b", "LGPU_TG_PART_FRACTIONAL_ODD", t)
t = re.sub(r"\bPIPE_TESSELLATOR_PARTITIONING_FRACTIONAL_EVEN\b", "LGPU_TG_PART_FRACTIONAL_EVEN", t)
t = re.sub(r"\bPIPE_TESSELLATOR_OUTPUT_TRIANGLE_CW\b", "LGPU_TG_OUT_TRIANGLE_CW", t)
t = re.sub(r"\bPIPE_TESSELLATOR_OUTPUT_TRIANGLE_CCW\b", "LGPU_TG_OUT_TRIANGLE_CCW", t)
t = re.sub(r"\bPIPE_TESSELLATOR_OUTPUT_POINT\b", "LGPU_TG_OUT_POINT", t)
t = re.sub(r"\bPIPE_TESSELLATOR_OUTPUT_LINE\b", "LGPU_TG_OUT_LINE", t)
for name in ["QUAD_AXES", "QUAD_EDGES", "TRI_EDGES", "Ueq0", "Veq0", "Weq0",
             "Ueq1", "Veq1", "U", "V", "W"]:
    t = re.sub(rf"\b{name}\b", f"TG_{name}", t)
t = re.sub(r"\bbool\b", "int", t)
t = re.sub(r"\btrue\b", "1", t)
t = re.sub(r"\bfalse\b", "0", t)
t = re.sub(r"\bfloat\b", "uint32_t", t)
t = re.sub(r"\bFXP\b", "lgpu_tg_fxp", t)

# --- float-edge rewrites (bit patterns; see prologue helpers)
t = t.replace("uint32_t lowerBound = 0.0, upperBound = 0.0;",
              "uint32_t lowerBound = 0, upperBound = 0;")
bound_bits = {
 "PIPE_TESSELLATOR_MIN_ODD_TESSELLATION_FACTOR": "0x3F800000u",   # 1.0f
 "PIPE_TESSELLATOR_MAX_ODD_TESSELLATION_FACTOR": "0x427C0000u",   # 63.0f
 "PIPE_TESSELLATOR_MIN_EVEN_TESSELLATION_FACTOR": "0x40000000u",  # 2.0f
 "PIPE_TESSELLATOR_MAX_EVEN_TESSELLATION_FACTOR": "0x42800000u",  # 64.0f
 "PIPE_TESSELLATOR_MIN_ISOLINE_DENSITY_TESSELLATION_FACTOR": "0x3F800000u",
 "PIPE_TESSELLATOR_MAX_ISOLINE_DENSITY_TESSELLATION_FACTOR": "0x42800000u",
}
t = t.replace("lowerBound = PIPE_TESSELLATOR_MIN_ODD_TESSELLATION_FACTOR + EPSILON;",
              "lowerBound = 0x3F800080u; /* 1 + 2^-16 */")
for k, v in bound_bits.items():
    t = t.replace(k, v)
t = re.sub(r"(?m)^#define EPSILON.*\n", "", t)
t = re.sub(r"(?m)^#define MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON.*\n", "", t)
t = t.replace("MIN_ODD_TESSFACTOR_PLUS_HALF_EPSILON", "0x3F800040u")  # 1 + 2^-17
t = re.sub(r"!\((\w+) > 0\)", r"!tg_f_gt(\1, 0u)", t)
t = re.sub(r"\((\w+) > 0x3F800040u\)", r"(tg_f_gt(\1, 0x3F800040u))", t)
t = t.replace("FLOAT_ONE == ", "0x3F800000u == ")
t = re.sub(r"\bceil\(", "tg_f_ceil(", t)
t = re.sub(r"\bisEven\(", "tg_f_is_even(", t)
t = re.sub(r"\bfloatToFixed\(", "tg_float_to_fixed(", t)
t = re.sub(r"\bfixedToFloat\(", "tg_fixed_to_float(", t)
t = re.sub(r"\bmin\(", "tg_min_i(", t)
t = re.sub(r"\bmax\(", "tg_max_i(", t)

for fn in ["lgpu_tg_tessellate_quad", "lgpu_tg_tessellate_tri",
           "lgpu_tg_tessellate_isoline"]:
    m = re.search(rf"static void {fn}\(.*?\n(?=//-)", t, re.S)
    assert m, fn
    t = t[:m.start()] + m.group(0).replace("ptf->", "processedTessFactors.") + t[m.end():]

# Emit-counter reset at each public entry.
for fn in ["lgpu_tg_tessellate_quad", "lgpu_tg_tessellate_tri",
           "lgpu_tg_tessellate_isoline"]:
    t = re.sub(rf"(static void {fn}\([^)]*\)\n\{{)",
               r"\1\n    tg->m_PointEmit = 0;\n    tg->m_IndexEmit = 0;", t)

# FXP region: same type rename, drop FLOAT_* defines.
fxp = re.sub(r"\bFXP\b", "lgpu_tg_fxp", fxp_region)
fxp = re.sub(r"(?m)^#define FLOAT_(THREE|ONE).*\n", "", fxp)
fxp = fxp.replace("PIPE_TESSELLATOR_MAX_TESSELLATION_FACTOR+1", "LGPU_TG_MAX_FACTOR+1")
fxp = fxp.replace("fxpCeil(const lgpu_tg_fxp& input)", "tg_fxp_ceil(lgpu_tg_fxp input)")
fxp = fxp.replace("fxpFloor(const lgpu_tg_fxp& input)", "tg_fxp_floor(lgpu_tg_fxp input)")
t = t.replace("fxpCeil(", "tg_fxp_ceil(").replace("fxpFloor(", "tg_fxp_floor(")

prologue = r'''/* lgpu_tg_core.h -- TG tessellation generator core (ADR-0016;
 * rate width Q8.4 / ADR-0018).
 *
 * C transcription of CHWTessellator, the Microsoft D3D11
 * fixed-function tessellator reference as carried in mesa
 * src/gallium/auxiliary/tessellator/ (the host generator this
 * replaces). The subdivision algorithm is transcribed operation
 * for operation: FXP 15.16 integer core, 65-entry reciprocal LUT,
 * ring/trapezoid stitching. Two form changes, both
 * semantics-preserving and differentially checked bit-exact
 * against the host generator (blocks/checker/tg_diff.py):
 *
 *  - Tessellation factors travel as uint32_t f32 bit patterns.
 *    The factor front-end (clamp, cleanse, ceil, parity) is
 *    integer bit work; there is no native FP anywhere in this
 *    core, so the fixed-function block needs no SoftFloat seam
 *    for TG and the mesa shim carriage runs the identical code.
 *  - Points and indices stream through an emit sink in
 *    generation order instead of materializing the reference's
 *    worst-case buffers (4225 points + 24576 indices). The
 *    reference defines both streams at sequential offsets; the
 *    sink form checks that (m_Error) rather than assuming it.
 *    TG state is the factor contexts plus sequencer counters:
 *    sub-KB, per the Q8 pricing.
 *  - Rate width (Q8.4 ruled (b), ADR-0018): TG generation width
 *    is a parameter, LGPU_TG_WIDTH_DEFAULT points/cycle, values
 *    1/2/4. Points emit in beats of up to width points and
 *    indices in beats of up to 6*width indices (the scalar
 *    form's 1 point + 6 indices per cycle, scaled: the stitch
 *    sequencer issues 2*width triangles/cycle). Beats are
 *    consecutive slices of the scalar generation stream, so the
 *    point/index streams are bit-identical at every width; only
 *    beat boundaries and the cycle account change. Silicon form:
 *    width replicated point-placement lanes (placement is a pure
 *    function of factor context + point index, so lanes are
 *    independent) and a stitch sequencer unrolled to issue
 *    2*width triangles/cycle in ring order, trailing placement
 *    by a ring so the two streams overlap; generation cycles
 *    per patch are max(point beats, index beats). This
 *    functional core computes the scalar stream and groups it
 *    into beats -- rate is the architectural parameter plus the
 *    cycle account, the function is width-invariant. Coupled
 *    knob: SETUP bandwidth (primitives/cycle, parameter in
 *    blocks/common/lgpu_tg.h); TG produces ~2 primitives per
 *    generated point at high levels, so width >= ceil(SETUP/2)
 *    keeps TG off the bottleneck path if SETUP widens.
 *
 * This header is the single TG core: identical copies live in
 * lgpu blocks/geom/ and in the mesa fork
 * (src/gallium/auxiliary/draw/), the lgpu_enc.h precedent.
 * Generated by lgpu tools/gen_tg_core.py from the mesa
 * tessellator.cpp; do not hand-edit either copy.
 * CHLSLTessellator (the HLSL preconditioning wrapper, unused by
 * p_tessellator) is not transcribed.
 *
 * Copyright (c) Microsoft Corporation -- original reference
 * tessellator; permission notice as in the mesa copy:
 * Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation
 * files (the "Software"), to deal in the Software without
 * restriction, including without limitation the rights to use,
 * copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following
 * conditions: The above copyright notice and this permission
 * notice shall be included in all copies or substantial portions
 * of the Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT
 * WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
 * LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
 * PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
 * OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#ifndef LGPU_TG_CORE_H
#define LGPU_TG_CORE_H

#include <stdint.h>
#include <string.h>

#define LGPU_TG_MAX_FACTOR 64
/* Rate width parameter (Q8.4/ADR-0018): points/cycle, 1/2/4.
 * Default 2 (pricing in the Q8.4 record): covers SETUP up to
 * 4 primitives/cycle under the width >= ceil(SETUP/2) coupling,
 * halves the trivial-TES level-64 corner vs scalar, at half the
 * placement-lane / stitch-issue cost of width 4. */
#ifndef LGPU_TG_WIDTH_DEFAULT /* blocks/common/lgpu_tg.h may pin these first */
#define LGPU_TG_WIDTH_DEFAULT 2
#define LGPU_TG_WIDTH_MAX 4
#endif
#define LGPU_TG_INDICES_PER_LANE 6 /* index port per point lane */
#ifndef LGPU_TG_MAX_POINTS /* blocks/common/lgpu_tg.h may pin these first */
#define LGPU_TG_MAX_POINTS ((LGPU_TG_MAX_FACTOR + 1) * (LGPU_TG_MAX_FACTOR + 1)) /* 4225 */
#define LGPU_TG_MAX_INDICES (LGPU_TG_MAX_FACTOR * LGPU_TG_MAX_FACTOR * 2 * 3)    /* 24576 */
#endif

enum lgpu_tg_partitioning {
  LGPU_TG_PART_INTEGER,
  LGPU_TG_PART_POW2,
  LGPU_TG_PART_FRACTIONAL_ODD,
  LGPU_TG_PART_FRACTIONAL_EVEN
};
enum lgpu_tg_output_prim {
  LGPU_TG_OUT_POINT,
  LGPU_TG_OUT_LINE,
  LGPU_TG_OUT_TRIANGLE_CW,
  LGPU_TG_OUT_TRIANGLE_CCW
};
enum lgpu_tg_parity { TESSELLATOR_PARITY_EVEN, TESSELLATOR_PARITY_ODD };
enum lgpu_tg_diagonals {
  DIAGONALS_INSIDE_TO_OUTSIDE,
  DIAGONALS_INSIDE_TO_OUTSIDE_EXCEPT_MIDDLE,
  DIAGONALS_MIRRORED
};

/* Point/edge indices (the reference's self-commenting defines). */
enum {
  TG_U = 0, TG_V = 1, TG_W = 2,
  TG_Ueq0 = 0, TG_Veq0 = 1, TG_Weq0 = 2, TG_Ueq1 = 2, TG_Veq1 = 3,
  TG_QUAD_AXES = 2, TG_QUAD_EDGES = 4, TG_TRI_EDGES = 3
};

typedef uint32_t lgpu_tg_fxp; /* FXP 15.16 */

struct lgpu_tg_factor_ctx {
  lgpu_tg_fxp fxpInvNumSegmentsOnFloorTessFactor;
  lgpu_tg_fxp fxpInvNumSegmentsOnCeilTessFactor;
  lgpu_tg_fxp fxpHalfTessFactorFraction;
  int numHalfTessFactorPoints;
  int splitPointOnFloorHalfTessFactor;
};
struct lgpu_tg_processed_isoline {
  enum lgpu_tg_parity lineDensityParity;
  enum lgpu_tg_parity lineDetailParity;
  struct lgpu_tg_factor_ctx lineDensityTessFactorCtx;
  struct lgpu_tg_factor_ctx lineDetailTessFactorCtx;
  int bPatchCulled;
  int numPointsPerLine;
  int numLines;
};
struct lgpu_tg_processed_tri {
  lgpu_tg_fxp outsideTessFactor[TG_TRI_EDGES];
  lgpu_tg_fxp insideTessFactor;
  enum lgpu_tg_parity outsideTessFactorParity[TG_TRI_EDGES];
  enum lgpu_tg_parity insideTessFactorParity;
  struct lgpu_tg_factor_ctx outsideTessFactorCtx[TG_TRI_EDGES];
  struct lgpu_tg_factor_ctx insideTessFactorCtx;
  int bJustDoMinimumTessFactor;
  int bPatchCulled;
  int numPointsForOutsideEdge[TG_TRI_EDGES];
  int numPointsForInsideTessFactor;
  int insideEdgePointBaseOffset;
};
struct lgpu_tg_processed_quad {
  lgpu_tg_fxp outsideTessFactor[TG_QUAD_EDGES];
  lgpu_tg_fxp insideTessFactor[TG_QUAD_AXES];
  enum lgpu_tg_parity outsideTessFactorParity[TG_QUAD_EDGES];
  enum lgpu_tg_parity insideTessFactorParity[TG_QUAD_AXES];
  struct lgpu_tg_factor_ctx outsideTessFactorCtx[TG_QUAD_EDGES];
  struct lgpu_tg_factor_ctx insideTessFactorCtx[TG_QUAD_AXES];
  int bJustDoMinimumTessFactor;
  int bPatchCulled;
  int numPointsForOutsideEdge[TG_QUAD_EDGES];
  int numPointsForInsideTessFactor[TG_QUAD_AXES];
  int insideEdgePointBaseOffset;
};
struct lgpu_tg_index_patch_ctx {
  int insidePointIndexDeltaToRealValue;
  int insidePointIndexBadValue;
  int insidePointIndexReplacementValue;
  int outsidePointIndexPatchBase;
  int outsidePointIndexDeltaToRealValue;
  int outsidePointIndexBadValue;
  int outsidePointIndexReplacementValue;
};
struct lgpu_tg_index_patch_ctx2 {
  int baseIndexToInvert;
  int indexInversionEndPoint;
  int cornerCaseBadValue;
  int cornerCaseReplacementValue;
};

/* One TG instance (one per slice in the architecture; the block
 * model launches one). The emit sink receives domain points
 * (u, v f32 bit patterns, interleaved) and indices in generation
 * order, in beats of up to m_Width points / 6*m_Width indices
 * (Q8.4); counts land in m_NumPoints / m_NumIndices. m_Error is
 * set if generation ever defines a point/index out of sequence
 * or past the architectural maxima, or the width is not 1/2/4 --
 * a transcription guard, checked by every consumer. Consumers
 * call lgpu_tg_flush_beats after each patch: it emits the tail
 * beats, returns the patch generation cycles
 * (max(point beats, index beats), overlapped streams), and
 * resets the beat account for the next patch. */
struct lgpu_tg {
  enum lgpu_tg_parity m_originalParity;
  enum lgpu_tg_parity m_parity;
  enum lgpu_tg_partitioning m_originalPartitioning;
  enum lgpu_tg_partitioning m_partitioning;
  enum lgpu_tg_output_prim m_outputPrimitive;
  int m_NumPoints;
  int m_NumIndices;
  int m_PointEmit;
  int m_IndexEmit;
  int m_Error;
  int m_bUsingPatchedIndices;
  int m_bUsingPatchedIndices2;
  struct lgpu_tg_index_patch_ctx m_IndexPatchContext;
  struct lgpu_tg_index_patch_ctx2 m_IndexPatchContext2;
  int m_Width;      /* points/cycle: 1, 2, or 4 */
  int m_PointBeats; /* beats emitted this patch */
  int m_IndexBeats;
  int m_PointBeatN; /* points buffered in the open beat */
  int m_IndexBeatN; /* indices buffered in the open beat */
  uint32_t m_PointBeat[2 * LGPU_TG_WIDTH_MAX];
  uint32_t m_IndexBeat[LGPU_TG_INDICES_PER_LANE * LGPU_TG_WIDTH_MAX];
  void *sink_ctx;
  void (*emit_points)(void *ctx, const uint32_t *uv, int n);
  void (*emit_indices)(void *ctx, const uint32_t *indices, int n);
};

static inline void lgpu_tg_init(struct lgpu_tg *tg,
                                enum lgpu_tg_partitioning partitioning,
                                enum lgpu_tg_output_prim output_primitive,
                                int width, void *sink_ctx,
                                void (*emit_points)(void *,
                                                    const uint32_t *, int),
                                void (*emit_indices)(void *,
                                                     const uint32_t *, int)) {
  memset(tg, 0, sizeof(*tg));
  tg->m_partitioning = partitioning;
  tg->m_originalPartitioning = partitioning;
  /* Integer partitioning sets no parity in the reference (the
   * member is left unset and never read on that path: parity is
   * derived per factor); EVEN is the defined form of that. */
  switch (partitioning) {
  case LGPU_TG_PART_FRACTIONAL_ODD:
    tg->m_parity = TESSELLATOR_PARITY_ODD;
    break;
  case LGPU_TG_PART_FRACTIONAL_EVEN:
    tg->m_parity = TESSELLATOR_PARITY_EVEN;
    break;
  default:
    break;
  }
  tg->m_originalParity = tg->m_parity;
  tg->m_outputPrimitive = output_primitive;
  if (width == 0)
    width = LGPU_TG_WIDTH_DEFAULT;
  if (width != 1 && width != 2 && width != 4) {
    tg->m_Error = 1;
    width = LGPU_TG_WIDTH_DEFAULT;
  }
  tg->m_Width = width;
  tg->sink_ctx = sink_ctx;
  tg->emit_points = emit_points;
  tg->emit_indices = emit_indices;
}

/* Emit tail beats, return patch generation cycles (overlapped
 * point/index streams: max of the two beat counts), reset the
 * beat account. Call after every tessellate entry. */
static inline int lgpu_tg_flush_beats(struct lgpu_tg *tg) {
  if (tg->m_PointBeatN) {
    tg->emit_points(tg->sink_ctx, tg->m_PointBeat, tg->m_PointBeatN);
    tg->m_PointBeatN = 0;
    tg->m_PointBeats++;
  }
  if (tg->m_IndexBeatN) {
    tg->emit_indices(tg->sink_ctx, tg->m_IndexBeat, tg->m_IndexBeatN);
    tg->m_IndexBeatN = 0;
    tg->m_IndexBeats++;
  }
  int cycles = tg->m_PointBeats > tg->m_IndexBeats ? tg->m_PointBeats
                                                    : tg->m_IndexBeats;
  tg->m_PointBeats = 0;
  tg->m_IndexBeats = 0;
  return cycles;
}

/* ---- factor front-end: f32 bit-pattern ops, integer only ---- */
static inline int tg_f_isnan(uint32_t a) {
  return ((a >> 23) & 0xffu) == 0xffu && (a & 0x7fffffu) != 0;
}
/* Denormal flush to signed zero (the reference's tess_flush). */
static inline uint32_t tg_f_flush(uint32_t a) {
  if ((a & 0x7fffffffu) < 0x00800000u)
    return a & 0x80000000u;
  return a;
}
static inline int tg_f_lt(uint32_t a, uint32_t b) {
  if (tg_f_isnan(a) || tg_f_isnan(b))
    return 0;
  if ((a & 0x7fffffffu) == 0 && (b & 0x7fffffffu) == 0)
    return 0; /* +0 == -0 */
  if ((a ^ b) & 0x80000000u)
    return (a & 0x80000000u) != 0;
  return (a & 0x80000000u) ? a > b : a < b;
}
static inline int tg_f_gt(uint32_t a, uint32_t b) { return tg_f_lt(b, a); }
/* The reference's tess_fmin / tess_fmax: flushed compare,
 * original operand returned (NaN in b yields a). */
static inline uint32_t tg_fmin(uint32_t a, uint32_t b) {
  uint32_t fa = tg_f_flush(a), fb = tg_f_flush(b);
  if (tg_f_isnan(fb))
    return a;
  if ((fa & 0x7fffffffu) == 0 && (fb & 0x7fffffffu) == 0)
    return (fa & 0x80000000u) ? a : b;
  return tg_f_lt(fa, fb) ? a : b;
}
static inline uint32_t tg_fmax(uint32_t a, uint32_t b) {
  uint32_t fa = tg_f_flush(a), fb = tg_f_flush(b);
  if (tg_f_isnan(fb))
    return a;
  if ((fa & 0x7fffffffu) == 0 && (fb & 0x7fffffffu) == 0)
    return (fb & 0x80000000u) ? a : b;
  return !tg_f_lt(fa, fb) && !tg_f_isnan(fa) ? a : b;
}
/* ceilf on bit patterns (call sites pass clamped [1, 64]
 * factors; the general form is kept exact anyway). */
static inline uint32_t tg_f_ceil(uint32_t a) {
  uint32_t mag = a & 0x7fffffffu;
  int exp = (int)(a >> 23) - 127;
  if (mag == 0 || exp >= 23 || tg_f_isnan(a))
    return a; /* zero, integral, inf, NaN */
  if (exp < 0)
    return (a & 0x80000000u) ? 0x80000000u : 0x3F800000u;
  {
    uint32_t frac_mask = (1u << (23 - exp)) - 1u;
    if (!(a & frac_mask))
      return a;
    if (a & 0x80000000u)
      return a & ~frac_mask; /* toward zero */
    return (a & ~frac_mask) + (1u << (23 - exp));
  }
}
/* (int)factor parity: truncation toward zero. Call sites pass
 * ceiled factors in [1, 64]; out-of-range saturates (the C++
 * cast was undefined there). */
static inline int tg_f_is_even(uint32_t a) {
  int exp = (int)(a >> 23) - 127;
  uint32_t mant = (a & 0x7fffffu) | 0x800000u;
  uint32_t v;
  if (tg_f_isnan(a) || exp < 0)
    return 1; /* truncates to 0 (NaN: undefined in the reference) */
  if (exp >= 31)
    v = 0x7fffffffu;
  else if (exp >= 23)
    v = mant << (exp - 23);
  else
    v = mant >> (23 - exp);
  return (v & 1u) == 0;
}
static inline int tg_min_i(int a, int b) { return a < b ? a : b; }
static inline int tg_max_i(int a, int b) { return a > b ? a : b; }

'''

mid = r'''
/* float -> FXP 15.16, the reference's floatToIDotF<15, 16, false>
 * instantiated: integer bit work, round-to-nearest-even at the
 * fraction LSB, NaN -> 0, saturation at the format bounds. */
static inline lgpu_tg_fxp tg_float_to_fixed(uint32_t input) {
  const int32_t c_iMinResult = 0;
  const int32_t c_iMaxResult = ~c_iMinResult;
  const int32_t _fltMantissaBitCount = 23;
  const int32_t _fltExponentBias = 127;
  const int32_t _fltHiddenBit = 1 << 23;
  const int32_t _fltMantissaMask = _fltHiddenBit - 1;
  const int32_t _fltExponentMask = 0x7f800000;
  const int32_t _fltSignBit = (int32_t)0x80000000u;
  /* Max positive: 2^15 - 2^-16 as an f32 pattern; max negative: 0. */
  /* (127 + 15) << 23; the reference's iShift correction is
   * negative at 15.16 and does not apply. */
  const int32_t _fxpMaxPosValueFloat = 0x47000000;
  const int32_t _fxpMaxNegValueFloat = 0;

  int32_t output = (int32_t)input;
  int32_t unbiasedExponent =
      ((output & _fltExponentMask) >> _fltMantissaBitCount) -
      _fltExponentBias;
  int32_t isNegative = output & _fltSignBit;

  if (unbiasedExponent == (_fltExponentBias + 1) &&
      (output & _fltMantissaMask)) {
    output = 0; /* NaN */
  } else if (!isNegative && output >= _fxpMaxPosValueFloat) {
    output = c_iMaxResult;
  } else if (isNegative &&
             (output & ~_fltSignBit) >= _fxpMaxNegValueFloat) {
    output = c_iMinResult;
  } else if (unbiasedExponent < -FXP_FRACTION_BITS - 1) {
    output = 0;
  } else {
    output = (output & _fltMantissaMask) | _fltHiddenBit;
    int32_t extraBits =
        _fltMantissaBitCount - FXP_FRACTION_BITS - unbiasedExponent;
    if (extraBits >= 0) {
      if (isNegative)
        output = ~output + 1;
      int32_t LSB = 1 << extraBits;
      int32_t extraBitsMask = LSB - 1;
      int32_t half = LSB >> 1;
      if ((output & LSB) || (output & extraBitsMask) > half)
        output += half;
      output >>= extraBits;
    } else {
      output <<= -extraBits;
      if (isNegative)
        output = ~output + 1;
    }
  }
  return (lgpu_tg_fxp)output;
}

/* FXP 15.16 -> f32 bits. The value is exactly representable
 * (22 significant bits at most in [0, 64]), so this integer
 * normalization is the reference's (float)(input>>16) +
 * (float)(input&mask)/65536 bit for bit. */
static inline uint32_t tg_fixed_to_float(lgpu_tg_fxp input) {
  if (input == 0)
    return 0;
  int msb = 31 - __builtin_clz(input); /* input <= 64<<16 here */
  int exp = msb - FXP_FRACTION_BITS + 127;
  uint32_t mant;
  if (msb >= 23)
    mant = (input >> (msb - 23)) & 0x7fffffu;
  else
    mant = (input << (23 - msb)) & 0x7fffffu;
  return ((uint32_t)exp << 23) | mant;
}

/* Inline state helpers (the reference's private inline methods). */
static inline int tg_Odd(struct lgpu_tg *tg) {
  return tg->m_parity == TESSELLATOR_PARITY_ODD;
}
static inline void tg_SetTessellationParity(struct lgpu_tg *tg,
                                            enum lgpu_tg_parity parity) {
  tg->m_parity = parity;
}
static inline int tg_HWIntegerPartitioning(struct lgpu_tg *tg) {
  return tg->m_partitioning == LGPU_TG_PART_INTEGER ||
         tg->m_partitioning == LGPU_TG_PART_POW2;
}
static inline void tg_RestorePartitioning(struct lgpu_tg *tg) {
  tg->m_partitioning = tg->m_originalPartitioning;
}
static inline void tg_OverridePartitioning(struct lgpu_tg *tg,
                                           enum lgpu_tg_partitioning p) {
  tg->m_partitioning = p;
}
static inline void tg_SetUsingPatchedIndices(struct lgpu_tg *tg, int b) {
  tg->m_bUsingPatchedIndices = b;
}
static inline void tg_SetUsingPatchedIndices2(struct lgpu_tg *tg, int b) {
  tg->m_bUsingPatchedIndices2 = b;
}

static int tg_PatchIndexValue(struct lgpu_tg *tg, int index);
static void tg_QuadProcessTessFactors(struct lgpu_tg *, uint32_t, uint32_t,
                                      uint32_t, uint32_t, uint32_t, uint32_t,
                                      struct lgpu_tg_processed_quad *);
static void tg_QuadGeneratePoints(struct lgpu_tg *,
                                  const struct lgpu_tg_processed_quad *);
static void tg_QuadGenerateConnectivity(struct lgpu_tg *,
                                        const struct lgpu_tg_processed_quad *);
static void tg_TriProcessTessFactors(struct lgpu_tg *, uint32_t, uint32_t,
                                     uint32_t, uint32_t,
                                     struct lgpu_tg_processed_tri *);
static void tg_TriGeneratePoints(struct lgpu_tg *,
                                 const struct lgpu_tg_processed_tri *);
static void tg_TriGenerateConnectivity(struct lgpu_tg *,
                                       const struct lgpu_tg_processed_tri *);
static void tg_IsoLineProcessTessFactors(struct lgpu_tg *, uint32_t, uint32_t,
                                         struct lgpu_tg_processed_isoline *);
static void tg_IsoLineGeneratePoints(struct lgpu_tg *,
                                     const struct lgpu_tg_processed_isoline *);
static void tg_IsoLineGenerateConnectivity(struct lgpu_tg *,
                                           const struct lgpu_tg_processed_isoline *);
static void tg_DefineClockwiseTriangle(struct lgpu_tg *, int, int, int, int);
static void tg_DumpAllPoints(struct lgpu_tg *);
static void tg_DumpAllPointsAsInOrderLineList(struct lgpu_tg *);
static int tg_NumPointsForTessFactor(struct lgpu_tg *, lgpu_tg_fxp);
static void tg_ComputeTessFactorContext(struct lgpu_tg *, lgpu_tg_fxp,
                                        struct lgpu_tg_factor_ctx *);
static void tg_PlacePointIn1D(struct lgpu_tg *,
                              const struct lgpu_tg_factor_ctx *, int,
                              lgpu_tg_fxp *);
static void tg_StitchRegular(struct lgpu_tg *, int, enum lgpu_tg_diagonals,
                             int, int, int, int);
static void tg_StitchTransition(struct lgpu_tg *, int, int, int,
                                enum lgpu_tg_parity, int, int,
                                enum lgpu_tg_parity);

/* Streaming DefinePoint / DefineIndex: the reference stores at
 * pointStorageOffset / indexStorageOffset; both are sequential
 * in every generation path, checked here. Emit is beat-grouped
 * at the width parameter (Q8.4): points collect into beats of
 * m_Width, indices into beats of 6*m_Width -- consecutive slices
 * of the scalar stream, so stream order/content are identical
 * at every width. */
static int tg_DefinePoint(struct lgpu_tg *tg, lgpu_tg_fxp fxpU,
                          lgpu_tg_fxp fxpV, int pointStorageOffset) {
  if (pointStorageOffset != tg->m_PointEmit ||
      pointStorageOffset >= LGPU_TG_MAX_POINTS)
    tg->m_Error = 1;
  else {
    tg->m_PointBeat[2 * tg->m_PointBeatN] = tg_fixed_to_float(fxpU);
    tg->m_PointBeat[2 * tg->m_PointBeatN + 1] = tg_fixed_to_float(fxpV);
    if (++tg->m_PointBeatN == tg->m_Width) {
      tg->emit_points(tg->sink_ctx, tg->m_PointBeat, tg->m_PointBeatN);
      tg->m_PointBeatN = 0;
      tg->m_PointBeats++;
    }
  }
  tg->m_PointEmit++;
  return pointStorageOffset;
}
static void tg_DefineIndex(struct lgpu_tg *tg, int index,
                           int indexStorageOffset) {
  index = tg_PatchIndexValue(tg, index);
  if (indexStorageOffset != tg->m_IndexEmit ||
      indexStorageOffset >= LGPU_TG_MAX_INDICES || index < 0 ||
      index >= LGPU_TG_MAX_POINTS)
    tg->m_Error = 1;
  else {
    tg->m_IndexBeat[tg->m_IndexBeatN] = (uint32_t)index;
    if (++tg->m_IndexBeatN == LGPU_TG_INDICES_PER_LANE * tg->m_Width) {
      tg->emit_indices(tg->sink_ctx, tg->m_IndexBeat, tg->m_IndexBeatN);
      tg->m_IndexBeatN = 0;
      tg->m_IndexBeats++;
    }
  }
  tg->m_IndexEmit++;
}

'''

# tess_fmin/tess_fmax call sites -> tg_fmin/tg_fmax
t = t.replace("tess_fmin(", "tg_fmin(").replace("tess_fmax(", "tg_fmax(")

t = t.replace("static void lgpu_tg_tessellate_", "static void __attribute__((unused)) lgpu_tg_tessellate_")
out = prologue + fxp + "\n" + mid + t + "\n#endif /* LGPU_TG_CORE_H */\n"
open(sys.argv[2], "w").write(out)
print(f"wrote {sys.argv[2]}: {out.count(chr(10))} lines")

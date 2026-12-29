/*
 * lp_lgpu_interp.h — LGPU Xlgpu warp interpreter (Mesa LGPU sim, S1).
 *
 * A scalar, per-lane interpreter for the LGPU shader ISA subset:
 * RV32GC base integer ops, the Zfinx/Zdinx/Zhinx/Zhinxmin
 * floating-point forms (FP values are bit patterns in the x
 * registers: singles in one register, doubles in even-odd register
 * pairs, halves in the low half of a register, NaN-boxed), Zicsr CSR
 * reads against a shim-provided CSR file, and the Xlgpu custom
 * instructions setrecon / kill / endpgm / rtwrite / zwrite, with
 * encodings exactly as pinned in the LGPU repo's isa/lgpu_isa.py
 * (the single source of truth for the encodings).
 *
 * Execution model (ISA spec sections 3/5/6): a warp of 32 lanes with
 * a warp-uniform PC, an active mask, a hardware mask stack
 * implementing the spec's two-arrival reconvergence at setrecon
 * points, a deferred kill mask (dead lanes lose side effects but
 * keep data flow), and an exited mask (endpgm). The tex channel is
 * the M3 scoreboard form (G7): tex ops issue asynchronously, their
 * results pend in a per-register scoreboard, and the warp parks
 * instead of blocking (see the run codes below).
 *
 * Memory (this copy): the single 32-bit GPU address space (spec
 * section 6) reaches the interpreter through the bus seam. An
 * address is either core-local — the SLM aperture
 * [0xFFFE0000, +slmsize), served from the shell's scratch buffer,
 * or inside one of the two declared local windows below (the param
 * block and the per-lane stack arena, whose guest bases the shell
 * assigns outside the bus space) — or it is a GPU-space offset,
 * served by the shell-bound bus accessors at the bottom of this
 * header (the unified bus API, blocks/common/lgpu_bus.h). An
 * SLM-aperture overrun is a clean fault (fault_addr / fault_access
 * recorded); an out-of-space bus offset hard-faults in the bus.
 */

#ifndef LP_LGPU_INTERP_H
#define LP_LGPU_INTERP_H

#include <stdbool.h>
#include <stdint.h>

#define LP_LGPU_WARP_WIDTH 32
#define LP_LGPU_MAX_OUTPUTS 8
/* Sample counts (mirrors LP_MAX_SAMPLES in lp_limits.h) and the
 * sample-mask word count they bound: the launch-published interp
 * sample table and the smaskwrite capture are sized from these. */
#define LP_LGPU_MAX_SAMPLES 8
#define LP_LGPU_MAX_SMASK_WORDS ((LP_LGPU_MAX_SAMPLES + 31) / 32)
#define LP_LGPU_SLM_APERTURE_BASE 0xFFFE0000u

/* Memory fault access kinds recorded in fault_access (0 = none). */
#define LP_LGPU_FAULT_LOAD 1
#define LP_LGPU_FAULT_STORE 2
#define LP_LGPU_FAULT_AMO 3

/* CSR read provider: the shim serves per-lane / uniform CSR values.
 * Returns false for an unimplemented CSR (the interpreter faults). */
typedef bool (*lp_lgpu_csr_read_fn)(void *opaque, unsigned lane,
                                    uint32_t csr, uint64_t *value);

struct lp_lgpu_warp_state;

/* Tex op descriptor handed to the shim's tex callback (S3). The run
 * loop fills the masks from its locals at dispatch. group is the
 * funct7 low-5 group tag: LGPU_TEX_FUNCT5 for the tex group,
 * LGPU_IATOM_FUNCT5 for the iatom group (image atomics; pinned
 * 2026-12-07, ruling (a')), LGPU_STEX_FUNCT5 for the stex group
 * (sparse tex/image forms; pinned 2026-12-07), LGPU_DQUERY_FUNCT5
 * for the descriptor-query group (Landing 2). Landing 2 bank
 * operand model: for tex/stex/iatom, dst_bank is the rd field
 * (destination SPR bank) and src_bank the rs2 field (source SPR
 * bank); for dquery, rd/rs1/rs2 are the result, handle and lod
 * registers (dquery.lodq, B-LODQ: rs2 is the source SPR bank of
 * staged coordinates, result pair at rd/rd+1). The sampler
 * handle rides the fixed staging register
 * x7 (t2) by convention for the sample-class forms. */
struct lp_lgpu_tex_op {
   unsigned group;
   unsigned funct3;
   unsigned aux;
   unsigned dst_bank;
   unsigned src_bank;
   unsigned rs1;
   unsigned rs2;
   unsigned rd;
   uint32_t active;
   uint32_t dead;
   uint32_t exited;
};

/* Tex callback return codes (M3 async model, G7). SYNC: the
 * results are installed in the register file before returning
 * (the M2 service path; the M3 block keeps this for sample-class
 * ops when its response is already in hand). ASYNC: the op was
 * enqueued and its results pend in the scoreboard until the
 * shell installs the response. FULL: the outstanding queue is
 * full — nothing was enqueued and the interpreter re-issues the
 * instruction after other responses land. FAULT: bad
 * op/descriptor; the warp faults. */
#define LP_LGPU_TEXCB_FAULT (-1)
#define LP_LGPU_TEXCB_SYNC  0
#define LP_LGPU_TEXCB_ASYNC 1
#define LP_LGPU_TEXCB_FULL  2

typedef int (*lp_lgpu_tex_fn)(void *opaque, struct lp_lgpu_warp_state *w,
                              const struct lp_lgpu_tex_op *op);

/* Trace op descriptor handed to the shim's trace callback (M5).
 * group_base is the x-register group base B of the in-place query
 * group (ray in x[B..B+7], committed hit record out); rs1 holds the
 * TLAS handle, rs2 the packed query word (ray flags in bits [15:0],
 * cull mask in bits [23:16]). The block form is the M3 async form
 * (G7): the callback returns the LP_LGPU_TEXCB_* codes — SYNC means
 * it ran the query for every active lane and installed the hit
 * record itself; ASYNC means the query is enqueued and the hit
 * group pends in the scoreboard like a tex result; FULL re-issues
 * after other responses land; FAULT faults the warp. */
struct lp_lgpu_trace_op {
   unsigned group_base;
   unsigned rs1;
   unsigned rs2;
   uint32_t active;
   uint32_t dead;
   uint32_t exited;
};

typedef int (*lp_lgpu_trace_fn)(void *opaque, struct lp_lgpu_warp_state *w,
                                const struct lp_lgpu_trace_op *op);

/* Framebuffer-fetch op descriptor handed to the shim's fb fetch
 * callback (gates item 5, ruled 2026-12-14: the dedicated fetch
 * path -- the texture unit never sees the framebuffer). group_base
 * is the x-register group base in the rd field: the fetched
 * texel's four words land in x[base..base+3]. rs1 names the
 * register holding the attachment selector (the fetch-entry handle
 * the launch published for the shader's subpass slot), rs2 the
 * register holding the sample index (multisample attachments;
 * 0 otherwise). The shader supplies no coordinates: the callback
 * takes each lane's fragment position from the shim's own launch
 * state. */
struct lp_lgpu_fb_fetch_op {
   unsigned group_base;
   unsigned rs1;
   unsigned rs2;
   uint32_t active;
   uint32_t dead;
   uint32_t exited;
};

typedef bool (*lp_lgpu_fb_fetch_fn)(void *opaque,
                                    struct lp_lgpu_warp_state *w,
                                    const struct lp_lgpu_fb_fetch_op *op);


/* One mask/PC-stack frame: a divergent branch parks one side of
 * the split here until the reconvergence point (spec sections
 * 5.1/5.2, ADR-0009: every nesting level's restore mask is a proper
 * subset of its parent's, so depth == warp width is unreachable
 * overflow). Public because warp_state embeds the saved stack for
 * bar.wg suspension (S4). */
/* Depth: nesting frames plus parked escape entries (one per
 * loop iteration whose lanes broke/continued ahead of the rest,
 * elect-peeling loops included), so the bound is a small multiple
 * of the warp width rather than the width itself. */
#define LP_LGPU_MASK_STACK_MAX 128

struct lp_lgpu_mask_frame {
   uint32_t restore_mask;   /**< active mask before the divergent branch */
   uint32_t deferred_mask;  /**< lanes of the not-yet-executed side */
   uint32_t deferred_pc;    /**< first PC of the deferred side */
   uint32_t recon_pc;       /**< merge reconvergence PC (RECON_NONE =
                             * warp end); for a parked entry, the
                             * release PC (loop exit or header) */
   uint32_t break_pc;       /**< loop-exit escape PC named by
                             * setrecon.break (RECON_NONE = none);
                             * a parked continue entry also carries
                             * its loop exit here */
   uint32_t continue_pc;    /**< loop-header escape PC named by
                             * setrecon.continue (RECON_NONE = none) */
   uint32_t arrived_mask;   /**< lanes that reached recon_pc */
   uint32_t escaped_break_mask;    /**< lanes parked at break_pc;
                                    * a parked break entry carries
                                    * its lanes here */
   uint32_t escaped_continue_mask; /**< lanes parked at continue_pc;
                                    * a parked continue entry carries
                                    * its lanes here */
   bool deferred_done;
   bool armed;              /**< branch was named by a setrecon (a
                             * genuine region split); unarmed frames
                             * are compiler-created branches, whose
                             * deferred lanes stay groupmask
                             * participants (spec section 5.1) */
   uint8_t parked;          /**< 0 = divergence frame, 1 = parked
                             * break lanes awaiting the loop exit,
                             * 2 = parked continue lanes awaiting
                             * the loop header */
};

/* SPR file geometry (Landing 2): 256 registers of 32 bits per
 * lane, organized as 32 banks of 8 slots
 * (docs/records/LGPU_SPR_RV32_Design.md section 1.1). */
#define LP_LGPU_SPR_BANKS 32
#define LP_LGPU_SPR_BANK_SLOTS 8
#define LP_LGPU_SPR_REGS (LP_LGPU_SPR_BANKS * LP_LGPU_SPR_BANK_SLOTS)

struct lp_lgpu_warp_state {
   /* The single integer register file, lane-major (Zfinx family:
    * FP values are bit patterns here — a float in one register, a
    * double in an even-odd register pair, a half in the low 16
    * bits of a register, NaN-boxed). There is no F register file. */
   uint32_t x[LP_LGPU_WARP_WIDTH][32];

   /* The SPR file, lane-major, bank-major within a lane:
    * spr[l][bank * 8 + slot]. Landing 3: spr[][] is the
    * canonical storage and x[l][8..31] is the mapped window
    * triple's cache (see spr_base below); the flush / load /
    * sync discipline at the tex, push/pop, switch and install
    * points lives in lp_lgpu_interp.c and lgpu_sh.c. */
   uint32_t spr[LP_LGPU_WARP_WIDTH][LP_LGPU_SPR_REGS];
   /* Per-bank outstanding-operation bitmask (design section
    * 1.4): a set bit names a bank whose tex-class op is in
    * flight. In this async block model the bit is the SPR
    * scoreboard: it is set when the shell enqueues the op and
    * cleared when it installs the response into the bank.
    * Instructions that address a busy bank through the SPR
    * operand paths (push/pop, a tex-class launch) or READ a
    * busy bank through the window park until the response
    * lands (the design's launch wait and sync wait, realized
    * by the slice scheduler); a window WRITE to a busy bank
    * does not park -- the completion install overwrites it
    * (grill item 2 point 3; see spr_park_needed). */
   uint32_t spr_busy;

   /* Landing 3: per-lane window base bank (CSR lgpu.sprmap,
    * 0x8DA); reset 0, as the whole state is zero-initialized. */
   uint8_t spr_base[LP_LGPU_WARP_WIDTH];

   uint32_t initial_mask;          /**< lanes active at warp launch */
   uint32_t initial_dead;          /**< lanes born dead (helpers): they
                                    * execute data flow but have no side
                                    * effects; seeded into dead at start */
   bool group_include_dead;        /**< full-quads launch mode: dead
                                    * (helper) lanes are subgroup
                                    * participants (groupmask/ballot/
                                    * vote), as gallivm's
                                    * group_op_mask_vec requires */

   /* Tex channel (S3): callback + resident descriptor tables the
    * callback validates handles against. */
   lp_lgpu_tex_fn tex_op;
   void *tex_opaque;
   lp_lgpu_trace_fn trace_op;
   void *trace_opaque;
   lp_lgpu_fb_fetch_fn fb_fetch;
   void *fb_fetch_opaque;
   const uint8_t *tex_img_table;
   uint32_t tex_img_table_bytes;
   const uint8_t *tex_samp_table;
   uint32_t tex_samp_table_bytes;
   lp_lgpu_csr_read_fn csr_read;
   void *csr_opaque;
   uint8_t *slm;                   /**< SLM scratch (may be NULL) */
   uint32_t slm_size;

   /* Per-lane stack window: the shim binds the GPU base of this
    * warp's slice of its stack arena (a registered region) and the
    * per-lane stride it provisioned (frame-size dependent where
    * the shim sizes stacks to the program). Lane l's own stack
    * window is [stack_gpu_base + l*stack_stride,
    * stack_gpu_base + (l+1)*stack_stride) -- the guest-visible,
    * logical layout, unchanged by the transposed physical backing
    * below. Stores into it are the lane's private data flow (the
    * translator demotes cross-block SSA values and phis to stack
    * slots), not side effects, and are exempt from the killed
    * gate in the interpreter's store cases; stores that leave
    * the lane (global/SSBO/image) and AMOs stay gated. */
   uint32_t stack_gpu_base;
   uint32_t stack_stride;
   /* Lanes in one stack slice for the transposed SoA backing
    * (Q13): the warp width, except the GS shim's 4-primitive
    * packing. 0 reads as the warp width. The physical layout
    * and binding contract are in lp_lgpu_interp.c. */
   uint32_t stack_lanes;

   /* Bus seam (this copy): guest addresses that are neither SLM
    * nor inside one of these two declared local windows are
    * GPU-space offsets, served by the bus accessors below. The
    * windows name core-local launch state — the param block and
    * the per-lane stack arena. The shell assigns each window a
    * guest base in the 32-bit GPU address space (outside the bus
    * space and the SLM aperture) and binds the host backing
    * alongside; stack_gpu_base above is this warp's slice base
    * inside the stack window (the shell seeds it from
    * local_stack_addr). A zero size disables the window. */
   uint32_t local_param_addr;       /**< param block guest base */
   const uint8_t *local_param_host; /**< param block host backing */
   uint32_t local_param_size;
   uint32_t local_stack_addr;       /**< stack arena guest base */
   const uint8_t *local_stack_host; /**< stack arena host backing */
   uint32_t local_stack_size;

   /* Outputs captured from rtwrite / zwrite, indexed [rt][lane]. */
   float rt_color[LP_LGPU_MAX_OUTPUTS][LP_LGPU_WARP_WIDTH][4];
   uint32_t rt_written[LP_LGPU_MAX_OUTPUTS];  /**< per-lane bitmask */
   float depth_value[LP_LGPU_WARP_WIDTH];
   uint32_t depth_written;                    /**< per-lane bitmask */

   /* Outputs captured from stwrite / smaskwrite (xlate B-OUT
    * tail), indexed [lane] / [lane][word]: the shader-written
    * stencil reference (recorded value & 0xFF) and the
    * shader-written sample-mask words. The FS shim's late
    * stencil test consumes stencil_value for lanes whose
    * stencil_written bit is set; the commit ANDs smask_value
    * words into the coverage of lanes whose smask_written
    * word bit is set. */
   uint32_t stencil_value[LP_LGPU_WARP_WIDTH];
   uint32_t stencil_written;                  /**< per-lane bitmask */
   uint32_t smask_value[LP_LGPU_WARP_WIDTH][LP_LGPU_MAX_SMASK_WORDS];
   uint32_t smask_written[LP_LGPU_WARP_WIDTH]; /**< per-lane word bitmask */

   /* Interp channel (S2): coefficient triples per flat FS input
    * channel (attr = input_slot*4 + component, position slot
    * excluded — see isa/lgpu_isa.py enc_interp), plus the
    * perspective w plane triple (position slot channel 3) and the
    * per-lane pixel coordinates the plane evaluation needs. The
    * interpreter evaluates interp with exactly llvmpipe's native
    * float sequence (lp_bld_interp.c): a = fmaf(dadx, x, a0) then
    * fmaf(dady, y, a); for perspective modes additionally
    * w = fmaf(dwdx, x, w0), fmaf(dwdy, y, w) and a *= 1.0f/w with
    * the divide exact (lp_build_rcp is an IEEE fdiv). */
   const float *interp_a0;
   const float *interp_dadx;
   const float *interp_dady;
   unsigned interp_channels;
   float interp_w_a0, interp_w_dadx, interp_w_dady;
   uint32_t interp_pix_x[LP_LGPU_WARP_WIDTH];
   uint32_t interp_pix_y[LP_LGPU_WARP_WIDTH];
   /* Multisample evaluation-point deltas (gates item 6). Pinned
    * op-level convention: the interp op evaluates the coefficient
    * planes at interp_pix (the lane pixel's integer index -- the
    * pixel's origin point in the planes' window frame) plus the
    * delta selected by the op's mode bits, add-then-fma; FLAT
    * ignores position and plain (unqualified) inputs use delta 0,
    * i.e. the base point itself. The delta channels carry
    * ABSOLUTE in-pixel positions in that frame -- the quantities
    * the native builder adds to its integer pixel offset
    * (lp_bld_interp.c:449-450): interp_samp_d* is the uniform
    * AT_SAMPLE position sample_pos[k] (the launch leaves it zero
    * at coverage 1, where native applies no qualifier
    * displacement); interp_cent_d*[lane] is the per-lane CENTROID
    * position from calc_centroid_offsets (lp_bld_interp.c:
    * 205-257) over the full per-sample coverage mask -- the
    * lowest-index covered sample's position, 0.5 when every
    * sample is covered, the nonecovered position when none is.
    * Every other launch leaves them zero, which reproduces the
    * single-sample evaluation point exactly (x + 0.0f == x for
    * the non-negative integer pixel coords). */
   float interp_samp_dx, interp_samp_dy;
   float interp_cent_dx[LP_LGPU_WARP_WIDTH];
   float interp_cent_dy[LP_LGPU_WARP_WIDTH];
   /* Explicit evaluation points (xlate B-INTERPIDX): the launch's
    * sample-position table for INTERP_MODE_EXPLICIT | AT_SAMPLE --
    * the same absolute in-pixel positions interp_samp_d* carries
    * for the launch's own sample, published for every sample of
    * the launch (interp_samp_count entries; a single-sample
    * launch publishes one (0,0) entry, where native applies no
    * sample displacement) -- and the center displacement for the
    * EXPLICIT offset form (0.5 at coverage > 1, else 0: the
    * native builder's gated pix_center_offset add). A launch
    * that publishes no table leaves the count 0, and an explicit
    * sample interp faults exactly as an interp with no launch
    * state does. */
   float interp_samp_pos[LP_LGPU_MAX_SAMPLES][2];
   unsigned interp_samp_count;
   float interp_off_cen;

   /* Resumable execution state (S4): lp_lgpu_warp_run_slice saves
    * the control state here at every suspension/return so a warp
    * stopped at bar.wg resumes exactly where it left off (the
    * register arrays above persist naturally). exec_started is
    * false until the first slice runs; zero-initialise the state. */
   uint32_t exec_pc;
   uint32_t exec_active, exec_exited, exec_dead, exec_killed;
   uint32_t exec_pending_recon;
   int64_t exec_pending_wide_hi; /* setrecon.wide hi arm */
   uint32_t exec_pending_break;
   uint32_t exec_pending_continue;
   struct lp_lgpu_mask_frame exec_stack[LP_LGPU_MASK_STACK_MAX];
   int exec_sp;
   unsigned exec_steps;
   bool exec_started;
   bool exec_done;

   /* Tex scoreboard + outstanding counts (M3, G7): pend_x marks
    * result registers of tex ops that have issued but whose
    * responses the shell has not yet installed. The interpreter
    * sets bits and counts at issue; the shell clears bits and
    * decrements counts when it installs a response.
    * tex_out_stores additionally gates the implicit drains
    * (bar.wg / fences / syncwarp / endpgm). */
   uint32_t pend_x;
   uint32_t tex_out_loads;
   uint32_t tex_out_stores;
   /* Trace outstanding count (M5): trace.query issues counted at
    * issue, decremented by the shell when it installs a response.
    * Trace results pend in pend_x like tex results (the
    * scoreboard is shared); trace has no store class, so it
    * never gates the implicit drains. */
   uint32_t trace_out;
   /* Why the warp last parked (LP_LGPU_PARK_*), valid when
    * lp_lgpu_warp_run_slice returns LP_LGPU_RUN_TEXWAIT. */
   uint32_t exec_park_cause;

   /* Fault reporting (lp_lgpu_warp_run return != 0). For a memory
    * fault, fault_addr / fault_access record the faulting GPU
    * address and the access kind (LP_LGPU_FAULT_*); both are 0 for
    * an instruction fault. */
   uint32_t fault_pc;
   uint32_t fault_word;
   uint32_t fault_addr;
   unsigned fault_access;
   /* Why an interpreter (non-memory) fault fired:
    * LP_LGPU_FAULT_REASON_*. */
   unsigned fault_reason;
};

/* Run codes for lp_lgpu_warp_run_slice. */
#define LP_LGPU_RUN_DONE    0   /* warp finished                    */
#define LP_LGPU_RUN_BARRIER 1   /* warp suspended at bar.wg         */
#define LP_LGPU_RUN_TEXWAIT 2   /* warp parked on the tex scoreboard
                                 * or a full outstanding queue (M3) */
#define LP_LGPU_RUN_YIELD   3   /* slice quantum expired; resume the
                                 * warp in scheduler rotation */

/* Interpreter fault reasons (fault_reason). */
#define LP_LGPU_FAULT_REASON_INSTRUCTION 0
#define LP_LGPU_FAULT_REASON_STEP_CAP    1
#define LP_LGPU_FAULT_REASON_MASK_STACK  2

/* Park causes for LP_LGPU_RUN_TEXWAIT (exec_park_cause). */
#define LP_LGPU_PARK_NONE  0
#define LP_LGPU_PARK_SCORE 1   /* read/write of a pending register */
#define LP_LGPU_PARK_DRAIN 2   /* sync point with tex stores out   */
#define LP_LGPU_PARK_FULL  3   /* outstanding queue full at issue  */

/* Run one warp until it finishes, faults, or hits bar.wg.
 * Returns LP_LGPU_RUN_DONE (0) on completion, LP_LGPU_RUN_BARRIER
 * when the warp suspended at a bar.wg with its full execution
 * state saved in the warp state (call again to resume it past the
 * barrier once the workgroup scheduler releases it),
 * LP_LGPU_RUN_TEXWAIT when the warp parked on the tex scoreboard
 * or a full outstanding queue (exec_park_cause says which; call
 * again once the shell has installed responses),
 * LP_LGPU_RUN_YIELD when the slice quantum expired (call again in
 * scheduler rotation; no state change is needed), or -1 on fault,
 * with fault_pc / fault_word set. The first call starts
 * from the launch state in the fields above; later calls resume.
 * A warp is finished when exec_done is set. The caller owns the
 * state's register arrays between calls (rt_color etc. are read
 * back after the run); the interpreter never allocates. */
int lp_lgpu_warp_run_slice(struct lp_lgpu_warp_state *w,
                           const uint32_t *prog, unsigned prog_words);

/* Run one warp to completion. Returns 0 on success, -1 on fault
 * (fault_pc / fault_word in the state). A bar.wg counts as
 * immediately complete - correct for the single-warp VS/FS
 * launches that use this entry point; workgroups run through
 * lp_lgpu_warp_run_slice under the CS shim's scheduler. */
int lp_lgpu_warp_run(struct lp_lgpu_warp_state *w,
                     const uint32_t *prog, unsigned prog_words);

/* Bus accessors (this copy): implemented by the SH shell over the
 * unified bus API (blocks/common/lgpu_bus.h). The interpreter
 * routes every guest load/store that is neither SLM nor a declared
 * local window through these, with the guest address taken as a
 * GPU-space offset; an out-of-range offset hard-faults inside the
 * shell's bus access. */
uint64_t lp_lgpu_bus_load(uint32_t addr, unsigned size);
void lp_lgpu_bus_store(uint32_t addr, uint64_t value, unsigned size);
/* Non-data range query over the same GPU space (the bus's
 * lgpu_bus_range_ok): true when [addr, addr+size) lies inside the
 * mapped space. load_mem consults it for ruling A (gates item 6):
 * an inactive lane's load to an address in no mapped space
 * returns 0 instead of issuing a bus load that hard-faults. */
bool lp_lgpu_bus_range_ok(uint32_t addr, unsigned size);

/* Atomic hooks (bus-atomic landing, 2026-12-05): an AMO is issued
 * to the memory side as ONE request and performed there; the
 * interpreter never splits it into a load and a store. The
 * classification matches load/store exactly: a bus-class (global)
 * address goes to lp_lgpu_bus_atomic, which the shell forwards to
 * the bus's own atomic primitive (the RMW is executed in the bus,
 * at L2; ISA section 5.5); a core-local address (the SLM aperture
 * or a declared local window) goes to lp_lgpu_local_atomic with
 * the resolved pointer into shell-owned memory, and the shell
 * performs the RMW there (the SLM unit executing). Both return
 * the old value. amo_op carries the A-extension funct5[6:2]
 * decode, unchanged from the instruction to the memory side; for
 * AMOCAS (amo_op == 5) the operand is the new value and
 * comparand the expected value (register pairs for the .D form);
 * plain AMOs ignore comparand. */
uint64_t lp_lgpu_bus_atomic(uint32_t addr, unsigned amo_op,
                            unsigned size, uint64_t operand,
                            uint64_t comparand);
uint64_t lp_lgpu_local_atomic(uint8_t *ptr, unsigned amo_op,
                              unsigned size, uint64_t operand,
                              uint64_t comparand);

/* One AMO against the transposed stack arena (Q13, defined in
 * lp_lgpu_interp.c; mirrors the mesa copy): returns true and
 * the old value when [addr, addr+size) lies wholly in the
 * arena, false otherwise. amo_mem tries this before the local
 * window / bus classification. */
bool lp_lgpu_stack_atomic(struct lp_lgpu_warp_state *w, uint32_t addr,
                          unsigned amo_op, unsigned size,
                          uint64_t operand, uint64_t comparand,
                          uint64_t *old_out);

#endif


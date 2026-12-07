/*
 * lp_lgpu_interp.h — LGPU Xlgpu warp interpreter (Mesa LGPU sim, S1).
 *
 * A scalar, per-lane interpreter for the LGPU shader ISA subset:
 * RV64I base integer ops, the F/D single/double load-store + fmv forms
 * the S1 shaders use, Zicsr CSR reads against a shim-provided CSR file,
 * and the Xlgpu custom instructions setrecon / kill / endpgm / rtwrite /
 * zwrite, with encodings exactly as pinned in the LGPU repo's
 * isa/lgpu_isa.py (the single source of truth for the encodings).
 *
 * Execution model (ISA spec sections 3/5): a warp of 32 lanes with a
 * warp-uniform PC, an active mask, a hardware mask stack implementing
 * the spec's two-arrival reconvergence at setrecon points, a deferred
 * kill mask (dead lanes lose side effects but keep data flow), and an
 * exited mask (endpgm). Memory: the SLM aperture
 * [0xFFFE_0000_0000, +slmsize) redirects to a shim-provided scratch
 * buffer; the shim's declared local windows (param block, stack
 * arena — core-local launch state) are served directly; every other
 * guest address is a GPU-space offset served through the bus
 * accessors declared below (block copy only — see lp_lgpu_interp.c).
 */

#ifndef LP_LGPU_INTERP_H
#define LP_LGPU_INTERP_H

#include <stdbool.h>
#include <stdint.h>

#define LP_LGPU_WARP_WIDTH 32
#define LP_LGPU_MAX_OUTPUTS 8
#define LP_LGPU_SLM_APERTURE_BASE 0xFFFE00000000ull

/* CSR read provider: the shim serves per-lane / uniform CSR values.
 * Returns false for an unimplemented CSR (the interpreter faults). */
typedef bool (*lp_lgpu_csr_read_fn)(void *opaque, unsigned lane,
                                    uint32_t csr, uint64_t *value);

struct lp_lgpu_warp_state;

/* Tex op descriptor handed to the shim's tex callback (S3). The run
 * loop fills the masks from its locals at dispatch; group_base is the
 * f-register group base (sample-class) or x-register destination
 * (tex.size/tex.levels, funct3 == LGPU_TEX_F3_SIZE). The group field
 * carries the funct7 low-5 tag (LGPU_TEX_FUNCT5 / LGPU_IATOM_FUNCT5,
 * iatom pinned 2026-12-07); funct3/aux are read in the group's
 * space. IATOM: no sampler (rs2 unused); coords f[B..B+3], value
 * f[B+4], compare f[B+5] in; the old value lands in f[B]. */
struct lp_lgpu_tex_op {
   unsigned group;
   unsigned funct3;
   unsigned aux;
   unsigned group_base;
   unsigned rs1;
   unsigned rs2;
   unsigned rd;
   uint32_t active;
   uint32_t dead;
   uint32_t exited;
};

/* Tex callback result codes (M3): the callback is the SH shell's
 * tex client. FAULT fails the warp. SYNC means the request
 * completed synchronously and results are already installed in the
 * register files (the M2 form; kept for single-warp paths). ASYNC
 * means the request was posted and completes later: the
 * interpreter marks the destination registers pending in the
 * scoreboard and counts the op outstanding; the shell installs
 * the response and clears the pending bits when it arrives. FULL
 * means the warp's outstanding queue (or the TEX ring) has no
 * room: nothing was posted, and the interpreter parks the warp at
 * the tex instruction itself. */
#define LP_LGPU_TEXCB_FAULT 0
#define LP_LGPU_TEXCB_SYNC  1
#define LP_LGPU_TEXCB_ASYNC 2
#define LP_LGPU_TEXCB_FULL  3

typedef int (*lp_lgpu_tex_fn)(void *opaque, struct lp_lgpu_warp_state *w,
                              const struct lp_lgpu_tex_op *op);

/* Trace op descriptor handed to the shim's trace callback (M5).
 * group_base is the f-register group base B of the in-place query
 * group (ray in f[B..B+7], committed hit record out); rs1 holds the
 * TLAS handle, rs2 the packed query word (ray flags in bits [15:0],
 * cull mask in bits [23:16]). The callback returns the tex result
 * codes (LP_LGPU_TEXCB_*): SYNC = results installed by the
 * callback, ASYNC = posted (the interpreter pends f[B..B+7] and
 * counts the query outstanding in trace_out), FULL = nothing
 * posted, park at the instruction, FAULT = fail the warp. */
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

/* One mask/PC-stack frame: a divergent branch parks one side of
 * the split here until the reconvergence point (spec sections
 * 5.1/5.2, D-ISA-9: every nesting level's restore mask is a proper
 * subset of its parent's, so depth == warp width is unreachable
 * overflow). Public because warp_state embeds the saved stack for
 * bar.wg suspension (S4). */
#define LP_LGPU_MASK_STACK_MAX 32

struct lp_lgpu_mask_frame {
   uint32_t restore_mask;   /**< active mask before the divergent branch */
   uint32_t deferred_mask;  /**< lanes of the not-yet-executed side */
   uint32_t deferred_pc;    /**< first PC of the deferred side */
   uint32_t recon_pc;       /**< reconvergence PC (RECON_NONE = warp end) */
   bool deferred_done;
};

struct lp_lgpu_warp_state {
   /* Register files, lane-major. f[] holds raw bit patterns; 32-bit
    * float values are NaN-boxed in the low half (FLEN=64 semantics). */
   uint64_t x[LP_LGPU_WARP_WIDTH][32];
   uint64_t f[LP_LGPU_WARP_WIDTH][32];

   uint32_t initial_mask;          /**< lanes active at warp launch */
   uint32_t initial_dead;          /**< lanes born dead (helpers): they
                                    * execute data flow but have no side
                                    * effects; seeded into dead at start */

   /* Tex channel (S3): callback + resident descriptor tables the
    * callback validates handles against. */
   lp_lgpu_tex_fn tex_op;
   void *tex_opaque;
   lp_lgpu_trace_fn trace_op;
   void *trace_opaque;
   const uint8_t *tex_img_table;
   uint32_t tex_img_table_bytes;
   const uint8_t *tex_samp_table;
   uint32_t tex_samp_table_bytes;
   lp_lgpu_csr_read_fn csr_read;
   void *csr_opaque;

   uint8_t *slm;                   /**< SLM scratch (may be NULL) */
   uint32_t slm_size;

   /* Per-lane stack window: the shell binds the base of this warp's
    * slice of its stack arena and the per-lane stride it
    * provisioned. Lane l's own stack window is
    * [stack_base + l*stack_stride, stack_base + (l+1)*stack_stride).
    * Stores into it are the lane's private data flow (the
    * translator demotes cross-block SSA values and phis to stack
    * slots), not side effects, and are exempt from the killed gate
    * in the interpreter's store cases; stores that leave the lane
    * (global/SSBO/image) and AMOs stay gated. (Mirror of the fork
    * interpreter's fields of the same name; distinct from the
    * local_stack_* window below, which names the whole arena for
    * address classification.) */
   uint8_t *stack_base;
   uint32_t stack_stride;

   /* Bus seam (block copy only): guest addresses that are neither
    * SLM nor inside one of these two declared local windows are
    * GPU-space offsets, served by the shell-bound bus accessors
    * below. The windows name core-local launch state — the param
    * block and the per-lane stack arena — whose guest addresses
    * are the shell's own addresses for them; an address outside
    * every window and outside the GPU space faults in the bus. */
   uint64_t local_param_addr;      /**< param block host address */
   uint32_t local_param_size;
   uint64_t local_stack_addr;      /**< stack arena host address */
   uint32_t local_stack_size;

   /* Outputs captured from rtwrite / zwrite, indexed [rt][lane]. */
   float rt_color[LP_LGPU_MAX_OUTPUTS][LP_LGPU_WARP_WIDTH][4];
   uint32_t rt_written[LP_LGPU_MAX_OUTPUTS];  /**< per-lane bitmask */
   float depth_value[LP_LGPU_WARP_WIDTH];
   uint32_t depth_written;                    /**< per-lane bitmask */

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

   /* Resumable execution state (S4): lp_lgpu_warp_run_slice saves
    * the control state here at every suspension/return so a warp
    * stopped at bar.wg resumes exactly where it left off (the
    * register arrays above persist naturally). exec_started is
    * false until the first slice runs; zero-initialise the state. */
   uint32_t exec_pc;
   uint32_t exec_active, exec_exited, exec_dead, exec_killed;
   uint32_t exec_pending_recon;
   struct lp_lgpu_mask_frame exec_stack[LP_LGPU_MASK_STACK_MAX];
   int exec_sp;
   unsigned exec_steps;
   bool exec_started;
   bool exec_done;

   /* Tex scoreboard + outstanding counts (M3, G7): pend_f /
    * pend_x mark result registers of tex ops that have issued but
    * whose responses the shell has not yet installed. The
    * interpreter sets bits and counts at issue; the shell clears
    * bits and decrements counts when it installs a response.
    * tex_out_stores additionally gates the implicit drains
    * (bar.wg / fences / syncwarp / endpgm). */
   uint32_t pend_f;
   uint32_t pend_x;
   uint32_t tex_out_loads;
   uint32_t tex_out_stores;
   /* Trace outstanding count (M5): trace.query issues counted at
    * issue, decremented by the shell when it installs a response.
    * Trace results pend in pend_f like tex results (the scoreboard
    * is shared); trace has no store class, so it never gates the
    * implicit drains. */
   uint32_t trace_out;
   /* Why the warp last parked (LP_LGPU_PARK_*), valid when
    * lp_lgpu_warp_run_slice returns LP_LGPU_RUN_TEXWAIT. */
   uint32_t exec_park_cause;

   /* Fault reporting (lp_lgpu_warp_run return != 0). */
   uint32_t fault_pc;
   uint32_t fault_word;
};

/* Park causes for LP_LGPU_RUN_TEXWAIT (exec_park_cause). */
#define LP_LGPU_PARK_NONE  0
#define LP_LGPU_PARK_SCORE 1   /* read/write of a pending register */
#define LP_LGPU_PARK_DRAIN 2   /* sync point with tex stores out   */
#define LP_LGPU_PARK_FULL  3   /* outstanding queue full at issue  */

/* Run codes for lp_lgpu_warp_run_slice. */
#define LP_LGPU_RUN_DONE    0   /* warp finished                    */
#define LP_LGPU_RUN_BARRIER 1   /* warp suspended at bar.wg         */
#define LP_LGPU_RUN_TEXWAIT 2   /* warp parked on tex (G7): the    */
                                /* scoreboard, an implicit drain,  */
                                /* or a full outstanding queue;    */
                                /* exec_park_cause says which. The */
                                /* shell resumes the warp after it */
                                /* installs a response for it.     */

/* Run one warp until it finishes, faults, or hits bar.wg.
 * Returns LP_LGPU_RUN_DONE (0) on completion, LP_LGPU_RUN_BARRIER
 * when the warp suspended at a bar.wg with its full execution
 * state saved in the warp state (call again to resume it past the
 * barrier once the workgroup scheduler releases it), or -1 on
 * fault, with fault_pc / fault_word set. The first call starts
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

/* Bus accessors (block copy only): implemented by the SH shell
 * over the unified bus API (blocks/common/lgpu_bus.h). The
 * interpreter routes every guest load/store that is neither SLM
 * nor a declared local window through these, with the guest
 * address taken as a GPU-space offset; an out-of-range offset
 * hard-faults inside the shell's bus access. */
uint64_t lp_lgpu_bus_load(uint64_t addr, unsigned size);
void lp_lgpu_bus_store(uint64_t addr, uint64_t value, unsigned size);

/* Atomic hooks (bus-atomic landing, 2026-12-05): an AMO is
 * issued to the memory side as ONE request and performed there;
 * the interpreter never splits it into a load and a store. The
 * classification matches load/store exactly: a bus-class
 * (global) address goes to lp_lgpu_bus_atomic, which the shell
 * forwards to the bus's own atomic primitive (lgpu_bus_atomic —
 * the RMW is executed in the bus, at L2; ISA §5.5); a
 * core-local address (the SLM aperture or a declared local
 * window) goes to lp_lgpu_local_atomic with the resolved
 * pointer into shell-owned memory, and the shell performs the
 * RMW there (the SLM unit executing). Both return the old
 * value. amo_op carries the A-extension funct5[6:2] decode,
 * unchanged from the instruction to the memory side. */
uint64_t lp_lgpu_bus_atomic(uint64_t addr, unsigned amo_op,
                            unsigned size, uint64_t operand);
uint64_t lp_lgpu_local_atomic(uint8_t *ptr, unsigned amo_op,
                              unsigned size, uint64_t operand);

#endif


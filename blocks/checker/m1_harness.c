// m1_harness.c — M1 Spike checker differential (plan S3.6, G5).
//
// Runs the M1 pipeline's OWN shader words (extracted from the
// DRAM-resident bundle by gen_m1_checker.py) on the Xlgpu Spike,
// one directed thread per stage, and compares against the SH
// block's outputs from the gate run:
//
//   VS: vertex 0's S9 input record in, output slots compared
//       bit-exact vs the VSOUT region the SH block wrote.
//   FS: the directed pixel (402,302) — stamp (400,300), lane 12 —
//       with the interp launch state built from the arena setup
//       record (via the extlib's harness-only interp CSR 0x8F5);
//       the rtwrite capture is compared bit-exact vs the SH
//       block's debug dump for that lane.
//
// Exit code: 0 = pass; otherwise a bitmask (bit0 VS, bit1 FS
// rtwrite count, bit2 FS rgba bits).
#include <stdint.h>
#include <stddef.h>

void *memset(void *d, int v, size_t n) {
  unsigned char *p = d;
  while (n--) *p++ = (unsigned char)v;
  return d;
}
void *memcpy(void *d, const void *s, size_t n) {
  unsigned char *p = d;
  const unsigned char *q = s;
  while (n--) *p++ = *q++;
  return d;
}

#include "m1_words.h"

static volatile uint32_t capture[16];

// Interp launch-state struct shared with the extlib (xlgpu.cc,
// do_interp): pix, per-attr coefficient triples (FS attr space,
// 8 slots reserved), the perspective w triple, channel count.
struct interp_state {
  uint32_t pix_x, pix_y;
  float a0[8], dadx[8], dady[8];
  float w_a0, w_dadx, w_dady;
  uint32_t channels;
  uint32_t reserved;
};

static struct interp_state istate;
static uint64_t params[80];
static uint32_t vs_out[8];

typedef void (*shader_vs_t)(const void *, const void *, void *, uint64_t);
typedef void (*shader_fs_t)(const void *);

int main(void) {
  int fails = 0;
  __asm__ volatile("csrw 0x8f0, %0" ::"r"((uint64_t)(uintptr_t)capture));

  // ---- VS, vertex 0 -------------------------------------------------
  static const float zero_params[16] = {0};
  // Zero-initialized, matching the block pipeline's fresh VSOUT
  // region: the VS writes only the components the shader produces
  // (the vec3 varying's w is never stored), so the unwritten tail
  // must start from the same state on both sides of the compare.
  memset(vs_out, 0, sizeof(vs_out));
  ((shader_vs_t)m1_vs_words)(zero_params, m1_vs_in, vs_out, 16);
  for (int i = 0; i < 8; i++)
    if (vs_out[i] != m1_vs_out_expect[i]) fails |= 1;

  // ---- FS, directed pixel (402,302) ---------------------------------
  memset(&istate, 0, sizeof(istate));
  istate.pix_x = 402;
  istate.pix_y = 302;
  for (int i = 0; i < 3; i++) {
    memcpy(&istate.a0[i], &m1_interp_a0[i], 4);
    memcpy(&istate.dadx[i], &m1_interp_dadx[i], 4);
    memcpy(&istate.dady[i], &m1_interp_dady[i], 4);
  }
  memcpy(&istate.w_a0, &m1_w_triple[0], 4);
  memcpy(&istate.w_dadx, &m1_w_triple[1], 4);
  memcpy(&istate.w_dady, &m1_w_triple[2], 4);
  istate.channels = 3;
  __asm__ volatile("csrw 0x8f5, %0" ::"r"((uint64_t)(uintptr_t)&istate));

  memset(params, 0, sizeof(params));
  float *pos = (float *)&params[68];
  for (int i = 0; i < 6; i++) memcpy(&pos[i], &m1_pos_triples[i], 4);

  // Lane for (402,302) in stamp (400,300): dx=2, dy=2 -> lane 12.
  const int lane = 12;
  if (!(m1_shdbg_mask & (1u << lane))) fails |= 2;
  ((shader_fs_t)m1_fs_words)(params);
  if (capture[0] != 1) fails |= 2;
  for (int c = 0; c < 4; c++)
    if (capture[2 + c] != m1_shdbg_rt[lane * 4 + c]) fails |= 4;

  return fails;
}

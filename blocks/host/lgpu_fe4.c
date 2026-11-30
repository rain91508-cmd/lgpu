// lgpu_fe4.c — FE (Vulkan frontend) + REC (recorder), M4 form.
//
// FE's M4 scope: the compute workloads' Vulkan state, captured as
// data (struct lgpu_scene4 at LGPU_HOST_OFF_SCENE4) — per
// dispatch: the kernel's bundle4 slot, grid (4096,1,1), workgroup
// size (256,1,1) and SLM size from the .comp sources, the SSBO
// bindings, and the push constants (tests/workloads/saxpy.comp,
// reduce.comp; the demos' vkCmdDispatch arguments in saxpy.c /
// reduce.c). FE also fills the bulk staging area with the input
// pattern stream the dispatch will consume: the workloads' inputs
// are pure functions (compute_pattern.h streams), and the app-side
// fill is FE's role in block form — MEM4 migrates the staging area
// into GPU space inside Copy Engine jobs (G2 placement policy).
//
// Modes:
//   saxpy   scene4 = [saxpy dispatch];  staging <- stream 1 (x)
//   reduce  scene4 = [reduce dispatch]; staging <- stream 1 (in)
//   both    scene4 = [saxpy, reduce];   staging <- stream 1
//   y       staging <- stream 2 (SAXPY's y input; run after MEM4
//           migrated stream 1 out of the staging area)
//
// REC4 emits the DISPATCH packet templates (one per dispatch in
// scene4, desc index as a CSDESC fixup) at LGPU_HOST_OFF_PKTS4;
// MEM4 resolves them into the final stream (appending END for a
// pure compute stream, or interleaving them into the v2 stream
// for the mixed D3 run).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m4.h"
#include "../../tests/workloads/compute_pattern.h"

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

static void fill_stream(uint8_t *host, uint32_t stream) {
  uint32_t *data = (uint32_t *)(host + LGPU_HOST_OFF_CSDATA4);
  for (uint32_t i = 0; i < LGPU_CS_N_ELEMS; i++) {
    float f = compute_pattern_value(stream, i);
    memcpy(&data[i], &f, 4);
  }
  __sync_synchronize();
  printf("fe4: staging filled with compute_pattern stream %u "
         "(%u floats)\n", stream, LGPU_CS_N_ELEMS);
}

static void fill_dispatch(struct lgpu_dispatch4 *d, int kernel) {
  memset(d, 0, sizeof(*d));
  d->kernel = (uint32_t)kernel;
  d->grid[0] = 4096; d->grid[1] = 1; d->grid[2] = 1;
  d->wg[0] = 256; d->wg[1] = 1; d->wg[2] = 1;
  if (kernel == 0) {
    // saxpy.comp: y[i] = a*x[i] + y[i]; bindings 0=X, 1=Y;
    // push { float a = 1.375; uint n }.
    d->shared_size = 0;
    d->n_ssbo = 2;
    d->ssbo[0].buffer_id = LGPU_CSBUF_IN;
    d->ssbo[0].num_elements = LGPU_CS_N_ELEMS;
    d->ssbo[1].buffer_id = LGPU_CSBUF_Y;
    d->ssbo[1].num_elements = LGPU_CS_N_ELEMS;
    float a = 1.375f;
    uint32_t n = LGPU_CS_N_ELEMS;
    memcpy(&d->push[0], &a, 4);
    memcpy(&d->push[4], &n, 4);
    d->push_bytes = 8;
  } else {
    // reduce.comp: partial[wgid] = tree sum of v[gid*256..+256);
    // bindings 0=In, 1=Out; shared float s[256]; push { uint n }.
    d->shared_size = 1024;
    d->n_ssbo = 2;
    d->ssbo[0].buffer_id = LGPU_CSBUF_IN;
    d->ssbo[0].num_elements = LGPU_CS_N_ELEMS;
    d->ssbo[1].buffer_id = LGPU_CSBUF_OUT;
    d->ssbo[1].num_elements = 4096;
    uint32_t n = LGPU_CS_N_ELEMS;
    memcpy(&d->push[0], &n, 4);
    d->push_bytes = 4;
  }
}

#define MAX_PKTS 24

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: lgpu_fe4 <host_space> <saxpy|reduce|both|y>\n");
    return 2;
  }
  uint8_t *host = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  const char *mode = argv[2];

  if (strcmp(mode, "y") == 0) {
    fill_stream(host, 2);
    return 0;
  }
  int n_disp;
  struct lgpu_scene4 *sc = (struct lgpu_scene4 *)(host + LGPU_HOST_OFF_SCENE4);
  memset(sc, 0, sizeof(*sc));
  sc->magic = LGPU_SCENE4_MAGIC;
  sc->version = LGPU_FORMAT_VERSION;
  if (strcmp(mode, "saxpy") == 0) {
    fill_dispatch(&sc->disp[0], 0);
    n_disp = 1;
  } else if (strcmp(mode, "reduce") == 0) {
    fill_dispatch(&sc->disp[0], 1);
    n_disp = 1;
  } else if (strcmp(mode, "both") == 0) {
    fill_dispatch(&sc->disp[0], 0);
    fill_dispatch(&sc->disp[1], 1);
    n_disp = 2;
  } else {
    fprintf(stderr, "lgpu_fe4: unknown mode %s\n", mode);
    return 2;
  }
  sc->n_dispatch = (uint32_t)n_disp;
  __sync_synchronize();
  fill_stream(host, 1);

  // ---- REC4: one DISPATCH packet template per dispatch.
  struct lgpu_pkt_area *pa =
      (struct lgpu_pkt_area *)(host + LGPU_HOST_OFF_PKTS4);
  struct lgpu_packet *pk =
      (struct lgpu_packet *)(host + LGPU_HOST_OFF_PKTS4 + sizeof(*pa));
  struct lgpu_fixup *fx = (struct lgpu_fixup *)(pk + MAX_PKTS);
  memset(pa, 0, sizeof(*pa));
  memset(pk, 0, MAX_PKTS * sizeof(*pk));
  memset(fx, 0, 8 * sizeof(*fx));
  for (int i = 0; i < n_disp; i++) {
    pk[i].opcode = LGPU_PKT4_DISPATCH;
    pk[i].a = (uint64_t)i;  // desc index; MEM4 resolves (CSDESC)
    fx[i].packet_idx = (uint32_t)i;
    fx[i].field = 0;
    fx[i].object = LGPU_OBJ_CSDESC;
  }
  pa->n_packets = (uint32_t)n_disp;
  pa->n_fixups = (uint32_t)n_disp;
  __sync_synchronize();
  printf("fe4/rec4: scene4 (%d dispatch(es)) + %d DISPATCH packet "
         "templates\n", n_disp, n_disp);
  return 0;
}

// lgpu_fe3.c — FE (Vulkan frontend) + REC (recorder), M3 form.
//
// FE's M3 scope: the fractal (Mandelbulb) workload's Vulkan object
// state, captured as data in the v2 scene container
// (struct lgpu_scene2 at LGPU_HOST_OFF_SCENE3):
//   - a fullscreen triangle from gl_VertexIndex: NO vertex buffer
//     elements (n_elems = 0, vertex_stride = 0), non-indexed draw
//     of 3 vertices — the VS sources its position from the
//     LGPU_CSR_VERTEXID system value;
//   - no depth attachment (the demo's pipeline has none), clear
//     color (0.05, 0.07, 0.12, 1.0) (tests/workloads/fractal/
//     scene.c);
//   - the FS push constants { (float)W, (float)H, 8.0f, 0.0f }
//     (scene.c:182-183) at the scene data area; MEM3 places them
//     in GPU space and the draw state's M3 extension points SH at
//     them (param qword 36, lgpu_m3.h).
// REC translates the state into the v2 command-packet stream with
// fixups for the GPU addresses MEM3 assigns (bundle3, draw state).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m3.h"

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

static void putf(uint64_t *w, int idx, float f) {
  uint32_t bits;
  memcpy(&bits, &f, 4);
  if (idx == 0) *w = (*w & 0xFFFFFFFF00000000ull) | bits;
  else *w = (*w & 0x00000000FFFFFFFFull) | ((uint64_t)bits << 32);
}

#define MAX_PKTS 24

int main(int argc, char **argv) {
  if (argc != 3 || strcmp(argv[2], "fractal") != 0) {
    fprintf(stderr, "usage: lgpu_fe3 <host_space> fractal\n");
    return 2;
  }
  uint8_t *host = map_file(argv[1], LGPU_HOST_SPACE_SIZE);

  struct lgpu_scene2 *sc = (struct lgpu_scene2 *)(host + LGPU_HOST_OFF_SCENE3);
  memset(sc, 0, sizeof(*sc));
  sc->magic = LGPU_SCENE2_MAGIC;
  sc->version = LGPU_FORMAT_VERSION;
  sc->fb_w = LGPU_FB_W;
  sc->fb_h = LGPU_FB_H;
  sc->viewport_scale[0] = 400.0f;
  sc->viewport_scale[1] = 300.0f;
  sc->viewport_scale[2] = 0.5f;
  sc->viewport_translate[0] = 400.0f;
  sc->viewport_translate[1] = 300.0f;
  sc->viewport_translate[2] = 0.5f;
  const uint64_t data_base = LGPU_HOST_OFF_SCENE3 + 1024;

  sc->vertex_count = 3;
  sc->vertex_stride = 0;   // no vertex buffer: gl_VertexIndex only
  sc->n_elems = 0;
  sc->index_count = 0;
  sc->clear[0] = 0.05f; sc->clear[1] = 0.07f;
  sc->clear[2] = 0.12f; sc->clear[3] = 1.0f;
  sc->has_depth = 0;
  sc->n_draws = 1;
  sc->tex_levels = 0;
  sc->tex_dim = 0;
  sc->n_samplers = 0;
  sc->verts_off = data_base + 64;  // unused (stride 0, no elements)
  sc->idx_off = 0;
  sc->tex_off = 0;

  // Push constants (scene.c:182-183): { (float)W, (float)H,
  // power 8.0f, 0.0f }. MEM3 copies these 16 bytes from the scene
  // data area to LGPU_GPU_OFF_CONST3.
  {
    float pc[4] = { (float)LGPU_FB_W, (float)LGPU_FB_H, 8.0f, 0.0f };
    memcpy(host + data_base, pc, sizeof(pc));
  }

  struct lgpu_draw2 *dr = &sc->draws[0];
  dr->index_count = 0;
  dr->vertex_count = 3;
  dr->first_vertex = 0;
  dr->scissor[0] = 0; dr->scissor[1] = 0;
  dr->scissor[2] = LGPU_FB_W; dr->scissor[3] = LGPU_FB_H;
  dr->sampler_idx = 0;
  __sync_synchronize();

  // ---- REC: packet stream + fixups (fixups follow MAX_PKTS slots).
  struct lgpu_pkt_area *pa =
      (struct lgpu_pkt_area *)(host + LGPU_HOST_OFF_PKTS3);
  struct lgpu_packet *pk =
      (struct lgpu_packet *)(host + LGPU_HOST_OFF_PKTS3 + sizeof(*pa));
  struct lgpu_fixup *fx = (struct lgpu_fixup *)(pk + MAX_PKTS);
  memset(pa, 0, sizeof(*pa));
  memset(pk, 0, MAX_PKTS * sizeof(*pk));
  memset(fx, 0, 8 * sizeof(*fx));
  int n = 0, nf = 0;
  pk[n].opcode = LGPU_PKT_SET_BUNDLE;
  pk[n].a = LGPU_HOST_OFF_BUNDLE3;
  fx[nf].packet_idx = n; fx[nf].field = 0;
  fx[nf].object = LGPU_OBJ_BUNDLE; nf++;
  n++;
  pk[n].opcode = LGPU_PKT_SET_VBUF;
  pk[n].a = sc->verts_off;
  pk[n].b = 0;  // vertex_count * vertex_stride == 0
  pk[n].c = 0;
  fx[nf].packet_idx = n; fx[nf].field = 0;
  fx[nf].object = LGPU_OBJ_VBUF; nf++;
  n++;
  pk[n].opcode = LGPU_PKT2_SET_ELEMS;
  pk[n].a = 0;
  pk[n].b = 0;
  pk[n].c = 0;  // n_elems = 0
  n++;
  pk[n].opcode = LGPU_PKT_SET_VIEWPORT;
  putf(&pk[n].a, 0, sc->viewport_scale[0]);
  putf(&pk[n].a, 1, sc->viewport_scale[1]);
  putf(&pk[n].b, 0, sc->viewport_scale[2]);
  putf(&pk[n].b, 1, sc->viewport_translate[0]);
  putf(&pk[n].c, 0, sc->viewport_translate[1]);
  putf(&pk[n].c, 1, sc->viewport_translate[2]);
  n++;
  pk[n].opcode = LGPU_PKT2_SET_PASS;
  pk[n].a = 0;  // no depth
  pk[n].b = 0;
  n++;
  pk[n].opcode = LGPU_PKT_CLEAR;
  putf(&pk[n].a, 0, sc->clear[0]); putf(&pk[n].a, 1, sc->clear[1]);
  putf(&pk[n].b, 0, sc->clear[2]); putf(&pk[n].b, 1, sc->clear[3]);
  n++;
  pk[n].opcode = LGPU_PKT2_SET_DRAWSTATE;
  pk[n].a = 0;
  fx[nf].packet_idx = n; fx[nf].field = 0;
  fx[nf].object = LGPU_OBJ_DRAWSTATE; nf++;
  n++;
  pk[n].opcode = LGPU_PKT2_DRAW;
  pk[n].a = dr->vertex_count;
  pk[n].b = dr->first_vertex;
  n++;
  pk[n].opcode = LGPU_PKT_END;
  n++;
  pa->n_packets = (uint32_t)n;
  pa->n_fixups = (uint32_t)nf;
  __sync_synchronize();
  printf("fe3/rec: fractal scene (3 verts, 1 draw, no vertex buffer) "
         "+ %d packets, %d fixups\n", n, nf);
  return 0;
}

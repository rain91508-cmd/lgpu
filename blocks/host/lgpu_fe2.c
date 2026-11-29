// lgpu_fe2.c — FE (Vulkan frontend) + REC (recorder), M2 form.
//
// FE's M2 scope: the Vulkan object state of the two M2 workloads,
// captured as data (struct lgpu_scene2):
//   texquad  — indexed quad, one pipeline, dynamic scissor split
//              into two draws selecting sampler A (NEAREST) / B
//              (LINEAR), one 256x256 texture with 9 mip levels
//              (tests/workloads/texquad.c + tex_pattern.h).
//   depthtri — two overlapping non-indexed triangles at different
//              depths, D32 depth attachment, depth test LESS +
//              depth write on (the F3 ZS workload; the near
//              triangle extends past the left frustum edge, so the
//              draw also exercises PA clipping).
// REC translates the state into the v2 command-packet stream with
// fixups for the GPU addresses MEM assigns (bundle, vbuf, ibuf,
// per-draw state records).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m2.h"
#include "../../tests/workloads/tex_pattern.h"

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

// texquad vertices (texquad.c): pos2 + uv2, stride 16.
static const float tq_verts[4][4] = {
    { -0.90f, -0.9f, 0.0f, 0.0f },
    {  0.90f, -0.9f, 3.0f, 0.0f },
    {  0.45f,  0.9f, 3.0f, 3.0f },
    { -0.45f,  0.9f, 0.0f, 3.0f },
};
static const uint32_t tq_indices[6] = { 0, 1, 2, 2, 3, 0 };

// depthtri vertices: pos3 + color3, stride 24. Far green z=0.7
// in buffer order; the draws run near-first (see scene setup).
// Buffer order is far-then-near; the DRAWS run near first, then
// far (see the scene setup), so the depth test is discriminating.
static const float dt_verts[6][6] = {
    { -0.6f, -0.6f, 0.7f, 0.20f, 0.90f, 0.20f },
    {  0.6f, -0.6f, 0.7f, 0.20f, 0.90f, 0.20f },
    {  0.0f,  0.6f, 0.7f, 0.30f, 1.00f, 0.30f },
    { -1.6f, -0.5f, 0.3f, 1.00f, 0.25f, 0.20f },
    {  0.3f, -0.5f, 0.3f, 1.00f, 0.25f, 0.20f },
    { -0.4f,  0.7f, 0.3f, 1.00f, 0.35f, 0.25f },
};

#define MAX_PKTS 24

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: lgpu_fe2 <host_space> <texquad|depthtri>\n");
    return 2;
  }
  uint8_t *host = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  const int texquad = strcmp(argv[2], "texquad") == 0;
  if (!texquad && strcmp(argv[2], "depthtri") != 0) {
    fprintf(stderr, "lgpu_fe2: unknown workload %s\n", argv[2]);
    return 2;
  }

  struct lgpu_scene2 *sc = (struct lgpu_scene2 *)(host + LGPU_HOST_OFF_SCENE2);
  memset(sc, 0, sizeof(*sc));
  sc->magic = LGPU_SCENE2_MAGIC;
  sc->version = LGPU_FORMAT_VERSION;
  sc->fb_w = LGPU_FB_W;
  sc->fb_h = LGPU_FB_H;
  sc->viewport_scale[0] = 400.0f;
  sc->viewport_scale[1] = 300.0f;
  sc->viewport_translate[0] = 400.0f;
  sc->viewport_translate[1] = 300.0f;
  const uint64_t data_base = LGPU_HOST_OFF_SCENE2 + 1024;

  if (texquad) {
    sc->vertex_count = 4;
    sc->vertex_stride = 16;
    sc->elems[0] = (struct lgpu_elem){ 0, 2, 0 };
    sc->elems[1] = (struct lgpu_elem){ 8, 2, 0 };
    sc->n_elems = 2;
    sc->index_count = 6;
    sc->viewport_scale[2] = 0.5f;
    sc->viewport_translate[2] = 0.5f;
    sc->clear[0] = 0.1f; sc->clear[1] = 0.1f;
    sc->clear[2] = 0.1f; sc->clear[3] = 1.0f;
    sc->has_depth = 0;
    sc->n_draws = 2;
    sc->tex_levels = TEX_PATTERN_LEVELS;
    sc->tex_dim = 256;
    sc->n_samplers = 2;
    // Sampler A: NEAREST everywhere, mip NEAREST. B: LINEAR
    // everywhere, mip LINEAR. Both REPEAT, lod [0, 9].
    for (int i = 0; i < 2; i++) {
      struct lgpu_samp_desc *sd = &sc->samplers[i];
      sd->wrap_s = sd->wrap_t = sd->wrap_r = 0;
      sd->min_lod_x16 = 0;
      sd->max_lod_x16 = 9 * 16;
      sd->lod_bias = 0.0f;
      sd->border_color_idx = 0;
    }
    sc->samplers[0].min_filter = sc->samplers[0].mag_filter = 0;
    sc->samplers[0].mip_filter = 0;
    sc->samplers[1].min_filter = sc->samplers[1].mag_filter = 1;
    sc->samplers[1].mip_filter = 1;
    sc->verts_off = data_base;
    sc->idx_off = data_base + sizeof(tq_verts);
    sc->tex_off = data_base + sizeof(tq_verts) + sizeof(tq_indices);
    memcpy(host + sc->verts_off, tq_verts, sizeof(tq_verts));
    memcpy(host + sc->idx_off, tq_indices, sizeof(tq_indices));
    uint8_t *tex = host + sc->tex_off;
    size_t off = 0;
    for (uint32_t l = 0; l < TEX_PATTERN_LEVELS; l++) {
      tex_pattern_fill_level(l, tex + off);
      uint32_t d = tex_pattern_level_dim(l);
      off += (size_t)d * d * 4;
    }
    for (int d = 0; d < 2; d++) {
      struct lgpu_draw2 *dr = &sc->draws[d];
      dr->index_count = 6;
      dr->first_index = 0;
      dr->vertex_count = 4;
      dr->first_vertex = 0;
      dr->scissor[0] = d * 400; dr->scissor[1] = 0;
      dr->scissor[2] = 400;     dr->scissor[3] = 600;
      dr->sampler_idx = (uint32_t)d;
    }
  } else {
    sc->vertex_count = 6;
    sc->vertex_stride = 24;
    sc->elems[0] = (struct lgpu_elem){ 0, 3, 0 };
    sc->elems[1] = (struct lgpu_elem){ 12, 3, 0 };
    sc->n_elems = 2;
    sc->index_count = 0;
    // Vulkan clip_halfz depth xform: scale 1, translate 0.
    sc->viewport_scale[2] = 1.0f;
    sc->viewport_translate[2] = 0.0f;
    sc->clear[0] = 0.05f; sc->clear[1] = 0.07f;
    sc->clear[2] = 0.12f; sc->clear[3] = 1.0f;
    sc->has_depth = 1;
    sc->depth_clear = 1.0f;
    sc->depth_func = 2;   // LESS (pipe func 1 + 1)
    sc->depth_write = 1;
    sc->n_draws = 2;
    sc->verts_off = data_base;
    sc->idx_off = 0;
    sc->tex_off = 0;
    memcpy(host + sc->verts_off, dt_verts, sizeof(dt_verts));
    for (int d = 0; d < 2; d++) {
      struct lgpu_draw2 *dr = &sc->draws[d];
      dr->index_count = 0;
      dr->vertex_count = 3;
      dr->first_vertex = (uint32_t)(3 * (1 - d));  // near (3) first
      dr->scissor[0] = 0; dr->scissor[1] = 0;
      dr->scissor[2] = 800; dr->scissor[3] = 600;
      dr->sampler_idx = 0;
    }
  }
  __sync_synchronize();

  // ---- REC: packet stream + fixups (fixups follow MAX_PKTS slots).
  struct lgpu_pkt_area *pa =
      (struct lgpu_pkt_area *)(host + LGPU_HOST_OFF_PKTS2);
  struct lgpu_packet *pk =
      (struct lgpu_packet *)(host + LGPU_HOST_OFF_PKTS2 + sizeof(*pa));
  struct lgpu_fixup *fx = (struct lgpu_fixup *)(pk + MAX_PKTS);
  memset(pa, 0, sizeof(*pa));
  memset(pk, 0, MAX_PKTS * sizeof(*pk));
  memset(fx, 0, 8 * sizeof(*fx));
  int n = 0, nf = 0;
  pk[n].opcode = LGPU_PKT_SET_BUNDLE;
  pk[n].a = LGPU_HOST_OFF_BUNDLE2;
  fx[nf].packet_idx = n; fx[nf].field = 0;
  fx[nf].object = LGPU_OBJ_BUNDLE; nf++;
  n++;
  pk[n].opcode = LGPU_PKT_SET_VBUF;
  pk[n].a = sc->verts_off;
  pk[n].b = (uint64_t)sc->vertex_count * sc->vertex_stride;
  pk[n].c = sc->vertex_stride;
  fx[nf].packet_idx = n; fx[nf].field = 0;
  fx[nf].object = LGPU_OBJ_VBUF; nf++;
  n++;
  if (sc->index_count) {
    pk[n].opcode = LGPU_PKT2_SET_IBUF;
    pk[n].a = sc->idx_off;
    fx[nf].packet_idx = n; fx[nf].field = 0;
    fx[nf].object = LGPU_OBJ_IBUF; nf++;
    n++;
  }
  pk[n].opcode = LGPU_PKT2_SET_ELEMS;
  {
    uint32_t e[4];
    memcpy(&e[0], &sc->elems[0], 4);
    memcpy(&e[1], &sc->elems[1], 4);
    memcpy(&e[2], &sc->elems[2], 4);
    memcpy(&e[3], &sc->elems[3], 4);
    pk[n].a = (uint64_t)e[0] | ((uint64_t)e[1] << 32);
    pk[n].b = (uint64_t)e[2] | ((uint64_t)e[3] << 32);
    pk[n].c = sc->n_elems;
  }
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
  pk[n].a = sc->has_depth ? 1 : 0;
  {
    uint32_t bits;
    memcpy(&bits, &sc->depth_clear, 4);
    pk[n].b = bits;
  }
  n++;
  pk[n].opcode = LGPU_PKT_CLEAR;
  putf(&pk[n].a, 0, sc->clear[0]); putf(&pk[n].a, 1, sc->clear[1]);
  putf(&pk[n].b, 0, sc->clear[2]); putf(&pk[n].b, 1, sc->clear[3]);
  n++;
  for (uint32_t d = 0; d < sc->n_draws; d++) {
    const struct lgpu_draw2 *dr = &sc->draws[d];
    pk[n].opcode = LGPU_PKT2_SET_DRAWSTATE;
    pk[n].a = d;
    fx[nf].packet_idx = n; fx[nf].field = 0;
    fx[nf].object = LGPU_OBJ_DRAWSTATE; nf++;
    n++;
    if (dr->index_count) {
      pk[n].opcode = LGPU_PKT2_DRAW_INDEXED;
      pk[n].a = dr->index_count;
      pk[n].b = dr->first_index;
      pk[n].c = dr->first_vertex;
    } else {
      pk[n].opcode = LGPU_PKT2_DRAW;
      pk[n].a = dr->vertex_count;
      pk[n].b = dr->first_vertex;
    }
    n++;
  }
  pk[n].opcode = LGPU_PKT_END;
  n++;
  pa->n_packets = (uint32_t)n;
  pa->n_fixups = (uint32_t)nf;
  __sync_synchronize();
  printf("fe2/rec: %s scene (%u verts, %u draws) + %d packets, %d fixups\n",
         argv[2], sc->vertex_count, sc->n_draws, n, nf);
  return 0;
}

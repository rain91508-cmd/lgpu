// lgpu_fe.c — FE (Vulkan frontend) + REC (recorder), M1 form.
//
// FE's M1 scope: the workload's Vulkan object state for the triangle
// demo, captured as data — one render pass (single color attachment,
// load = CLEAR, no depth attachment), one pipeline (viewport
// 800x600, no blending, depth test disabled), one vertex buffer with
// the demo's two vertex elements (R32G32_FLOAT pos at offset 0,
// R32G32B32_FLOAT color at offset 8, stride 20). The vertex data and
// pipeline constants are the demo's own (tests/workloads/triangle.c).
//
// REC translates that state into the command-packet stream
// (lgpu_packet) in host space, with a fixup table for the two
// GPU addresses it cannot know (bundle, vertex buffer — MEM assigns
// them). The recorded bytes are the hardware-format stream the
// firmware will decode from GPU DRAM.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m1.h"

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

// The demo's vertices (triangle.c): pos (x,y), color (r,g,b).
static const float verts[3][5] = {
    { 0.0f, -0.8f, 1.0f, 0.25f, 0.2f },
    { 0.85f, 0.7f, 0.25f, 1.0f, 0.35f },
    { -0.85f, 0.7f, 0.25f, 0.45f, 1.0f },
};

static void putf(uint64_t *w, int idx, float f) {
  uint32_t bits;
  memcpy(&bits, &f, 4);
  if (idx == 0) *w = (*w & 0xFFFFFFFF00000000ull) | bits;
  else *w = (*w & 0x00000000FFFFFFFFull) | ((uint64_t)bits << 32);
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: lgpu_fe <host_space>\n");
    return 2;
  }
  uint8_t *host = map_file(argv[1], LGPU_HOST_SPACE_SIZE);

  // ---- FE: scene record.
  struct lgpu_scene *sc = (struct lgpu_scene *)(host + LGPU_HOST_OFF_SCENE);
  memset(sc, 0, sizeof(*sc));
  sc->magic = LGPU_SCENE_MAGIC;
  sc->version = LGPU_FORMAT_VERSION;
  sc->vertex_count = 3;
  sc->vertex_stride = 20;
  // Vulkan viewport (0,0,800,600,0,1): scale/translate per the
  // Vulkan viewport transform.
  sc->viewport_scale[0] = 400.0f;
  sc->viewport_scale[1] = 300.0f;
  sc->viewport_scale[2] = 0.5f;
  sc->viewport_translate[0] = 400.0f;
  sc->viewport_translate[1] = 300.0f;
  sc->viewport_translate[2] = 0.5f;
  sc->clear[0] = 0.05f;
  sc->clear[1] = 0.07f;
  sc->clear[2] = 0.12f;
  sc->clear[3] = 1.0f;
  sc->fb_w = LGPU_FB_W;
  sc->fb_h = LGPU_FB_H;
  memcpy(host + LGPU_HOST_OFF_SCENE + 128, verts, sizeof(verts));
  __sync_synchronize();

  // ---- REC: packet stream + fixups.
  struct lgpu_pkt_area *pa =
      (struct lgpu_pkt_area *)(host + LGPU_HOST_OFF_PKTS);
  struct lgpu_packet *pk =
      (struct lgpu_packet *)(host + LGPU_HOST_OFF_PKTS + sizeof(*pa));
  struct lgpu_fixup *fx = (struct lgpu_fixup *)(pk + 8);
  memset(pa, 0, sizeof(*pa));
  memset(pk, 0, 8 * sizeof(*pk));
  memset(fx, 0, 4 * sizeof(*fx));

  int n = 0;
  pk[n].opcode = LGPU_PKT_SET_BUNDLE; pk[n].a = LGPU_HOST_OFF_BUNDLE; n++;
  pk[n].opcode = LGPU_PKT_SET_VBUF; pk[n].a = LGPU_HOST_OFF_SCENE + 128;
  pk[n].b = sizeof(verts); pk[n].c = 20; n++;
  pk[n].opcode = LGPU_PKT_SET_VIEWPORT;
  putf(&pk[n].a, 0, 400.0f); putf(&pk[n].a, 1, 300.0f);
  putf(&pk[n].b, 0, 0.5f);   putf(&pk[n].b, 1, 400.0f);
  putf(&pk[n].c, 0, 300.0f); putf(&pk[n].c, 1, 0.5f);
  n++;
  pk[n].opcode = LGPU_PKT_CLEAR;
  putf(&pk[n].a, 0, 0.05f); putf(&pk[n].a, 1, 0.07f);
  putf(&pk[n].b, 0, 0.12f); putf(&pk[n].b, 1, 1.0f);
  n++;
  pk[n].opcode = LGPU_PKT_DRAW; pk[n].a = 3; pk[n].b = 0; n++;
  pk[n].opcode = LGPU_PKT_END; n++;
  pa->n_packets = n;

  int nf = 0;
  fx[nf].packet_idx = 0; fx[nf].field = 0; fx[nf].object = LGPU_OBJ_BUNDLE; nf++;
  fx[nf].packet_idx = 1; fx[nf].field = 0; fx[nf].object = LGPU_OBJ_VBUF; nf++;
  pa->n_fixups = nf;
  __sync_synchronize();

  printf("fe/rec: scene (3 verts) + %d packets, %d fixups recorded\n", n, nf);
  return 0;
}

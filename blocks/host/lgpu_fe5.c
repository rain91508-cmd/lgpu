// lgpu_fe5.c — FE (Vulkan frontend) + REC (recorder), M5 form.
//
// FE's M5 scope: the rtquery workload's Vulkan state, captured as
// data (struct lgpu_scene5 at LGPU_HOST_OFF_SCENE5):
//   - the three AS build descriptions (BLAS0 = 1 triangle, BLAS1 =
//     2 triangles (the quad), TLAS = 4 instances), with the build
//     inputs written into the STAGE5 host area: the vertex arrays
//     verbatim from tests/workloads/rtquery.c, and the instance
//     array in VkAccelerationStructureInstanceKHR layout whose
//     accelerationStructureReference fields carry the BLOCK form
//     of the BLAS addresses (GPU offsets of the AS5 slots — the
//     leaf kernel stores the reference into the IR instance node
//     and MEM5's encode copies it to the final bvh_ptr, exactly
//     where lvp puts the device address);
//   - per-build scratch sizes from the Vulkan runtime's own
//     build_state_init math (vk_acceleration_structure.c, LBVH
//     path, 32-bit morton keys);
//   - per-kernel SLM sizes: morton_sort's is its MEASURED shared
//     footprint 8224 (the front-end's info.shared_size says 8192,
//     but the shared layout places wg_id at byte 8192 and the
//     merge params after it; max byte touched measured 8204 in
//     the fork CS shim at M5 bring-up — see the M5 report);
//   - the FS push constants: rtquery.c's camera block, computed
//     with the demo's exact float operation order;
//   - the clear color (0.02, 0.02, 0.04, 1).
// REC5's packet stream is built by MEM5 (it assigns every GPU
// address, so no fixup pass is needed at M5).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m5.h"

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

/* rtquery.c's scene, verbatim. */
static const float tri_verts[] = {
    -0.85f, -0.65f, 0.0f,   0.85f, -0.65f, 0.0f,   0.0f, 0.95f, 0.0f };
static const float quad_verts[] = {
    -2.4f, 0.0f, -2.4f,   2.4f, 0.0f, -2.4f,   2.4f, 0.0f, 2.4f,
    -2.4f, 0.0f, -2.4f,   2.4f, 0.0f,  2.4f,  -2.4f, 0.0f, 2.4f };
static const float inst_xform[4][3][4] = {
    {{ 0.81915204f, 0.0f,  0.57357644f, -1.05f },
     { 0.0f,        1.0f,  0.0f,         0.15f },
     {-0.57357644f, 0.0f,  0.81915204f, -0.90f }},
    {{ 1.0f, 0.0f, 0.0f,  0.0f  },
     { 0.0f, 1.0f, 0.0f, -1.05f },
     { 0.0f, 0.0f, 1.0f,  0.0f  }},
    {{ 0.36373067f, 0.0f, 0.21f,        0.35f },
     { 0.0f,        0.42f, 0.0f,        1.15f },
     {-0.21f,       0.0f, 0.36373067f, -0.55f }},
    {{ 0.44995133f, 0.0f, -0.53623111f,  1.15f },
     { 0.0f,        0.7f,  0.0f,        -0.05f },
     { 0.53623111f, 0.0f,  0.44995133f, -1.40f }},
};
static const uint32_t inst_blas[4] = { 0, 1, 1, 0 };

/* vk_acceleration_structure_build_state_init scratch size, LBVH
 * path (leaf_count <= 4), 32-bit keys, lvp encode scratch = 0:
 * header 108; sort buffers leaf*8 x2; sort_internal =
 * max(passes*8, internal*16) with passes = 1 (dispatch size 1);
 * ir = ir_leaf_size * leaf (68 triangles / 96 instances);
 * internal nodes = 40 * internal_count. */
static uint32_t vk_scratch_size(uint32_t leaf_count, uint32_t geom_type) {
  uint32_t internal = leaf_count > 2 ? leaf_count - 1 : 1;
  if (leaf_count <= 2) internal = 1;
  uint32_t ir_leaf = geom_type == 0 ? 68 : 96;
  uint32_t off = 108;
  off += leaf_count * 8;   // sort[0]
  off += leaf_count * 8;   // sort[1]
  uint32_t si = internal * 16;
  if (si < 8) si = 8;      // morton internal: passes(1) * 8
  off += si;               // sort_internal / lbvh_node (aliased)
  off += ir_leaf * leaf_count;
  off += 40 * internal;
  return off;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: lgpu_fe5 <host_space>\n");
    return 2;
  }
  uint8_t *host = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  struct lgpu_scene5 *sc = (struct lgpu_scene5 *)(host + LGPU_HOST_OFF_SCENE5);
  memset(sc, 0, sizeof(*sc));
  sc->magic = LGPU_SCENE5_MAGIC;
  sc->version = LGPU_FORMAT_VERSION;

  uint8_t *stage = host + LGPU_HOST_OFF_STAGE5;
  uint32_t soff = 0;

  // BLAS0: the triangle.
  memcpy(stage + soff, tri_verts, sizeof(tri_verts));
  sc->builds[0] = (struct lgpu_build5){
      .geom_type = 0, .leaf_count = 1,
      .data_host_off = LGPU_HOST_OFF_STAGE5 + soff,
      .data_bytes = sizeof(tri_verts), .stride = 12,
      .scratch_bytes = vk_scratch_size(1, 0) };
  soff += sizeof(tri_verts);
  // BLAS1: the quad (2 triangles).
  memcpy(stage + soff, quad_verts, sizeof(quad_verts));
  sc->builds[1] = (struct lgpu_build5){
      .geom_type = 0, .leaf_count = 2,
      .data_host_off = LGPU_HOST_OFF_STAGE5 + soff,
      .data_bytes = sizeof(quad_verts), .stride = 12,
      .scratch_bytes = vk_scratch_size(2, 0) };
  soff += sizeof(quad_verts);
  // TLAS: 4 instances, VkAccelerationStructureInstanceKHR layout
  // (transform 48 B, custom+mask u32, sbt+flags u32, ref u64).
  {
    uint8_t *inst = stage + soff;
    for (int i = 0; i < 4; i++) {
      uint8_t *rec = inst + i * 64;
      memcpy(rec, inst_xform[i], 48);
      uint32_t custom_mask = (uint32_t)i | (0xFFu << 24);
      uint32_t sbt_flags = 0u | (1u << 24);  // flags byte: TRIANGLE_
      // FACING_CULL_DISABLE = Vk flag 0x1 in the byte at bits 24..31
      memcpy(rec + 48, &custom_mask, 4);
      memcpy(rec + 52, &sbt_flags, 4);
      uint64_t ref = LGPU_GPU_OFF_AS5 +
                     (uint64_t)inst_blas[i] * LGPU_AS5_SLOT_SIZE;
      memcpy(rec + 56, &ref, 8);
    }
    sc->builds[2] = (struct lgpu_build5){
        .geom_type = 2, .leaf_count = 4,
        .data_host_off = LGPU_HOST_OFF_STAGE5 + soff,
        .data_bytes = 4 * 64, .stride = 64,
        .scratch_bytes = vk_scratch_size(4, 2) };
    soff += 4 * 64;
  }

  sc->kernel_shared[LGPU_M5_KERNEL_LEAF] = 0;
  sc->kernel_shared[LGPU_M5_KERNEL_MORTON] = 8224;  // measured, above
  sc->kernel_shared[LGPU_M5_KERNEL_MAIN] = 0;
  sc->kernel_shared[LGPU_M5_KERNEL_GEN] = 0;

  // Camera push constants, rtquery.c's exact computation.
  {
    float origin[3] = { 0.0f, 1.35f, 4.6f }, target[3] = { 0.0f, -0.15f, -0.6f };
    float fwd[3], right[3], upv[3], d[3];
    for (int i = 0; i < 3; i++) d[i] = target[i] - origin[i];
    float dl = sqrtf(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
    for (int i = 0; i < 3; i++) fwd[i] = d[i] / dl;
    float cx = fwd[1] * 0.0f - fwd[2] * 1.0f, cy = fwd[2] * 0.0f - fwd[0] * 0.0f,
          cz = fwd[0] * 1.0f - fwd[1] * 0.0f;
    float cl = sqrtf(cx*cx + cy*cy + cz*cz);
    right[0] = cx / cl; right[1] = cy / cl; right[2] = cz / cl;
    upv[0] = right[1] * fwd[2] - right[2] * fwd[1];
    upv[1] = right[2] * fwd[0] - right[0] * fwd[2];
    upv[2] = right[0] * fwd[1] - right[1] * fwd[0];
    float push[16] = {
        origin[0], origin[1], origin[2], tanf(20.0f * 3.14159265f / 180.0f),
        fwd[0], fwd[1], fwd[2], 800.0f / 600.0f,
        right[0], right[1], right[2], 0.0f,
        upv[0], upv[1], upv[2], 0.0f };
    memcpy(sc->push, push, sizeof(push));
  }
  sc->clear[0] = 0.02f; sc->clear[1] = 0.02f;
  sc->clear[2] = 0.04f; sc->clear[3] = 1.0f;
  sc->verts_ssbo_floats = 27;
  __sync_synchronize();
  printf("fe5: scene5 written: builds (1 tri / 2 tri / 4 inst), "
         "scratch %u/%u/%u bytes, inputs %u bytes in STAGE5\n",
         sc->builds[0].scratch_bytes, sc->builds[1].scratch_bytes,
         sc->builds[2].scratch_bytes, soff);
  return 0;
}

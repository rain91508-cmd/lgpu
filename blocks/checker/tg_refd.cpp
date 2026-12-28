// tg_refd.cpp -- TG gate oracle: the host generator
// (CHWTessellator, mesa auxiliary/tessellator) driven over job
// lines on stdin: "domain spacing output f0 f1 f2 f3 f4 f5"
// (factors as hex f32 bit patterns; domain/spacing/output in
// the lgpu_tg.h / core encodings). Per job, stdout carries
// "n_points n_indices" then the point u/v bit patterns and the
// indices as hex words, space-separated, one job per line pair.
#include <cstdio>
#include <cstring>
#include <cstdint>
#include "tessellator.hpp"

static float bf(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}
static uint32_t fb(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

int main() {
  unsigned dom, spacing, outp;
  unsigned f[6];
  while (scanf("%u %u %u %x %x %x %x %x %x", &dom, &spacing, &outp, &f[0],
               &f[1], &f[2], &f[3], &f[4], &f[5]) == 9) {
    CHWTessellator t;
    t.Init((PIPE_TESSELLATOR_PARTITIONING)spacing,
           (PIPE_TESSELLATOR_OUTPUT_PRIMITIVE)outp);
    if (dom == 0)
      t.TessellateQuadDomain(bf(f[0]), bf(f[1]), bf(f[2]), bf(f[3]),
                             bf(f[4]), bf(f[5]));
    else if (dom == 1)
      t.TessellateTriDomain(bf(f[0]), bf(f[1]), bf(f[2]), bf(f[4]));
    else
      t.TessellateIsoLineDomain(bf(f[0]), bf(f[1]));
    printf("%d %d\n", t.GetPointCount(), t.GetIndexCount());
    DOMAIN_POINT *pts = t.GetPoints();
    for (int i = 0; i < t.GetPointCount(); i++)
      printf("%08x %08x ", fb(pts[i].u), fb(pts[i].v));
    int *idx = t.GetIndices();
    for (int i = 0; i < t.GetIndexCount(); i++)
      printf("%x ", (unsigned)idx[i]);
    printf("\n");
  }
  return 0;
}

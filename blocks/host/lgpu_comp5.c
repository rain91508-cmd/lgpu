// lgpu_comp5.c — COMP (shader compiler service), M5 form.
//
// Two capture modes, both under the fork ICD with a caller-provided
// fresh MESA_SHADER_CACHE_DIR (the M3 cold-cache discipline), and
// both HARD-FAIL on any "translation declined" line (no native
// fallback in the block phase):
//
//   kernels  Run the build-only workload (rtbuild: one 1-triangle
//            BLAS build) and capture the four BVH build kernels'
//            word dumps in stage order (leaf, morton_sort,
//            lbvh_main, lbvh_generate_ir) into bundle5 slots 0..3.
//   gfx      Run rtquery and capture the VS/FS word dumps + the
//            tex-slot and AS-slot records into the v2 bundle
//            (BUNDLE3 region, COMP3's form; AS records are kind 3,
//            LGPU_SLOT_KIND_AS). The run's four CS dumps must match
//            the bundle5 slots captured by `kernels` word-for-word
//            (same kernels, same build flags) — a mismatch fails
//            COMP5, since MEM5 dispatches the bundle5 copies for
//            the rtquery scene's builds too.
//
// The gfx run also validates the milestone's central consistency
// property for free: the demo itself completes the render through
// the fork's LGPU path (its exit status is checked).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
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

static char *read_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); exit(1); }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *buf = malloc((size_t)n + 1);
  if (fread(buf, 1, (size_t)n, f) != (size_t)n) { perror("read"); exit(1); }
  buf[n] = 0;
  fclose(f);
  return buf;
}

// Parse one "<stage> words:" dump starting the search at *cursor;
// advances the cursor past it. Returns the word count or -1.
static int parse_stage_at(const char *log, const char **cursor,
                          const char *stage, uint32_t *out, uint32_t cap) {
  char marker[64];
  snprintf(marker, sizeof(marker), "lp_lgpu: %s words:", stage);
  const char *p = strstr(*cursor, marker);
  if (!p) return -1;
  p += strlen(marker);
  uint32_t n = 0;
  for (;;) {
    while (*p == ' ' || *p == '\t') p++;
    const char *q = p;
    if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) q += 2;
    if (!isxdigit((unsigned char)q[0])) break;
    char *end;
    unsigned long v = strtoul(p, &end, 16);
    if (end == p) break;
    if (n >= cap) { fprintf(stderr, "comp5: word cap\n"); exit(1); }
    out[n++] = (uint32_t)v;
    p = end;
  }
  *cursor = p;
  return (int)n;
}

static void check_no_decline(const char *log) {
  if (strstr(log, "translation declined")) {
    fprintf(stderr, "comp5: TRANSLATION DECLINED in log — hard fail "
            "(block phase has no native fallback)\n");
    exit(1);
  }
}

static int run_demo(const char *scratch, const char *demo,
                    const char *args, const char *logname) {
  char cmd[2048];
  snprintf(cmd, sizeof(cmd),
           "cd %s && "
           "VK_ICD_FILENAMES=/Local/chenpeng/mesa-lgpu-build/prefix/share/"
           "vulkan/icd.d/lvp_icd.x86_64.json "
           "LD_LIBRARY_PATH=/Local/chenpeng/lavapipe-demo/deps/llvm/lib/"
           "x86_64-unknown-linux-gnu:/Local/chenpeng/mesa-lgpu-build/prefix/"
           "lib/x86_64-linux-gnu "
           "LGPU_SIM=1 LGPU_DEBUG=1 LGPU_CAPTURE=1 ./%s %s "
           "> comp5_stdout.txt 2> %s",
           scratch, demo, args, logname);
  printf("comp5: %s\n", cmd);
  return system(cmd);
}

static uint32_t words_buf[262144];
static uint32_t words_b[262144];

static int mode_kernels(uint8_t *host, const char *scratch) {
  if (run_demo(scratch, "rtbuild", "", "comp5_kernels_stderr.txt") != 0) {
    fprintf(stderr, "comp5: rtbuild run failed\n");
    return 1;
  }
  char logpath[1024];
  snprintf(logpath, sizeof(logpath), "%s/comp5_kernels_stderr.txt", scratch);
  char *log = read_file(logpath);
  check_no_decline(log);
  const char *cursor = log;
  const char *names[4] = { "leaf", "morton_sort", "lbvh_main",
                           "lbvh_generate_ir" };
  for (int k = 0; k < 4; k++) {
    int nw = parse_stage_at(log, &cursor, "CS", words_buf, 262144);
    if (nw <= 0) {
      fprintf(stderr, "comp5: CS dump %d (%s) missing\n", k, names[k]);
      return 1;
    }
    if ((uint32_t)nw * 4 + sizeof(struct lgpu_bundle4_hdr) >
        LGPU_BUNDLE5_STRIDE) {
      fprintf(stderr, "comp5: kernel %s: %d words exceed bundle5 slot\n",
              names[k], nw);
      return 1;
    }
    uint8_t *dst = host + LGPU_HOST_OFF_BUNDLE5 + k * LGPU_BUNDLE5_STRIDE;
    struct lgpu_bundle4_hdr *h = (struct lgpu_bundle4_hdr *)dst;
    memset(dst, 0, LGPU_BUNDLE5_STRIDE);
    h->magic = LGPU_BUNDLE4_MAGIC;
    h->version = LGPU_FORMAT_VERSION;
    h->cs_off = (uint32_t)sizeof(*h);
    h->cs_words = (uint32_t)nw;
    memcpy(dst + sizeof(*h), words_buf, (size_t)nw * 4);
    printf("comp5: bundle5 slot %d (%s): %d words\n", k, names[k], nw);
  }
  __sync_synchronize();
  return 0;
}

// COMP3's stage parser (VS/FS dumps carry the "0x" prefix and the
// full translated: report line).
static int parse_gfx_stage(const char *log, const char *stage,
                           uint32_t *words, uint32_t max_words,
                           uint32_t *interp_ch, uint32_t *in_slots,
                           uint32_t *out_slots) {
  char pat[64];
  snprintf(pat, sizeof(pat), "lp_lgpu: %s words:", stage);
  const char *p = strstr(log, pat);
  if (!p) return -1;
  p += strlen(pat);
  uint32_t n = 0;
  for (;;) {
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\n' || *p == '\0') break;
    char *end;
    unsigned long w = strtoul(p, &end, 16);
    if (end == p) return -1;
    if (n >= max_words) return -1;
    words[n++] = (uint32_t)w;
    p = end;
  }
  snprintf(pat, sizeof(pat), "lp_lgpu: %s translated:", stage);
  p = strstr(log, pat);
  if (!p) return -1;
  unsigned nw = 0, ic = 0, is = 0, os = 0;
  if (sscanf(p + strlen(pat), " %u words, %u interp channels, in %u / out %u slots",
             &nw, &ic, &is, &os) != 4)
    return -1;
  if (nw != n) return -1;
  *interp_ch = ic;
  *in_slots = is;
  *out_slots = os;
  return (int)n;
}

static int parse_slot_records(const char *log, struct lgpu_tex_slot_rec *recs,
                              int max_recs) {
  int n = 0;
  const char *p = log;
  while ((p = strstr(p, "lp_lgpu: tex slot ")) != NULL) {
    unsigned slot = 0, cbuf = 0, off = 0;
    char kind[16] = { 0 };
    if (sscanf(p, "lp_lgpu: tex slot %u: %15s cbuf %u offset 0x%x",
               &slot, kind, &cbuf, &off) != 4)
      return -1;
    if ((int)slot != n || n >= max_recs) return -1;
    recs[n].kind = strcmp(kind, "image") == 0 ? 1
                 : strcmp(kind, "sampler") == 0 ? 2 : 0;
    if (!recs[n].kind) return -1;
    recs[n].cbuf = cbuf;
    recs[n].offset = off;
    recs[n].reserved = 0;
    n++;
    p += 10;
  }
  p = log;
  int n_as = 0;
  while ((p = strstr(p, "lp_lgpu: as slot ")) != NULL) {
    unsigned slot = 0, cbuf = 0, off = 0;
    if (sscanf(p, "lp_lgpu: as slot %u: cbuf %u offset 0x%x",
               &slot, &cbuf, &off) != 3)
      return -1;
    if ((int)slot != n_as || n >= max_recs) return -1;
    n_as++;
    recs[n].kind = LGPU_SLOT_KIND_AS;
    recs[n].cbuf = cbuf;
    recs[n].offset = off;
    recs[n].reserved = 0;
    n++;
    p += 10;
  }
  return n;
}

static int mode_gfx(uint8_t *host, const char *scratch) {
  if (run_demo(scratch, "rtquery", "comp_out.png", "comp5_gfx_stderr.txt") != 0) {
    fprintf(stderr, "comp5: rtquery run failed\n");
    return 1;
  }
  char logpath[1024];
  snprintf(logpath, sizeof(logpath), "%s/comp5_gfx_stderr.txt", scratch);
  char *log = read_file(logpath);
  check_no_decline(log);

  // Cross-check: the run's four CS dumps == bundle5 slots.
  {
    const char *cursor = log;
    for (int k = 0; k < 4; k++) {
      int nw = parse_stage_at(log, &cursor, "CS", words_b, 262144);
      const struct lgpu_bundle4_hdr *h =
          (const struct lgpu_bundle4_hdr *)(host + LGPU_HOST_OFF_BUNDLE5 +
                                             k * LGPU_BUNDLE5_STRIDE);
      if (nw <= 0 || h->magic != LGPU_BUNDLE4_MAGIC ||
          (uint32_t)nw != h->cs_words ||
          memcmp(words_b, (const uint8_t *)h + h->cs_off,
                 (size_t)nw * 4) != 0) {
        fprintf(stderr, "comp5: CS dump %d does not match bundle5 slot "
                "(run `kernels` first; kernels must be identical)\n", k);
        return 1;
      }
    }
    printf("comp5: rtquery CS dumps match bundle5 slots word-for-word\n");
  }

  static uint32_t vs_words[65536], fs_words[65536];
  uint32_t vs_ic, vs_is, vs_os, fs_ic, fs_is, fs_os;
  int nvs = parse_gfx_stage(log, "VS", vs_words, 65536, &vs_ic, &vs_is, &vs_os);
  int nfs = parse_gfx_stage(log, "FS", fs_words, 65536, &fs_ic, &fs_is, &fs_os);
  if (nvs <= 0 || nfs <= 0) {
    fprintf(stderr, "comp5: missing word dump (VS %d, FS %d)\n", nvs, nfs);
    return 1;
  }
  struct lgpu_tex_slot_rec recs[32];
  int nrec = parse_slot_records(log, recs, 32);
  if (nrec < 1) {
    fprintf(stderr, "comp5: no slot records (AS record required)\n");
    return 1;
  }
  int has_as = 0;
  for (int i = 0; i < nrec; i++) if (recs[i].kind == LGPU_SLOT_KIND_AS) has_as = 1;
  if (!has_as) {
    fprintf(stderr, "comp5: no AS slot record in the FS capture\n");
    return 1;
  }
  uint32_t total = sizeof(struct lgpu_bundle_hdr) +
                   (uint32_t)(nvs + nfs) * 4 + (uint32_t)nrec * 16u;
  if (total > LGPU_BUNDLE3_SIZE) {
    fprintf(stderr, "comp5: bundle %u exceeds BUNDLE3\n", total);
    return 1;
  }
  struct lgpu_bundle_hdr *b = (struct lgpu_bundle_hdr *)(host + LGPU_HOST_OFF_BUNDLE3);
  memset(b, 0, sizeof(*b));
  b->magic = LGPU_BUNDLE_MAGIC;
  b->version = LGPU_FORMAT_VERSION;
  b->vs_off = sizeof(*b);
  b->vs_words = (uint32_t)nvs;
  b->fs_off = sizeof(*b) + (uint32_t)nvs * 4;
  b->fs_words = (uint32_t)nfs;
  b->interp_channels = fs_ic;
  b->vs_in_slots = vs_is;
  b->vs_out_slots = vs_os;
  b->uses_textures = 0;
  b->reserved[0] = (uint32_t)nrec;
  b->reserved[1] = b->fs_off + (uint32_t)nfs * 4;
  memcpy(host + LGPU_HOST_OFF_BUNDLE3 + b->vs_off, vs_words, nvs * 4);
  memcpy(host + LGPU_HOST_OFF_BUNDLE3 + b->fs_off, fs_words, nfs * 4);
  memcpy(host + LGPU_HOST_OFF_BUNDLE3 + b->reserved[1], recs,
         (size_t)nrec * sizeof(recs[0]));
  __sync_synchronize();
  printf("comp5: bundle emitted: VS %d words, FS %d words, %u interp "
         "channels, %d slot records (AS present)\n", nvs, nfs, fs_ic, nrec);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "usage: lgpu_comp5 <host_space> <scratch_dir> "
            "<kernels|gfx>\n");
    return 2;
  }
  if (!getenv("MESA_SHADER_CACHE_DIR")) {
    fprintf(stderr, "comp5: MESA_SHADER_CACHE_DIR must name a fresh "
            "shader cache dir (cold-cache discipline)\n");
    return 2;
  }
  uint8_t *host = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  if (strcmp(argv[3], "kernels") == 0) return mode_kernels(host, argv[2]);
  if (strcmp(argv[3], "gfx") == 0) return mode_gfx(host, argv[2]);
  fprintf(stderr, "lgpu_comp5: unknown mode %s\n", argv[3]);
  return 2;
}

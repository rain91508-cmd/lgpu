// lgpu_comp4.c — COMP (shader compiler), M4 form.
//
// COMP4 translates one compute shader (saxpy or reduce) by
// running its demo under the Mesa fork ICD with LGPU_SIM=1 and
// capturing the translator's word dump — COMP3's capture
// discipline verbatim (the fork debug seam; finding F5 in the M1
// report stands: the word dump is the capture mechanism). The
// translator's CS path is stage-generic (lp_lgpu_nir.c dumps
// "CS words:" / "CS translated:"); COMP4 parses the words,
// requires the count to match the translator's own report, and
// HARD FAILS on any "translation declined" line — the block
// phase has no native fallback; a decline is milestone work,
// never a silent pass.
//
// Cold-cache discipline (M3 lesson): the caller (the harness)
// sets MESA_SHADER_CACHE_DIR to a fresh directory; COMP4 refuses
// to run without it. Mesa's disk cache is not keyed by the LGPU
// switches — a warm cache silently served stock shaders during
// M3 bring-up.
//
// Output: lgpu_bundle4_hdr + CS words at LGPU_HOST_OFF_BUNDLE4 +
// slot * LGPU_BUNDLE4_STRIDE (saxpy slot 0, reduce slot 1).
// MEM4 stages the bundle into GPU space and points the CS desc
// record at it.
//
// Usage: lgpu_comp4 <host_space> <scratch_dir> <saxpy|reduce>
// The demo binaries + SPVs are built by the harness into the
// scratch dir; the demo doubles as the translator driver (it
// creates the compute pipeline and dispatches under the sim,
// which executes the kernel CPU-verified — a demo failure fails
// COMP4).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m4.h"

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

// Parse "<stage> words: 0x........ ..." following the marker.
// Returns the word count, or -1. Hard-fails on a decline
// anywhere in the log (no native fallback).
static int parse_stage(const char *log, const char *stage,
                       uint32_t *out, uint32_t cap) {
  if (strstr(log, "translation declined")) {
    fprintf(stderr, "comp4: TRANSLATION DECLINED in log — hard fail "
            "(block phase has no native fallback)\n");
    exit(1);
  }
  char marker[64];
  snprintf(marker, sizeof(marker), "lp_lgpu: %s words:", stage);
  const char *p = strstr(log, marker);
  if (!p) return -1;
  p += strlen(marker);
  uint32_t n = 0;
  for (;;) {
    while (*p == ' ' || *p == '\t') p++;
    // The CS dump prints bare hex words (no 0x prefix, unlike
    // the VS/FS dumps); accept both forms.
    const char *q = p;
    if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) q += 2;
    if (!isxdigit((unsigned char)q[0])) break;
    char *end;
    unsigned long v = strtoul(p, &end, 16);
    if (end == p) break;
    if (n >= cap) { fprintf(stderr, "comp4: word cap\n"); exit(1); }
    out[n++] = (uint32_t)v;
    p = end;
  }
  char tmark[64];
  snprintf(tmark, sizeof(tmark), "lp_lgpu: %s translated:", stage);
  const char *t = strstr(log, tmark);
  if (!t) { fprintf(stderr, "comp4: no translated report\n"); exit(1); }
  unsigned reported = 0;
  if (sscanf(t + strlen(tmark), " %u words", &reported) != 1 ||
      reported != n) {
    fprintf(stderr, "comp4: word count mismatch: parsed %u, "
            "translator reported %u\n", n, reported);
    exit(1);
  }
  return (int)n;
}

static uint32_t words_buf[262144];

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "usage: lgpu_comp4 <host_space> <scratch_dir> "
            "<saxpy|reduce>\n");
    return 2;
  }
  if (!getenv("MESA_SHADER_CACHE_DIR")) {
    fprintf(stderr, "comp4: MESA_SHADER_CACHE_DIR must name a fresh "
            "shader cache dir (cold-cache discipline)\n");
    return 2;
  }
  uint8_t *host = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  const char *scratch = argv[2];
  const char *demo = argv[3];
  uint32_t slot;
  if (strcmp(demo, "saxpy") == 0) slot = 0;
  else if (strcmp(demo, "reduce") == 0) slot = 1;
  else {
    fprintf(stderr, "lgpu_comp4: unknown kernel %s\n", demo);
    return 2;
  }

  char cmd[2048];
  snprintf(cmd, sizeof(cmd),
           "cd %s && "
           "VK_ICD_FILENAMES=/Local/chenpeng/mesa-lgpu-build/prefix/share/"
           "vulkan/icd.d/lvp_icd.x86_64.json "
           "LD_LIBRARY_PATH=/Local/chenpeng/lavapipe-demo/deps/llvm/lib/"
           "x86_64-unknown-linux-gnu:/Local/chenpeng/mesa-lgpu-build/prefix/"
           "lib/x86_64-linux-gnu "
           "LGPU_SIM=1 LGPU_DEBUG=1 ./%s comp_out.bin "
           "> comp4_stdout.txt 2> comp4_stderr.txt",
           scratch, demo);
  printf("comp4: %s\n", cmd);
  if (system(cmd) != 0) {
    fprintf(stderr, "comp4: translator harness run failed for %s\n", demo);
    return 1;
  }
  char logpath[1024];
  snprintf(logpath, sizeof(logpath), "%s/comp4_stderr.txt", scratch);
  char *log = read_file(logpath);
  int nw = parse_stage(log, "CS", words_buf, 262144);
  if (nw <= 0) {
    fprintf(stderr, "comp4: no CS words captured for %s\n", demo);
    return 1;
  }
  uint8_t *dst = host + LGPU_HOST_OFF_BUNDLE4 + slot * LGPU_BUNDLE4_STRIDE;
  struct lgpu_bundle4_hdr *h = (struct lgpu_bundle4_hdr *)dst;
  memset(dst, 0, LGPU_BUNDLE4_STRIDE);
  h->magic = LGPU_BUNDLE4_MAGIC;
  h->version = LGPU_FORMAT_VERSION;
  h->cs_off = (uint32_t)sizeof(*h);
  h->cs_words = (uint32_t)nw;
  memcpy(dst + sizeof(*h), words_buf, (size_t)nw * 4);
  __sync_synchronize();
  printf("comp4: kernel slot %u (%s): CS %d words captured, bundle4 "
         "emitted\n", slot, demo, nw);
  return 0;
}

// lgpu_comp.c — COMP (shader compiler), M1 form.
//
// COMP runs the sim phase's scalar NIR->Xlgpu translator
// (lp_lgpu_nir.c in the Mesa fork, lgpu-sim) on the workload's
// shaders and emits the shader bundle (lgpu_bundle_hdr + words)
// into host space. The translator's only existing harness is the
// fork's lavapipe build itself: COMP runs the triangle demo under
// LGPU_SIM=1 + LGPU_DEBUG=1 against the fork ICD and captures the
// translator's verbatim word dumps from its stderr (the same words
// the sim executed, printed by lp_lgpu_translate_nir). The demo's
// own rendered output is discarded — COMP is used purely as the
// compiler; execution is the block pipeline's job.
//
// NO FALLBACK: if either stage fails to translate (no word dump,
// a decline line, or textures in the FS), COMP exits nonzero and
// the gate fails. There is no other shader source in the system.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "../common/lgpu_m1.h"

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

// Parse one "lp_lgpu: <STAGE> words:" line + the following
// "translated:" summary from the captured stderr buffer.
static int parse_stage(const char *log, const char *stage,
                       uint32_t *words, uint32_t max_words,
                       uint32_t *interp_ch, uint32_t *in_slots,
                       uint32_t *out_slots, int *uses_tex) {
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
  // Texture use shows up as tex-slot lines for the stage.
  char tpat[64];
  snprintf(tpat, sizeof(tpat), "lp_lgpu: tex slot");
  *uses_tex = strstr(log, tpat) != NULL;
  return (int)n;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: lgpu_comp <host_space> <scratch_dir>\n");
    return 2;
  }
  uint8_t *host = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  const char *scratch = argv[2];

  char cmd[2048];
  snprintf(cmd, sizeof(cmd),
           "cd %s && cp /Local/chenpeng/lavapipe-demo/demo/triangle "
           "/Local/chenpeng/lavapipe-demo/demo/vert.spv "
           "/Local/chenpeng/lavapipe-demo/demo/frag.spv . && "
           "VK_ICD_FILENAMES=/Local/chenpeng/mesa-lgpu-build/prefix/share/"
           "vulkan/icd.d/lvp_icd.x86_64.json "
           "LD_LIBRARY_PATH=/Local/chenpeng/lavapipe-demo/deps/llvm/lib/"
           "x86_64-unknown-linux-gnu:/Local/chenpeng/mesa-lgpu-build/prefix/"
           "lib/x86_64-linux-gnu "
           "LGPU_SIM=1 LGPU_DEBUG=1 ./triangle comp_out.png "
           "> comp_stdout.txt 2> comp_stderr.txt",
           scratch);
  if (system(cmd) != 0) {
    fprintf(stderr, "comp: translator harness run failed\n");
    return 1;
  }
  char logpath[1024];
  snprintf(logpath, sizeof(logpath), "%s/comp_stderr.txt", scratch);
  FILE *f = fopen(logpath, "rb");
  if (!f) { perror(logpath); return 1; }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *log = malloc(sz + 1);
  if (fread(log, 1, sz, f) != (size_t)sz) { fclose(f); return 1; }
  fclose(f);
  log[sz] = '\0';

  if (strstr(log, "translation declined")) {
    fprintf(stderr, "comp: TRANSLATION DECLINED — no fallback at M1\n");
    return 1;
  }
  static uint32_t vs_words[4096], fs_words[4096];
  uint32_t vs_ic, vs_is, vs_os, fs_ic, fs_is, fs_os;
  int vs_tex = 0, fs_tex = 0;
  int nvs = parse_stage(log, "VS", vs_words, 4096, &vs_ic, &vs_is, &vs_os, &vs_tex);
  int nfs = parse_stage(log, "FS", fs_words, 4096, &fs_ic, &fs_is, &fs_os, &fs_tex);
  if (nvs <= 0 || nfs <= 0) {
    fprintf(stderr, "comp: missing word dump (VS %d, FS %d) — decline?\n",
            nvs, nfs);
    return 1;
  }
  if (fs_tex || vs_tex) {
    fprintf(stderr, "comp: bundle uses textures — not admitted at M1\n");
    return 1;
  }

  struct lgpu_bundle_hdr *b =
      (struct lgpu_bundle_hdr *)(host + LGPU_HOST_OFF_BUNDLE);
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
  memcpy(host + LGPU_HOST_OFF_BUNDLE + b->vs_off, vs_words, nvs * 4);
  memcpy(host + LGPU_HOST_OFF_BUNDLE + b->fs_off, fs_words, nfs * 4);
  __sync_synchronize();
  printf("comp: bundle emitted: VS %d words, FS %d words, %u interp "
         "channels, VS in %u / out %u slots\n",
         nvs, nfs, fs_ic, vs_is, vs_os);
  return 0;
}

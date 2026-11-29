// lgpu_comp3.c — COMP (shader compiler service), M3 form.
//
// As lgpu_comp2, with the M3 sizing treatment (lgpu_m3.h): the
// fractal FS translates to ~19.6k words, so the capture arrays
// hold LGPU_COMP3_MAX_WORDS per stage and the bundle is emitted
// into the 1 MiB BUNDLE3 host region. An optional extra-args
// argument is appended to the workload invocation (the fractal
// demo takes its render size as argv: "800 600" — the gate size;
// without it the demo renders at its 2560x1440 default).
//
// Generalizes M1's COMP: runs the named workload under the fork
// ICD with the LGPU translator active (LGPU_SIM=1 LGPU_DEBUG=1) and
// captures the translated Xlgpu word streams from the translator's
// debug dump (the F5 seam — see the M1 report), INCLUDING the
// bindless tex-slot records the translator traced (image/sampler
// handle chains to (cbuf, offset) slots). Emits the v2 bundle:
// header, VS words, FS words, then the lgpu_tex_slot_rec records
// the header's trailer fields point at. MEM builds the pinned
// descriptor tables those slots index; SH publishes handles at FS
// param qword 4+slot.
//
// Hard rule (no native fallback): a decline marker in the log, or
// a missing VS/FS word dump, fails COMP — the workload simply does
// not run through the pipeline.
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

static int parse_stage(const char *log, const char *stage,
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

// "lp_lgpu: tex slot N: image cbuf C offset 0xO" / "sampler ...".
static int parse_tex_slots(const char *log, struct lgpu_tex_slot_rec *recs,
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
  return n;
}

int main(int argc, char **argv) {
  if (argc < 4 || argc > 5) {
    fprintf(stderr, "usage: lgpu_comp3 <host_space> <scratch_dir> "
                    "<workload_dir_name> [extra_args]\n");
    return 2;
  }
  const char *extra = argc == 5 ? argv[4] : "";
  uint8_t *host = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  const char *scratch = argv[2];
  const char *wl = argv[3];

  // The workload binaries + SPVs are built by the harness into the
  // scratch dir (tests/workloads sources); run the named one there.
  char cmd[2048];
  snprintf(cmd, sizeof(cmd),
           "cd %s && "
           "VK_ICD_FILENAMES=/Local/chenpeng/mesa-lgpu-build/prefix/share/"
           "vulkan/icd.d/lvp_icd.x86_64.json "
           "LD_LIBRARY_PATH=/Local/chenpeng/lavapipe-demo/deps/llvm/lib/"
           "x86_64-unknown-linux-gnu:/Local/chenpeng/mesa-lgpu-build/prefix/"
           "lib/x86_64-linux-gnu "
           "LGPU_SIM=1 LGPU_DEBUG=1 LGPU_CAPTURE=1 ./%s comp_out.png %s "
           "> comp_stdout.txt 2> comp_stderr.txt",
           scratch, wl, extra);
  if (system(cmd) != 0) {
    fprintf(stderr, "comp3: translator harness run failed\n");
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
    fprintf(stderr, "comp3: TRANSLATION DECLINED — no fallback\n");
    return 1;
  }
  static uint32_t vs_words[LGPU_COMP3_MAX_WORDS],
                  fs_words[LGPU_COMP3_MAX_WORDS];
  uint32_t vs_ic, vs_is, vs_os, fs_ic, fs_is, fs_os;
  int nvs = parse_stage(log, "VS", vs_words, LGPU_COMP3_MAX_WORDS,
                        &vs_ic, &vs_is, &vs_os);
  int nfs = parse_stage(log, "FS", fs_words, LGPU_COMP3_MAX_WORDS,
                        &fs_ic, &fs_is, &fs_os);
  if (nvs <= 0 || nfs <= 0) {
    fprintf(stderr, "comp3: missing word dump (VS %d, FS %d) — decline?\n",
            nvs, nfs);
    return 1;
  }
  struct lgpu_tex_slot_rec recs[32];
  int nrec = parse_tex_slots(log, recs, 32);
  if (nrec < 0) {
    fprintf(stderr, "comp3: malformed tex slot records\n");
    return 1;
  }

  // The whole bundle (header + both stages + tex-slot records)
  // must fit the 1 MiB BUNDLE3 region (lgpu_m3.h sizing).
  {
    uint32_t total = sizeof(struct lgpu_bundle_hdr) +
                     (uint32_t)(nvs + nfs) * 4 +
                     (uint32_t)(nrec > 0 ? nrec : 0) * 16u;
    if (total > LGPU_BUNDLE3_SIZE) {
      fprintf(stderr, "comp3: bundle %u bytes exceeds BUNDLE3 (%u)\n",
              total, (unsigned)LGPU_BUNDLE3_SIZE);
      return 1;
    }
  }
  struct lgpu_bundle_hdr *b =
      (struct lgpu_bundle_hdr *)(host + LGPU_HOST_OFF_BUNDLE3);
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
  b->uses_textures = nrec > 0 ? 1 : 0;
  b->reserved[0] = (uint32_t)nrec;
  b->reserved[1] = b->fs_off + (uint32_t)nfs * 4;
  memcpy(host + LGPU_HOST_OFF_BUNDLE3 + b->vs_off, vs_words, nvs * 4);
  memcpy(host + LGPU_HOST_OFF_BUNDLE3 + b->fs_off, fs_words, nfs * 4);
  if (nrec > 0)
    memcpy(host + LGPU_HOST_OFF_BUNDLE3 + b->reserved[1], recs,
           (size_t)nrec * sizeof(recs[0]));
  __sync_synchronize();
  printf("comp3: bundle emitted: VS %d words, FS %d words, %u interp "
         "channels, VS in %u / out %u slots, %d tex slot records\n",
         nvs, nfs, fs_ic, vs_is, vs_os, nrec);
  return 0;
}

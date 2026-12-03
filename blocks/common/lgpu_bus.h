/* lgpu_bus.h — the unified bus-access API for the LGPU block
 * model, v2 (see docs/LGPU_Bus_Interface.md).
 *
 * Every access a hardware block process makes to modeled memory —
 * the host space, the GPU space, or the MMIO register page — goes
 * through this header. v1 replaced each block's private map_file()
 * copies and GPU(off) pointer macros with one checked accessor;
 * v2 (rulings G1–G4, 2026-12-03) removes the raw pointers:
 *
 *   - NO raw data pointers. All data movement is a transaction
 *     through the one primitive pair, lgpu_bus_read() /
 *     lgpu_bus_write(). A transfer of any length executes as a
 *     sequence of bursts of at most LGPU_BUS_MAX_BURST bytes
 *     (AXI/CHI-style; build-time parameter, default 256), each
 *     burst bounds-checked against the space and individually
 *     traced under the BUS debug flag (lgpu_log.h).
 *   - The typed helpers (lgpu_bus_rd8/16/32/64, lgpu_bus_wr8/16/32/64)
 *     and the register accessors are built on the primitives; the
 *     register page is a space like the others (REG), its
 *     transfers keeping the volatile semantics polling requires.
 *   - lgpu_bus_copy() moves data between spaces burst-by-burst
 *     through a bounded staging buffer.
 *   - lgpu_bus_range_ok() is the non-data validation query —
 *     bounds only, touches no memory — for untrusted descriptors
 *     (the Copy Engine's job ranges, whose contract is to fault
 *     the *request*, never the block).
 *   - lgpu_bus_fence() is the ordering transaction (full-barrier
 *     semantics); blocks never call __sync_synchronize directly.
 *   - lgpu_bus_window() is the ONLY pointer the bus hands out: a
 *     setup-time grant for the two compiled-code paths that cannot
 *     transact per access — (i) the TEX shell programming the JIT
 *     sampler's texture base pointers, (ii) the SH shell resolving
 *     the shader program pointer for the interpreter's fetch. No
 *     other use is permitted.
 *
 * A transaction that names an unmapped space or crosses its end
 * is a hard fault (message + abort), the codebase's style.
 *
 * Permissions follow the G1 audit: lgpu_bus_init() maps exactly
 * the spaces named in its mask, so a process physically cannot
 * touch a space it may not see; an access to an unmapped space
 * faults at the accessor. lgpu_bus_init also parses the
 * LGPU_DEBUG module flags once (see lgpu_log.h).
 *
 * Shape: header-only. The per-process mapping state lives in the
 * globals below; exactly one translation unit per binary defines
 * them by defining LGPU_BUS_GLOBALS before including this header.
 * All other TUs in the binary see them as externs.
 */
#ifndef LGPU_BUS_H
#define LGPU_BUS_H

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "lgpu_block.h"
#include "lgpu_log.h"

/* glibc global; declared here so the header does not depend on the
 * includer having defined _GNU_SOURCE. */
extern char *program_invocation_short_name;

/* Space ids: host and GPU reuse the pinned lgpu_space enum. */
#define LGPU_BUS_HOST LGPU_SPACE_HOST
#define LGPU_BUS_GPU  LGPU_SPACE_GPU
#define LGPU_BUS_REG  2
#define LGPU_BUS_NSPACES 3

/* lgpu_bus_init() mask bits. */
#define LGPU_BUS_MAP_HOST (1u << LGPU_BUS_HOST)
#define LGPU_BUS_MAP_GPU  (1u << LGPU_BUS_GPU)
#define LGPU_BUS_MAP_REG  (1u << LGPU_BUS_REG)

/* The burst limit (bytes): no single bus transaction moves more
 * than this; longer transfers execute as a burst sequence. */
#ifndef LGPU_BUS_MAX_BURST
#define LGPU_BUS_MAX_BURST 256
#endif

#ifdef LGPU_BUS_GLOBALS
uint8_t *lgpu_bus_base[LGPU_BUS_NSPACES];
size_t lgpu_bus_len[LGPU_BUS_NSPACES];
#ifndef LGPU_NO_LOG
/* Default flag state: every block module on, BUS off (the trace
 * is opt-in — see lgpu_log.h). */
unsigned lgpu_dbg_flags = LGPU_DBG_ALL & ~(1u << LGPU_DBG_BUS);
#endif
#else
extern uint8_t *lgpu_bus_base[LGPU_BUS_NSPACES];
extern size_t lgpu_bus_len[LGPU_BUS_NSPACES];
#endif

#if defined(LGPU_BUS_GLOBALS) && !defined(LGPU_NO_LOG)
/* The LGPU_DEBUG parse (lgpu_log.h): comma-separated module
 * names, case-insensitive, "all" enables everything. An unset
 * variable keeps the default flag set. This getenv is the only
 * one in the model. */
static int lgpu_bus_name_eq(const char *s, size_t n, const char *name) {
  size_t i = 0;
  while (name[i]) {
    if (i >= n) return 0;
    char a = s[i];
    if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
    if (a != name[i]) return 0;
    i++;
  }
  return i == n;
}

void lgpu_bus_parse_debug(void) {
  static const char *const names[8] =
      {"BUS", "TEX", "SH", "GEOM", "RAST", "BE", "RT", "DMA"};
  const char *env = getenv("LGPU_DEBUG");
  if (!env) return;
  unsigned flags = 0;
  const char *p = env;
  while (*p) {
    while (*p == ',' || *p == ' ' || *p == '\t') p++;
    const char *s = p;
    while (*p && *p != ',') p++;
    size_t n = (size_t)(p - s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    if (!n) continue;
    if (lgpu_bus_name_eq(s, n, "ALL")) {
      flags = LGPU_DBG_ALL;
      continue;
    }
    for (int i = 0; i < 8; i++)
      if (lgpu_bus_name_eq(s, n, names[i])) flags |= 1u << i;
  }
  lgpu_dbg_flags = flags;
}
#endif /* LGPU_BUS_GLOBALS && !LGPU_NO_LOG */

static inline size_t lgpu_bus_space_size(int space) {
  switch (space) {
    case LGPU_BUS_HOST: return LGPU_HOST_SPACE_SIZE;
    case LGPU_BUS_GPU:  return LGPU_GPU_SPACE_SIZE;
    case LGPU_BUS_REG:  return LGPU_REGFILE_SIZE;
    default:            return 0;
  }
}

static inline const char *lgpu_bus_space_name(int space) {
  switch (space) {
    case LGPU_BUS_HOST: return "host";
    case LGPU_BUS_GPU:  return "gpu";
    case LGPU_BUS_REG:  return "reg";
    default:            return "?";
  }
}

static inline void lgpu_bus_fault(const char *what, int space,
                                  uint64_t off, uint64_t len) {
  /* The (void) casts keep LGPU_NO_LOG builds warning-free: there
   * the message macro compiles away and the arguments go unused. */
  (void)what; (void)space; (void)off; (void)len;
  LGPU_ERR("lgpu_bus: %s: %s space=%s off=0x%llx len=%llu\n",
          program_invocation_short_name, what,
          lgpu_bus_space_name(space), (unsigned long long)off,
          (unsigned long long)len);
  abort();
}

/* The non-data validation query: true when the space is mapped
 * and [off, off+len) lies inside it. Touches no memory. */
static inline bool lgpu_bus_range_ok(int space, uint64_t off,
                                     uint64_t len) {
  if (space < 0 || space >= LGPU_BUS_NSPACES) return false;
  if (!lgpu_bus_base[space]) return false;
  uint64_t size = lgpu_bus_len[space];
  return off <= size && len <= size - off;
}

/* Map exactly the spaces named in mask (paths for the others are
 * ignored and may be NULL). Failure to open/map is fatal, in the
 * style of the map_file() copies this replaces. Also parses the
 * LGPU_DEBUG flags, so every block process gets them. */
static inline void lgpu_bus_init(unsigned mask, const char *host_path,
                                 const char *gpu_path,
                                 const char *reg_path) {
#ifndef LGPU_NO_LOG
  lgpu_bus_parse_debug();
#endif
  const char *paths[LGPU_BUS_NSPACES];
  paths[LGPU_BUS_HOST] = host_path;
  paths[LGPU_BUS_GPU] = gpu_path;
  paths[LGPU_BUS_REG] = reg_path;
  for (int s = 0; s < LGPU_BUS_NSPACES; s++) {
    if (!(mask & (1u << s))) continue;
    const char *path = paths[s];
    if (!path)
      lgpu_bus_fault("no path for mapped space", s, 0, 0);
    int fd = open(path, O_RDWR);
    if (fd < 0) { LGPU_PERROR(path); exit(1); }
    size_t size = lgpu_bus_space_size(s);
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { LGPU_PERROR("mmap"); exit(1); }
    close(fd);
    lgpu_bus_base[s] = (uint8_t *)p;
    lgpu_bus_len[s] = size;
  }
}

/* One burst of a transfer; the caller has range-checked the whole
 * transfer. Register-space bursts move byte-wise through a
 * volatile pointer, preserving the polling semantics of the v1
 * register accessors. */
static inline void lgpu_bus_burst(int space, uint64_t off, uint8_t *buf,
                                  uint64_t n, int is_write) {
  if (space == LGPU_BUS_REG) {
    volatile uint8_t *m =
        (volatile uint8_t *)(lgpu_bus_base[space] + off);
    if (is_write) {
      for (uint64_t i = 0; i < n; i++) m[i] = buf[i];
    } else {
      for (uint64_t i = 0; i < n; i++) buf[i] = m[i];
    }
  } else if (is_write) {
    memcpy(lgpu_bus_base[space] + off, buf, (size_t)n);
  } else {
    memcpy(buf, lgpu_bus_base[space] + off, (size_t)n);
  }
}

/* The transaction primitives. Any length executes as a sequence
 * of bursts of at most LGPU_BUS_MAX_BURST bytes; each burst is
 * traced under the BUS flag. */
static inline void lgpu_bus_read(int space, uint64_t off, void *dst,
                                 uint64_t len) {
  if (!lgpu_bus_range_ok(space, off, len))
    lgpu_bus_fault("bad read", space, off, len);
  uint8_t *p = (uint8_t *)dst;
  uint64_t rem = len;
  if (!rem)
    LGPU_LOG(BUS, "lgpu_bus: %s rd %s off=0x%llx len=0\n",
             program_invocation_short_name,
             lgpu_bus_space_name(space), (unsigned long long)off);
  while (rem) {
    uint64_t n = rem > LGPU_BUS_MAX_BURST ? LGPU_BUS_MAX_BURST : rem;
    lgpu_bus_burst(space, off, p, n, 0);
    LGPU_LOG(BUS, "lgpu_bus: %s rd %s off=0x%llx len=%llu\n",
             program_invocation_short_name,
             lgpu_bus_space_name(space), (unsigned long long)off,
             (unsigned long long)n);
    p += n;
    off += n;
    rem -= n;
  }
}

static inline void lgpu_bus_write(int space, uint64_t off,
                                  const void *src, uint64_t len) {
  if (!lgpu_bus_range_ok(space, off, len))
    lgpu_bus_fault("bad write", space, off, len);
  uint8_t *p = (uint8_t *)src;
  uint64_t rem = len;
  if (!rem)
    LGPU_LOG(BUS, "lgpu_bus: %s wr %s off=0x%llx len=0\n",
             program_invocation_short_name,
             lgpu_bus_space_name(space), (unsigned long long)off);
  while (rem) {
    uint64_t n = rem > LGPU_BUS_MAX_BURST ? LGPU_BUS_MAX_BURST : rem;
    LGPU_LOG(BUS, "lgpu_bus: %s wr %s off=0x%llx len=%llu\n",
             program_invocation_short_name,
             lgpu_bus_space_name(space), (unsigned long long)off,
             (unsigned long long)n);
    lgpu_bus_burst(space, off, p, n, 1);
    p += n;
    off += n;
    rem -= n;
  }
}

/* Typed scalar accessors, built on the primitives (a scalar is a
 * single burst). Their trace lines carry the value. */
static inline uint64_t lgpu_bus_rd(int space, uint64_t off,
                                   unsigned size) {
  uint64_t v = 0;
  if (!lgpu_bus_range_ok(space, off, size))
    lgpu_bus_fault("bad read", space, off, size);
  lgpu_bus_burst(space, off, (uint8_t *)&v, size, 0);
  LGPU_LOG(BUS, "lgpu_bus: %s rd %s off=0x%llx len=%u val=0x%llx\n",
           program_invocation_short_name, lgpu_bus_space_name(space),
           (unsigned long long)off, size, (unsigned long long)v);
  return v;
}

static inline void lgpu_bus_wr(int space, uint64_t off, uint64_t v,
                               unsigned size) {
  if (!lgpu_bus_range_ok(space, off, size))
    lgpu_bus_fault("bad write", space, off, size);
  LGPU_LOG(BUS, "lgpu_bus: %s wr %s off=0x%llx len=%u val=0x%llx\n",
           program_invocation_short_name, lgpu_bus_space_name(space),
           (unsigned long long)off, size, (unsigned long long)v);
  lgpu_bus_burst(space, off, (uint8_t *)&v, size, 1);
}

static inline uint8_t  lgpu_bus_rd8 (int space, uint64_t off) {
  return (uint8_t)lgpu_bus_rd(space, off, 1);
}
static inline uint16_t lgpu_bus_rd16(int space, uint64_t off) {
  return (uint16_t)lgpu_bus_rd(space, off, 2);
}
static inline uint32_t lgpu_bus_rd32(int space, uint64_t off) {
  return (uint32_t)lgpu_bus_rd(space, off, 4);
}
static inline uint64_t lgpu_bus_rd64(int space, uint64_t off) {
  return lgpu_bus_rd(space, off, 8);
}
static inline void lgpu_bus_wr8 (int space, uint64_t off, uint8_t v) {
  lgpu_bus_wr(space, off, v, 1);
}
static inline void lgpu_bus_wr16(int space, uint64_t off, uint16_t v) {
  lgpu_bus_wr(space, off, v, 2);
}
static inline void lgpu_bus_wr32(int space, uint64_t off, uint32_t v) {
  lgpu_bus_wr(space, off, v, 4);
}
static inline void lgpu_bus_wr64(int space, uint64_t off, uint64_t v) {
  lgpu_bus_wr(space, off, v, 8);
}

/* Space-to-space copy: burst-by-burst through a bounded staging
 * buffer. Both ranges are validated before the first burst moves.
 * (As with memcpy, overlapping ranges within one space are not a
 * supported use.) */
static inline void lgpu_bus_copy(int dst_space, uint64_t dst_off,
                                 int src_space, uint64_t src_off,
                                 uint64_t len) {
  if (!lgpu_bus_range_ok(dst_space, dst_off, len) ||
      !lgpu_bus_range_ok(src_space, src_off, len))
    lgpu_bus_fault("bad copy", src_space, src_off, len);
  uint8_t stage[LGPU_BUS_MAX_BURST];
  uint64_t done = 0;
  while (done < len) {
    uint64_t n = len - done;
    if (n > LGPU_BUS_MAX_BURST) n = LGPU_BUS_MAX_BURST;
    lgpu_bus_burst(src_space, src_off + done, stage, n, 0);
    LGPU_LOG(BUS, "lgpu_bus: %s rd %s off=0x%llx len=%llu\n",
             program_invocation_short_name,
             lgpu_bus_space_name(src_space),
             (unsigned long long)(src_off + done),
             (unsigned long long)n);
    lgpu_bus_burst(dst_space, dst_off + done, stage, n, 1);
    LGPU_LOG(BUS, "lgpu_bus: %s wr %s off=0x%llx len=%llu\n",
             program_invocation_short_name,
             lgpu_bus_space_name(dst_space),
             (unsigned long long)(dst_off + done),
             (unsigned long long)n);
    done += n;
  }
}

/* The ordering transaction: full-barrier semantics, traced under
 * the BUS flag. Blocks call this, never __sync_synchronize. */
static inline void lgpu_bus_fence(void) {
  __sync_synchronize();
  LGPU_LOG(BUS, "lgpu_bus: %s fence\n",
           program_invocation_short_name);
}

/* Register page: 32-bit registers at byte offsets, built on the
 * primitives (the REG space's bursts are volatile). Unaligned or
 * out-of-page offsets fault, as in v1. */
static inline uint32_t lgpu_bus_reg_rd(uint32_t off) {
  if (off & 3u)
    lgpu_bus_fault("bad register read", LGPU_BUS_REG, off, 4);
  return lgpu_bus_rd32(LGPU_BUS_REG, off);
}
static inline void lgpu_bus_reg_wr(uint32_t off, uint32_t v) {
  if (off & 3u)
    lgpu_bus_fault("bad register write", LGPU_BUS_REG, off, 4);
  lgpu_bus_wr32(LGPU_BUS_REG, off, v);
}

/* EXCEPTION-ONLY window grant: a checked raw pointer into a
 * space, for setup-time programming of compiled code that cannot
 * transact per access. The complete list of permitted uses:
 *   (i)  the TEX shell programming the JIT sampler's texture base
 *        pointers (tex/lgpu_tex.c);
 *   (ii) the SH shell resolving the shader program pointer for
 *        the interpreter's fetch (sh/lgpu_sh.c).
 * Any other use is a ruling violation, not a shortcut. */
static inline uint8_t *lgpu_bus_window(int space, uint64_t off,
                                       uint64_t len) {
  if (!lgpu_bus_range_ok(space, off, len))
    lgpu_bus_fault("bad window grant", space, off, len);
  return lgpu_bus_base[space] + off;
}

#endif /* LGPU_BUS_H */

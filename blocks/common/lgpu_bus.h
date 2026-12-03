/* lgpu_bus.h — the unified bus-access API for the LGPU block
 * model (see docs/LGPU_Bus_Interface.md).
 *
 * Every access a hardware block process makes to modeled memory —
 * the host space, the GPU space, or the MMIO register page — goes
 * through this header. Before it, each block process carried its
 * own map_file(), its own GPU(off) pointer macro, and raw volatile
 * register dereferences; there was no single point where an access
 * was checked, or could be observed.
 *
 * Shape: header-only. The per-process mapping state lives in the
 * globals below; exactly one translation unit per binary defines
 * them by defining LGPU_BUS_GLOBALS before including this header.
 * All other TUs in the binary see them as externs.
 *
 * Access discipline:
 *   - Structures (rings, records, tables) are reached through
 *     lgpu_bus_ptr(), which validates the space and the
 *     [off, off+len) range and returns the pointer to dereference.
 *   - Scalars go through the typed helpers (lgpu_bus_rd8/16/32/64,
 *     lgpu_bus_wr8/16/32/64) and bulk transfers through
 *     lgpu_bus_read()/lgpu_bus_write().
 *   - The register page goes through lgpu_bus_reg_rd() /
 *     lgpu_bus_reg_wr() only.
 *   - A failed check is a hard fault (message + abort), the
 *     codebase's style — EXCEPT lgpu_bus_try_ptr(), which returns
 *     NULL instead, for blocks whose contract is to fault the
 *     *request* on a bad descriptor (the Copy Engine's job error),
 *     never for a block's own structures.
 *
 * Permissions follow the G1 audit: lgpu_bus_init() maps exactly
 * the spaces named in its mask, so a process physically cannot
 * touch a space it may not see; an access to an unmapped space
 * faults at the accessor.
 *
 * Trace: with LGPU_BUS_TRACE set in the environment, every typed,
 * bulk, and register access prints one line to stderr (program,
 * space, offset, size, direction, value for scalars/registers).
 * Off by default; checked-pointer acquisitions are not traced.
 */
#ifndef LGPU_BUS_H
#define LGPU_BUS_H

#include <fcntl.h>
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

#ifdef LGPU_BUS_GLOBALS
uint8_t *lgpu_bus_base[LGPU_BUS_NSPACES];
size_t lgpu_bus_len[LGPU_BUS_NSPACES];
int lgpu_bus_trace;
#else
extern uint8_t *lgpu_bus_base[LGPU_BUS_NSPACES];
extern size_t lgpu_bus_len[LGPU_BUS_NSPACES];
extern int lgpu_bus_trace;
#endif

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
  LGPU_LOG(stderr, "lgpu_bus: %s: %s space=%s off=0x%llx len=%llu\n",
          program_invocation_short_name, what,
          lgpu_bus_space_name(space), (unsigned long long)off,
          (unsigned long long)len);
  abort();
}

/* Map exactly the spaces named in mask (paths for the others are
 * ignored and may be NULL). Failure to open/map is fatal, in the
 * style of the map_file() copies this replaces. */
static inline void lgpu_bus_init(unsigned mask, const char *host_path,
                                 const char *gpu_path,
                                 const char *reg_path) {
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
    if (fd < 0) { perror(path); exit(1); }
    size_t size = lgpu_bus_space_size(s);
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { perror("mmap"); exit(1); }
    close(fd);
    lgpu_bus_base[s] = (uint8_t *)p;
    lgpu_bus_len[s] = size;
  }
  lgpu_bus_trace = getenv("LGPU_BUS_TRACE") != NULL;
}

/* Checked pointer accessor, non-faulting form: NULL when the space
 * is unmapped or [off, off+len) leaves the space. */
static inline uint8_t *lgpu_bus_try_ptr(int space, uint64_t off,
                                        uint64_t len) {
  if (space < 0 || space >= LGPU_BUS_NSPACES) return NULL;
  uint8_t *base = lgpu_bus_base[space];
  if (!base) return NULL;
  uint64_t size = lgpu_bus_len[space];
  if (off > size || len > size - off) return NULL;
  return base + off;
}

/* Checked pointer accessor: the block's own structures go through
 * this; a bad access is a model bug and hard-faults. */
static inline uint8_t *lgpu_bus_ptr(int space, uint64_t off, uint64_t len) {
  uint8_t *p = lgpu_bus_try_ptr(space, off, len);
  if (!p) lgpu_bus_fault("bad pointer access", space, off, len);
  return p;
}

static inline void lgpu_bus_trace_xfer(int space, uint64_t off,
                                       uint64_t len, int is_write,
                                       int have_value, uint64_t value) {
  if (!lgpu_bus_trace) return;
  if (have_value)
    LGPU_LOG(stderr, "lgpu_bus: %s %s %s off=0x%llx len=%llu val=0x%llx\n",
            program_invocation_short_name, is_write ? "wr" : "rd",
            lgpu_bus_space_name(space), (unsigned long long)off,
            (unsigned long long)len, (unsigned long long)value);
  else
    LGPU_LOG(stderr, "lgpu_bus: %s %s %s off=0x%llx len=%llu\n",
            program_invocation_short_name, is_write ? "wr" : "rd",
            lgpu_bus_space_name(space), (unsigned long long)off,
            (unsigned long long)len);
}

static inline uint64_t lgpu_bus_rd(int space, uint64_t off, unsigned size) {
  uint64_t v = 0;
  memcpy(&v, lgpu_bus_ptr(space, off, size), size);
  lgpu_bus_trace_xfer(space, off, size, 0, 1, v);
  return v;
}

static inline void lgpu_bus_wr(int space, uint64_t off, uint64_t v,
                               unsigned size) {
  lgpu_bus_trace_xfer(space, off, size, 1, 1, v);
  memcpy(lgpu_bus_ptr(space, off, size), &v, size);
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

/* Bulk transfers (the memcpy form). */
static inline void lgpu_bus_read(int space, uint64_t off, void *dst,
                                 uint64_t len) {
  memcpy(dst, lgpu_bus_ptr(space, off, len), len);
  lgpu_bus_trace_xfer(space, off, len, 0, 0, 0);
}
static inline void lgpu_bus_write(int space, uint64_t off, const void *src,
                                  uint64_t len) {
  lgpu_bus_trace_xfer(space, off, len, 1, 0, 0);
  memcpy(lgpu_bus_ptr(space, off, len), src, len);
}

/* Register page: 32-bit registers at byte offsets, volatile access
 * (doorbell/status polling re-reads on every call). */
static inline uint32_t lgpu_bus_reg_rd(uint32_t off) {
  if ((off & 3u) || off + 4 > LGPU_REGFILE_SIZE)
    lgpu_bus_fault("bad register read", LGPU_BUS_REG, off, 4);
  volatile uint32_t *p =
      (volatile uint32_t *)(lgpu_bus_ptr(LGPU_BUS_REG, off, 4));
  uint32_t v = *p;
  lgpu_bus_trace_xfer(LGPU_BUS_REG, off, 4, 0, 1, v);
  return v;
}
static inline void lgpu_bus_reg_wr(uint32_t off, uint32_t v) {
  if ((off & 3u) || off + 4 > LGPU_REGFILE_SIZE)
    lgpu_bus_fault("bad register write", LGPU_BUS_REG, off, 4);
  lgpu_bus_trace_xfer(LGPU_BUS_REG, off, 4, 1, 1, v);
  volatile uint32_t *p =
      (volatile uint32_t *)(lgpu_bus_ptr(LGPU_BUS_REG, off, 4));
  *p = v;
}

#endif /* LGPU_BUS_H */

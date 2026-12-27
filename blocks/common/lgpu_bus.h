/* lgpu_bus.h — the unified bus-access API for the LGPU block
 * model, v2 (see docs/spec/top/LGPU_Bus_Interface.md).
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
 *   - lgpu_bus_atomic() is the atomic transaction (bus-atomic
 *     landing, 2026-12-05): one indivisible read-modify-write of
 *     a naturally aligned 4- or 8-byte word, GPU space only,
 *     performed by the bus itself — atomics live where the data
 *     is coherent (ISA §5.5), so the RMW is the bus's, never the
 *     issuing block's. Its write snoops exactly like a write
 *     burst (the shared lgpu_watch_snoop below).
 *   - lgpu_bus_window() is the ONLY pointer the bus hands out: a
 *     setup-time grant for the two compiled-code paths that cannot
 *     transact per access — (i) the TEX shell programming the JIT
 *     sampler's texture base pointers, (ii) the SH shell resolving
 *     the shader program pointer for the interpreter's fetch. No
 *     other use is permitted.
 *   - lgpu_bus_stream_*() is the fabric stream-tunnel API
 *     (fabric stage 1, docs/spec/top/LGPU_Fabric_Communication_Spec.md
 *     §3): fixed-type FIFO channels between block instances,
 *     bound by the firmware through the binding table
 *     (lgpu_stream.h). Tunnel records move through the
 *     fabric-private backing below, never through a modeled
 *     space, so they are not bus transactions and cannot be
 *     reached by lgpu_bus_read/write.
 *   - lgpu_bus_watch_wait() is the fabric watch unit's wait
 *     call (fabric stage 2, docs/LGPU_Fabric_Communication_
 *     Spec.md §2; shared definitions in lgpu_watch.h). The
 *     watch layer below snoops every write transaction the
 *     primitives issue — both data spaces and the register
 *     page, per burst — against the firmware-programmed watch
 *     table, and maintains the per-block pending bitmasks and
 *     wake counters in the register page. A block declares its
 *     identity once (lgpu_bus_watch_set_self) so its own
 *     writes are masked out of its own entries.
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
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "lgpu_block.h"
#include "lgpu_log.h"
#include "lgpu_stream.h"
#include "lgpu_watch.h"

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

/* Stream-layer state (fabric stage 1): the GPU backing path
 * (the fabric backing's path derives from it), the fabric
 * mapping, the last-synced TUN_COMMIT generation, the pop-any
 * arbitration cursor, and this process's resolved view of the
 * binding table. Defined once per binary, like the bus bases. */
struct lgpu_stream_view {
  uint8_t bound;
  uint32_t type;
  uint32_t depth;
  uint32_t rec_size;
};
#ifdef LGPU_BUS_GLOBALS
char lgpu_bus_gpu_path[1024];
int lgpu_stream_fd = -1;
uint8_t *lgpu_stream_fab;
uint32_t lgpu_stream_gen;
uint32_t lgpu_stream_rr_last;
struct lgpu_stream_view lgpu_stream_view[LGPU_TUN_MAX];
#else
extern char lgpu_bus_gpu_path[1024];
extern int lgpu_stream_fd;
extern uint8_t *lgpu_stream_fab;
extern uint32_t lgpu_stream_gen;
extern uint32_t lgpu_stream_rr_last;
extern struct lgpu_stream_view lgpu_stream_view[LGPU_TUN_MAX];
#endif

/* Resolve this process's tunnel view against the committed
 * binding set; defined in the LGPU_BUS_GLOBALS TU below, called
 * at the head of every stream call. */
void lgpu_stream_sync(void);

/* Watch-layer state (fabric stage 2): the last-synced
 * WATCH_COMMIT generation, whether a table generation is
 * active, this process's resolved copy of the table, and this
 * process's own block id (LGPU_WATCH_NO_SELF until a block
 * declares itself with lgpu_bus_watch_set_self() — processes
 * that never declare an identity are masked against nothing
 * and cannot wait). Defined once per binary, like the bus
 * bases. */
#define LGPU_WATCH_NO_SELF 0xFFFFFFFFu
#ifdef LGPU_BUS_GLOBALS
uint32_t lgpu_watch_gen;
uint32_t lgpu_watch_active;
uint32_t lgpu_watch_self = LGPU_WATCH_NO_SELF;
struct lgpu_watch_entry lgpu_watch_view[LGPU_WATCH_TABLE_SIZE];
#else
extern uint32_t lgpu_watch_gen;
extern uint32_t lgpu_watch_active;
extern uint32_t lgpu_watch_self;
extern struct lgpu_watch_entry lgpu_watch_view[LGPU_WATCH_TABLE_SIZE];
#endif

/* Re-resolve this process's watch-table view against the
 * committed generation; defined in the LGPU_BUS_GLOBALS TU
 * below, called at the head of the snoop and of every wait. */
void lgpu_watch_sync(void);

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
  if ((mask & LGPU_BUS_MAP_GPU) && gpu_path) {
    size_t n = strlen(gpu_path);
    if (n >= sizeof(lgpu_bus_gpu_path))
      lgpu_bus_fault("GPU path too long", LGPU_BUS_GPU, 0, n);
    memcpy(lgpu_bus_gpu_path, gpu_path, n + 1);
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

/* ------------------------------------------------ watch snoop
 * The fabric watch unit's evaluation (fabric stage 2, spec
 * §2.4), run on every write burst the primitives issue: the
 * burst's (space, range) is compared against the active watch
 * table; a write overlapping an enabled entry trips it — the
 * owner's pending bit is set and its wake counter bumped in
 * the register page (LGPU_REG_WATCH_STAT). The entry owner's
 * own writes never trip its entry (self-masking — the caller
 * identity is lgpu_watch_self). Evaluation is per burst, so a
 * long transfer trips on its first overlapping burst, exactly
 * as spec §2.4 requires of per-transaction evaluation.
 *
 * The notify registers are manipulated with raw bursts, not
 * bus transactions: they are fabric-internal state, and routing
 * them through the primitives would recurse into the snoop.
 * (The pending bitmask has several writers — any process whose
 * write trips, plus the owner clearing returned bits; the
 * read-modify-write windows are the model's usual shared-
 * memory races, and correctness never depends on a trip: the
 * backstop in lgpu_bus_watch_wait() is the guarantee, §2.6.)
 */
static inline uint32_t lgpu_watch_stat_rd(uint32_t blk, uint32_t word) {
  uint32_t v = 0;
  lgpu_bus_burst(LGPU_BUS_REG,
                 LGPU_REG_WATCH_STAT + 8 * blk + 4 * word,
                 (uint8_t *)&v, 4, 0);
  return v;
}

static inline void lgpu_watch_stat_wr(uint32_t blk, uint32_t word,
                                      uint32_t v) {
  lgpu_bus_burst(LGPU_BUS_REG,
                 LGPU_REG_WATCH_STAT + 8 * blk + 4 * word,
                 (uint8_t *)&v, 4, 1);
}

static inline void lgpu_watch_snoop(int space, uint64_t off,
                                    uint64_t len) {
  if (!len) return;
  /* A process that cannot see the register page or the GPU
   * space cannot sync the table or deliver a trip; it does not
   * participate in the watch fabric. */
  if (!lgpu_bus_base[LGPU_BUS_REG] || !lgpu_bus_base[LGPU_BUS_GPU])
    return;
  lgpu_watch_sync();
  if (!lgpu_watch_active) return;
  for (uint32_t i = 0; i < LGPU_WATCH_TABLE_SIZE; i++) {
    const struct lgpu_watch_entry *e = &lgpu_watch_view[i];
    if (!e->enable || !e->size) continue;
    if (e->space != (uint32_t)space) continue;
    if (e->owner == lgpu_watch_self) continue;  // §2.4 self-mask
    if (e->owner >= LGPU_BLK_COUNT || e->slot >= 32) continue;
    if (off >= e->base + e->size || e->base >= off + len) continue;
    uint32_t pend = lgpu_watch_stat_rd(e->owner, 0);
    lgpu_watch_stat_wr(e->owner, 0, pend | (1u << e->slot));
    uint32_t wake = lgpu_watch_stat_rd(e->owner, 1);
    lgpu_watch_stat_wr(e->owner, 1, wake + 1);
    LGPU_LOG(BUS, "lgpu_bus: %s watch trip owner=%u slot=%u %s "
             "off=0x%llx len=%llu\n",
             program_invocation_short_name, e->owner, e->slot,
             lgpu_bus_space_name(space),
             (unsigned long long)off, (unsigned long long)len);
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
    lgpu_watch_snoop(space, off, n);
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
  lgpu_watch_snoop(space, off, size);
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
    lgpu_watch_snoop(dst_space, dst_off + done, n);
    LGPU_LOG(BUS, "lgpu_bus: %s wr %s off=0x%llx len=%llu\n",
             program_invocation_short_name,
             lgpu_bus_space_name(dst_space),
             (unsigned long long)(dst_off + done),
             (unsigned long long)n);
    done += n;
  }
}

/* ------------------------------------------------ atomic RMW
 * lgpu_bus_atomic(): the bus's atomic transaction (bus-atomic
 * landing, 2026-12-05, rulings G1–G3). The ISA assigns a global
 * AMO's read-modify-write to the memory system — "atomics live
 * where the data is coherent" (ISA §5.5: global addresses
 * execute at the L2 atomic units, .gpu scope) — so the bus
 * performs the RMW itself, in one place, and returns the old
 * value; the issuing block never splits it into a read and a
 * write.
 *
 * G1: one generic primitive; the operation is an enum whose
 * values are the RISC-V A-extension funct5[6:2] codes — the
 * same decode the SH interpreter produces from the instruction
 * — so an AMO passes from decoder to bus with no remapping
 * table. G2: GPU space only; any other space faults, as do an
 * unaligned address and an out-of-range one (an AMO is a single
 * naturally aligned word, never a burst). G3: the atomic's
 * write snoops exactly like a write burst — the shared
 * lgpu_watch_snoop above, address-only trip semantics (fabric
 * W5), not a copy of it. aq/rl are not modeled, exactly as the
 * interpreter treats them today.
 *
 * The RMW is performed per-address on the shared backing with
 * host __atomic builtins: a compare-exchange loop, so every
 * operation in the set — including the min/max forms, which
 * have no fetch-op builtin — is one indivisible step. The
 * backing is a MAP_SHARED mapping, so the host atomics are
 * indivisible across the block PROCESSES sharing it, not just
 * across threads.
 */
enum lgpu_bus_atomic_op {
  LGPU_BUS_AMO_ADD  = 0x00,
  LGPU_BUS_AMO_SWAP = 0x01,
  LGPU_BUS_AMO_XOR  = 0x04,
  LGPU_BUS_AMO_OR   = 0x08,
  LGPU_BUS_AMO_AND  = 0x0C,
  LGPU_BUS_AMO_MIN  = 0x10,  /* signed */
  LGPU_BUS_AMO_MAX  = 0x14,  /* signed */
  LGPU_BUS_AMO_MINU = 0x18,
  LGPU_BUS_AMO_MAXU = 0x1C,
};

static inline uint32_t lgpu_bus_amo_apply32(uint32_t o, int op,
                                            uint32_t r) {
  switch (op) {
    case LGPU_BUS_AMO_ADD:  return o + r;
    case LGPU_BUS_AMO_SWAP: return r;
    case LGPU_BUS_AMO_XOR:  return o ^ r;
    case LGPU_BUS_AMO_OR:   return o | r;
    case LGPU_BUS_AMO_AND:  return o & r;
    case LGPU_BUS_AMO_MIN:  return (int32_t)o < (int32_t)r ? o : r;
    case LGPU_BUS_AMO_MAX:  return (int32_t)o > (int32_t)r ? o : r;
    case LGPU_BUS_AMO_MINU: return o < r ? o : r;
    case LGPU_BUS_AMO_MAXU: return o > r ? o : r;
    default:                return o;  /* unreachable: validated */
  }
}

static inline uint64_t lgpu_bus_amo_apply64(uint64_t o, int op,
                                            uint64_t r) {
  switch (op) {
    case LGPU_BUS_AMO_ADD:  return o + r;
    case LGPU_BUS_AMO_SWAP: return r;
    case LGPU_BUS_AMO_XOR:  return o ^ r;
    case LGPU_BUS_AMO_OR:   return o | r;
    case LGPU_BUS_AMO_AND:  return o & r;
    case LGPU_BUS_AMO_MIN:  return (int64_t)o < (int64_t)r ? o : r;
    case LGPU_BUS_AMO_MAX:  return (int64_t)o > (int64_t)r ? o : r;
    case LGPU_BUS_AMO_MINU: return o < r ? o : r;
    case LGPU_BUS_AMO_MAXU: return o > r ? o : r;
    default:                return o;  /* unreachable: validated */
  }
}

static inline uint64_t lgpu_bus_atomic(int space, uint64_t off,
                                       int op, unsigned width,
                                       uint64_t operand) {
  if (space != LGPU_BUS_GPU)
    lgpu_bus_fault("atomic outside GPU space", space, off, width);
  if (width != 4 && width != 8)
    lgpu_bus_fault("bad atomic width", space, off, width);
  if (off & (uint64_t)(width - 1))
    lgpu_bus_fault("unaligned atomic", space, off, width);
  if (!lgpu_bus_range_ok(space, off, width))
    lgpu_bus_fault("bad atomic", space, off, width);
  switch (op) {
    case LGPU_BUS_AMO_ADD: case LGPU_BUS_AMO_SWAP:
    case LGPU_BUS_AMO_XOR: case LGPU_BUS_AMO_OR:
    case LGPU_BUS_AMO_AND: case LGPU_BUS_AMO_MIN:
    case LGPU_BUS_AMO_MAX: case LGPU_BUS_AMO_MINU:
    case LGPU_BUS_AMO_MAXU:
      break;
    default:
      lgpu_bus_fault("bad atomic op", space, off, width);
  }
  uint64_t old;
  if (width == 4) {
    uint32_t *q = (uint32_t *)(void *)(lgpu_bus_base[space] + off);
    uint32_t o = __atomic_load_n(q, __ATOMIC_SEQ_CST);
    for (;;) {
      uint32_t n = lgpu_bus_amo_apply32(o, op, (uint32_t)operand);
      if (__atomic_compare_exchange_n(q, &o, n, false,
                                      __ATOMIC_SEQ_CST,
                                      __ATOMIC_SEQ_CST))
        break;
    }
    old = o;
  } else {
    uint64_t *q = (uint64_t *)(void *)(lgpu_bus_base[space] + off);
    uint64_t o = __atomic_load_n(q, __ATOMIC_SEQ_CST);
    for (;;) {
      uint64_t n = lgpu_bus_amo_apply64(o, op, operand);
      if (__atomic_compare_exchange_n(q, &o, n, false,
                                      __ATOMIC_SEQ_CST,
                                      __ATOMIC_SEQ_CST))
        break;
    }
    old = o;
  }
  LGPU_LOG(BUS, "lgpu_bus: %s atomic gpu off=0x%llx width=%u "
           "op=0x%x old=0x%llx\n",
           program_invocation_short_name, (unsigned long long)off,
           width, (unsigned)op, (unsigned long long)old);
  lgpu_watch_snoop(space, off, width);
  return old;
}

/* The compare-exchange transaction (Landing 1, Zacas): the CAS
 * half of the A-extension atomic set — funct5 00101 — which the
 * plain-op primitive above does not carry because it takes a
 * second operand (the comparand). Same contract as
 * lgpu_bus_atomic (G2 checks, G3 snoop): if the word at off
 * equals comparand it is replaced by operand; the old value is
 * returned either way. One indivisible host compare-exchange on
 * the shared backing, so it is atomic across the block
 * processes sharing it. */
static inline uint64_t lgpu_bus_atomic_cas(int space, uint64_t off,
                                           unsigned width,
                                           uint64_t comparand,
                                           uint64_t operand) {
  if (space != LGPU_BUS_GPU)
    lgpu_bus_fault("atomic outside GPU space", space, off, width);
  if (width != 4 && width != 8)
    lgpu_bus_fault("bad atomic width", space, off, width);
  if (off & (uint64_t)(width - 1))
    lgpu_bus_fault("unaligned atomic", space, off, width);
  if (!lgpu_bus_range_ok(space, off, width))
    lgpu_bus_fault("bad atomic", space, off, width);
  uint64_t old;
  if (width == 4) {
    uint32_t *q = (uint32_t *)(void *)(lgpu_bus_base[space] + off);
    uint32_t o = (uint32_t)comparand;
    __atomic_compare_exchange_n(q, &o, (uint32_t)operand, false,
                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    old = o;
  } else {
    uint64_t *q = (uint64_t *)(void *)(lgpu_bus_base[space] + off);
    uint64_t o = comparand;
    __atomic_compare_exchange_n(q, &o, operand, false,
                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    old = o;
  }
  LGPU_LOG(BUS, "lgpu_bus: %s atomic-cas gpu off=0x%llx width=%u "
           "old=0x%llx\n",
           program_invocation_short_name, (unsigned long long)off,
           width, (unsigned long long)old);
  lgpu_watch_snoop(space, off, width);
  return old;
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


#ifdef LGPU_BUS_GLOBALS
/* ------------------------------------------------ stream layer
 * Fabric stream tunnels (docs/spec/top/LGPU_Fabric_Communication_Spec.md
 * §3; shared definitions in lgpu_stream.h).
 *
 * The fabric backing is a file next to the GPU backing
 * ("<gpu_path>.fab"), created and mapped here on first stream
 * use — the same file-per-space pattern as the modeled spaces,
 * but fabric-private: no block can address it through the bus.
 * The binding table in GPU space (LGPU_GPU_OFF_TUNTAB) is the
 * configuration authority; LGPU_REG_TUN_COMMIT is its doorbell.
 * A process re-resolves its view whenever the commit value
 * changes (lgpu_stream_sync, at the head of every stream call):
 *
 *   - commit == 0: no set is active. If the backing still
 *     carries an older activation (a reused run directory), the
 *     first observer resets it — blocks all observe this window
 *     because the firmware commits only after they are up (the
 *     harness releases the firmware last), so the reset lands
 *     before any traffic of the new run.
 *   - commit != activated_gen: activation. On a first activation
 *     the FIFO state is already zero (fresh backing); on a
 *     rebind over live state it resets wholesale — bindings are
 *     frozen during a run and rebinds land on a quiesced system
 *     (spec §3.3), so no record can be in flight. The claim is
 *     serialized with flock so exactly one process initializes.
 *
 * FIFO discipline is the rings' SPSC discipline (head written
 * by the producer only, tail by the consumer only) over the
 * state pinned in lgpu_stream.h, so the Python supervisors can
 * drive tunnels through the backing directly.
 */
static void lgpu_stream_open(void) {
  if (lgpu_stream_fab) return;
  if (!lgpu_bus_gpu_path[0])
    lgpu_bus_fault("stream backing needs the GPU mapping",
                   LGPU_BUS_GPU, 0, 0);
  char path[sizeof(lgpu_bus_gpu_path) + 8];
  snprintf(path, sizeof(path), "%s.fab", lgpu_bus_gpu_path);
  int fd = open(path, O_RDWR | O_CREAT, 0666);
  if (fd < 0) { LGPU_PERROR(path); exit(1); }
  struct stat st;
  if (fstat(fd, &st) != 0) { LGPU_PERROR("fstat"); exit(1); }
  if (st.st_size != (off_t)LGPU_FAB_SIZE &&
      ftruncate(fd, (off_t)LGPU_FAB_SIZE) != 0) {
    LGPU_PERROR("ftruncate");
    exit(1);
  }
  void *mp = mmap(NULL, LGPU_FAB_SIZE, PROT_READ | PROT_WRITE,
                  MAP_SHARED, fd, 0);
  if (mp == MAP_FAILED) { LGPU_PERROR("mmap"); exit(1); }
  lgpu_stream_fd = fd;
  lgpu_stream_fab = (uint8_t *)mp;
}

static struct lgpu_fab_tun *lgpu_stream_fabtun(uint32_t t) {
  return (struct lgpu_fab_tun *)(void *)(lgpu_stream_fab +
      LGPU_FAB_STATE_OFF + (size_t)t * sizeof(struct lgpu_fab_tun));
}

void lgpu_stream_sync(void) {
  uint32_t commit = lgpu_bus_rd32(LGPU_BUS_REG, LGPU_REG_TUN_COMMIT);
  if (commit == lgpu_stream_gen && lgpu_stream_fab) return;
  if (commit == 0) {
    lgpu_stream_open();
    struct lgpu_fab_hdr *h =
        (struct lgpu_fab_hdr *)(void *)lgpu_stream_fab;
    if (h->magic == LGPU_FAB_MAGIC && h->activated_gen != 0) {
      flock(lgpu_stream_fd, LOCK_EX);
      if (h->activated_gen != 0) {
        memset(lgpu_stream_fab + LGPU_FAB_STATE_OFF, 0,
               LGPU_TUN_MAX * sizeof(struct lgpu_fab_tun));
        __sync_synchronize();
        h->activated_gen = 0;
      }
      flock(lgpu_stream_fd, LOCK_UN);
    }
    for (uint32_t t = 0; t < LGPU_TUN_MAX; t++)
      lgpu_stream_view[t].bound = 0;
    lgpu_stream_gen = 0;
    return;
  }
  lgpu_stream_open();
  struct lgpu_fab_hdr *h =
      (struct lgpu_fab_hdr *)(void *)lgpu_stream_fab;
  struct lgpu_tunnel_binding tab[LGPU_TUN_MAX];
  lgpu_bus_read(LGPU_BUS_GPU, LGPU_GPU_OFF_TUNTAB, tab, sizeof(tab));
  if (h->activated_gen != commit) {
    flock(lgpu_stream_fd, LOCK_EX);
    if (h->activated_gen != commit) {
      if (h->magic == LGPU_FAB_MAGIC && h->activated_gen != 0)
        memset(lgpu_stream_fab + LGPU_FAB_STATE_OFF, 0,
               LGPU_TUN_MAX * sizeof(struct lgpu_fab_tun));
      for (uint32_t t = 0; t < LGPU_TUN_MAX; t++) {
        struct lgpu_fab_tun *ft = lgpu_stream_fabtun(t);
        if (tab[t].enable && tab[t].type < LGPU_TUN_NTYPES) {
          ft->depth = tab[t].depth;
          ft->rec_size = lgpu_stream_types[tab[t].type].record_size;
        } else {
          ft->depth = 0;
          ft->rec_size = 0;
        }
      }
      __sync_synchronize();
      h->magic = LGPU_FAB_MAGIC;
      h->version = LGPU_FAB_VERSION;
      h->activated_gen = commit;
      __sync_synchronize();
    }
    flock(lgpu_stream_fd, LOCK_UN);
  }
  for (uint32_t t = 0; t < LGPU_TUN_MAX; t++) {
    struct lgpu_stream_view *v = &lgpu_stream_view[t];
    const uint64_t at = LGPU_GPU_OFF_TUNSTAT +
        (uint64_t)t * sizeof(struct lgpu_tun_stat);
    if (tab[t].enable && tab[t].type < LGPU_TUN_NTYPES) {
      v->bound = 1;
      v->type = tab[t].type;
      v->depth = tab[t].depth;
      v->rec_size = lgpu_stream_types[tab[t].type].record_size;
      lgpu_bus_wr32(LGPU_BUS_GPU,
                    at + offsetof(struct lgpu_tun_stat, type),
                    tab[t].type);
      lgpu_bus_wr32(LGPU_BUS_GPU,
                    at + offsetof(struct lgpu_tun_stat, depth),
                    tab[t].depth);
    } else {
      v->bound = 0;
      lgpu_bus_wr32(LGPU_BUS_GPU,
                    at + offsetof(struct lgpu_tun_stat, type),
                    0xFFFFFFFFu);
      lgpu_bus_wr32(LGPU_BUS_GPU,
                    at + offsetof(struct lgpu_tun_stat, depth), 0);
    }
  }
  lgpu_stream_gen = commit;
}
#endif /* LGPU_BUS_GLOBALS */

#ifdef LGPU_BUS_GLOBALS
/* ------------------------------------------------ watch layer
 * Fabric watch unit (docs/spec/top/LGPU_Fabric_Communication_Spec.md
 * §2; shared definitions in lgpu_watch.h).
 *
 * The watch table in GPU space (LGPU_GPU_OFF_WATCHTAB) is the
 * configuration authority; LGPU_REG_WATCH_COMMIT is its
 * doorbell, rung by the firmware with a fresh generation after
 * each (re)programming (spec §2.3's protocol: entries written
 * disabled, enabled as a complete set, then committed). A
 * process re-resolves its view whenever the commit value
 * changes (lgpu_watch_sync, at the head of the snoop and of
 * every wait): commit == 0 means no set is active — the window
 * before the firmware's boot commit, during which the snoop is
 * inert and waits are pure backstop.
 *
 * Unlike the stream layer there is no fabric-private state to
 * reset at activation: the notify state (pending bitmasks,
 * wake counters) lives in the register page and is NOT reset
 * on a generation change — pending bits are in the owner's
 * slot numbering and a reallocation preserves them; a stale
 * bit costs one spurious immediate return, and correctness
 * never depends on a trip (§2.6). So activation needs no
 * flock-claimed initializer: each process just re-reads the
 * table.
 */
void lgpu_watch_sync(void) {
  if (!lgpu_bus_base[LGPU_BUS_REG] || !lgpu_bus_base[LGPU_BUS_GPU]) {
    lgpu_watch_active = 0;
    return;
  }
  uint32_t commit = lgpu_bus_rd32(LGPU_BUS_REG, LGPU_REG_WATCH_COMMIT);
  if (commit == lgpu_watch_gen) return;
  if (commit == 0) {
    lgpu_watch_active = 0;
    lgpu_watch_gen = 0;
    return;
  }
  lgpu_bus_read(LGPU_BUS_GPU, LGPU_GPU_OFF_WATCHTAB, lgpu_watch_view,
                sizeof(lgpu_watch_view));
  __sync_synchronize();
  lgpu_watch_active = 1;
  lgpu_watch_gen = commit;
}
#endif /* LGPU_BUS_GLOBALS */

/* ------------------------------------------------ stream tunnels
 * The push/pop API over the fabric stream layer. A push blocks
 * while the tunnel's FIFO is full, a pop blocks while it is
 * empty (bounded sleep-retry inside the call, at the backstop
 * cadence — the process model stays poll-based until the stage-2
 * watch unit exists). The try_* forms are the non-blocking
 * variants for callers that interleave several concerns in one
 * loop and cannot hard-block on one tunnel: SH's interpreter
 * callbacks (a full TEX_REQ parks the warp instead — blocking
 * there could deadlock against TEX's response push), SH's warp
 * scheduler (it multiplexes response collection with slice
 * execution), and the TEX/RT/BE service loops (they poll their
 * residue concerns alongside). They return 1 when the transfer
 * happened, 0 when it could not (full / empty / unbound).
 *
 * pop_any arbitrates round-robin over the caller's inbound set
 * (fabric arbitration, spec §3.4): the scan starts after the
 * last-served tunnel, so no member starves. Source identity is
 * the returned tunnel id — records carry no requester field.
 * Stream transfers are traced under the BUS flag as their own
 * kind ("stream push"/"stream pop"), distinct from rd/wr lines:
 * they move no modeled-space bytes.
 */
#define LGPU_STREAM_POLL_US 100

static inline struct lgpu_fab_tun *lgpu_stream_state(uint32_t t) {
  return (struct lgpu_fab_tun *)(void *)(lgpu_stream_fab +
      LGPU_FAB_STATE_OFF + (size_t)t * sizeof(struct lgpu_fab_tun));
}

static inline uint8_t *lgpu_stream_slot(uint32_t t, uint32_t idx) {
  const struct lgpu_stream_view *v = &lgpu_stream_view[t];
  return lgpu_stream_fab + LGPU_FAB_SLOTS_OFF +
      (size_t)t * LGPU_FAB_TUN_STRIDE + (size_t)idx * v->rec_size;
}

/* One pop on an already-synced, bound tunnel; 0 when empty. */
static inline int lgpu_stream_pop_one(uint32_t tunnel, void *rec_out) {
  const struct lgpu_stream_view *v = &lgpu_stream_view[tunnel];
  struct lgpu_fab_tun *ft = lgpu_stream_state(tunnel);
  uint32_t tail = ft->tail;
  if (ft->head == tail) return 0;
  memcpy(rec_out, lgpu_stream_slot(tunnel, tail % v->depth),
         v->rec_size);
  __sync_synchronize();
  ft->tail = tail + 1;
  lgpu_bus_wr64(LGPU_BUS_GPU, LGPU_GPU_OFF_TUNSTAT +
      (uint64_t)tunnel * sizeof(struct lgpu_tun_stat) +
      offsetof(struct lgpu_tun_stat, popped), tail + 1);
  LGPU_LOG(BUS, "lgpu_bus: %s stream pop tun=%u (%s) len=%u\n",
           program_invocation_short_name, tunnel,
           lgpu_stream_types[v->type].name, v->rec_size);
  return 1;
}

static inline int lgpu_bus_stream_try_push(uint32_t tunnel,
                                           const void *rec) {
  lgpu_stream_sync();
  if (tunnel >= LGPU_TUN_MAX || !lgpu_stream_view[tunnel].bound)
    return 0;
  const struct lgpu_stream_view *v = &lgpu_stream_view[tunnel];
  struct lgpu_fab_tun *ft = lgpu_stream_state(tunnel);
  uint32_t head = ft->head;
  if (head - ft->tail >= v->depth) return 0;
  memcpy(lgpu_stream_slot(tunnel, head % v->depth), rec, v->rec_size);
  __sync_synchronize();
  ft->head = head + 1;
  lgpu_bus_wr64(LGPU_BUS_GPU, LGPU_GPU_OFF_TUNSTAT +
      (uint64_t)tunnel * sizeof(struct lgpu_tun_stat) +
      offsetof(struct lgpu_tun_stat, pushed), head + 1);
  LGPU_LOG(BUS, "lgpu_bus: %s stream push tun=%u (%s) len=%u\n",
           program_invocation_short_name, tunnel,
           lgpu_stream_types[v->type].name, v->rec_size);
  return 1;
}

static inline int lgpu_bus_stream_try_pop(uint32_t tunnel,
                                          void *rec_out) {
  lgpu_stream_sync();
  if (tunnel >= LGPU_TUN_MAX || !lgpu_stream_view[tunnel].bound)
    return 0;
  return lgpu_stream_pop_one(tunnel, rec_out);
}

static inline int lgpu_bus_stream_try_pop_any(const uint32_t *tunnels,
                                              uint32_t n, void *rec_out,
                                              uint32_t *which) {
  lgpu_stream_sync();
  if (!n) return 0;
  uint32_t start = 0;
  for (uint32_t i = 0; i < n; i++)
    if (tunnels[i] == lgpu_stream_rr_last) { start = i + 1; break; }
  for (uint32_t k = 0; k < n; k++) {
    uint32_t t = tunnels[(start + k) % n];
    if (t >= LGPU_TUN_MAX || !lgpu_stream_view[t].bound) continue;
    if (lgpu_stream_pop_one(t, rec_out)) {
      lgpu_stream_rr_last = t;
      *which = t;
      return 1;
    }
  }
  return 0;
}

static inline void lgpu_bus_stream_push(uint32_t tunnel,
                                        const void *rec) {
  while (!lgpu_bus_stream_try_push(tunnel, rec))
    usleep(LGPU_STREAM_POLL_US);
}

static inline void lgpu_bus_stream_pop(uint32_t tunnel, void *rec_out) {
  while (!lgpu_bus_stream_try_pop(tunnel, rec_out))
    usleep(LGPU_STREAM_POLL_US);
}

static inline uint32_t lgpu_bus_stream_pop_any(const uint32_t *tunnels,
                                               uint32_t n,
                                               void *rec_out) {
  uint32_t which = 0;
  while (!lgpu_bus_stream_try_pop_any(tunnels, n, rec_out, &which))
    usleep(LGPU_STREAM_POLL_US);
  return which;
}

/* ------------------------------------------------ watch unit
 * The watch wait (spec §2.5). A block declares its identity
 * once, after lgpu_bus_init():
 *
 *   lgpu_bus_watch_set_self(LGPU_BLK_GEOM);
 *
 * so the snoop masks its own writes out of its own entries
 * and the wait knows whose notify registers are its own.
 *
 * lgpu_bus_watch_wait(interest_mask) — interest_mask in the
 * caller's local slot numbering — returns the bitmask of
 * interested entries that have tripped, clearing exactly
 * those pending bits (implicit clear); events already pending
 * return immediately. Otherwise the call suspends on the
 * block's wake counter: the counter is snapshotted before the
 * first sleep, and any trip — the counter changing — ends the
 * suspension and re-reads the pending mask, so a trip landing
 * between the check and the sleep cannot be slept through
 * (the process model implements the suspension as a bounded
 * sleep-retry keyed on the counter value; the contract is the
 * return semantics). Trips outside the interest mask set
 * their pending bits but do not end the wait early in effect:
 * the re-check finds no interested bit and the wait resumes
 * until the backstop. A return of 0 is backstop expiry
 * (LGPU_WATCH_BACKSTOP_US): no event — the caller re-checks
 * its state through the bus and waits again. An interest mask
 * of 0 is the pure backstop form, for waits whose producer is
 * outside the snoop domain (DMA's job ring, §2.7).
 */
#define LGPU_WATCH_POLL_US 50

static inline void lgpu_bus_watch_set_self(uint32_t blk) {
  lgpu_watch_self = blk;
}

static inline uint64_t lgpu_watch_now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000ull +
         (uint64_t)ts.tv_nsec / 1000ull;
}

static inline uint32_t lgpu_bus_watch_wait(uint32_t interest_mask) {
  lgpu_watch_sync();
  if (lgpu_watch_self == LGPU_WATCH_NO_SELF ||
      !lgpu_bus_base[LGPU_BUS_REG]) {
    /* No identity (or no register page): nothing can be
     * delivered to this process — the pure backstop form. */
    usleep(LGPU_WATCH_BACKSTOP_US);
    return 0;
  }
  const uint32_t self = lgpu_watch_self;
  const uint64_t t0 = lgpu_watch_now_us();
  uint32_t wake0 = lgpu_watch_stat_rd(self, 1);
  for (;;) {
    uint32_t hits = lgpu_watch_stat_rd(self, 0) & interest_mask;
    if (hits) {
      /* Implicit clear of exactly the returned bits (§2.5),
       * re-read first so a bit tripped in the meantime and
       * not being returned survives. */
      uint32_t cur = lgpu_watch_stat_rd(self, 0);
      lgpu_watch_stat_wr(self, 0, cur & ~hits);
      return hits;
    }
    if (lgpu_watch_now_us() - t0 >= LGPU_WATCH_BACKSTOP_US)
      return 0;
    uint32_t wake = lgpu_watch_stat_rd(self, 1);
    if (wake != wake0) {
      /* A trip landed (interested or not): re-check the
       * pending mask at the head of the loop. */
      wake0 = wake;
      continue;
    }
    usleep(LGPU_WATCH_POLL_US);
  }
}

#endif /* LGPU_BUS_H */


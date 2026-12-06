// bus_atomic_test.c — directed test for lgpu_bus_atomic(), the
// bus's atomic transaction (bus-atomic landing, 2026-12-05,
// rulings G1–G3). Stands up scratch host/GPU/register backings
// and checks, against the bus API exactly as the blocks use it:
//
//   (i)   every operation x width against a sequential
//         reference, including the returned old values;
//   (ii)  multi-PROCESS concurrency: several processes hammer
//         atomic adds on one word through their own mappings of
//         the shared backing — the final value must be exact
//         and the multiset of returned old values must be
//         exactly the sequential set (no duplicates, no gaps),
//         which is the cross-process indivisibility the design
//         requires (blocks are separate processes);
//   (iii) the G3 snoop is LIVE: a watch entry programmed on a
//         word trips — owner's pending bit set, wake counter
//         bumped — when an atomic (not just a plain write)
//         modifies it;
//   (iv)  a HOST-space atomic faults (G2: GPU space only), as
//         does an unaligned GPU-space atomic.
//
// Exit 0 = all parts pass; a failure prints FAIL and exits 1
// (a faulted child in (iv) is the expected outcome there).
// Run via run_bus_atomic_test.sh.

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define LGPU_BUS_GLOBALS
#include "lgpu_bus.h"

static int failures;

#define CHECK(cond, ...)                          \
  do {                                            \
    if (!(cond)) {                                \
      printf("FAIL: " __VA_ARGS__);               \
      putchar('\n');                              \
      failures++;                                 \
    }                                             \
  } while (0)

/* The test's own sequential reference (independent of the bus
 * header's apply helpers). */
static uint64_t ref_apply(uint64_t o, int op, uint64_t r,
                          unsigned width) {
  if (width == 4) {
    const uint32_t o32 = (uint32_t)o, r32 = (uint32_t)r;
    uint32_t n32 = o32;
    switch (op) {
    case LGPU_BUS_AMO_ADD:  n32 = o32 + r32; break;
    case LGPU_BUS_AMO_SWAP: n32 = r32; break;
    case LGPU_BUS_AMO_XOR:  n32 = o32 ^ r32; break;
    case LGPU_BUS_AMO_OR:   n32 = o32 | r32; break;
    case LGPU_BUS_AMO_AND:  n32 = o32 & r32; break;
    case LGPU_BUS_AMO_MIN:  n32 = (int32_t)o32 < (int32_t)r32 ? o32 : r32; break;
    case LGPU_BUS_AMO_MAX:  n32 = (int32_t)o32 > (int32_t)r32 ? o32 : r32; break;
    case LGPU_BUS_AMO_MINU: n32 = o32 < r32 ? o32 : r32; break;
    case LGPU_BUS_AMO_MAXU: n32 = o32 > r32 ? o32 : r32; break;
    }
    return n32;
  }
  uint64_t nv = o;
  switch (op) {
  case LGPU_BUS_AMO_ADD:  nv = o + r; break;
  case LGPU_BUS_AMO_SWAP: nv = r; break;
  case LGPU_BUS_AMO_XOR:  nv = o ^ r; break;
  case LGPU_BUS_AMO_OR:   nv = o | r; break;
  case LGPU_BUS_AMO_AND:  nv = o & r; break;
  case LGPU_BUS_AMO_MIN:  nv = (int64_t)o < (int64_t)r ? o : r; break;
  case LGPU_BUS_AMO_MAX:  nv = (int64_t)o > (int64_t)r ? o : r; break;
  case LGPU_BUS_AMO_MINU: nv = o < r ? o : r; break;
  case LGPU_BUS_AMO_MAXU: nv = o > r ? o : r; break;
  }
  return nv;
}

static const int kOps[] = {
  LGPU_BUS_AMO_ADD, LGPU_BUS_AMO_SWAP, LGPU_BUS_AMO_XOR,
  LGPU_BUS_AMO_OR, LGPU_BUS_AMO_AND, LGPU_BUS_AMO_MIN,
  LGPU_BUS_AMO_MAX, LGPU_BUS_AMO_MINU, LGPU_BUS_AMO_MAXU,
};
#define NOPS (sizeof(kOps) / sizeof(kOps[0]))

#define OFF_A    0x100000ull  /* 64-bit hammer word */
#define OFF_B    0x100080ull  /* 32-bit hammer word */
#define OFF_SEQ  0x100100ull  /* sequential-test word */
#define OFF_WATCH 0x100200ull /* watched word */

static void make_backing(const char *path, uint64_t size) {
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
  if (fd < 0 || ftruncate(fd, (off_t)size) != 0) {
    perror("backing");
    exit(1);
  }
  close(fd);
}

/* ---------------------------------------------------------- (i) */
static void part_sequential(void) {
  static const uint64_t pairs64[][2] = {
    {0, 0}, {5, 3}, {3, 5}, {100, 250},
    {0xFFFFFFFFFFFFFFFFull, 1},
    {0x8000000000000000ull, 0x7FFFFFFFFFFFFFFFull},
    {0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull},
    {42, 42},
    {0xDEADBEEFCAFEBABEull, 0x1234567890ABCDEFull},
  };
  static const uint64_t pairs32[][2] = {
    {0, 0}, {5, 3}, {3, 5},
    {0xFFFFFFFFull, 1},
    {0x80000000ull, 0x7FFFFFFFull},
    {0x7FFFFFFFull, 0x80000000ull},
    {0xDEADBEEFull, 0x12345678ull},
  };
  unsigned checks = 0;
  for (unsigned oi = 0; oi < NOPS; oi++) {
    const int op = kOps[oi];
    for (unsigned pi = 0;
         pi < sizeof(pairs64) / sizeof(pairs64[0]); pi++) {
      const uint64_t init = pairs64[pi][0], operand = pairs64[pi][1];
      lgpu_bus_wr64(LGPU_BUS_GPU, OFF_SEQ, init);
      const uint64_t old =
          lgpu_bus_atomic(LGPU_BUS_GPU, OFF_SEQ, op, 8, operand);
      const uint64_t now = lgpu_bus_rd64(LGPU_BUS_GPU, OFF_SEQ);
      CHECK(old == init,
            "(i) w8 op=0x%x init=0x%llx: old=0x%llx", op,
            (unsigned long long)init, (unsigned long long)old);
      CHECK(now == ref_apply(init, op, operand, 8),
            "(i) w8 op=0x%x init=0x%llx opnd=0x%llx: now=0x%llx "
            "want=0x%llx",
            op, (unsigned long long)init,
            (unsigned long long)operand, (unsigned long long)now,
            (unsigned long long)ref_apply(init, op, operand, 8));
      checks += 2;
    }
    for (unsigned pi = 0;
         pi < sizeof(pairs32) / sizeof(pairs32[0]); pi++) {
      const uint64_t init = pairs32[pi][0], operand = pairs32[pi][1];
      /* Sentinel in the upper half: a width-4 atomic must not
       * touch it. */
      lgpu_bus_wr64(LGPU_BUS_GPU, OFF_SEQ,
                    0xA5A5A5A500000000ull | init);
      const uint64_t old =
          lgpu_bus_atomic(LGPU_BUS_GPU, OFF_SEQ, op, 4, operand);
      const uint64_t now = lgpu_bus_rd64(LGPU_BUS_GPU, OFF_SEQ);
      CHECK(old == init,
            "(i) w4 op=0x%x init=0x%llx: old=0x%llx", op,
            (unsigned long long)init, (unsigned long long)old);
      CHECK(now ==
                (0xA5A5A5A500000000ull |
                 ref_apply(init, op, operand, 4)),
            "(i) w4 op=0x%x init=0x%llx opnd=0x%llx: now=0x%llx",
            op, (unsigned long long)init,
            (unsigned long long)operand, (unsigned long long)now);
      checks += 2;
    }
  }
  printf("part (i) sequential: %u checks, %s\n", checks,
         failures ? "FAILURES" : "ok");
}

/* --------------------------------------------------------- (ii) */
#define NPROC 8
#define K64 20000
#define K32 5000

static int cmp_u64(const void *a, const void *b) {
  const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}
static int cmp_u32(const void *a, const void *b) {
  const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
  return (x > y) - (x < y);
}

static void hammer_child(const char *dir, int idx) {
  uint64_t *olds64 = malloc(K64 * sizeof(uint64_t));
  uint32_t *olds32 = malloc(K32 * sizeof(uint32_t));
  if (!olds64 || !olds32) _exit(2);
  for (int i = 0; i < K64; i++)
    olds64[i] = lgpu_bus_atomic(LGPU_BUS_GPU, OFF_A,
                                LGPU_BUS_AMO_ADD, 8, 1);
  for (int i = 0; i < K32; i++)
    olds32[i] = (uint32_t)lgpu_bus_atomic(LGPU_BUS_GPU, OFF_B,
                                          LGPU_BUS_AMO_ADD, 4, 1);
  char path[512];
  snprintf(path, sizeof(path), "%s/child-%d.bin", dir, idx);
  FILE *f = fopen(path, "wb");
  if (!f) _exit(2);
  fwrite(olds64, sizeof(uint64_t), K64, f);
  fwrite(olds32, sizeof(uint32_t), K32, f);
  fclose(f);
  _exit(0);
}

static void part_concurrent(const char *dir) {
  lgpu_bus_wr64(LGPU_BUS_GPU, OFF_A, 0);
  lgpu_bus_wr64(LGPU_BUS_GPU, OFF_B, 0);
  pid_t kids[NPROC];
  for (int i = 0; i < NPROC; i++) {
    kids[i] = fork();
    if (kids[i] == 0) hammer_child(dir, i);
    if (kids[i] < 0) { perror("fork"); exit(1); }
  }
  for (int i = 0; i < NPROC; i++) {
    int st;
    waitpid(kids[i], &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "(ii) child %d status=0x%x", i, st);
  }
  const uint64_t fin64 = lgpu_bus_rd64(LGPU_BUS_GPU, OFF_A);
  const uint32_t fin32 = lgpu_bus_rd32(LGPU_BUS_GPU, OFF_B);
  CHECK(fin64 == (uint64_t)NPROC * K64,
        "(ii) 64-bit final=%llu want=%d",
        (unsigned long long)fin64, NPROC * K64);
  CHECK(fin32 == (uint32_t)NPROC * K32,
        "(ii) 32-bit final=%u want=%d", fin32, NPROC * K32);

  const int tot64 = NPROC * K64, tot32 = NPROC * K32;
  uint64_t *all64 = malloc((size_t)tot64 * sizeof(uint64_t));
  uint32_t *all32 = malloc((size_t)tot32 * sizeof(uint32_t));
  for (int i = 0; i < NPROC; i++) {
    char path[512];
    snprintf(path, sizeof(path), "%s/child-%d.bin", dir, i);
    FILE *f = fopen(path, "rb");
    if (!f) { CHECK(0, "(ii) missing %s", path); continue; }
    if (fread(all64 + (size_t)i * K64, sizeof(uint64_t), K64, f) !=
            (size_t)K64 ||
        fread(all32 + (size_t)i * K32, sizeof(uint32_t), K32, f) !=
            (size_t)K32)
      CHECK(0, "(ii) short read %s", path);
    fclose(f);
  }
  qsort(all64, (size_t)tot64, sizeof(uint64_t), cmp_u64);
  qsort(all32, (size_t)tot32, sizeof(uint32_t), cmp_u32);
  int bad64 = 0, bad32 = 0;
  for (int i = 0; i < tot64; i++)
    if (all64[i] != (uint64_t)i) bad64++;
  for (int i = 0; i < tot32; i++)
    if (all32[i] != (uint32_t)i) bad32++;
  CHECK(bad64 == 0,
        "(ii) 64-bit old-value multiset: %d of %d out of place "
        "(duplicates/gaps = lost or repeated RMWs)",
        bad64, tot64);
  CHECK(bad32 == 0,
        "(ii) 32-bit old-value multiset: %d of %d out of place",
        bad32, tot32);
  printf("part (ii) concurrent: %d processes x (%d + %d) adds, "
         "finals %llu / %u, old-value multisets %s\n",
         NPROC, K64, K32, (unsigned long long)fin64, fin32,
         (bad64 || bad32) ? "MISMATCH" : "exact");
  free(all64);
  free(all32);
}

/* -------------------------------------------------------- (iii) */
static void part_watch(void) {
  const uint32_t owner = LGPU_BLK_SH, slot = 0;
  const uint64_t stat = LGPU_REG_WATCH_STAT + 8ull * owner;

  struct lgpu_watch_entry e;
  memset(&e, 0, sizeof(e));
  e.owner = owner;
  e.slot = slot;
  e.space = LGPU_WATCH_SPACE_GPU;
  e.enable = 1;
  e.base = OFF_WATCH;
  e.size = 8;
  /* Program while no generation is committed (snoop inert),
   * preset the watched word, then commit generation 1. */
  lgpu_bus_write(LGPU_BUS_GPU, LGPU_GPU_OFF_WATCHTAB, &e,
                 sizeof(e));
  lgpu_bus_wr64(LGPU_BUS_GPU, OFF_WATCH, 7);
  lgpu_bus_reg_wr(LGPU_REG_WATCH_COMMIT, 1);
  /* Zero the owner's notify state (register writes do not trip
   * a GPU-space entry). */
  lgpu_bus_reg_wr((uint32_t)stat, 0);
  lgpu_bus_reg_wr((uint32_t)stat + 4, 0);

  uint32_t pend = lgpu_bus_rd32(LGPU_BUS_REG, (uint32_t)stat);
  uint32_t wake = lgpu_bus_rd32(LGPU_BUS_REG, (uint32_t)stat + 4);
  CHECK(pend == 0 && wake == 0,
        "(iii) pre-atomic stat pend=0x%x wake=%u", pend, wake);

  const uint64_t old = lgpu_bus_atomic(LGPU_BUS_GPU, OFF_WATCH,
                                       LGPU_BUS_AMO_ADD, 8, 1);
  CHECK(old == 7, "(iii) atomic old=%llu want 7",
        (unsigned long long)old);
  pend = lgpu_bus_rd32(LGPU_BUS_REG, (uint32_t)stat);
  wake = lgpu_bus_rd32(LGPU_BUS_REG, (uint32_t)stat + 4);
  CHECK(pend == (1u << slot),
        "(iii) after atomic: pend=0x%x want 0x%x", pend, 1u << slot);
  CHECK(wake == 1, "(iii) after atomic: wake=%u want 1", wake);

  /* An atomic on an unwatched word must not move the counters. */
  lgpu_bus_atomic(LGPU_BUS_GPU, OFF_A, LGPU_BUS_AMO_ADD, 8, 1);
  wake = lgpu_bus_rd32(LGPU_BUS_REG, (uint32_t)stat + 4);
  CHECK(wake == 1, "(iii) after unwatched atomic: wake=%u want 1",
        wake);

  /* Control: a plain write trips through the same evaluator. */
  lgpu_bus_wr64(LGPU_BUS_GPU, OFF_WATCH, 100);
  wake = lgpu_bus_rd32(LGPU_BUS_REG, (uint32_t)stat + 4);
  CHECK(wake == 2, "(iii) after plain write: wake=%u want 2",
        wake);
  printf("part (iii) watch snoop: pending/wake moved on atomic "
         "(wake 0 -> 1; plain-write control -> 2): %s\n",
         failures ? "see FAILs" : "ok");
}

/* --------------------------------------------------------- (iv) */
static int child_faults(int space, uint64_t off, unsigned width) {
  pid_t pid = fork();
  if (pid == 0) {
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) dup2(devnull, 2);
    (void)lgpu_bus_atomic(space, off, LGPU_BUS_AMO_ADD, width, 1);
    _exit(42);  /* reached only if the call did NOT fault */
  }
  int st;
  waitpid(pid, &st, 0);
  return WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT;
}

static void part_faults(void) {
  CHECK(child_faults(LGPU_BUS_HOST, 0x1000, 8),
        "(iv) HOST-space atomic did not abort");
  CHECK(child_faults(LGPU_BUS_GPU, OFF_SEQ + 4, 8),
        "(iv) unaligned GPU atomic did not abort");
  printf("part (iv) faults: HOST-space and unaligned atomics "
         "abort in a child: %s\n",
         failures ? "see FAILs" : "ok");
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <scratch-dir>\n", argv[0]);
    return 2;
  }
  const char *dir = argv[1];
  char host[512], gpu[512], reg[512];
  snprintf(host, sizeof(host), "%s/host.bin", dir);
  snprintf(gpu, sizeof(gpu), "%s/gpu.bin", dir);
  snprintf(reg, sizeof(reg), "%s/reg.bin", dir);
  make_backing(host, LGPU_HOST_SPACE_SIZE);
  make_backing(gpu, LGPU_GPU_SPACE_SIZE);
  make_backing(reg, LGPU_REGFILE_SIZE);
  lgpu_bus_init(LGPU_BUS_MAP_HOST | LGPU_BUS_MAP_GPU |
                    LGPU_BUS_MAP_REG,
                host, gpu, reg);

  part_sequential();
  part_concurrent(dir);
  part_watch();
  part_faults();

  if (failures) {
    printf("BUS-ATOMIC TEST FAIL (%d failures)\n", failures);
    return 1;
  }
  printf("BUS-ATOMIC TEST PASS\n");
  return 0;
}

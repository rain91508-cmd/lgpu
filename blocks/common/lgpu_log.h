/* lgpu_log.h — the HW block logging channel, bus API v2 form
 * (rulings G3/G4, 2026-12-03).
 *
 * LGPU_LOG(MODULE, fmt, ...) is the diagnostic channel: it writes
 * to stderr only when MODULE's debug flag is enabled. MODULE is
 * one of BUS, TEX, SH, GEOM, RAST, BE, RT, DMA. The enabled set is
 * parsed once from the LGPU_DEBUG environment variable
 * (comma-separated module names, case-insensitive; "all" enables
 * every module) by lgpu_bus_parse_debug(), which lgpu_bus_init()
 * invokes — that getenv is the only one in the model. The default
 * state, when LGPU_DEBUG is unset, is every block module enabled
 * and BUS disabled: the blocks' ready/info lines were
 * unconditional in the v1 model and are part of its observable
 * behavior, so v2 keeps them visible unless the operator opts
 * into gem5-style selectivity — while the bus transaction trace
 * is firehose-class (one line per transaction) and stays opt-in,
 * as it was under v1's LGPU_BUS_TRACE.
 *
 * LGPU_ERR(fmt, ...) is the always-on sibling for hard errors and
 * usage lines: visible in every normal build regardless of flags.
 * LGPU_PERROR(msg) wraps perror for OS-error reports.
 * LGPU_AUDIT(stream, ...) is the non-gated form for observability
 * streams that are not stderr diagnostics (the DMA audit log,
 * whose writes the harness reads back).
 *
 * A formal-equivalence-checking build defines LGPU_NO_LOG: every
 * macro above compiles away, the resulting objects link no stdio
 * logging at all, and the flag parse — including its getenv — is
 * compiled out with them.
 */
#ifndef LGPU_LOG_H
#define LGPU_LOG_H

#ifdef LGPU_NO_LOG

#define LGPU_LOG(MODULE, ...) ((void)0)
#define LGPU_ERR(...) ((void)0)
#define LGPU_PERROR(msg) ((void)0)
#define LGPU_AUDIT(stream, ...) ((void)0)

#else

#include <stdio.h>

/* Module flag bits (the LGPU_DBG_<MODULE> token LGPU_LOG builds
 * from its MODULE argument). */
#define LGPU_DBG_BUS  0
#define LGPU_DBG_TEX  1
#define LGPU_DBG_SH   2
#define LGPU_DBG_GEOM 3
#define LGPU_DBG_RAST 4
#define LGPU_DBG_BE   5
#define LGPU_DBG_RT   6
#define LGPU_DBG_DMA  7
#define LGPU_DBG_ALL  0xFFu

/* The enabled-flag set. Defined in lgpu_bus.h's LGPU_BUS_GLOBALS
 * block, initialized to every module except BUS (see the
 * default-state note above) and overridden by the LGPU_DEBUG
 * parse in lgpu_bus_init when the variable is set. */
extern unsigned lgpu_dbg_flags;

/* Parse LGPU_DEBUG once; defined in lgpu_bus.h, called from
 * lgpu_bus_init. */
void lgpu_bus_parse_debug(void);

#define LGPU_LOG(MODULE, ...)                                             \
  do {                                                                    \
    if (lgpu_dbg_flags & (1u << LGPU_DBG_##MODULE))                       \
      fprintf(stderr, __VA_ARGS__);                                       \
  } while (0)

#define LGPU_ERR(...) fprintf(stderr, __VA_ARGS__)
#define LGPU_PERROR(msg) perror(msg)
#define LGPU_AUDIT(stream, ...) fprintf(stream, __VA_ARGS__)

#endif /* LGPU_NO_LOG */

#endif /* LGPU_LOG_H */

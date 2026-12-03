/* lgpu_log.h — the HW block logging channel.
 *
 * LGPU_LOG is the ONLY logging channel in the HW blocks. A
 * formal-equivalence-checking build defines LGPU_NO_LOG, in which
 * case every logging call is excluded and the resulting objects
 * link no stdio logging at all. In a normal build, LGPU_LOG is
 * exactly fprintf with the caller's stream and arguments.
 */
#ifndef LGPU_LOG_H
#define LGPU_LOG_H

#ifdef LGPU_NO_LOG
#define LGPU_LOG(stream, ...) ((void)0)
#else
#include <stdio.h>
#define LGPU_LOG(stream, ...) fprintf(stream, __VA_ARGS__)
#endif

#endif /* LGPU_LOG_H */

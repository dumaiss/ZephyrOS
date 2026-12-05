/**
 * stream.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_STREAM_H
#define KOS_SDK_STREAM_H

#include "kos/types.h"
#include "kos/errno.h"
#include "klibc/stdio.h"

/**
 * Caller-owned snapshot of refill count,min/max/integer mean in TIMER25.6us
 * counts. Counts/sum can wrap and failed timestamps can distort samples; no
 * timing bound follows from observed maxima.
 */
struct kos_stream_stats {
	unsigned int refills;   /* refills measured */
	uint32_t min;           /* fastest refill */
	uint32_t max;           /* slowest refill */
	uint32_t mean;          /* sum / refills */
};

/**
 * Caller-owned pure planning input:rate bytes/sec,period/mean/worst TIMER
 * counts,chunk bytes,safety factor(0=>2). Nonzero rate/period/chunk/mean
 * required; representative measurements and arithmetic-range bounds are caller
 * policy.
 */
struct kos_stream_need {
	unsigned long rate;
	unsigned int period;
	unsigned int chunk;
	unsigned int mean;
	unsigned int worst;
	unsigned int safety;
};

/**
 * Caller-owned integer estimate:millibytes-per-period,clamped16bit refill
 * ticks,chunk-rounded prefetch,startupms,16bit utilisation and
 * feasible(utilisation<50). Arithmetic can wrap/narrow; fields are heuristic
 * estimates, not guaranteed schedulability or lossless buffering.
 */
struct kos_stream_plan {
	unsigned long bytes_per_tick_millis;
	unsigned int ticks_per_refill;
	unsigned long prefetch;
	unsigned long startup_ms;
	unsigned int utilisation_pct;
	unsigned char feasible;
};

/**
 * Require live accessible stream and timer>=0, else EINVAL. Store borrowed
 * timer handle (0 disables) and reset measurement counters. No validation of
 * handle type/liveness or clock ownership.
 */
int fmeasure(FILE *stream, int timer);

/**
 * Require live stream/nonnull writable stats, else EINVAL. No refills returns
 * ENOENT without output; otherwise copy counters/min/max and integer sum/count
 * mean. Counters may wrap; clock read failures can distort samples.
 */
int fstats(FILE *stream, struct kos_stream_stats *stats);

/**
 * Require nonnull need/plan and nonzero rate/period/chunk/mean, else EINVAL
 * without output. Compute integer millibytes-per-period, clamped refill ticks,
 * chunk-rounded prefetch, utilisation and startup estimate; safety0 selects2.
 * Products wrap modulo32bits, utilisation narrows16bits, feasible is ONLY
 * utilisation<50 heuristic. Not a starvation/timing proof; caller supplies
 * representative measured values.
 */
int stream_plan(const struct kos_stream_need *need,
		struct kos_stream_plan *plan);

#endif /* KOS_SDK_STREAM_H */

/**
 * stream.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "stdio_internal.h"

/**
 * Shift/add unsigned32 value times unsigned16 factor, modulo2^32. No32-bit
 * multiply helper or shared state; factor consumed until zero, at
 * most16iterations.
 */
static unsigned long mul16(unsigned long value, unsigned int factor)
{
	unsigned long result = 0ul;

	while (factor != 0u) {
		if ((factor & 1u) != 0u) {
			result += value;
		}
		value <<= 1;
		factor >>= 1;
	}
	return result;
}

/**
 *  Require live accessible stream and timer>=0, else EINVAL.
 * @see user/sdk/include/kos/stream.h for caller contract.
 */
int fmeasure(FILE *stream, int timer)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);

	if (s == (struct kos_stream *)0 || timer < 0) {
		return -KOS_EINVAL;
	}
	s->timer = timer;
	s->refill_count = 0u;
	s->refill_min = 0u;
	s->refill_max = 0u;
	s->refill_sum = 0u;
	return 0;
}

/**
 *  Require live stream/nonnull writable stats, else EINVAL.
 * @see user/sdk/include/kos/stream.h for caller contract.
 */
int fstats(FILE *stream, struct kos_stream_stats *stats)
{
	struct kos_stream *s = KOS_STREAM_SLOT(stream);

	if (s == (struct kos_stream *)0 ||
	    stats == (struct kos_stream_stats *)0) {
		return -KOS_EINVAL;
	}
	if (s->refill_count == 0u) {
		return -KOS_ENOENT;
	}
	stats->refills = s->refill_count;
	stats->min = s->refill_min;
	stats->max = s->refill_max;
	stats->mean = s->refill_sum / s->refill_count;
	return 0;
}

/**
 *  Require nonnull need/plan and nonzero rate/period/chunk/mean, else EINVAL
 * without output.
 * @see user/sdk/include/kos/stream.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Validate pointers and required rates/durations before writing plan.
 * 2. Choose default safety and scale millibytes; arithmetic is modulo32, not a
 * proof.
 * 3. Derive refill ticks with0-to65535 fallback and lower/upper clamps.
 * 4. Estimate worst bytes and round prefetch to whole chunks under target
 * arithmetic.
 * 5. Estimate throughput, narrowed utilisation and heuristic feasibility/start
 * delay.
 */
int stream_plan(const struct kos_stream_need *need,
		struct kos_stream_plan *plan)
{
	unsigned int safety;
	unsigned long scaled;
	unsigned long worst_bytes;
	unsigned long medium;

	/* Phase 1 — Validate pointers and required rates/durations before
	 * writing plan. */
	if (need == (const struct kos_stream_need *)0 ||
	    plan == (struct kos_stream_plan *)0) {
		return -KOS_EINVAL;
	}
	if (need->rate == 0ul || need->period == 0u || need->chunk == 0u ||
	    need->mean == 0u) {
		return -KOS_EINVAL;
	}
	/* Phase 2 — Choose default safety and scale millibytes; arithmetic is
	 * modulo32, not a proof. */
	safety = need->safety == 0u ? 2u : need->safety;

	/* b = B * T * 16/625 bytes per tick, reported in milli-bytes so
	 * a slow consumer does not lose its fraction. */
	scaled = mul16(need->rate, need->period);
	plan->bytes_per_tick_millis = scaled / 625ul * 16ul +
				      scaled % 625ul * 16ul / 625ul;

	/* n = floor(C / b): how many ticks one refill's worth lasts. */
	/* Phase 3 — Derive refill ticks with0-to65535 fallback and
	 * lower/upper clamps. */
	if (plan->bytes_per_tick_millis == 0ul) {
		/* Below a milli-byte per tick: no refill ever comes due
		 * inside the 16-bit tick count. */
		plan->ticks_per_refill = 65535u;
	} else {
		unsigned long ticks = mul16((unsigned long)need->chunk,
					    1000u) /
				      plan->bytes_per_tick_millis;

		if (ticks == 0ul) {
			ticks = 1ul;
		}
		plan->ticks_per_refill = ticks > 65535ul ? 65535u :
							   (unsigned int)ticks;
	}

	/* The worst refill's worth of bytes, then the pre-fetch, rounded
	 * up to whole chunks. */
	/* Phase 4 — Estimate worst bytes and round prefetch to whole chunks
	 * under target arithmetic. */
	worst_bytes = mul16(need->rate / 39062ul, need->worst) +
		      mul16(need->rate % 39062ul, need->worst) / 39062ul;
	plan->prefetch = mul16(worst_bytes, safety) + need->chunk;
	if (plan->prefetch % need->chunk != 0ul) {
		plan->prefetch = mul16(plan->prefetch / need->chunk + 1ul,
				       need->chunk);
	}

	/* The medium's own rate, the utilisation against it, and the
	 * delay before the first pre-fetch has arrived. */
	/* Phase 5 — Estimate throughput, narrowed utilisation and heuristic
	 * feasibility/start delay. */
	medium = mul16((unsigned long)need->chunk, 39062u) / need->mean;
	plan->utilisation_pct = medium == 0ul ? 100u :
				(unsigned int)(mul16(need->rate, 100u) /
					       medium);
	plan->feasible = plan->utilisation_pct < 50u ? 1u : 0u;
	plan->startup_ms = medium == 0ul ? 0ul :
			   mul16(plan->prefetch, 1000u) / medium;
	return 0;
}

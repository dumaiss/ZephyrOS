/*
 * KonaOS TIMER driver implementation (drivers/timer/). The monotonic clock:
 * CTC channel 2 free-runs at 156.25 Hz (250 counts of 25.6 µs on the 10 MHz
 * system clock) and the interrupt handler counts the ticks. The current count
 * is now = tick count * 250 + (250 - the channel's down-counter) read as
 * ticks, channel counter, ticks again, retrying when the tick count moved in
 * between, with the caller's interrupt state saved and interrupts opened
 * across the read so a rollover and its handler cannot separate the counter
 * from the tick count: a reading is never torn across a tick, successive
 * readings are monotonic, and the caller's state is put back when the read is
 * done. The count wraps after about 30.5 hours; elapsed values use unsigned
 * subtraction. The tick handler increments the tick count and, while an event
 * period is armed, checks the next deadline (below). This source,
 * timer_proto.c and timer_io.asm (the interrupt-token helpers) are hot code
 * (the runtime driver domain reaches them while the driver's window is
 * mapped); timer_boot.c programs the channel once through the boot-domain
 * entry. This source is compiled into the `timer` driver image's hot segment.
 * The image links no multiply or divide runtime, so every scaling here is a
 * shift or an add.
 */

#include "kos/errno.h"
#include "kos/types.h"

#include "driver.h"
#include "hardware.h"

/**
 * CTC channel port binding; timer owns programming/status under its boot and
 * masked event paths. Physical crossed channel wiring is defined by
 * hardware.h.
 */
static __sfr __at KOS_CTC2_PORT timer_ctc2_port;

/**
 * Ticks since boot; the handler is the only writer. The tick/counter/tick
 * sequence in `timer_counts_now` guards a reader against a rollover between
 * the two tick reads. A replay reads the live count through the packed symbol
 * offset.
 */
volatile uint32_t timer_ticks;

/*
 * The interrupt-token helpers (timer_io.asm). The read opens interrupts for
 * its critical section and restores the state the caller had.
 */
extern uint8_t timer_irq_save_enable(void);
extern uint8_t timer_irq_save_disable(void);
extern void timer_irq_restore(uint8_t token);

uint32_t timer_counts_now(void);
uint32_t timer_counts_now_locked(void);
static void timer_event_service(uint32_t now);

/**
 * CTC channel port binding; timer owns programming/status under its boot and
 * masked event paths. Physical crossed channel wiring is defined by
 * hardware.h.
 */
static __sfr __at KOS_CTC3_PORT timer_ctc3_port;

/**
 * Driver-owned borrowed fixed bootstrap API pointer, initialized before
 * dispatch/IRQ use and retained for image lifetime.
 */
extern const struct driver_api *timer_driver_api;

/**
 * Timer-owned subscription id;0 absent. Dispatch updates and masked handlers
 * consume it, event channel stops when released.
 */
static uint8_t timer_event_sub;      /* 0 = no subscription          */
/**
 * Timer-owned active-period flag. Publish deadline/period before set under DI;
 * stop clears before resetting channel. Tick/event handlers consume under
 * mask.
 */
static uint8_t timer_event_armed;    /* a period is set              */
/**
 * Timer-owned flag that CTC3 holds final deadline stretch. Set before channel
 * programming, cleared before reset; handler rejects stale expiry.
 */
static uint8_t timer_event_loaded;   /* channel 3 holds the stretch  */
/**
 * Timer event state in clock-count units, wrapping 32-bit. Published/advanced
 * under IRQ masking; active lifetime bounded by armed flag and subscription.
 */
volatile uint32_t timer_event_deadline;
/**
 * Timer event state in clock-count units, wrapping 32-bit. Published/advanced
 * under IRQ masking; active lifetime bounded by armed flag and subscription.
 */
volatile uint32_t timer_event_period;

/**
 * Masked CTC2 handler: increment wrapping 32-bit tick count, service armed
 * event if channel 3 not loaded. context ignored. Nucleus owns ISR stack/RETI;
 * no IRQ enable here.
 */
void timer_irq_handler(void *context)
{
	(void)context;
	timer_ticks = timer_ticks + 1u;
	if (timer_event_armed != 0u && timer_event_loaded == 0u) {
		timer_event_service(timer_counts_now_locked());
	}
}

/**
 * With IRQs masked, publish loaded flag then write one CTC3 control word and
 * 8-bit count constant (256 encoded 0). Caller provides 1..KOS_CTC3_REACH and
 * owns channel; no separate reset write or saved-config restoration.
 */
static void timer_event_load(uint16_t counts)
{
	timer_event_loaded = 1u;
	timer_ctc3_port = KOS_CTC3_CONTROL_LOAD;
	timer_ctc3_port = (uint8_t)counts;
}

/**
 * Clear loaded flag then reset CTC3. Caller masks IRQs/owns timer state; no
 * subscription/deadline clearing or result.
 */
static void timer_event_stop_channel(void)
{
	timer_event_loaded = 0u;
	timer_ctc3_port = KOS_CTC_RESET;
}

/**
 * With IRQs masked and nonzero active period, post every deadline interpreted
 * reached by sign-bit modular comparison and advance absolute deadline by
 * period. Load CTC3 only for next deadline within reach. Caller maintains
 * half-range ordering assumption; no validation and high-bit periods can
 * appear due immediately. Posts use borrowed permanent API/subscription, no
 * delivery acknowledgment.
 *
 * Implementation walkthrough:
 * 1. Post every modular deadline interpreted due, advancing absolute deadline
 * by nonzero period.
 * 2. Compute remaining stretch only after overdue deadlines are consumed.
 * 3. Load one CTC3 stretch only within reach; caller keeps IRQs masked.
 */
static void timer_event_service(uint32_t now)
{
	uint32_t left;

	/*
	 * Phase 1 — Post every modular deadline interpreted due, advancing absolute
	 * deadline by nonzero period.
	 */
	while (((now - timer_event_deadline) & 0x80000000u) == 0u) {
		timer_driver_api->event_post(timer_event_sub);
		timer_event_deadline += timer_event_period;
	}
	/*
	 * Phase 2 — Compute remaining stretch only after overdue deadlines are
	 * consumed.
	 */
	left = timer_event_deadline - now;
	/*
	 * Phase 3 — Load one CTC3 stretch only within reach; caller keeps IRQs
	 * masked.
	 */
	if (left <= KOS_CTC3_REACH) {
		timer_event_load((uint16_t)left);
	}
}

/**
 * Masked CTC3 handler: stale/unarmed request resets channel; active request
 * reads clock, corrects one pending stale tick, stops channel then services
 * deadline. context ignored. Nucleus owns ISR stack/RETI; no IRQ enable or
 * independent timer subscription ownership.
 */
void timer_event_irq_handler(void *context)
{
	uint32_t now;

	(void)context;
	if (timer_event_armed == 0u || timer_event_loaded == 0u) {
		/*
		 * A stop raced the expiry: the request is stale.
		 */
		timer_event_stop_channel();
		return;
	}
	/*
	 * The clock reading is one tick low when a tick expired while this handler
	 * was being entered and its own handler has not run yet. The channel only
	 * expires at or after the deadline, so a reading below the deadline is that
	 * stale one.
	 */
	now = timer_counts_now_locked();
	if (((now - timer_event_deadline) & 0x80000000u) != 0u) {
		now += KOS_CTC2_TIME_CONSTANT;
	}
	timer_event_stop_channel();
	timer_event_service(now);
}

/**
 * period 0 idempotently stops event under captured DI token. Nonzero period
 * requires subscription (EINVAL), refuses already armed under mask (EBUSY),
 * corrects one stale tick using prior open reading, then publishes
 * deadline/period and services before IFF restore. Modular comparison assumes
 * deadlines within half 32-bit range; any uint32 period is accepted without
 * that validation, so high-bit periods can appear immediately due. No
 * allocation.
 *
 * Implementation walkthrough:
 * 1. Stop idempotently under captured DI token even after unsubscribe.
 * 2. Take open reading before DI so stale masked tick can be detected.
 * 3. Reject double arm then correct stale tick and publish period/deadline.
 * 4. Schedule/post under mask before restoring exact caller IFF.
 */
int timer_event_arm(uint32_t period)
{
	uint32_t before;
	uint32_t now;
	uint8_t token;

	/*
	 * Phase 1 — Stop idempotently under captured DI token even after unsubscribe.
	 */
	if (period == 0u) {
		/*
		 * Stopping is always allowed and always idempotent: the unsubscribe and the
		 * release both drop the subscription first and stop the channel after, so
		 * this cannot require one to still be in place.
		 */
		token = timer_irq_save_disable();
		timer_event_armed = 0u;
		timer_event_stop_channel();
		timer_irq_restore(token);
		return 0;
	}
	if (timer_event_sub == 0u) {
		return -KOS_EINVAL;
	}
	/*
	 * The masked reading below can stand one tick low when a tick expired after
	 * the mask and its handler has not run; the open reading just before is a few
	 * counts earlier and never low, so a masked reading below it is the stale
	 * one.
	 */
	/*
	 * Phase 2 — Take open reading before DI so stale masked tick can be detected.
	 */
	before = timer_counts_now();
	token = timer_irq_save_disable();
	if (timer_event_armed != 0u) {
		timer_irq_restore(token);
		return -KOS_EBUSY;
	}
	/*
	 * Phase 3 — Reject double arm then correct stale tick and publish
	 * period/deadline.
	 */
	now = timer_counts_now_locked();
	if (((now - before) & 0x80000000u) != 0u) {
		now += KOS_CTC2_TIME_CONSTANT;
	}
	timer_event_period = period;
	timer_event_deadline = now + period;
	timer_event_armed = 1u;
	timer_event_loaded = 0u;
	/*
	 * Phase 4 — Schedule/post under mask before restoring exact caller IFF.
	 */
	timer_event_service(now);
	timer_irq_restore(token);
	return 0;
}

/**
 * Return stored subscription id (0 absent), without masking or changing timer
 * hardware. Serialized dispatch/IRQ ownership supplies consistency.
 */
uint8_t timer_event_subscribed(void)
{
	return timer_event_sub;
}

/**
 * Set one nonzero subscription only when absent; repeated nonzero request
 * silently ignored. sub 0 clears subscription then stops event channel via arm
 * 0; stop is idempotent. Caller serializes nucleus-issued ids.
 */
void timer_event_subscribe(uint8_t sub)
{
	if (sub == 0u) {
		timer_event_sub = 0u;
		(void)timer_event_arm(0u); /* stop the channel with it */
		return;
	}
	if (timer_event_sub != 0u) {
		return; /* the nucleus asks one subscription at a time */
	}
	timer_event_sub = sub;
}

/**
 * Clear subscription then stop armed channel using arm 0, ignoring its
 * always-success stop result. Tick clock remains running.
 */
void timer_event_release(void)
{
	timer_event_sub = 0u;
	(void)timer_event_arm(0u);
}

/**
 * Return wrapping 32-bit ticks*250 as shifts/subtractions, avoiding multiply
 * runtime. Pure arithmetic, no state/IFF change.
 */
static uint32_t timer_tick_counts(uint32_t ticks)
{
	return (ticks << 8) - (ticks << 2) - (ticks << 1);
}

/**
 * Read ticks/counter without changing IFF; caller already masks IRQs and owns
 * timer state. A pending unserviced tick can make result one tick stale;
 * arm/event handler explicitly compensate. Return wrapping count, no status or
 * independent monotonicity guarantee.
 */
uint32_t timer_counts_now_locked(void)
{
	return timer_tick_counts(timer_ticks) +
	       (uint16_t)(KOS_CTC2_TIME_CONSTANT - (uint16_t)timer_ctc2_port);
}

/**
 * Read wrapping count by saving IFF, opening IRQs for tick/counter/tick retry,
 * then restoring exact entry IFF. Return ticks*250 plus elapsed counter, no
 * status. No IRQ-context use: it deliberately enables interrupts and assumes
 * timer interrupt can progress. Counter wrap and masked lost ticks remain
 * hardware constraints.
 *
 * Implementation walkthrough:
 * 1. Capture caller IFF and open interrupts so tick handler can observe
 * rollover.
 * 2. Retry tick/counter/tick until stable; no epoch is inferred while masked.
 * 3. Restore caller IFF after snapshot, then scale wrapping ticks.
 */
uint32_t timer_counts_now(void)
{
	uint32_t before;
	uint32_t after;
	uint16_t down;
	uint8_t state;

	/*
	 * A driver call runs with the caller's interrupt state: the syscall gate
	 * hands the body the state it was entered with, so neither open nor masked
	 * can be assumed. A masked read could pair a stale tick count with a counter
	 * the handler has not observed yet - `now` would go backwards - and the retry
	 * cannot see a rollover that never interrupts. Save the state, open for the
	 * read (the handler then lands between the two tick reads, which the retry
	 * covers) and restore it: same discipline as the IOC driver's critical
	 * segments.
	 */
	/*
	 * Phase 1 — Capture caller IFF and open interrupts so tick handler can
	 * observe rollover.
	 */
	state = timer_irq_save_enable();

	/*
	 * Phase 2 — Retry tick/counter/tick until stable; no epoch is inferred while
	 * masked.
	 */
	for (;;) {
		before = timer_ticks;
		down = (uint16_t)timer_ctc2_port;
		after = timer_ticks;
		if (before == after) {
			break;
		}
	}

	/*
	 * Phase 3 — Restore caller IFF after snapshot, then scale wrapping ticks.
	 */
	timer_irq_restore(state);

	return timer_tick_counts(before) +
	       (uint16_t)(KOS_CTC2_TIME_CONSTANT - down);
}

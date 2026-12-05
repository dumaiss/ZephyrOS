/* KonaOS per-process zone state on the Zephyr-80 Mk2 board (architecture
 * 2.7.6); see kernel/memory/mk2/view.h.  Single-tasking: the nucleus calls
 * this from the loader and the process lifecycle, never from an
 * interrupt.
 */

#include "kernel/memory/mk2/view.h"
#include "kernel/memory/mk2/pages.h"
#include "kernel/event/event.h"

#if defined(__SDCC)
_Static_assert(sizeof(struct kos_zone_state) == 2u * KOS_ZONES_MAX,
	       "a zone row is the plan and the open-view tops");
_Static_assert(sizeof(kos_zone_state) == 8u * PROCESS_TABLE_SIZE,
	       "one zone row per pid");
_Static_assert(sizeof(struct kos_view) == 13u, "view_ops.asm KOS_VIEW_SIZE");
_Static_assert(__builtin_offsetof(struct kos_view, below) == 3u &&
	       __builtin_offsetof(struct kos_view, entry) == 5u &&
	       __builtin_offsetof(struct kos_view, pages) == 7u,
	       "view_ops.asm KOS_VIEW_BELOW, _ENTRY, _PAGES");
_Static_assert(KOS_VIEW_MAX * 8u <= 0x80u, "a view id is one byte");
_Static_assert(sizeof(struct kos_act) == 4u, "view_ops.asm KOS_ACT_SIZE");
_Static_assert(__builtin_offsetof(struct kos_act, view) == 2u,
	       "view_ops.asm KOS_ACT_VIEW");
_Static_assert((KOS_ACT_COOKIE | ((KOS_ACT_MAX - 1u) << 3) |
		KOS_VIEW_GEN_MASK) <= 0xFFu &&
	       KOS_ACT_COOKIE >= KOS_VIEW_MAX * 8u,
	       "a cookie is one byte and never a view id");
#endif

/**
 * Immutable zero zone plan used when zones is NULL; static storage survives
 * the entire system lifetime and is visible in this body's mapping.
 */
static const uint8_t no_zones[KOS_ZONES_MAX];

/**
 * Set a process zone plan and empty every zone top; this does not close live
 * views or remap DAT. Implementation walkthrough: select the pid row,
 * substitute the immutable zero plan for NULL, then copy each plan byte while
 * clearing its matching top. Caller ensures pid is in range and old
 * view/activation ownership is already resolved; zones remains readable
 * outside this cold set window.
 */
void kos_zone_plan_set(uint8_t pid, const uint8_t *zones)
{
	struct kos_zone_state *row = &kos_zone_state[pid];
	uint8_t i;

	/* Phase 1: substitute immutable empty plan when caller supplies NULL. */
	if (zones == (const uint8_t *)0) {
		zones = no_zones;
	}
	/* Phase 2: copy validated plan while resetting matching tops to home backing. */
	for (i = 0u; i < KOS_ZONES_MAX; ++i) {
		row->plan[i] = zones[i];
		row->top[i] = 0u;
	}
}

/**
 * Retarget fixed-core mapping pointers after process_running_pid changes. An
 * out-of-range pid leaves both pointers unchanged. Valid pid binds the zone
 * tops and event-handler flag without allocation, locking or DAT writes.
 */
void kos_view_home(void)
{
	if (process_running_pid >= PROCESS_TABLE_SIZE) {
		return;
	}
	kos_view_tops = kos_zone_state[process_running_pid].top;
	kos_view_handler = &kos_event_in_handler[process_running_pid];
}

/**
 * Free each live activation owned by pid, retaining its generation in the
 * last-generation bits so reused cookies differ. Other processes, including
 * suspended parents, remain untouched. Caller owns serialized teardown and
 * later clears zone tops; this routine does not remap or unwind a live
 * invocation.
 */
void kos_act_release_process(uint8_t pid)
{
	struct kos_act *act = kos_acts;
	uint8_t i;

	for (i = 0u; i < KOS_ACT_MAX; ++i, ++act) {
		if ((act->gen & KOS_VIEW_GEN_MASK) != 0u && act->pid == pid) {
			act->gen = (uint8_t)((act->gen & KOS_VIEW_GEN_MASK) <<
					     KOS_VIEW_LAST_SHIFT);
		}
	}
}

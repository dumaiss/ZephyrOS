/**
 * process.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_PROCESS_H
#define KOS_SDK_PROCESS_H

#include "kos/types.h"
#include "kos/process.h"
#include "kos/syscall.h"

/* Largest argv crt0 stores. */
#define KOS_ARGV_MAX 16

/**
 * Return the borrowed startup-block pointer saved by crt0; NULL before
 * startup. Page-zero bytes can be overwritten by crossings; crt0 parses its
 * own tail copy.
 */
struct kos_startup *startup(void);

/**
 * Compact writable NUL-terminated tail in place and store the first max word
 * pointers in writable argv. Return the TOTAL word count, even above max, with
 * no argv NULL sentinel. NULL inputs or max<=0 return0 without mutation.
 * Space/tab separate plain words; quoted and adjacent runs join, empty quotes
 * count. Unclosed quotes extend to end. Plain backslash quotes any following
 * byte, retaining a trailing backslash; double quotes escape only
 * quote/backslash; single quotes are literal. Pointers borrow the modified
 * tail for its lifetime.
 */
int splitargs(char *tail, char **argv, int max);

/**
 * Cache one timer bind/type probe as halt-capable or never-halt; unbind errors
 * ignored. When capable call kos_idle_halt, which returns immediately with
 * interrupts masked. Probe does not establish perpetual timer liveness; halted
 * wait depends on a future maskable IRQ.
 */
void idle(void);

/**
 * When fast counter nonzero, decrement once per call and invoke idle once;
 * otherwise invoke idle16times. Time depends on actual wake sources and idle
 * capability. Shared pacing does not guarantee input retention.
 */
void idle_input(void);
/**
 * Set singleton fast-call budget to156 for later idle_input calls; does not
 * inspect timer or drain input.
 */
void idle_input_ready(void);

/**
 * Validate path1..127 and optional raw tail<=125, else EINVAL. Attempt console
 * flush ignoring failure, then stage EXEC through shared low scratch. Return
 * signed16 representation of child exit status or negative error. Child runs
 * synchronously; do not infer console delivery from the ignored flush.
 */
int run(const char *path, const char *args);

/**
 * Request IOC reset through nucleus. Return negative ENODEV if absent, EBUSY
 * while RT-owned, or EIO when a reset attempt returns regardless of provider
 * result. Successful controller reset does not return. No local ROM jump or
 * universal quiesce guarantee.
 */
int reboot(void);

#endif /* KOS_SDK_PROCESS_H */

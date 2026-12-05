/*
 * KonaOS Mk2 process lifecycle contract (kernel-private).
 *
 * A fixed seven-entry table describes process-owned pages and synchronous
 * parent/child execution. One process runs at a time, with a bounded exec
 * chain. The loader prepares pages, segment objects and views; the common
 * launch/resume gate preserves the exact parent mapping, SP and IFF.
 * Call process_prepare/process_launch with the system DAT selected and a
 * common stack. Kernel continuations use the boot stack; user continuations
 * use the syscall gate stack. This interface is not the public syscall ABI.
 */

#ifndef KONAOS_PROCESS_H
#define KONAOS_PROCESS_H

#include "kos/types.h"
#include "kos/process.h"
#include "exe.h"

/* Fixed process-table capacity, independent of physical page allocation. */
#define PROCESS_TABLE_SIZE 7u

/*
 * Nesting geometry.  KOS_EXEC_MAX_DEPTH user processes may
 * form one synchronous exec chain; the kernel launcher sits at depth 0:
 *
 * kernel launcher (boot stack)
 * +- shell       depth 1: kernel continuation, no saved gate frame
 * +- IDE      depth 2: frame save #0 holds the shell's SYS_EXEC
 * +- compiler  depth 3: frame save #1 holds the IDE's
 * +- linker  depth 4: frame save #2 holds the compiler's
 * linker calls SYS_EXEC -> KOS_EBUSY (before allocation)
 *
 * So there are exactly KOS_EXEC_MAX_DEPTH - 1 frame-save areas: the
 * outermost process is launched by the kernel from the boot stack and
 * needs no copy.  The continuation arrays carry one saved launcher
 * context (SP, mapping value, IFF) per depth.  The value itself is owned by the
 * public ABI header abi/kos/process.h.
 */

/*
 * Gate-frame save size.  Measured in the simulator from the acceptance
 * image: the launch gate's captured continuation SP is exactly
 * kos_gate_stack_top - 32 at every depth in the chain (the gate's saved
 * registers, the SYS_EXEC frame and the process_launch() frame), so
 * 32 + 25% = 40 rounds up to 16-byte units as KOS_EXEC_FRAME_SAVE = 48.
 * The save areas live in permanent common memory beside the gate stack
 * they copy, so their size is not part of the nucleus arena budget.
 */
#define KOS_EXEC_FRAME_SAVE 48u

/*
 * Headroom between the frame the preflight measures and the frame the
 * launch gate actually copies.  The preflight runs in the SYS_EXEC
 * handler frame (measured 21 bytes); the copy starts in the deeper
 * process_launch() frame (measured 32 bytes), because the compiler keeps
 * live values in registers across the launch call.  A conservative bound
 * keeps an oversize frame from reaching the copy: the preflight rejects
 * the handler frame above KOS_EXEC_FRAME_SAVE - KOS_EXEC_FRAME_SLACK.
 * The simulator test asserts the copied length itself stays inside
 * KOS_EXEC_FRAME_SAVE at every depth.
 */
#define KOS_EXEC_FRAME_SLACK 16u

#if defined(__SDCC)
_Static_assert(KOS_EXEC_FRAME_SAVE % 16u == 0u,
	       "the exec frame save must be a 16-byte multiple");
_Static_assert(KOS_EXEC_FRAME_SAVE > KOS_EXEC_FRAME_SLACK,
	       "the exec frame preflight limit must stay positive");
#endif

/* Parent identity markers. */
#define PROCESS_KERNEL_PARENT 0xFFu /* no user parent descriptor     */
#define PROCESS_NO_PROCESS    0xFFu /* no RUNNING process            */

/*
 * Descriptor / getinfo flags.  The kernel-parent bit is shared by the
 * descriptor and the native getinfo record (see kos/process.h), so the
 * two must stay value-identical; the macro aliases the public value.
 */
#define PROCESS_FLAG_KERNEL_PARENT KOS_PROCESS_FLAG_KERNEL_PARENT

/**
 * Process slot state values: FREE permits allocation, SUSPENDED covers both
 * prepared loads and parent continuations, RUNNING identifies active child.
 * Only lifecycle owns transitions; these are kernel-private values.
 */
enum {
	PROCESS_FREE = 0,
	PROCESS_RUNNING,
	PROCESS_SUSPENDED
};

/**
 * Kernel-private packed five-byte slot descriptor. state controls reuse; bank
 * identifies physical page zero only, parent selects suspended continuation
 * owner and flags feed GETINFO. Primary pages and views live in external pid-
 * indexed tables; FREE rows may retain stale parent/flags.
 */
struct process {
	uint8_t  state;       /* PROCESS_*                          */
	uint8_t  bank;        /* page-0 identity                   */
	uint8_t  parent;      /* pid or PROCESS_KERNEL_PARENT       */
	uint16_t flags;       /* PROCESS_FLAG_*                     */
};

/**
 * Fixed nucleus-owned process rows, zero-initialized FREE by C runtime.
 * Lifecycle serializes mutation; pid 0 is an ordinary allocatable slot.
 * Memory/view ownership is indexed by pid outside these rows.
 */
extern struct process process_table[PROCESS_TABLE_SIZE];

/**
 * Lifecycle-owned last child exit status; overwritten before teardown,
 * consumed only after parent continuation resumes. Not an independent wait
 * queue.
 */
extern uint16_t process_last_status;

/**
 * Packed six-byte prepared-child value, owned by caller stack from successful
 * prepare through launch. pid identifies a SUSPENDED slot with loaded pages;
 * entry/stack_top are logical addresses. It owns no independent allocation
 * and is published only on success.
 */
struct process_child {
	uint8_t  pid;   /* slot index 0-6                     */
	uint8_t  bank;  /* page-0 identity                   */
	uint16_t entry; /* child logical entry address        */
	uint16_t stack_top; /* the exclusive top: SP at launch  */
};

/**
 * Kernel-launcher depth-zero composition of process_prepare and
 * process_launch. path is a borrowed NUL-terminated VFS path, absolute or
 * relative to root; path and status must be nonnull, readable/writable in
 * stable system storage. On success write the child exit status after
 * resumption and return EXE_EXEC_OK. Translate native prepare errors to
 * EXE_EXEC_ERR_ROMFS/TYPE/NOSPACE/READ, preserving granular validation codes;
 * failed preparation does not write status.
 */
int process_exec(const char *path, uint16_t *status);

/**
 * Prepare a SUSPENDED child from a borrowed NUL-terminated VFS path. Validate
 * tail length/null outputs, bind and inspect FILE metadata before reserving
 * child resources. parent_pid is a valid process id or PROCESS_KERNEL_PARENT.
 * args_length is 0..KOS_STARTUP_TAIL_MAX; args is ignored at zero, otherwise
 * a caller-prevalidated current-map buffer. Copy the tail verbatim and append
 * NUL in child startup block at 0080h. Loader scratch stays in cold storage
 * rather than placing buffers larger than 32 bytes on the SYS_EXEC common
 * gate stack; preparation fully returns before launch. Return native negative
 * provider/allocation error or granular EXE_EXEC_ERR_*; child is written only
 * on complete success. Normal failure paths unbind source and roll back
 * allocated slot; an unexpected missing handle after bind returns EINVAL
 * without explicit unbind. No RUNNING publication occurs here.
 */
int process_prepare(const char *path, uint8_t parent_pid, uint16_t args,
		    uint16_t args_length, struct process_child *child);

#if KOS_TARGET_TEST_BUILD
/* TEST-ONLY HOOK: a program whose bytes are in ROM, from `offset`
 * in ROM page `page` on. The image loads at EXE_LOAD_BASE; `bss` zeroed
 * bytes follow it, and the stack grows down from KOS_COMMON_BASE. */
struct process_program {
	uint8_t  page;
	uint16_t offset;
	uint16_t size;
	uint16_t bss;
	uint16_t entry;
};

/* Mk2 process_prepare: the slot, the child's pages (logical pages 0-6;
 * entry 7 the common page), its DAT image, page zero (the entry stubs
 * and the startup block with the caller's tail, read through the
 * caller's current mapping), the image and its BSS.  0 and `child`
 * filled, or -KOS_ENOSPC with nothing allocated. */
int process_prepare_program(const struct process_program *program,
			    uint8_t parent_pid, uint16_t args,
			    uint16_t args_length, struct process_child *child);

#endif /* KOS_TARGET_TEST_BUILD */

/**
 * Enter a successfully prepared child synchronously. child is borrowed stable
 * caller-stack storage; caller establishes legal depth and gate-frame
 * preflight. Publish child RUNNING/home pointers before the common gate saves
 * the launcher. Return only when child exit restores that continuation; no
 * fallible loader workspace or provider frame may remain live across
 * suspension.
 */
void process_launch(const struct process_child *child);

/**
 * Count every non-FREE slot, including partially prepared SUSPENDED children.
 * Caller serializes table mutation; this is the synchronous chain depth only
 * at the lifecycle points that establish that invariant.
 */
uint8_t process_active_count(void);
/**
 * Return the lifecycle-owned RUNNING identity or PROCESS_NO_PROCESS; no table
 * scan or validity check is performed.
 */
uint8_t process_current_pid(void);
/**
 * Return the current slot page-zero identity, or FFh when there is no valid
 * current pid. This is a physical page identity, not an aperture or complete
 * mapping.
 */
uint8_t process_current_bank(void);

/**
 * Reserve the lowest FREE slot, including pid 0, as SUSPENDED. Initialize
 * invalid bank, kernel parent and zero flags; pages/CWD are not allocated
 * here. Return pid 0..6 or -KOS_ENOSPC. Caller serializes process lifecycle
 * and completes loading or releases the slot.
 */
int process_slot_alloc(void);
/**
 * Roll back a valid prepared slot; out-of-range pid is ignored. Close VFS
 * state, invalidate activations/views before object pages, release RT
 * ownership and remaining pages, then mark FREE with invalid bank. No parent
 * continuation is resumed. Caller must not release the executing process
 * through this helper.
 */
void process_slot_release(uint8_t pid);

/**
 * Four-byte C record shape for SP/mapping/IFF fields. Assembly stores actual
 * continuation data in separate kos_proc_cont/ix/latch/iff arrays, not an
 * array of this structure; this record is not the live assembly layout.
 */
struct process_continuation {
	uint16_t saved_sp;    /* launcher SP at the launch call site   */
	uint8_t  saved_latch; /* launcher mapping value                 */
	uint8_t  saved_iff;   /* launcher IFF2 (0 = masked)            */
};

/**
 * Declared C continuation/frame storage names have no definitions or
 * production consumers. Live assembly storage uses kos_proc_cont and separate
 * arrays plus kos_proc_frames; do not treat these declarations as linked
 * aliases or dereference them.
 */
extern struct process_continuation
	kos_process_continuations[KOS_EXEC_MAX_DEPTH];
/**
 * Declared frame-array shape; no linked definition uses this C name.
 * Live common save areas are kos_proc_frames in launch.asm.
 */
extern uint8_t
	kos_process_frames[KOS_EXEC_MAX_DEPTH - 1][KOS_EXEC_FRAME_SAVE];

/**
 * Measure unsigned kos_gate_stack_top minus caller SP, excluding this helper
 * CALL word. Caller must be on the gate stack for the result to measure its
 * used bytes; other stacks are not detected or normalized to zero. SDCC
 * returns the 16-bit result in DE. No mapping or IFF change.
 */
uint16_t kos_process_continuation_size(void);

/**
 * Packed six-byte borrowed launch input: +0 physical page-zero identity, +1
 * little-endian entry, +3 depth, +4 little-endian exclusive stack top. Common
 * assembly reads it before remapping; caller owns stable storage and bounds.
 */
struct kos_process_launch_req {
	uint8_t bank;                          /* child page-0 identity       */
	uint16_t entry;                        /* child entry          */
	uint8_t index;                         /* continuation depth   */
	uint16_t stack_top;                    /* SP before the pushes */
};
/**
 * Common assembly primitive; req is a stable six-byte packed launch request
 * read before mapping changes. Caller supplies system context, valid
 * child/home image, legal index and preflighted saved-frame length. Saves
 * SP/IX/IFF and gate/DAT state per depth, then enables IRQs and enters child
 * with HL=0080h, SP=stack_top-2 and raw-return trap retained. Returns later
 * to original CALL site after resume, not directly from child.
 */
void kos_process_launch(const struct kos_process_launch_req *req);

/**
 * Packed three-byte borrowed resume input: +0 little-endian child status, +2
 * saved continuation index. Common assembly reads it before abandoning caller
 * stack; not a user ABI block.
 */
struct kos_process_resume_req {
	uint16_t status;                       /* child exit status    */
	uint8_t index;                         /* continuation depth   */
};
/**
 * Common nonreturning primitive; req supplies packed status/index for a live
 * saved continuation. Consumes child context, restores saved frame and exact
 * gate/DAT state, SP, IX and launcher IFF. Returns to the saved launch CALL
 * site with status in HL and carry clear, never to this caller. No bounds or
 * request validation; lifecycle caller owns valid depth.
 */
void kos_process_resume(const struct kos_process_resume_req *req);

#if defined(__SDCC)
_Static_assert(sizeof(struct process) == 5,
	       "process must be 5 packed bytes");
_Static_assert(sizeof(struct process_child) == 6,
	       "process_child must be 6 packed bytes");
_Static_assert(sizeof(struct kos_process_launch_req) == 6,
	       "launch request must be 6 packed bytes: launch.asm reads "
	       "stack_top at +4");
_Static_assert(sizeof(struct process_continuation) == 4,
	       "process_continuation must be 4 packed bytes");
_Static_assert(sizeof(struct kos_process_resume_req) == 3,
	       "resume request must be 3 packed bytes");
#endif


/**
 * Current RUNNING pid or PROCESS_NO_PROCESS, owned by process lifecycle;
 * transiently no current pid during exit cleanup.
 */
extern uint8_t process_running_pid;

/**
 * Shared 64-byte nucleus-owned staging for serialized syscall copy helpers.
 * Consumers bound chunks, supply validated caller ranges and do not retain
 * bytes across calls. Storage survives caller mapping changes; no
 * reentrant/IRQ use.
 */
extern uint8_t kos_user_copy_staging[];

/**
 * End the current process and resume its suspended parent; never return to
 * the child caller. Publish status and FREE/no-current state before closing
 * VFS, views/activations, objects, RT and pages. Drop cached image identity
 * before selecting parent home state. Panic if no current pid; teardown
 * helper return statuses are not propagated. Caller execution stack is
 * abandoned by the resume gate.
 */
void process_exit(uint16_t status);
/**
 * Raw entry-return trap target: delegate to process_exit with KOS_EFAULT.
 * This path never returns and owns no independent cleanup algorithm.
 */
void process_abort(void); /* exit with KOS_EFAULT (raw entry return) */

#endif /* KONAOS_PROCESS_H */

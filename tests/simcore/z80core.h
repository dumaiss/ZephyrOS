/* The simulator's Z80 core in C: the opcode chain, the flag results
 * (z80core.c lists where they differ from silicon), block instructions
 * as one step costed up front, the T-state tables (handed in by Python),
 * IM2 interrupts, HALT and the EI delay, the Zephyr-80 Mk2 mapper
 * (LS612 DAT, a 1 MiB physical array, the mapper's I/O decode) and the
 * CTC.  Every other port, and the V9958
 * frame clock, call back into Python.  tests/simcore/core.py is the
 * ctypes side; struct layouts here and there must match.
 */

#ifndef Z80CORE_H
#define Z80CORE_H

#include <stdint.h>

/* An error ends the current step at the point it happened. */
enum {
	CORE_OK = 0,
	CORE_PYERR = 1,     /* a Python callback raised; Python re-raises */
	CORE_EXIT = 2,      /* SystemExit(msg) */
	CORE_INDEXERR = 3   /* IndexError: access beyond physical memory */
};

typedef int (*core_io_in_fn)(int port);             /* 0..255, <0 error */
typedef int (*core_io_out_fn)(int port, int value); /* 0, <0 error */
typedef int (*core_clock_fn)(int64_t tstates);      /* 0, <0 error */
typedef int (*core_accept_fn)(void);                /* 0, <0 error */

struct core_ctc_channel {
	int32_t control_follows;
	int32_t counter_mode;
	int32_t prescaler;
	int32_t interrupt_enabled;
	int32_t constant;
	int32_t down;
	int32_t running;
	int32_t requested;
	int64_t remaining;
};

struct core_ctc {
	int32_t vector_base;
	int32_t pad;
	struct core_ctc_channel ch[4];
	int64_t delivered[4];
	int64_t expiries[4];
};

/* The optional profiler (Mk2 board only; NULL: off).  While `enabled`,
 * every step is charged to a context: `nmi_ctx` from an NMI's acceptance
 * to its RETN, `irq_ctx` from a maskable interrupt's acceptance to its
 * RETI, otherwise the host's `ctx`.  An acceptance's own T-states go to
 * `accept_t` (0 NMI, 1 IRQ), a halted step's to `idle_t`, every other
 * step's to `t` at the instruction's physical address (the mapping before
 * it) and to `cls_t` by the host's class byte of that address.  Masked
 * time is IFF1 clear: a section starts at the step that clears it (owner:
 * that instruction's physical address, the handler's entry for an IRQ
 * acceptance, MASK_OWNER_NMI for an NMI's) and ends at the step that sets
 * it.  tests/simcore/core.py's ProfState mirrors the layout. */
#define PROF_PHYS (1 << 20)
#define PROF_CTX_MAX 16
#define PROF_CLASSES 8
#define MASK_OWNER_NMI PROF_PHYS

struct core_prof {
	int32_t enabled;
	int32_t ctx;
	int32_t nctx;               /* contexts in `t` (<= PROF_CTX_MAX) */
	int32_t nmi_ctx;
	int32_t irq_ctx;
	int32_t nmi_depth;
	int32_t irq_depth;
	int32_t masked;             /* a section is open */
	int64_t mask_start;
	int32_t mask_owner;
	int32_t mask_worst_owner;
	int64_t mask_worst;
	int64_t mask_worst_start;
	int64_t mask_total;
	int64_t mask_sections;
	int64_t nmi_takes;
	int64_t irq_takes;
	int64_t accept_t[2];
	int64_t idle_t[PROF_CTX_MAX];
	int64_t cls_t[PROF_CTX_MAX][PROF_CLASSES];
	uint64_t *t;                /* [nctx * PROF_PHYS] */
	uint32_t *n;                /* [PROF_PHYS] executions */
	uint8_t *cls;               /* [PROF_PHYS] host class, < PROF_CLASSES */
	uint64_t *mask_t;           /* [PROF_PHYS + 1] masked T per owner */
	uint32_t *mask_n;           /* [PROF_PHYS + 1] sections per owner */
	uint32_t *mask_max;         /* [PROF_PHYS + 1] longest per owner */
	/* RT ticks that fell due inside one step beyond its first: the NMI
	 * line is a latch, so they are lost (the core slices only the block
	 * moves and the I/O block forms); the last such step's address */
	int64_t merged_ticks;
	int32_t merged_pa;
	int32_t pad;
};

struct core {
	/* registers */
	int32_t a, f, b, c, d, e, h, l;
	int32_t alt_a, alt_f, alt_b, alt_c, alt_d, alt_e, alt_h, alt_l;
	int32_t pc, sp, ix, iy, i, im;
	int32_t iff1, iff2, halted, int_pending, int_vector, ei_delay;
	int64_t cycles, tstates;
	/* T-state tables */
	int32_t one_t[256];
	int32_t ed_t[256];
	int32_t dd_t[256];
	int32_t ed_block[256];
	int32_t interrupt_tstates;
	/* attached models */
	struct core_ctc *ctc;       /* NULL: no CTC */
	int32_t py_clock;           /* nonzero: call `clock` every _clock */
	int32_t pad0;
	core_io_in_fn io_in;
	core_io_out_fn io_out;
	core_clock_fn clock;
	/* the pending error */
	int32_t err;
	int32_t err_arg;
	char msg[96];
	/* run stops after a step: an OUT to this port (< 0: none) */
	int32_t stop_out_port;
	int32_t out_hit;
	/* nonzero: an instance overrides _accept_interrupt; call `accept`
	 * (which reaches core_accept) instead of accepting directly */
	int32_t py_accept;
	int32_t pad1;
	core_accept_fn accept;
	/* the NMI line (edge already taken) and the IO controller's RT
	 * clock: an NMI every CLOCK_HZ / rt_hz T-states, kept exact in
	 * integers (rt_acc counts T-states * rt_hz); 0 = stopped */
	int32_t nmi_pending;
	int32_t pad2;
	int64_t rt_hz;
	int64_t rt_acc;
	int64_t rt_ticks;
	int64_t nmi_count;
	/* 16 DAT entries and one 1 MiB physical array:
	 * 00000h-7FFFFh ROM, 80000h-FFFFFh SRAM. */
	int32_t dat_bank;
	int32_t map_enable;
	int32_t dat_strict;  /* nonzero: an entry write's data must be A8-A14 */
	int32_t dat[16];
	uint8_t *phys;
	int64_t phys_len;
	struct core_prof *prof;     /* NULL: no profile */
};

int core_step(struct core *c);
/* Z80._accept_interrupt: take the pending interrupt now. */
int core_accept(struct core *c);
void core_clock(struct core *c, int64_t tstates);
int core_rd(struct core *c, int addr);
void core_wr(struct core *c, int addr, int v);
/* Mk2: the 20-bit physical address backing logical address `la`. */
int core_translate(struct core *c, int la);

/* Run up to `limit` iterations of: [stop check] step.
 * `stops` is a 65536-bit map (NULL: none), skipped on the first
 * iteration when `check_first` is zero. After a step, the run stops when it
 * wrote c->stop_out_port, or when `halt` is set and the CPU is halted.
 * Returns 0 (limit), 1 (a PC stop, before the iteration), 2 (an OUT
 * stop) or 3 (a halt stop), both after it, or -1 (an error, c->err
 * set); *done is the iterations completed. */
int core_run(struct core *c, int64_t limit, const uint8_t *stops,
	     int check_first, int halt,
	     int64_t *done);

#endif

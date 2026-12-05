/**
 * Recovery diagnostic ABI records and selectors. Mk2 implementation in
 * kernel/syscall/diag.c accepts memory bank0 ONLY, resolving current caller
 * page map, read0000h..DFFFh/write0100h..DFFFh. BANK_INFO returns
 * bank0/mask01h. Public constants MEM_BANK_MAX6/BANK_MASK7F remain declared
 * compatibility values and do NOT describe implemented acceptance. I/O
 * permits10h..FFh after block validation; accepted raw port access may have
 * device effects. SYSTEM_INFO is13bytes: size13,ABI1,compatibility
 * app_mode/os_mode/kernel_bank/romfs_first_page all0,common_base and atomic
 * IRQ counters/last-source snapshot. No obsolete latch-mode or physical bank
 * geometry is implied.
 */

#ifndef KOS_DIAG_H
#define KOS_DIAG_H

#include "kos/types.h"

/**
 * RST30 selector for memory-byte read; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_DIAG_MEM_READ    0x28u /* 40 */
/**
 * RST30 selector for memory-byte write; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_DIAG_MEM_WRITE   0x29u /* 41 */
/**
 * RST30 selector for port input; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_DIAG_IO_IN       0x2Au /* 42 */
/**
 * RST30 selector for port output; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_DIAG_IO_OUT      0x2Bu /* 43 */
/**
 * RST30 selector for bank compatibility query; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_DIAG_BANK_INFO   0x2Cu /* 44 */
/**
 * RST30 selector for system/IRQ information query; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_DIAG_SYSTEM_INFO 0x2Du /* 45 */

#define KOS_DIAG_MEM_BANK_MAX   6u      /* declared legacy max; Mk2 accepts only0 */
#define KOS_DIAG_MEM_READ_MIN   0x0000u /* page zero is readable          */
#define KOS_DIAG_MEM_READ_MAX   0xDFFFu
#define KOS_DIAG_MEM_WRITE_MIN  0x0100u /* native page zero is protected  */
#define KOS_DIAG_MEM_WRITE_MAX  0xDFFFu
#define KOS_DIAG_IO_PORT_MIN    0x10u  /* 00h-0Fh alias the latch        */
#define KOS_DIAG_IO_PORT_MAX    0xFFu

/**
 * Declared legacy mask7Fh; Mk2 BANK_INFO returns01h.
 */
#define KOS_DIAG_BANK_MASK      0x7Fu

/**
 * Four-byte recovery memory request: bank must be0, address resolves through
 * CURRENT caller map. Read reserved0; write carries byte value. Does not
 * identify arbitrary physical memory. Native SDCC layout is packed without
 * inserted field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_diag_mem_read_args {
	uint8_t  bank;     /* Mk2:0,current caller map */
	uint8_t  reserved; /* must be 0                            */
	uint16_t address;  /* 0000h-DFFFh; no wrap                 */
};

/**
 * Four-byte recovery memory request: bank must be0, address resolves through
 * CURRENT caller map. Read reserved0; write carries byte value. Does not
 * identify arbitrary physical memory. Native SDCC layout is packed without
 * inserted field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_diag_mem_write_args {
	uint8_t  bank;     /* Mk2:0,current caller map */
	uint8_t  value;    /* byte to store                        */
	uint16_t address;  /* 0100h-DFFFh; no wrap                 */
};

/**
 * Recovery I/O request with port10h..FFh and optional output byte. Caller owns
 * request; accepted I/O may change peripheral state and is not an ordinary
 * device-hold API. Native SDCC layout is packed without inserted field
 * padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_diag_io_in_args {
	uint8_t  port;     /* 10h-FFh                              */
};

/**
 * Recovery I/O request with port10h..FFh and optional output byte. Caller owns
 * request; accepted I/O may change peripheral state and is not an ordinary
 * device-hold API. Native SDCC layout is packed without inserted field
 * padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_diag_io_out_args {
	uint8_t  port;     /* 10h-FFh                              */
	uint8_t  value;    /* byte to write                        */
};

#define KOS_DIAG_SYSTEM_INFO_SIZE 13u
#define KOS_DIAG_SYSTEM_INFO_ABI  1u

/**
 * Thirteen-byte version1 system/IRQ snapshot: size13,ABI1,compatibility
 * app_mode/os_mode/kernel_bank/romfs_first_page bytes are all0. common_base
 * reports permanent common base; IRQ counters/last source are copied atomically.
 * Caller owns writable packed little-endian snapshot, with no device ownership.
 */
struct kos_diag_system_info {
	uint8_t  size;        /* = 13                                */
	uint8_t  abi;         /* = 1                                 */
	uint8_t  app_mode;    /* compatibility field0 */
	uint8_t  os_mode;     /* compatibility field0 */
	uint16_t common_base; /* first byte of permanent common RAM  */
	uint8_t  kernel_bank; /* compatibility field0 */
	uint8_t  romfs_first_page; /* compatibility field0 */
	uint16_t irq_unexpected;   /* dispatches with no source      */
	uint16_t irq_unclaimed;    /* dispatches with no handler     */
	uint8_t  irq_last_source;  /* last source the gate dispatched */
	                           /* (IRQ_SOURCE_COUNT before any)  */
};

#if defined(__SDCC)
_Static_assert(sizeof(struct kos_diag_mem_read_args) == 4,
	       "diag mem-read block must be 4 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_diag_mem_read_args, address) == 2,
	       "diag mem-read address offset");
_Static_assert(sizeof(struct kos_diag_mem_write_args) == 4,
	       "diag mem-write block must be 4 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_diag_mem_write_args, address) == 2,
	       "diag mem-write address offset");
_Static_assert(sizeof(struct kos_diag_io_in_args) == 1,
	       "diag io-in block must be 1 packed byte");
_Static_assert(sizeof(struct kos_diag_io_out_args) == 2,
	       "diag io-out block must be 2 packed bytes");
_Static_assert(sizeof(struct kos_diag_system_info) == KOS_DIAG_SYSTEM_INFO_SIZE,
	       "diag system-info record must be 8 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_diag_system_info,
				  common_base) == 4,
	       "diag system-info common_base offset");
_Static_assert(__builtin_offsetof(struct kos_diag_system_info,
				  kernel_bank) == 6,
	       "diag system-info kernel_bank offset");
_Static_assert(__builtin_offsetof(struct kos_diag_system_info,
				  romfs_first_page) == 7,
	       "diag system-info romfs_first_page offset");
_Static_assert(__builtin_offsetof(struct kos_diag_system_info,
				  irq_unexpected) == 8,
	       "diag system-info irq_unexpected offset");
_Static_assert(__builtin_offsetof(struct kos_diag_system_info,
				  irq_unclaimed) == 10,
	       "diag system-info irq_unclaimed offset");
_Static_assert(__builtin_offsetof(struct kos_diag_system_info,
				  irq_last_source) == 12,
	       "diag system-info irq_last_source offset");
#endif

#endif /* KOS_DIAG_H */

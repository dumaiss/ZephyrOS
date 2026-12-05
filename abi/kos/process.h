/**
 * Native process/startup ABI. Loader writes version1 raw tail
 * block0080h..00FFh in process page zero and launches with HL=0080h on
 * permanent stack. Raw bytes are transported verbatim; SDK copies tail before
 * crossings can reuse page zero, then parses it. GETINFO six-byte record uses
 * process slot pid and page-zero identity in compatibility bank field; neither
 * describes monolithic physical-bank ownership. Synchronous exec nesting and
 * record layouts below are stable ABI values.
 */

#ifndef KOS_PROCESS_H
#define KOS_PROCESS_H

#include "kos/types.h"

#define KOS_STARTUP_BASE     0x0080u /* startup block address            */
#define KOS_STARTUP_VERSION  1u      /* block version byte               */
#define KOS_STARTUP_TAIL_MAX 125u    /* largest accepted args_length     */

/**
 * 128-byte startup view at0080h: version1,length<=125,raw tail plus NUL.
 * Loader owns page-zero construction; program borrows until crossing can reuse
 * page zero. crt0 copies tail into permanent data before parsing. Native SDCC
 * layout is packed without inserted field padding; multibyte fields are
 * little-endian. Size/offset assertions pin the layout where present. This
 * record owns no allocation.
 */
struct kos_startup {
	uint8_t version;                              /* = 1            */
	uint8_t length;                               /* 0..TAIL_MAX    */
	char    tail[KOS_STARTUP_TAIL_MAX + 1u];      /* NUL-terminated */
};

/* SYS_GETINFO writes a six-byte v1 record at the argument block and
 * returns 6 in HL.  Record flag bit 0 is set when the parent is the
 * kernel launcher (no user parent process). */
#define KOS_GETINFO_SIZE 6u
#define KOS_GETINFO_ABI  1u
#define KOS_PROCESS_FLAG_KERNEL_PARENT 0x0001u

/**
 * Six-byte GETINFO v1 snapshot: size/ABI/pid, bank compatibility field
 * carrying process page-zero identity, and parent flag bits. Caller owns
 * writable copy; pid is slot0..6, bank is not a free-page allocator result.
 * Native SDCC layout is packed without inserted field padding; multibyte
 * fields are little-endian. Size/offset assertions pin the layout where
 * present. This record owns no allocation.
 */
struct kos_info_record {
	uint8_t  size;  /* = KOS_GETINFO_SIZE  */
	uint8_t  abi;   /* = KOS_GETINFO_ABI   */
	uint8_t  pid;   /* process slot 0-6    */
	uint8_t  bank;  /* process page-zero identity */
	uint16_t flags; /* KOS_PROCESS_FLAG_*  */
};

/* Nesting geometry.  KOS_EXEC_MAX_DEPTH user processes may
 * form one synchronous exec chain; the kernel launcher sits at depth 0.
 * The private frame-save geometry derived from this value lives in
 * kernel/include/process.h. */
#define KOS_EXEC_MAX_DEPTH 4u

#if defined(__SDCC)
_Static_assert(KOS_STARTUP_BASE + 2u + KOS_STARTUP_TAIL_MAX + 1u == 0x0100u,
	       "the startup block must exactly fill 0080h-00FFh");
_Static_assert(sizeof(struct kos_startup) == 2u + KOS_STARTUP_TAIL_MAX + 1u,
	       "the startup block view must match the page-zero layout");
_Static_assert(sizeof(struct kos_info_record) == KOS_GETINFO_SIZE,
	       "getinfo record must be 6 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_info_record, flags) == 4,
	       "getinfo flags offset");
#endif

#endif /* KOS_PROCESS_H */

/**
 * Native object/namespace ABI. bind resolves borrowed nonempty path1..127bytes
 * to process-owned opaque handle and reports actual protocol type; call names
 * that handle, not an endpoint/table index; unbind releases locally while
 * provider cleanup errors can be ignored. Process-start console handles1/2 are
 * bound afresh, can be absent or partially bound, and are not inherited
 * instances. Low0100h..1FFFh argument blocks and current caller0100h..DFFFh
 * buffers follow syscall gate validation. Enumeration records and cookie are
 * caller-owned output state; partial output may precede errors. Type numbers,
 * handle constants and packed records below are stable interface values.
 */

#ifndef KOS_OBJECT_H
#define KOS_OBJECT_H

#include "kos/types.h"

/* --- native syscall numbers (docs/abi.md section 6) -------------------- */

/**
 * RST30 selector for bind; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_BIND    0x06u
/**
 * RST30 selector for call; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_CALL    0x07u
/**
 * RST30 selector for unbind; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_UNBIND  0x08u
/**
 * RST30 selector for ns enum; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_NS_ENUM 0x09u
/**
 * RST30 selector for chdir; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_CHDIR   0x0Au
/**
 * RST30 selector for getcwd; native syscall input/output blocks and
 * carry/primary-result rules are documented in this header. This is the current native selector; it allocates no storage.
 */
#define KOS_SYSCALL_GETCWD  0x0Bu

/* --- 8-bit protocol types ------------------------------------------------ */

/**
 * Bound-object protocol type serial; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_SERIAL  1u
/**
 * Bound-object protocol type video; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_VIDEO   2u
/**
 * Bound-object protocol type block; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_BLOCK   3u
/**
 * Bound-object protocol type input; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_INPUT   4u
/**
 * Bound-object protocol type ioc; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_IOC     5u
/**
 * Bound-object protocol type console; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_CONSOLE 6u
/**
 * Bound-object protocol type file; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_FILE    7u
/**
 * Bound-object protocol type fs; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_FS      8u
/**
 * Bound-object protocol type sound; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_SOUND   9u
/**
 * Bound-object protocol type timer; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_TIMER   10u
/**
 * Bound-object protocol type mouse; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_MOUSE   11u
/**
 * Bound-object protocol type joy; type identity is distinct from endpoint
 * number/process handle. bind reports actual type and caller checks it.
 */
#define KOS_TYPE_JOY     12u

/* --- standard handle numbers -------------------------------------------- */

#define KOS_HANDLE_STDOUT 1u
#define KOS_HANDLE_STDIN  2u

/* The first number `bind` hands out; handles 1..2 are the standard ones. */
#define KOS_HANDLE_FIRST_BOUND 3u

/* --- namespace enumeration ---------------------------------------------- */

/* Entry name field: 24 bytes carries any ROMFS name (ROMFS_NAME_SIZE,
 * formats/include/romfs.h) and every `/dev` role name.  `name_length`
 * counts the terminating NUL. */
#define KOS_NS_NAME_MAX   24u
#define KOS_NS_ENTRY_SIZE 28u

#define KOS_NS_ENTRY_CONTAINER 0x01u /* further components may follow */

/* DEVICE bind flag: the caller asks for the object exclusively, so it may
 * reprogram the device beyond its protocol while it holds the handle.  The
 * bind fails with KOS_EBUSY when another handle already holds it that way,
 * and with KOS_ENOTSUP when the endpoint declares no exclusive support. */
#define KOS_BIND_EXCLUSIVE 0x8000u

/**
 * Twenty-eight-byte enumeration output: protocol type (0 for grouping),
 * container flags, name_length including NUL, reserved0 and24-byte zero-padded
 * name. Caller owns snapshot; cookie is separate enumeration state. Native
 * SDCC layout is packed without inserted field padding; multibyte fields are
 * little-endian. Size/offset assertions pin the layout where present. This
 * record owns no allocation.
 */
struct kos_ns_entry {
	uint8_t type;        /* protocol type, 0 when not bindable    */
	uint8_t flags;       /* KOS_NS_ENTRY_*                        */
	uint8_t name_length; /* bytes incl. the NUL, 1..KOS_NS_NAME_MAX */
	uint8_t reserved;    /* 0                                     */
	char    name[KOS_NS_NAME_MAX]; /* NUL-terminated, zero-padded  */
};

/* --- argument blocks ----------------------------------------------------- */

/**
 * Eight-byte low-window BIND input path pointer/length/flags and output
 * type/reserved0. Path1..127nonNUL bytes borrows caller mapping; returned
 * handle is process-owned and separate from this block. Native SDCC layout is
 * packed without inserted field padding; multibyte fields are little-endian.
 * Size/offset assertions pin the layout where present. This record owns no
 * allocation.
 */
struct kos_bind_args {
	uint16_t path;
	uint16_t length;
	uint16_t flags;    /* provider-interpreted; KFS_O_* for FILE binds,
			    * KOS_BIND_EXCLUSIVE for DEVICE binds      */
	uint8_t  type;     /* out: the bound object's protocol type       */
	uint8_t  reserved; /* out: 0                                      */
};

/**
 * One-byte low-window UNBIND request naming process-owned8-bit handle.
 * Successful local release does not propagate provider cleanup status; caller
 * owns block only. Native SDCC layout is packed without inserted field
 * padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_unbind_args {
	uint8_t handle;
};

/**
 * Twelve-byte low-window enumeration block: borrowed path and output array,
 * in/out cookie, byte output capacity and returned count. Partial records can
 * precede errors; SDK max_entries multiplication is caller-bounded. Native
 * SDCC layout is packed without inserted field padding; multibyte fields are
 * little-endian. Size/offset assertions pin the layout where present. This
 * record owns no allocation.
 */
struct kos_ns_enum_args {
	uint16_t path;
	uint16_t length;
	uint16_t cookie;
	uint16_t out;      /* struct kos_ns_entry destination array */
	uint16_t out_size; /* bytes available at `out`              */
	uint16_t count;    /* out: entries written                  */
};

/**
 * Four-byte low-window borrowed path pointer and1..127byte length, resolved
 * against process CWD. Nucleus validates/normalizes before publishing
 * canonical CWD; record owns no string. Native SDCC layout is packed without
 * inserted field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kos_chdir_args {
	uint16_t path;
	uint16_t length;
};

/**
 * Four-byte low-window writable output pointer/capacity including NUL. Success
 * copies canonical CWD and primary result excludes NUL. Caller owns
 * destination. Native SDCC layout is packed without inserted field padding;
 * multibyte fields are little-endian. Existing size/offset assertions remain
 * unchanged. This record owns no allocation.
 */
struct kos_getcwd_args {
	uint16_t buffer;
	uint16_t length;
};

#if defined(__SDCC)
_Static_assert(sizeof(struct kos_ns_entry) == KOS_NS_ENTRY_SIZE,
	       "namespace entry must be 28 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_ns_entry, name) == 4,
	       "namespace entry name offset");
_Static_assert(sizeof(struct kos_bind_args) == 8,
	       "bind argument block must be 8 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_bind_args, type) == 6,
	       "bind type offset");
_Static_assert(sizeof(struct kos_unbind_args) == 1,
	       "unbind argument block must be 1 packed byte");
_Static_assert(sizeof(struct kos_ns_enum_args) == 12,
	       "ns_enum argument block must be 12 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_ns_enum_args, cookie) == 4,
	       "ns_enum cookie offset");
_Static_assert(__builtin_offsetof(struct kos_ns_enum_args, count) == 10,
	       "ns_enum count offset");
_Static_assert(sizeof(struct kos_chdir_args) == 4,
	       "chdir argument block must be 4 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_chdir_args, path) == 0,
	       "chdir path offset");
_Static_assert(sizeof(struct kos_getcwd_args) == 4,
	       "getcwd argument block must be 4 packed bytes");
_Static_assert(__builtin_offsetof(struct kos_getcwd_args, buffer) == 0,
	       "getcwd buffer offset");
#endif

#endif /* KOS_OBJECT_H */

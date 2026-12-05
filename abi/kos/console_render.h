/* KonaOS console render transaction and grid ABI.
 *
 * One descriptor contains one validated stream.  Records use absolute
 * 0-based cells inside the grid the console reports (KCONSOLE_OP_INFO,
 * kos/protocol.h) and never expose a display controller command.  INVERT keeps
 * fallback text so a non-bitmap backend can repaint the same result.
 */

#ifndef KOS_CONSOLE_RENDER_H
#define KOS_CONSOLE_RENDER_H

#include "kos/types.h"

#define KCONSOLE_RENDER_VERSION 1u

#define KCONSOLE_RENDER_TEXT   1u
#define KCONSOLE_RENDER_INVERT 2u
#define KCONSOLE_RENDER_STATE  3u
#define KCONSOLE_RENDER_SCROLL 4u

#define KCONSOLE_SCROLL_UP   0u
#define KCONSOLE_SCROLL_DOWN 1u

/* The console's grid (KCONSOLE_OP_INFO and KVIDEO_OP_INFO,
 * kos/protocol.h): struct kconsole_info's attr_bits and flags. */
#define KCONSOLE_ATTR_REVERSE 0x01u /* attr bit 0: reverse video         */
#define KCONSOLE_INFO_RENDER  0x01u /* KCONSOLE_OP_RENDER is served      */

/* KCONSOLE_OP_INFO's (and KVIDEO_OP_INFO's) reply payload, the first
 * KCONSOLE_INFO_SIZE bytes of the frame payload. */
#define KCONSOLE_INFO_SIZE 8u
/**
 * Eight-byte INFO reply copy: column/row grid, allowed attribute bits,
 * capability flags and four zero reserved bytes. Caller owns mutable snapshot;
 * no renderer state ownership. Native SDCC layout is packed without inserted
 * field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kconsole_info {
	uint8_t cols;        /* text columns                             */
	uint8_t rows;        /* text rows                                */
	uint8_t attr_bits;   /* KCONSOLE_ATTR_* a render record may use  */
	uint8_t flags;       /* KCONSOLE_INFO_*                          */
	uint8_t reserved[4]; /* zero                                     */
};
#if defined(__SDCC)
_Static_assert(sizeof(struct kconsole_info) == KCONSOLE_INFO_SIZE,
	       "kconsole_info size");
#endif

#define KCONSOLE_RENDER_HEADER_SIZE 4u
#define KCONSOLE_RENDER_SPAN_BASE   6u
#define KCONSOLE_RENDER_STATE_SIZE  6u
#define KCONSOLE_RENDER_SCROLL_SIZE 6u

/**
 * Four-byte stream prefix: version1, flags0 and total_length equal to
 * descriptor stream extent. Caller owns immutable bytes during render; records
 * follow without pointers. Native SDCC layout is packed without inserted field
 * padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kconsole_render_header {
	uint8_t version;
	uint8_t flags;
	uint16_t total_length;
};

/**
 * Six-byte TEXT/INVERT prefix followed by count text bytes; record_length
 * includes prefix+text. x/y are zero-based grid cells and attr uses allowed
 * bits. INVERT retains fallback text; range/record validation precedes backend
 * output. Native SDCC layout is packed without inserted field padding;
 * multibyte fields are little-endian. Existing size/offset assertions remain
 * unchanged. This record owns no allocation.
 */
struct kconsole_render_span {
	uint8_t op;
	uint8_t record_length;
	uint8_t x;
	uint8_t y;
	uint8_t attr;
	uint8_t count;
};

/**
 * Six-byte STATE record: cursor x/y, attribute and visibility. record_length
 * is6; caller owns stream, renderer owns resulting cursor state. Native SDCC
 * layout is packed without inserted field padding; multibyte fields are
 * little-endian. Size/offset assertions pin the layout where present. This
 * record owns no allocation.
 */
struct kconsole_render_state {
	uint8_t op;
	uint8_t record_length;
	uint8_t x;
	uint8_t y;
	uint8_t attr;
	uint8_t visible;
};

/**
 * Six-byte SCROLL record: full-width top/height region, UP/DOWN by one row,
 * attr for exposed blank row. Caller owns immutable stream; validation checks
 * grid region before backend effects. Native SDCC layout is packed without
 * inserted field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kconsole_render_scroll {
	uint8_t op;
	uint8_t record_length;
	uint8_t top;
	uint8_t height;
	uint8_t direction;
	uint8_t attr;
};

#if defined(__SDCC)
_Static_assert(sizeof(struct kconsole_render_header) ==
	       KCONSOLE_RENDER_HEADER_SIZE, "render header size");
_Static_assert(sizeof(struct kconsole_render_span) ==
	       KCONSOLE_RENDER_SPAN_BASE, "render span size");
_Static_assert(sizeof(struct kconsole_render_state) ==
	       KCONSOLE_RENDER_STATE_SIZE, "render state size");
_Static_assert(sizeof(struct kconsole_render_scroll) ==
	       KCONSOLE_RENDER_SCROLL_SIZE, "render scroll size");
#endif

#endif /* KOS_CONSOLE_RENDER_H */

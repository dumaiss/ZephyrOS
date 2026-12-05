/**
 * kimg.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_KIMG_H
#define KOS_SDK_KIMG_H

#include "kos/types.h"

#define KIMG_MAGIC_0 'K'
#define KIMG_MAGIC_1 'I'
#define KIMG_MAGIC_2 'M'
#define KIMG_MAGIC_3 'G'

#define KIMG_VERSION    1u
#define KIMG_FLAGS      0u
#define KIMG_HEADER_SIZE 16u

/**
 * Sixteen-byte KIMGv1 on-disk header:magic,version,mode,flags0,palette
 * count,width/height,payload size. Host file owns immutable LE metadata
 * followed by RGB triples and packed pixels; target consumer validates before
 * drawing, no decoded buffer ownership. Native SDCC layout is packed without
 * inserted field padding; multibyte fields are little-endian. Size/offset assertions pin layout where present. This record owns no allocation.
 */
struct kimg_header {
	uint8_t magic[4];        /* "KIMG"                   */
	uint8_t version;         /* KIMG_VERSION             */
	uint8_t mode;            /* the enum gfx_mode value  */
	uint8_t flags;           /* 0                        */
	uint8_t palette_count;   /* RGB triples that follow  */
	uint16_t width;
	uint16_t height;
	uint32_t payload_size;
};

#if defined(__SDCC)
_Static_assert(sizeof(struct kimg_header) == KIMG_HEADER_SIZE,
	       "kimg_header must be 16 packed bytes");
_Static_assert(__builtin_offsetof(struct kimg_header, version) == 4 &&
	       __builtin_offsetof(struct kimg_header, mode) == 5 &&
	       __builtin_offsetof(struct kimg_header, palette_count) == 7 &&
	       __builtin_offsetof(struct kimg_header, width) == 8 &&
	       __builtin_offsetof(struct kimg_header, height) == 10 &&
	       __builtin_offsetof(struct kimg_header, payload_size) == 12,
	       "kimg_header layout");
#endif /* __SDCC */

#endif /* KOS_SDK_KIMG_H */

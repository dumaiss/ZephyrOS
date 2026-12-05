/* Native bound DATA segment `levels`.
 * Const tables form its image; uninitialized objects form its zeroed BSS.
 * The linker places both at the declared DATA zone base. Initialize
 * writable data at run time: initialized writable objects are refused.
 */

#define LEVEL_COUNT 4096u
#define LEVEL_STRIDE 512u

/* 4 KiB of table, mostly zero with one marker every 512 bytes: written as
 * C99 designated initializers, so the source stays a page and the linked
 * image contains the full 4 KiB table. */
const unsigned char levels[LEVEL_COUNT] = {
	[0] = 0x10u,
	[LEVEL_STRIDE] = 0x20u,
	[2u * LEVEL_STRIDE] = 0x30u,
	[3u * LEVEL_STRIDE] = 0x40u,
	[4u * LEVEL_STRIDE] = 0x50u,
	[5u * LEVEL_STRIDE] = 0x60u,
	[6u * LEVEL_STRIDE] = 0x70u,
	[7u * LEVEL_STRIDE] = 0x80u,
};


/* 2 KiB of zeroed variables: the loader zeroes the BSS of the segment
 * after copying the image, so this array reads as zeroes before the
 * program writes it. */
unsigned char history[2048];

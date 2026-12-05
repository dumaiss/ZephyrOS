/* KonaOS data-zone IPC probe (test only, Zephyr-80 Mk2).
 *
 * Runs with two data zones the test writes into its EXE header: zone 1
 * on logical pages 2-3 (4000h-7FFFh), zone 2 on page 5 (A000h-BFFFh).
 * The image, its BSS and its stack stay out of both.  A view of a
 * two-page object is opened on zone 1, and file reads and writes on the
 * card (driver IPC, the caller's buffer resolved through its map) use
 * buffers in the view, across its edges and on zone 2's default backing.
 * Prints one `xzone: <label> OK` or `xzone: FAIL <label>` line per
 * check, then `xzone: PASS` and exits 0 when none failed.  The card
 * holds ZDATA.BIN, 0800h bytes of data_at() (tests/test_mk2_programs.py).
 */

#include "kos.h"

#define OBJECT   0x4000u
#define ZONE1    ((unsigned char *)0x4000)
#define ZONE2    ((unsigned char *)0xA000)
#define VIEW_OPEN  0x0100u
#define VIEW_CLOSE 0x0200u

/* libkos's raw gate and its argument scratch (0100h: a syscall block
 * must lie in 0100h-1FFFh, and this program's BSS ends past 2000h). */
int kos_ipc_raw(unsigned char number, void *block);
extern unsigned char kos_scratch[];
#define prepare (*(struct kos_view_prepare_args *)kos_scratch)

static unsigned char buf[0x200];
static int failures;

static void check(const char *label, int ok)
{
	if (ok) {
		printf("xzone: %s OK\r\n", label);
	} else {
		++failures;
		printf("xzone: FAIL %s\r\n", label);
	}
}

/* The card file's byte at `o`. */
static unsigned char data_at(unsigned int o)
{
	return (unsigned char)(o * 7u + (o >> 8) + 1u);
}

static int is_data(const unsigned char *p, unsigned int from,
		   unsigned int length)
{
	unsigned int i;

	for (i = 0u; i < length; ++i) {
		if (p[i] != data_at(from + i)) {
			return 0;
		}
	}
	return 1;
}

static int is_byte(const unsigned char *p, unsigned char v,
		   unsigned int length)
{
	unsigned int i;

	for (i = 0u; i < length; ++i) {
		if (p[i] != v) {
			return 0;
		}
	}
	return 1;
}

/* RST 28h with HL = op | view: 0, or the error. */
static unsigned char view_op(unsigned int hl) __naked
{
	(void)hl;
	__asm
	rst	0x28
	ret	c
	xor	a
	ret
	__endasm;
}

/* The object's bytes at `offset` against the file's from `from`. */
static int object_has(unsigned int handle, unsigned int offset,
		      unsigned int from, unsigned int length)
{
	memset(buf, 0, length);
	return xread(handle, offset, buf, length) == (int)length &&
	       is_data(buf, from, length);
}

int main(void)
{
	unsigned int h;
	unsigned int i;
	int handle;
	int view;
	int fd;

	handle = xalloc(OBJECT, 0u);
	h = (unsigned int)handle;
	memset(buf, 0xEE, sizeof(buf));
	for (i = 0u; i < OBJECT / sizeof(buf); ++i) {
		(void)xwrite(h, (unsigned long)i * sizeof(buf), buf,
			     sizeof(buf));
	}
	/* The program's own pages behind both zones and around them. */
	memset((void *)0x3E00, 0x5A, 0x200);
	memset(ZONE1, 0x5A, 0x4000);
	memset((void *)0x8000, 0x5A, 0x200);
	memset(ZONE2, 0x5A, 0x200);

	prepare.handle = h;
	prepare.offset = 0u;
	prepare.offset_high = 0u;
	prepare.zone = 1u;
	prepare.length = OBJECT;
	view = kos_ipc_raw(KOS_SYSCALL_VIEW_PREPARE, &prepare);
	check("prepare", handle >= 1 && view > 0 &&
	      prepare.address == 0x4000u && prepare.span == OBJECT);
	check("open", view_op(VIEW_OPEN | (unsigned int)view) == 0u);
	check("view-shows", is_byte(ZONE1, 0xEE, 0x100) &&
	      is_byte(ZONE1 + 0x3F00, 0xEE, 0x100));

	fd = open("/fs/ZDATA.BIN", KFS_O_READ);
	check("read-edge-below", fd >= 0 &&
	      read((unsigned int)fd, (void *)0x3F00, 0x200) == 0x200);
	check("read-across-pages",
	      read((unsigned int)fd, ZONE1 + 0x1F00, 0x200) == 0x200);
	check("read-edge-above",
	      read((unsigned int)fd, ZONE1 + 0x3F00, 0x200) == 0x200);
	check("read-default-backing",
	      read((unsigned int)fd, ZONE2, 0x200) == 0x200);
	check("seen-in-view", is_data((void *)0x3F00, 0x000, 0x200) &&
	      is_data(ZONE1 + 0x1F00, 0x200, 0x200) &&
	      is_data(ZONE1 + 0x3F00, 0x400, 0x200) &&
	      is_data(ZONE2, 0x600, 0x200));
	(void)close((unsigned int)fd);

	/* A write from a buffer that straddles the program's page and the
	 * view: the file holds what the program addressed. */
	fd = open("/fs/ZOUT.BIN", KFS_O_WRITE | KFS_O_CREATE | KFS_O_TRUNC);
	check("write-edge", fd >= 0 &&
	      write((unsigned int)fd, (void *)0x3F00, 0x200) == 0x200);
	(void)close((unsigned int)fd);

	check("close", view_op(VIEW_CLOSE | (unsigned int)view) == 0u);
	check("own-pages", is_byte(ZONE1, 0x5A, 0x4000) &&
	      is_byte((void *)0x3E00, 0x5A, 0x100) &&
	      is_data((void *)0x3F00, 0x000, 0x100) &&
	      is_data((void *)0x8000, 0x500, 0x100) &&
	      is_byte((void *)0x8100, 0x5A, 0x100) &&
	      is_data(ZONE2, 0x600, 0x200));
	check("object-pages", object_has(h, 0x0000u, 0x100, 0x100) &&
	      object_has(h, 0x1F00u, 0x200, 0x200) &&
	      object_has(h, 0x3F00u, 0x400, 0x100));

	fd = open("/fs/ZOUT.BIN", KFS_O_READ);
	memset(buf, 0, sizeof(buf));
	check("written", fd >= 0 &&
	      read((unsigned int)fd, buf, 0x200) == 0x200 &&
	      is_data(buf, 0x000, 0x200));
	(void)close((unsigned int)fd);

	if (failures == 0) {
		printf("xzone: PASS\r\n");
	}
	return failures;
}

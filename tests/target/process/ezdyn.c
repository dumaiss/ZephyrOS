/* KonaOS data-only CODE segment probe (test only, Zephyr-80 Mk2).
 *
 * Built with ZONES=dz=4+2/code DATASEGS=zdyn@dz: segment zdyn
 * (ezdyn_d.c) holds data only.  Permanent code finds its view and handle
 * with `seginfo`, ENTERs the view (RST 28h, H = 3), reads the image and
 * the zeroed storage, writes it, LEAVEs, enters again to read the bytes
 * back, and reads them once more by handle (`xread`) with the segment
 * not shown.  Prints one `ezdyn: <label> OK` or `ezdyn: FAIL <label>`
 * line per check, then `ezdyn: PASS` and exits 0 when none failed.
 */

#include "kos.h"
#include "zones.h"

extern const unsigned char dyn_tab[4];
extern unsigned char dyn_buf[256];

static unsigned int failures;
static unsigned char copy[256];

static void check(const char *label, int ok)
{
	if (ok) {
		printf("ezdyn: %s OK\r\n", label);
	} else {
		++failures;
		printf("ezdyn: FAIL %s\r\n", label);
	}
}

/* ENTER CODE view `view`: the activation cookie, or 0 when refused. */
static unsigned int dyn_enter(unsigned char view) __naked
{
	(void)view;
	__asm
	ld	l,a
	ld	h,#0x03
	rst	0x28
	ex	de,hl
	ret	nc
	ld	de,#0
	ret
	__endasm;
}

/* LEAVE the activation `cookie`: 0, or the error. */
static unsigned char dyn_leave(unsigned int cookie) __naked
{
	(void)cookie;
	__asm
	ld	h,#0x04
	rst	0x28
	ret	c
	xor	a
	ret
	__endasm;
}

int main(void)
{
	struct kos_seg_info info;
	unsigned int cookie;
	unsigned int i;
	int ok;

	ok = seginfo(SEG_ZDYN, &info) == 0;
	check("info", ok && info.kind == KOS_SEG_KIND_CODE &&
	      info.zone == ZONE_DZ && info.base == ZONE_DZ_BASE &&
	      info.view != 0u && info.size == 260u);
	if (!ok) {
		return 1;
	}

	cookie = dyn_enter(info.view);
	check("enter", cookie != 0u);
	if (cookie == 0u) {
		return 1;
	}
	ok = dyn_tab[0] == 1u && dyn_tab[3] == 4u;
	for (i = 0u; i < 256u; ++i) {
		if (dyn_buf[i] != 0u) {
			ok = 0;
		}
		dyn_buf[i] = (unsigned char)(i ^ 0x5Au);
	}
	check("image", ok);
	check("leave", dyn_leave(cookie) == 0u);

	cookie = dyn_enter(info.view);
	ok = cookie != 0u;
	for (i = 0u; ok && i < 256u; ++i) {
		if (dyn_buf[i] != (unsigned char)(i ^ 0x5Au)) {
			ok = 0;
		}
	}
	check("write", ok);
	check("leave again", cookie != 0u && dyn_leave(cookie) == 0u);

	ok = xread(info.handle, (unsigned long)((unsigned int)dyn_buf -
						 ZONE_DZ_BASE),
		   copy, 256u) == 256;
	for (i = 0u; ok && i < 256u; ++i) {
		if (copy[i] != (unsigned char)(i ^ 0x5Au)) {
			ok = 0;
		}
	}
	check("handle", ok);

	if (failures == 0u) {
		console_puts("ezdyn: PASS\r\n");
		return 0;
	}
	console_puts("ezdyn: FAIL\r\n");
	return 1;
}

/**
 * printf.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "klibc/fmt.h"
#include "klibc/string.h"
#include "klibc/stdarg.h"
#include "kos/console.h"

/**
 * Automatic formatting sink:bufNULL selects console, otherwise bounded output;
 * size capacity,count would-be length modulo16bits. Caller owns buffer until
 * formatting finishes; console failures are ignored. No allocation or
 * persistent state.
 */
struct zout {
	char *buf;                 /* NULL selects the console sink */
	unsigned int size;
	unsigned int count;
};

/**
 * Append to bounded sink only while count+1<size, or call putchar when
 * bufNULL. Always increment unsigned16 count, even on truncation/console
 * failure; count must remain below wrap for valid length reporting.
 */
static void zout_putc(struct zout *o, char c)
{
	if (o->buf != (char *)0) {
		if (o->count + 1u < o->size) {
			o->buf[o->count] = c;
		}
	} else {
		(void)putchar((int)(unsigned char)c);
	}
	o->count++;
}

/**
 * Emit readable nonnull NUL-terminated string through the supplied sink;
 * caller owns sink and stable string. No error propagation from console.
 */
static void zout_str(struct zout *o, const char *s)
{
	while (*s != '\0') {
		zout_putc(o, *s++);
	}
}

/**
 * Emit n copies of pad through sink; contributes to count even after
 * truncation. Caller ensures count does not wrap.
 */
static void zout_pad(struct zout *o, unsigned int n, char pad)
{
	while (n-- != 0u) {
		zout_putc(o, pad);
	}
}

/**
 * Scan supported conversions and consume matching SDCC varargs, emitting
 * literal unknown conversions. Width accumulates modulo256; callers must bound
 * numeric widths to temporary capacity (unsigned16<=17,unsigned32<=33;
 * signed<=35) and total count below65536. NULL %s becomes(null). No
 * precision/left alignment; console errors ignored.
 *
 * Implementation walkthrough:
 * 1. Scan literals and escaped percent before consuming any varargs.
 * 2. Parse optional zero-pad and decimal width modulo256; caller enforces
 * temporary bounds.
 * 3. Dispatch conversion with its promoted argument type, formatting numbers
 * through bounded-by-caller temporary.
 * 4. Advance conversion suffix only when not at terminator; unknown suffixes
 * are emitted literally.
 */
static int zfmt(struct zout *o, const char *fmt, va_list ap)
{
	/* Phase 1 — Scan literals and escaped percent before consuming any
	 * varargs. */
	while (*fmt != '\0') {
		char tmp[36];

		if (*fmt != '%') {
			zout_putc(o, *fmt++);
			continue;
		}
		++fmt;
		if (*fmt == '%') {
			zout_putc(o, '%');
			++fmt;
			continue;
		}
		{
			/* Phase 2 — Parse optional zero-pad and decimal width
			 * modulo256; caller enforces temporary bounds. */
			char pad = ' ';
			unsigned char width = 0;

			if (*fmt == '0') {
				pad = '0';
				++fmt;
			}
			while (*fmt >= '0' && *fmt <= '9') {
				width = (unsigned char)(width * 10u +
					(unsigned char)(*fmt - '0'));
				++fmt;
			}
			/* Phase 3 — Dispatch conversion with its promoted
			 * argument type, formatting numbers through
			 * bounded-by-caller temporary. */
			if (*fmt == 's') {
				const char *s = va_arg(ap, char *);
				unsigned int len;

				if (s == (char *)0) {
					s = "(null)";
				}
				len = strlen(s);
				if (width > len) {
					zout_pad(o, (unsigned int)width - len, ' ');
				}
				zout_str(o, s);
			} else if (*fmt == 'c') {
				char c = (char)va_arg(ap, int);

				if (width > 1u) {
					zout_pad(o, (unsigned int)width - 1u, ' ');
				}
				zout_putc(o, c);
			} else if (*fmt == 'd') {
				itoa(tmp, va_arg(ap, int), 10, width, pad);
				zout_str(o, tmp);
			} else if (*fmt == 'u') {
				utoa(tmp, va_arg(ap, unsigned int), 10,
					 width, pad);
				zout_str(o, tmp);
			} else if (*fmt == 'x') {
				utoa(tmp, va_arg(ap, unsigned int), 16,
					 width, pad);
				zout_str(o, tmp);
			} else if (*fmt == 'l') {
				++fmt;
				if (*fmt == 'd') {
					ltoa(tmp, va_arg(ap, long), 10,
						 width, pad);
					zout_str(o, tmp);
				} else if (*fmt == 'u') {
					ultoa(tmp,
						  va_arg(ap, unsigned long), 10,
						  width, pad);
					zout_str(o, tmp);
				} else if (*fmt == 'x') {
					ultoa(tmp,
						  va_arg(ap, unsigned long), 16,
						  width, pad);
					zout_str(o, tmp);
				} else {
					zout_putc(o, 'l');
					if (*fmt != '\0') {
						zout_putc(o, *fmt);
					}
				}
			} else if (*fmt != '\0') {
				zout_putc(o, *fmt);
			}
		}
		/* Phase 4 — Advance conversion suffix only when not at
		 * terminator; unknown suffixes are emitted literally. */
		if (*fmt != '\0') {
			++fmt;
		}
	}
	return (int)o->count;
}

/**
 *  Format supported conversions into dst, retaining at most size-1 bytes and
 * NUL when size>0; return would-be unsigned16 count as int (>=32768 appears
 * negative, not errno).
 * @see user/sdk/include/klibc/fmt.h for caller contract.
 */
int snprintf(char *dst, unsigned int size, const char *fmt, ...)
{
	struct zout o;
	va_list ap;
	int r;

	o.buf = dst;
	o.size = size;
	o.count = 0;
	va_start(ap, fmt);
	r = zfmt(&o, fmt, ap);
	va_end(ap);
	if (size != 0u) {
		if (o.count < size) {
			dst[o.count] = '\0';
		} else {
			dst[size - 1u] = '\0';
		}
	}
	return r;
}

/**
 *  Format %s/%c/%d/%u/%x/%ld/%lu/%lx/%% plus optional0 and decimal width to
 * buffered console.
 * @see user/sdk/include/klibc/fmt.h for caller contract.
 */
int printf(const char *fmt, ...)
{
	struct zout o;
	va_list ap;
	int r;

	o.buf = (char *)0;
	o.size = 0;
	o.count = 0;
	va_start(ap, fmt);
	r = zfmt(&o, fmt, ap);
	va_end(ap);
	return r;
}

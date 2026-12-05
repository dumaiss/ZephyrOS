/*
 * KonaOS kernel ASCII name comparison. The one comparison every kernel caller
 * uses: namespace publication names and bounded ROMFS directory-entry names.
 * Each caller selects its semantics through the `field_size` and `fold`
 * selectors; see kernel/lib/name.h.
 */

#include "kernel/lib/name.h"

/**
 * Return nonzero when `stored` and `wanted` are the same ASCII name.
 * `field_size` selects the stored-name form. When it is nonzero, `stored` is a
 * fixed-size field and at most that many bytes are examined, so a bounded name
 * (a ROMFS directory entry) is never read past its width and an unterminated
 * field cannot match; when it is zero, `stored` and `wanted` are ordinary
 * NUL-terminated strings. `fold` selects ASCII case folding (A-Z == a-z) when
 * nonzero; zero compares the bytes exactly. Both callers fold. A null argument
 * is never equal.
 *
 * Implementation walkthrough:
 * 1. Reject null names before reading either string.
 * 2. Compare bounded stored field and optional ASCII-folded bytes.
 * 3. Stop on mismatch or matched NUL; an unterminated bounded field never
 * matches.
 */
uint8_t kos_ascii_equal(const char *stored, const char *wanted,
			uint16_t field_size, uint8_t fold)
{
	uint16_t i = 0;

	/*
	 * Phase 1 — Reject null names before reading either string.
	 */
	if (stored == (const char *)0 || wanted == (const char *)0) {
		return 0;
	}
	/*
	 * Phase 2 — Compare bounded stored field and optional ASCII-folded bytes.
	 */
	for (;;) {
		uint8_t a;
		uint8_t b;

		if (field_size != 0 && i >= field_size) {
			return 0; /* unterminated bounded field */
		}
		a = (uint8_t)stored[i];
		b = (uint8_t)wanted[i];
		if (fold != 0) {
			if (a >= 'a' && a <= 'z') {
				a = (uint8_t)(a - 32);
			}
			if (b >= 'a' && b <= 'z') {
				b = (uint8_t)(b - 32);
			}
		}
		/*
		 * Phase 3 — Stop on mismatch or matched NUL; an unterminated bounded field
		 * never matches.
		 */
		if (a != b) {
			return 0;
		}
		if (a == '\0') {
			return 1;
		}
		++i;
	}
}

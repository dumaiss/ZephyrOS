/**
 * args.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

/**
 * Program-lifetime borrowed page-zero startup pointer, written once by crt0
 * and read by startup. Tail is copied before crossings; the pointed raw block
 * is not persistent argv storage.
 */
struct kos_startup *kos_startup_block;

/**
 *  Return the borrowed startup-block pointer saved by crt0; NULL before
 * startup.
 * @see user/sdk/include/kos/process.h for caller contract.
 */
struct kos_startup *startup(void)
{
	return kos_startup_block;
}

/* The splitter's quoting states. */
#define SPLIT_PLAIN  0u
#define SPLIT_DOUBLE 1u
#define SPLIT_SINGLE 2u

/**
 *  Compact writable NUL-terminated tail in place and store the first max word
 * pointers in writable argv.
 * @see user/sdk/include/kos/process.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Reject unusable storage before compacting; source never falls behind
 * destination.
 * 2. Start in-place compaction with independent read/write cursors and total
 * word count.
 * 3. Resolve quote state before plain separators, preserving literal quoted
 * bytes.
 * 4. In plain state terminate words or open/join quoted runs; store only the
 * bounded pointer prefix.
 * 5. Terminate compacted tail even after unmatched quote; return total, not
 * stored count.
 */
int splitargs(char *tail, char **argv, int max)
{
	char *src;
	char *dst;
	int argc = 0;
	unsigned char quote = SPLIT_PLAIN;
	unsigned char in_word = 0;

	/* Phase 1 — Reject unusable storage before compacting; source never
	 * falls behind destination. */
	if (tail == (char *)0 || argv == (char **)0 || max <= 0) {
		return 0;
	}
	/* Phase 2 — Start in-place compaction with independent read/write
	 * cursors and total word count. */
	src = tail;
	dst = tail;
	for (;;) {
		char c = *src;

		if (c == '\0') {
			break;
		}
		/* Phase 3 — Resolve quote state before plain separators,
		 * preserving literal quoted bytes. */
		if (quote == SPLIT_SINGLE) {
			/* Single quotes: everything inside is literal. */
			if (c == '\'') {
				quote = SPLIT_PLAIN;
				++src;
				continue;
			}
			*dst++ = c;
			++src;
			continue;
		}
		if (quote == SPLIT_DOUBLE) {
			/* Double quotes: only \" and \\ are escapes. */
			if (c == '"') {
				quote = SPLIT_PLAIN;
				++src;
				continue;
			}
			if (c == '\\' &&
			    (src[1] == '"' || src[1] == '\\')) {
				c = src[1];
				++src;
			}
			*dst++ = c;
			++src;
			continue;
		}
		/* Phase 4 — In plain state terminate words or open/join
		 * quoted runs; store only the bounded pointer prefix. */
		if (c == ' ' || c == '\t') {
			if (in_word != 0) {
				*dst++ = '\0';
				in_word = 0;
			}
			++src;
			continue;
		}
		if (c == '\'' || c == '"') {
			if (in_word == 0) {
				if (argc < max) {
					argv[argc] = dst;
				}
				++argc;
				in_word = 1;
			}
			quote = (c == '\'') ? SPLIT_SINGLE : SPLIT_DOUBLE;
			++src;
			continue;
		}
		if (c == '\\') {
			/* Outside quotes, \x is a literal x; a trailing
			 * backslash stands for itself. */
			if (src[1] != '\0') {
				c = src[1];
				++src;
			}
		}
		if (in_word == 0) {
			if (argc < max) {
				argv[argc] = dst;
			}
			++argc;
			in_word = 1;
		}
		*dst++ = c;
		++src;
	}
	/* Phase 5 — Terminate compacted tail even after unmatched quote;
	 * return total, not stored count. */
	*dst = '\0';
	return argc;
}

/**
 * console_line.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#define KOS_BS  0x08
#define KOS_DEL 0x7F
#define KOS_CR  0x0D
#define KOS_LF  0x0A
#define KOS_BEL 0x07

/**
 * Immutable process-lifetime echo bytes used by line editor; console calls
 * borrow them synchronously, no writable ownership.
 */
static const char kos_erase_echo[] = "\b \b";
/**
 * Immutable process-lifetime echo bytes used by line editor; console calls
 * borrow them synchronously, no writable ownership.
 */
static const char kos_line_end[] = "\r\n";

/**
 *  Attempt console_flush and ignore its error, then retry single-byte
 * console_read on0 or -KOS_EAGAIN with idle_input pacing.
 * @see user/sdk/include/kos/console.h for caller contract.
 */
int getchar(void)
{
	char ch;

	/* The prompt (or the line so far) has to reach the console before
	 * this waits for its answer. */
	(void)console_flush();
	for (;;) {
		int result = console_read(&ch, 1);

		if (result == 1) {
			idle_input_ready();
			return (int)(unsigned char)ch;
		}
		if (result == 0 || result == -KOS_EAGAIN) {

			idle_input();
			continue;
		}
		if (result < 0) {
			return result;
		}
	}
}

/**
 *  Require writable nonnull buffer of capacity bytes; capacity0 returns
 * -KOS_EINVAL.
 * @see user/sdk/include/kos/console.h for caller contract.
 *
 * Implementation walkthrough:
 * 1. Validate capacity before input; caller establishes nonnull writable
 * buffer.
 * 2. Attempt prompt flush and enter input loop; a negative read returns
 * partial unterminated bytes.
 * 3. Suppress prior CRLF continuation, then decide line termination before
 * editing.
 * 4. Apply deletion/control filtering before capacity guard; ignored echo
 * errors do not alter edit state.
 * 5. Commit NUL only after successful line termination, then attempt trailing
 * echo.
 */
int console_readline(char *buffer, unsigned int capacity)
{
	static unsigned char cr_pending; /* CR consumed: drop a CRLF's LF */
	unsigned int length = 0;

	/* Phase 1 — Validate capacity before input; caller establishes
	 * nonnull writable buffer. */
	if (capacity == 0) {
		return -KOS_EINVAL;
	}
	/* Phase 2 — Attempt prompt flush and enter input loop; a negative
	 * read returns partial unterminated bytes. */
	(void)console_flush();
	for (;;) {
		int ch = getchar();
		unsigned char byte;

		if (ch < 0) {
			return ch;
		}
		byte = (unsigned char)ch;

		/* Phase 3 — Suppress prior CRLF continuation, then decide
		 * line termination before editing. */
		if (byte == KOS_LF && cr_pending != 0 && length == 0) {
			cr_pending = 0; /* second half of the previous CRLF */
			continue;
		}
		cr_pending = 0;
		if (byte == KOS_CR) {
			cr_pending = 1;
			break;
		}
		if (byte == KOS_LF) {
			break;
		}
		/* Phase 4 — Apply deletion/control filtering before capacity
		 * guard; ignored echo errors do not alter edit state. */
		if (byte == KOS_BS || byte == KOS_DEL) {
			if (length != 0) {
				--length;
				console_write(kos_erase_echo,
					(unsigned int)(sizeof(kos_erase_echo) - 1u));
			}
			continue;
		}
		if (byte < 0x20) {
			continue; /* other control bytes are ignored */
		}
		if (length >= (capacity - 1u)) {
			putchar(KOS_BEL);
			continue;
		}
		buffer[length] = (char)byte;
		++length;
		putchar((int)byte);
	}
	/* Phase 5 — Commit NUL only after successful line termination, then
	 * attempt trailing echo. */
	buffer[length] = '\0';
	console_write(kos_line_end,
			  (unsigned int)(sizeof(kos_line_end) - 1u));
	return (int)length;
}

/**
 * console.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KOS_SDK_CONSOLE_H
#define KOS_SDK_CONSOLE_H

#include "kos/types.h"
#include "kos/errno.h"
#include "kos/process.h"
#include "kos/console_render.h"

/* Line-editor capacity: at most KOS_LINE_MAX characters plus a NUL. */
#define KOS_LINE_MAX 80

/**
 * Attempt buffered console/stream flushes, ignoring errors, then terminate
 * with status low16bits. Does not return under accepted kernel contract;
 * cleanup/flush effects are attempts. Shared low-data staging and permanent
 * exit code required.
 */
void exit(int status);

/**
 * Return0 for length0 before pointer validation; NULL with nonzero length is
 * EINVAL. Above available buffer space, flush then return direct WRITE result.
 * Otherwise append every byte and retain the first flush error while
 * continuing. Accepted buffered bytes are not a durability guarantee; shared
 * output state requires serialized use.
 */
int console_write(const char *buf, unsigned int len);
/**
 * Return0 for length0; reject NULL nonempty buffer with EINVAL. Ignore
 * pre-read flush errors, then issue nonblocking READ through stdin into
 * caller-owned writable bytes. Return count or negative call result; no input
 * allocation or ownership transfer.
 */
int console_read(char *buf, unsigned int len);
/**
 * Ignore pending-output flush errors and issue descriptor-free POLL through
 * stdin; return provider readiness or negative call result. Does not consume
 * input, but may consume buffered output.
 */
int console_poll(void);
/**
 * Append the low byte to shared console output and ignore any flush error;
 * return that byte as0..255. An explicit later flush cannot recover an already
 * discarded failed batch.
 */
int putchar(int ch);
/**
 * Clear console_len BEFORE sending buffered bytes, so failures and short
 * writes discard that batch. Return first negative send result or0;
 * nonnegative short counts are treated as success. Serialized per-program
 * buffer ownership is required.
 */
int console_flush(void);

/**
 * Require nonnull stream and header-size..4096 length, else EINVAL. Flush
 * pending text and stop on its error before a single IN RENDER transaction.
 * Return provider status; caller retains immutable stream bytes until reply.
 * Backend may return ENOTSUP.
 */
int console_render(const void *stream, unsigned int length);

/**
 * Require nonnull writable out; send INFO through stdout and copy its payload
 * only after nonnegative result. Return0 or negative call/local EINVAL; buffer
 * and shared IPC blocks must remain available for the synchronous call.
 */
int console_info(struct kconsole_info *out);

/**
 * Require writable nonnull native six-byte record (SDK performs direct copy).
 * Marshal GETINFO through shared scratch, copy after success and return6 or
 * negative syscall error. bank field is process page-zero identity, not
 * physical-bank ownership.
 */
int getinfo(struct kos_info_record *record);

/**
 * Require readable NUL-terminated text; scan its length before console_write,
 * omitting the terminator. Return0 for empty text or console_write result; no
 * NULL validation before scanning.
 */
int console_puts(const char *text);

/**
 * Attempt console_flush and ignore its error, then retry single-byte
 * console_read on0 or -KOS_EAGAIN with idle_input pacing. Return unsigned
 * byte0..255 on one-byte success and reset fast pacing; return other negative
 * input errors. No lossless-controller or successful-prompt guarantee.
 */
int getchar(void);

/**
 * Require writable nonnull buffer of capacity bytes; capacity0 returns
 * -KOS_EINVAL. Edit BS/DEL, ignore other controls, ring and continue when
 * full. On CR/LF success append NUL, attempt CRLF echo and return length;
 * echo/flush errors are ignored. Negative input returns immediately and
 * partial buffer may lack NUL. Static CR suppression spans calls, so line
 * editing is nonreentrant.
 */
int console_readline(char *buffer, unsigned int capacity);

#endif /* KOS_SDK_CONSOLE_H */

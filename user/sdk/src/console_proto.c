/**
 * console_proto.c: native SDK implementation/contracts. Public declarations
 * own caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"

#include "kos/protocol.h"

#define console_handle() KOS_HANDLE_STDOUT
#define console_input_handle() KOS_HANDLE_STDIN

/* One output buffer per program: a screen line's worth, and a descriptor
 * well inside the 4,096 bytes the protocol allows. */
#define KOS_CONSOLE_BUF_SIZE 128u

/**
 * Per-program singleton128-byte output batch and valid length. console_append
 * writes; console_flush clears length before send even on failure. Serialized
 * callers only; no sticky output-error state.
 */
static char console_buf[KOS_CONSOLE_BUF_SIZE];
/**
 * Per-program singleton128-byte output batch and valid length. console_append
 * writes; console_flush clears length before send even on failure. Serialized
 * callers only; no sticky output-error state.
 */
static unsigned int console_len;

/* The stream layer's exit hook: `fopen` sets it, so a program that never
 * opens a stream links none of the stream code while exit still flushes
 * whatever a program did open. */
/** Optional program-lifetime stream exit hook, NULL until fopen installs kos_stdio_flush_all. Exit calls it after console flush and ignores failures; it is shared mutable SDK state. */
void (*kos_stream_flush)(void);

/**
 * Send one IN descriptor through the standard stdout handle, setting WRITE
 * length/offset. Caller owns readable bytes until synchronous reply; return
 * signed call result. Uses shared IPC marshaling; no retry of a short provider
 * write.
 */
static int console_send(const char *buf, unsigned int len)
{
	struct kos_ipc_request req;
	int handle;

	handle = console_handle();
	req.frame.op = KCONSOLE_OP_WRITE;
	req.frame.flags = 0;
	req.frame.arg0 = 0u;
	req.frame.arg1 = len;
	req.buffer = (void *)buf;
	req.length = len;
	req.direction = KOS_IPC_DESC_IN;
	return call((unsigned char)handle, &req);
}

/**
 *  Clear console_len BEFORE sending buffered bytes, so failures and short
 * writes discard that batch.
 * @see user/sdk/include/kos/console.h for caller contract.
 */
int console_flush(void)
{
	int result = 0;

	if (console_len != 0u) {
		unsigned int len = console_len;
		int sent;

		/* The bytes are consumed whether the write succeeds or
		 * not: the buffer never replays them. */
		console_len = 0u;
		sent = console_send(console_buf, len);
		result = sent < 0 ? sent : 0;
	}
	return result;
}

/**
 * Append one byte to the program buffer, flushing when full or newline; return
 * the triggered flush error or0. Caller maintains console_len below128; flush
 * consumes the batch even on failure.
 */
static int console_append(char c)
{
	int result = 0;

	console_buf[console_len] = c;
	++console_len;
	if (console_len == KOS_CONSOLE_BUF_SIZE || c == '\n') {
		result = console_flush();
	}
	return result;
}

/**
 *  Return0 for length0 before pointer validation; NULL with nonzero length is
 * EINVAL.
 * @see user/sdk/include/kos/console.h for caller contract.
 */
int console_write(const char *buf, unsigned int len)
{
	unsigned int i;
	int result = 0;

	if (len == 0u) {
		return 0;
	}
	if (buf == (const char *)0) {
		return -KOS_EINVAL;
	}
	if (len > KOS_CONSOLE_BUF_SIZE - console_len) {
		result = console_flush();
		if (result < 0) {
			return result;
		}
		return console_send(buf, len);
	}
	for (i = 0u; i < len; ++i) {
		int flushed = console_append(buf[i]);

		if (flushed < 0 && result == 0) {
			result = flushed;
		}
	}
	return result == 0 ? (int)len : result;
}

/**
 *  Return0 for length0; reject NULL nonempty buffer with EINVAL.
 * @see user/sdk/include/kos/console.h for caller contract.
 */
int console_read(char *buf, unsigned int len)
{
	struct kos_ipc_request req;
	int handle;

	if (len == 0) {
		return 0;
	}
	if (buf == (char *)0) {
		return -KOS_EINVAL;
	}
	(void)console_flush();
	handle = console_input_handle();
	req.frame.op = KCONSOLE_OP_READ;
	req.frame.flags = 0;
	req.frame.arg0 = 0u;
	req.frame.arg1 = len;
	req.buffer = (void *)buf;
	req.length = len;
	req.direction = KOS_IPC_DESC_OUT;
	return call((unsigned char)handle, &req);
}

/**
 *  Ignore pending-output flush errors and issue descriptor-free POLL through
 * stdin; return provider readiness or negative call result.
 * @see user/sdk/include/kos/console.h for caller contract.
 */
int console_poll(void)
{
	struct kos_ipc_request req;
	int handle;

	(void)console_flush();
	handle = console_input_handle();
	req.frame.op = KCONSOLE_OP_POLL;
	req.frame.flags = 0;
	req.frame.arg0 = 0u;
	req.frame.arg1 = 0u;
	req.buffer = (void *)0;
	req.length = 0u;
	req.direction = KOS_IPC_DESC_IN;
	return call((unsigned char)handle, &req);
}

/**
 *  Append the low byte to shared console output and ignore any flush error;
 * return that byte as0..255.
 * @see user/sdk/include/kos/console.h for caller contract.
 */
int putchar(int ch)
{
	(void)console_append((char)(unsigned char)ch);
	return (int)(unsigned char)ch;
}

/**
 * Attempt console flush, then invoke the stream hook when installed; ignore
 * all results. The hook is installed by fopen; exit flushing does not prove
 * delivery.
 */
void kos_exit_flush(void)
{
	(void)console_flush();
	if (kos_stream_flush != (void (*)(void))0) {
		kos_stream_flush();
	}
}

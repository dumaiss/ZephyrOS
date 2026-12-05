/**
 * exec.c: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#include "kos.h"
#include "kos/syscall.h"

#include "kos_internal.h"

/**
 * Return0 for NULL/empty raw tail, its length up to125, or FFFFh when longer.
 * Readable NUL-terminated input is borrowed; does not parse quoting.
 */
static unsigned int exeec_tail_len(const char *args)
{
	unsigned int n = 0;

	if (args == (const char *)0 || args[0] == '\0') {
		return 0u;
	}
	while (args[n] != '\0') {
		if (n >= (unsigned int)KOS_STARTUP_TAIL_MAX) {
			return 0xFFFFu;
		}
		++n;
	}
	return n;
}

/**
 * Measure a borrowed readable NUL-terminated path of1..127 bytes. Return FFFFh
 * for NULL, empty or overlong path; no normalization or allocation.
 */
static unsigned int exeec_path_len(const char *path)
{
	unsigned int n = 0;

	if (path == (const char *)0) {
		return 0xFFFFu;
	}
	while (path[n] != '\0') {
		if (n >= (unsigned int)(KOS_PATH_MAX - 1u)) {
			return 0xFFFFu;
		}
		++n;
	}
	if (n == 0u) {
		return 0xFFFFu;
	}
	return n;
}

/**
 *  Validate path1..127 and optional raw tail<=125, else EINVAL.
 * @see user/sdk/include/kos/process.h for caller contract.
 */
int run(const char *path, const char *args)
{
	unsigned int n = exeec_path_len(path);
	unsigned int an = exeec_tail_len(args);
	if (n == 0xFFFFu || an == 0xFFFFu) {
		return -KOS_EINVAL;
	}

	(void)console_flush();
	kos_scratch.exec.path = (unsigned int)path;
	kos_scratch.exec.length = n;
	kos_scratch.exec.args = (unsigned int)args;
	kos_scratch.exec.args_length = an;
	return kos_ipc_raw(KOS_SYSCALL_EXEC, &kos_scratch.exec);
}

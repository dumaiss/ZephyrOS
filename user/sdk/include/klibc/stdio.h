/**
 * stdio.h: native SDK implementation/contracts. Public declarations own
 * caller-facing behavior; definitions document local state and ordering.
 */

#ifndef KLIBC_STDIO_H
#define KLIBC_STDIO_H

#include "kos/types.h"
#include "kos/errno.h"
#include "kos/fs.h"

/* The platform has a 16-bit address space, so an object size is 16-bit
 * (the ISO type, defined here because --nostdinc brings no stddef.h). */
typedef unsigned int size_t;

/* The stream pool: four streams, one 512-byte buffer each. */
#define KOS_STREAM_MAX 4u
#define KOS_STREAM_BUF_SIZE 512u

/* The end-of-file and error result of the byte calls. */
#ifndef EOF
/**
 * Negative byte-I/O sentinel for end/error; inspect feof/ferror to
 * distinguish. It is not a native errno.
 */
#define EOF (-1)
#endif

/* The `whence` values of `fseek`: the ISO names for the SDK's own
 * KFS_SEEK_SET/CUR/END. */
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

/* One stream.  The layout is SDK-private: a program only holds the
 * pointer `fopen` returned. */
typedef struct kos_stream FILE;

/**
 * Validate path/mode, accept r/w/a with repeated b suffix, find one
 * of4free512-byte slots and open FILE. ReturnNULL on any failure; append seeks
 * END only initially, not per write. Failed append seek attempts close
 * ignoring result then frees slot. Success initializes state/measurement and
 * installs exit hook; caller owns FILE until fclose/exit.
 */
FILE *fopen(const char *path, const char *mode);

/**
 * Require live accessible stream else EINVAL. Attempt push then close even
 * after push error; return first push error else close result. Free/reset
 * local slot regardless of either failure, invalidating FILE pointer. Pending
 * output/remote handle cleanup need not succeed.
 */
int fclose(FILE *stream);

/**
 * Return whole items read; size0 or nmemb0 returns0 before validation. Require
 * live read stream and writable ptr covering the full mathematical size*nmemb
 * extent without target-address wrap (not checked). Invalid nonempty input
 * returns0 and sets ERR on a live stream. Partial final-item bytes remain
 * consumed/copied; grouped transfers avoid16-bit intermediate product wrap.
 */
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream);

/**
 * Return whole items accepted; zero size/count returns0. Require live write
 * stream and readable full size*nmemb extent without target-address wrap (not
 * checked). Invalid input returns0 and sets ERR on live stream. Bytes of a
 * partial item stay accepted; buffered acceptance can precede failed flush, so
 * full count need not mean successful output.
 */
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);

/**
 * Read one buffered unsigned byte and advance logical pos, refilling when
 * exhausted. Return EOF on end/error/invalid read stream; live invalid-mode
 * stream receives sticky ERR. getc delegates to fgetc.
 */
int fgetc(FILE *stream);
/**
 * Read one buffered unsigned byte and advance logical pos, refilling when
 * exhausted. Return EOF on end/error/invalid read stream; live invalid-mode
 * stream receives sticky ERR. getc delegates to fgetc.
 */
int getc(FILE *stream);
/**
 * Append the low byte to a live write stream, flushing a previously full
 * buffer first. Return byte0..255 or EOF with sticky ERR on invalid mode/flush
 * failure. A byte that fills the buffer stays pending until a later push. putc
 * delegates to fputc.
 */
int fputc(int c, FILE *stream);
/**
 * Append the low byte to a live write stream, flushing a previously full
 * buffer first. Return byte0..255 or EOF with sticky ERR on invalid mode/flush
 * failure. A byte that fills the buffer stays pending until a later push. putc
 * delegates to fputc.
 */
int putc(int c, FILE *stream);

/**
 * Read at most size-1 bytes through fgetc, retaining newline. Require writable
 * dst for positive size. NULL dst or size<=0 returnsNULL; size1 or zero bytes
 * read returnsNULL without touching dst. After any byte, append NUL and return
 * dst even if later EOF/error ends a partial line; inspect stream flags.
 */
char *fgets(char *dst, int size, FILE *stream);

/**
 * Require readable nonnull NUL-terminated src: strlen runs before stream
 * validation. Return0 if fwrite accepts its entire length, otherwise EOF;
 * buffered acceptance does not imply flush or durable output.
 */
int fputs(const char *src, FILE *stream);

/**
 * For nonnull live stream push pending writes, else EINVAL. NULL tries every
 * live stream and then console even after errors, returning first negative
 * result or0. Read buffers remain. Push failure can retain a whole batch after
 * partial provider progress.
 */
int fflush(FILE *stream);

/**
 * Return whether EOF is set on a nonnull live stream; NULL or handle0 returns
 * false. Caller supplies an actual accessible FILE pointer; slot macro does
 * not prove pool membership.
 */
int feof(FILE *stream);
/**
 * Return sticky ERR on a nonnull live stream; NULL or handle0 returns false.
 * Only rewind clears ERR independently of closing/reopening; arbitrary
 * pointers are not validated.
 */
int ferror(FILE *stream);

/**
 * Require live stream and SET/CUR/END, else EINVAL. Push writes first; on push
 * error stop. Discard read buffer and clear EOF BEFORE underlying seek; CUR
 * uses logical pos plus offset as absolute SET. On seek failure set ERR and
 * retain old pos with buffer already discarded. On success publish returned
 * position. Signed target arithmetic is not overflow-checked.
 */
int fseek(FILE *stream, long offset, int whence);
/**
 * Return the live stream logical byte position, accounting for unread or
 * pending bytes, or-1 for NULL/handle0. Does not seek or query the provider.
 */
long ftell(FILE *stream);
/**
 * For a live stream, ignore fseek(0,SET) result then clear ERR even on
 * failure. NULL/handle0 does nothing; it does not guarantee successful
 * repositioning.
 */
void rewind(FILE *stream);

#endif /* KLIBC_STDIO_H */

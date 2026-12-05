/* KRES KonaOS edition: the catalog cache and the stepwise loader (card
 * program, run from the production shell by tests/test_kres_native.py).
 * A reader: it installs the read side only, through a table that
 * counts the adapter's reads.
 *
 *   kresload cache N  the host-packed /fs/CACHE.KPR: N resources
 *                      R0000.. (resource i: i % 200 bytes, byte j
 *                      (i * 7 + j) & 0xFF) and ZBIG (10,000 bytes,
 *                      byte j (j * 11 + (j >> 8) + 7) & 0xFF).  The
 *                      catalog cached in an XMEM object; a sorted walk,
 *                      every resource by name and its bytes checked;
 *                      the adapter reads counted during the lookups;
 *                      ZBIG loaded in steps of 1 to 4,096 bytes into
 *                      memory and (Zephyr-80 Mk2, up to 8,192) into
 *                      an XMEM object through views, each checked, and with the view
 *                      kept, each step's bytes read through it; a
 *                      cancel mid-load; ZBIG whole by name
 *                      (kres_xget), too long, and a missing name.
 *   kresload time PATH NAME..
 *                      each NAME looked up, the catalog cached (on
 *                      Zephyr-80 Mk2 through views), each
 *                      NAME looked up again; then the first NAME's
 *                      first 4 KiB loaded in 2 KiB steps and read
 *                      again with kres_read_direct (the harness times
 *                      the calls by the map's symbols).
 */

#include "kos.h"
#if defined(KOS_BOARD_MK2)
#include "zones.h"
#endif

#include "kos/kres.h"
#include "kos/kres_konaos.h"
#include "kos/errno.h"

#define CACHE_PATH "/fs/CACHE.KPR"
#define BIG_NAME   "ZBIG"
#define BIG_BYTES  10000u
#define LOAD_BYTES 4096u

/* The time mode builds the cache in place through views on Zephyr-80
 * Mk2 (the cache mode through xread/xwrite). */
#if defined(KOS_BOARD_MK2)
#define TIME_SPAN (&kres_span_xview)
#else
#define TIME_SPAN (&kres_span_xmem)
#endif

static unsigned char load_buf[LOAD_BYTES];

/* --- the counting adapter: every read through it is counted ----------- */

static unsigned int reads;

static int count_open(void *ctx, const char *path, unsigned int flags)
{
	return kres_io_konaos_read.open(ctx, path, flags);
}

static int count_close(void *ctx)
{
	return kres_io_konaos_read.close(ctx);
}

static int count_size(void *ctx, uint32_t *out)
{
	return kres_io_konaos_read.size(ctx, out);
}

static int count_read(void *ctx, void *buf, unsigned int size)
{
	++reads;
	return kres_io_konaos_read.read(ctx, buf, size);
}

static int count_seek(void *ctx, uint32_t offset)
{
	return kres_io_konaos_read.seek(ctx, offset);
}

static int count_sync(void *ctx)
{
	return kres_io_konaos_read.sync(ctx);
}

static const struct kres_io count_io = {
	count_open, count_close, count_size, count_read,
	(int (*)(void *, const void *, unsigned int))0,
	count_seek, count_sync,
	(int (*)(void *, uint32_t))0,
	(int (*)(void *, const char *, const char *))0,
	(int (*)(void *, const char *))0,
};

/* --- patterns ----------------------------------------------------------- */

static unsigned char big_byte(uint32_t j)
{
	return (unsigned char)((uint16_t)j * 11u + (uint16_t)(j >> 8) + 7u);
}

static void many_name(char *out, unsigned int i)
{
	unsigned int k;

	out[0] = 'R';
	for (k = 4u; k >= 1u; --k) {
		unsigned int next = i / 10u;

		out[k] = (char)('0' + (i - next * 10u));
		i = next;
	}
	out[5] = '\0';
}

/* The bytes of `length` at `buf` against ZBIG from `offset`: the
 * mismatches. */
static unsigned int big_bad(const unsigned char *buf, uint32_t offset,
			    unsigned int length)
{
	unsigned int bad = 0u;
	unsigned int j;

	for (j = 0u; j < length; ++j) {
		if (buf[j] != big_byte(offset + j)) {
			++bad;
		}
	}
	return bad;
}

/* ZBIG [offset, offset + length) in steps of `step` into load_buf. */
static void load_memory(kres_resource *big, uint32_t offset,
			unsigned int length, uint16_t step)
{
	struct kres_load l;
	unsigned int total = 0u;
	unsigned int steps = 0u;
	int got;

	memset(load_buf, 0xEE, sizeof(load_buf));
	got = kres_load_begin(&l, big, offset, length, load_buf);
	while (got >= 0) {
		got = kres_load_step(&l, step);
		if (got <= 0) {
			break;
		}
		total += (unsigned int)got;
		++steps;
	}
	printf("kresload: cache-load %u %u %u %d %u\r\n", (unsigned int)step,
	       total, steps, got, big_bad(load_buf, offset, length));
}

#if defined(KOS_BOARD_MK2)
/* ZBIG [offset, offset + length) into an object at `at` in steps of
 * `step`, then read back: the mismatches. */
static void load_xmem(kres_resource *big, unsigned int handle,
		      uint32_t offset, unsigned int length, uint32_t at,
		      uint16_t step)
{
	struct kres_xload x;
	unsigned int total = 0u;
	unsigned int bad = 0u;
	unsigned int done = 0u;
	int got;

	got = kres_xload_begin(&x, big, offset, length, handle, at,
			       ZONE_VIEW, 0u);
	while (got >= 0) {
		got = kres_load_step(&x.load, step);
		if (got <= 0) {
			break;
		}
		total += (unsigned int)got;
	}
	while (done < length) {
		unsigned int chunk = length - done;

		if (chunk > LOAD_BYTES) {
			chunk = LOAD_BYTES;
		}
		if (xread(handle, at + done, load_buf, chunk) != (int)chunk) {
			bad += chunk;
		} else {
			bad += big_bad(load_buf, offset + done, chunk);
		}
		done += chunk;
	}
	printf("kresload: cache-xload %u %u %d %u %u\r\n", (unsigned int)step,
	       total, got, bad, (unsigned int)x.view.id);
}

/* The same with the view kept: after every step, the last one too, the
 * step's bytes read where kres_xload_show shows them (as a caller
 * uploads them); then the cancel frees the kept view. */
static void load_xkeep(kres_resource *big, unsigned int handle,
		       uint32_t offset, unsigned int length, uint32_t at,
		       uint16_t step)
{
	struct kres_xload x;
	unsigned int total = 0u;
	unsigned int bad = 0u;
	unsigned int kept;
	int got;

	got = kres_xload_begin(&x, big, offset, length, handle, at,
			       ZONE_VIEW, KRES_XLOAD_KEEP);
	while (got >= 0) {
		const uint8_t *data;

		got = kres_xload_show(&x, step, &data);
		if (got <= 0) {
			break;
		}
		bad += big_bad(data, offset + total, (unsigned int)got);
		(void)vclose(&x.view);
		total += (unsigned int)got;
	}
	kept = x.view.id;
	(void)kres_load_cancel(&x.load);
	printf("kresload: cache-xkeep %u %u %d %u %u %u\r\n",
	       (unsigned int)step, total, got, bad, kept != 0u ? 1u : 0u,
	       (unsigned int)x.view.id);
}
#endif

static int kresload_cache(unsigned int n)
{
	struct kres_xspan span;
	struct kres_iter it;
	struct kres_info info;
	kres_container c;
	kres_resource r;
	char name[8];
	char previous[8];
	uint32_t bytes = 0u;
	unsigned int seen = 0u;
	unsigned int bad = 0u;
	unsigned int lookup_reads;
	unsigned int i;
	int handle;
	int result;

	result = kres_open(&c, CACHE_PATH, KRES_OPEN_READ);
	printf("kresload: cache-open %d\r\n", result);
	if (result < 0) {
		return 1;
	}
	result = kres_catalog_bytes(&c, &bytes);
	printf("kresload: cache-bytes %d %u\r\n", result,
	       (unsigned int)bytes);
	handle = xalloc((unsigned int)bytes, KOS_XMEM_FLAG_NONE);
	span.handle = (unsigned int)handle;
	span.base = 0u;
	result = handle < 0 ? handle
			    : kres_cache_catalog(&c, &kres_span_xmem, &span);
	printf("kresload: cache-catalog %d\r\n", result);
	if (result < 0) {
		return 1;
	}

	/* Lookups: no adapter read at all. */
	reads = 0u;
	(void)kres_iter_begin(&c, &it);
	previous[0] = '\0';
	while (kres_iter_next(&it, &info) > 0) {
		if (seen != 0u &&
		    strcmp(previous, (const char *)info.name) >= 0) {
			++bad;
		}
		memcpy(previous, info.name, 6u);
		previous[6] = '\0';
		++seen;
	}
	for (i = 0u; i < n; ++i) {
		many_name(name, i);
		if (kres_stat(&c, name, &info) != 0 ||
		    info.used_bytes != (uint32_t)(i % 200u)) {
			++bad;
		}
	}
	many_name(name, n);
	if (kres_get(&c, name, &r, KRES_OPEN_READ) != -KOS_ENOENT ||
	    kres_get(&c, "R", &r, KRES_OPEN_READ) != -KOS_ENOENT) {
		++bad;
	}
	lookup_reads = reads;
	printf("kresload: cache-walk %u\r\n", seen);

	/* Every resource by name, its lookup read-free, then its bytes. */
	for (i = 0u; i < n; ++i) {
		unsigned int before = reads;
		unsigned int length = i % 200u;
		unsigned int j;

		many_name(name, i);
		if (kres_get(&c, name, &r, KRES_OPEN_READ) != 0 ||
		    r.used_bytes != (uint32_t)length) {
			++bad;
			continue;
		}
		lookup_reads += reads - before;
		if (length == 0u) {
			continue;
		}
		if (kres_read(&r, load_buf, (uint16_t)length) !=
		    (int)length) {
			++bad;
			continue;
		}
		for (j = 0u; j < length; ++j) {
			if (load_buf[j] != (unsigned char)(i * 7u + j)) {
				++bad;
				break;
			}
		}
	}
	printf("kresload: cache-lookup-reads %u\r\n", lookup_reads);
	printf("kresload: cache-bad %u\r\n", bad);

	/* The loader. */
	result = kres_get(&c, BIG_NAME, &r, KRES_OPEN_READ);
	printf("kresload: cache-big %d %u\r\n", result,
	       (unsigned int)r.used_bytes);
	if (result == 0) {
		struct kres_load l;

		load_memory(&r, 0u, 64u, 1u);
		load_memory(&r, 100u, 1000u, 7u);
		load_memory(&r, 0u, LOAD_BYTES, 512u);
		load_memory(&r, 5000u, LOAD_BYTES, 4096u);
		load_memory(&r, BIG_BYTES - 3u, 3u, 4096u);
		/* A cancel mid-load: nothing left, nothing read after. */
		result = kres_load_begin(&l, &r, 0u, BIG_BYTES, load_buf);
		if (result == 0) {
			result = kres_load_step(&l, 512u);
		}
		(void)kres_load_cancel(&l);
		{
			unsigned int before = reads;
			int after = kres_load_step(&l, 512u);

			printf("kresload: cache-cancel %d %d %u\r\n", result,
			       after, reads - before);
		}
#if defined(KOS_BOARD_MK2)
		{
			int object = xalloc(0x6000u, KOS_XMEM_FLAG_NONE);
			struct kres_xload x;

			printf("kresload: cache-xobject %d\r\n", object);
			if (object >= 1) {
				load_xmem(&r, (unsigned int)object, 0u,
					  BIG_BYTES, 0x1F00u, 4096u);
				load_xmem(&r, (unsigned int)object, 0u,
					  BIG_BYTES, 0u, 2048u);
				load_xmem(&r, (unsigned int)object, 0u,
					  BIG_BYTES, 0u, 8192u);
				load_xmem(&r, (unsigned int)object, 300u,
					  700u, 0x1FF0u, 7u);
				load_xmem(&r, (unsigned int)object, 9000u,
					  1000u, 0x2001u, 512u);
				load_xkeep(&r, (unsigned int)object, 0u,
					   BIG_BYTES, 0x1F00u, 2048u);
				/* A whole resource by name: its bytes, too
				 * long for `max`, missing. */
				result = kres_xget(&c, BIG_NAME,
						   (unsigned int)object, 0x1F00u,
						   BIG_BYTES, ZONE_VIEW);
				{
					unsigned int bad = 0u;
					unsigned int done;

					for (done = 0u; done < BIG_BYTES;
					     done += LOAD_BYTES) {
						unsigned int n = BIG_BYTES - done;

						if (n > LOAD_BYTES) {
							n = LOAD_BYTES;
						}
						(void)xread((unsigned int)object,
							    0x1F00u + done, load_buf,
							    n);
						bad += big_bad(load_buf, done, n);
					}
					printf("kresload: cache-xget %d %u %d %d\r\n",
					       result, bad,
					       kres_xget(&c, BIG_NAME,
							 (unsigned int)object,
							 0u, BIG_BYTES - 1u,
							 ZONE_VIEW),
					       kres_xget(&c, "ZNONE",
							 (unsigned int)object,
							 0u, BIG_BYTES, ZONE_VIEW));
				}
				result = kres_xload_begin(&x, &r, 0u,
							  BIG_BYTES,
							  (unsigned int)object,
							  0x1000u, ZONE_VIEW,
							  0u);
				if (result == 0) {
					result = kres_load_step(&x.load,
								4096u);
				}
				(void)kres_load_cancel(&x.load);
				printf("kresload: cache-xcancel %d %d %u\r\n",
				       result, kres_load_step(&x.load, 512u),
				       (unsigned int)x.view.id);
				(void)xfree((unsigned int)object);
			}
		}
#endif
	}
	result = kres_close(&c);
	printf("kresload: cache-close %d\r\n", result);
	(void)xfree((unsigned int)handle);
	return 0;
}

static int kresload_time(int argc, char **argv)
{
	struct kres_xspan span;
	struct kres_load l;
	kres_container c;
	kres_resource r;
	uint32_t bytes = 0u;
	int handle;
	int result;
	int i;

	if (argc < 3) {
		return 1;
	}
	result = kres_open(&c, argv[1], KRES_OPEN_READ);
	printf("kresload: time-open %d %u\r\n", result,
	       (unsigned int)c.resource_count);
	if (result < 0) {
		return 1;
	}
	printf("kresload: mark time-uncached\r\n");
	for (i = 2; i < argc; ++i) {
		result = kres_get(&c, argv[i], &r, KRES_OPEN_READ);
		printf("kresload: time-get %s %d\r\n", argv[i], result);
	}
	result = kres_catalog_bytes(&c, &bytes);
	handle = xalloc((unsigned int)bytes, KOS_XMEM_FLAG_NONE);
	span.handle = (unsigned int)handle;
	span.base = 0u;
#if defined(KOS_BOARD_MK2)
	span.zone = ZONE_VIEW;
	span.view.id = 0u;
#endif
	if (result == 0) {
		result = handle < 0 ? handle
				    : kres_cache_catalog(&c, TIME_SPAN, &span);
	}
	printf("kresload: time-cache %d %u %u\r\n", result,
	       (unsigned int)bytes, (unsigned int)c.catalog_width);
	for (i = 2; i < argc; ++i) {
		result = kres_get(&c, argv[i], &r, KRES_OPEN_READ);
		printf("kresload: time-get %s %d\r\n", argv[i], result);
	}
	result = kres_get(&c, argv[2], &r, KRES_OPEN_READ);
	if (result == 0 && r.used_bytes >= LOAD_BYTES) {
		int a;
		int b;

		result = kres_load_begin(&l, &r, 0u, LOAD_BYTES, load_buf);
		a = kres_load_step(&l, 2048u);
		b = kres_load_step(&l, 2048u);
		(void)kres_seek(&r, 0u);
		printf("kresload: time-load %d %d %d %d\r\n", result, a, b,
		       kres_read_direct(&r, load_buf, 2048u));
	}
	result = kres_close(&c);
	printf("kresload: time-close %d\r\n", result);
	if (handle >= 1) {
		(void)xfree((unsigned int)handle);
	}
	return 0;
}

static unsigned int parse_count(const char *text)
{
	unsigned int n = 0u;

	while (*text >= '0' && *text <= '9') {
		n = n * 10u + (unsigned int)(*text - '0');
		++text;
	}
	return n;
}

/* The install context. */
static unsigned char kresload_ctx;

int main(int argc, char **argv)
{
	/* argv holds the command-tail words only: argv[0] is the mode. */
	kres_install(&count_io, &kresload_ctx);
	if (argc >= 2 && strcmp(argv[0], "cache") == 0) {
		return kresload_cache(parse_count(argv[1]));
	}
	if (argc >= 1 && strcmp(argv[0], "time") == 0) {
		return kresload_time(argc, argv);
	}
	printf("kresload: cache N|time PATH NAME..\r\n");
	return 1;
}

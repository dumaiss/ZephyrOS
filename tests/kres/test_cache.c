/* KRES host tests: the catalog cache and the stepwise loader.
 *
 * - The catalog cache: sealed containers of 0 to 1,024 resources; the
 *   size kres_catalog_bytes reports (entries x (longest name + 9) and
 *   2 bytes a hash slot);
 *   with the catalog cached, every resource opens by name, stats and
 *   walks in name order with no adapter read, misses are refused with
 *   none, and every payload reads back byte for byte; a mutable
 *   container and a closed one are refused; the close drops the cache.
 * - The loader: one resource loaded in steps of 1 byte to 4 KiB, with
 *   other reads between the steps, gives the resource's bytes and
 *   leaves its cursor alone; a cancel mid-load leaves nothing to step;
 *   a destination window opens and closes around each step, ends after
 *   the last one and is released by the cancel; ranges and step bounds
 *   are checked.
 *
 * Built twice: the cache in plain memory (kres_span_mem, shown whole,
 * and a span shown in windows as views show an object), and
 * (KRES_TEST_XMEM) in an XMEM object over the XMEM shim
 * (kres_span_xmem). */

#include "kres_test.h"

#include "kos/kres.h"

#if defined(KRES_TEST_XMEM)
#include "kos.h"
#include "kos/kres_konaos.h"
#endif

static uint8_t ctx;

static void install(void)
{
	mem_io_reset();
	mem_truncate_refuses_growth(1);
	kres_install_mut(mem_io(), &kres_cache_mem, &ctx);
}

static void name_of(unsigned int i, char *out)
{
	switch (i % 3u) {
	case 0u:
		sprintf(out, "room-%u-state-%u.img", i / 3u, i % 5u);
		break;
	case 1u:
		sprintf(out, "room-%u-state-%u.wht", i / 3u, i % 5u);
		break;
	default:
		sprintf(out, "t%u", i);
		break;
	}
}

static uint32_t payload_size(unsigned int i)
{
	return (uint32_t)((i * 53u) % 1300u);
}

static uint8_t payload_byte(unsigned int i, uint32_t j)
{
	return (uint8_t)(i * 13u + j * 5u + 3u);
}

static void build(const char *path, unsigned int n)
{
	unsigned int i;

	CHECK_EQ(kres_build_begin(path), 0);
	for (i = 0u; i < n; ++i) {
		char name[KRES_NAME_MAX + 1u];
		uint8_t buf[1300];
		uint32_t j;
		uint32_t size = payload_size(i);

		name_of(i, name);
		CHECK_EQ(kres_build_add(name), 0);
		for (j = 0u; j < size; ++j) {
			buf[j] = payload_byte(i, j);
		}
		if (size != 0u) {
			CHECK_EQ(kres_build_write(buf, (uint16_t)size),
				 (int)size);
		}
	}
	CHECK_EQ(kres_build_end(), 0);
}

/* --- the cache memory ------------------------------------------------- */

#if defined(KRES_TEST_XMEM)
static struct kres_xspan xspan;

static int cache_on(kres_container *c, uint32_t bytes)
{
	int handle = xalloc(bytes != 0u ? (unsigned int)bytes : 1u,
			    KOS_XMEM_FLAG_NONE);

	CHECK(handle >= 1);
	xspan.handle = (unsigned int)handle;
	xspan.base = 0u;
	return kres_cache_catalog(c, &kres_span_xmem, &xspan);
}

static void cache_off(void)
{
	CHECK_EQ(xfree(xspan.handle), 0);
}
#else
static uint8_t *memory;
static uint32_t memory_bytes;
/* Nonzero: the cache is shown as views are, up to the next multiple of
 * `window` bytes at a time (and never past its end). */
static uint32_t window;
static unsigned int maps;
static int mapped_now;

static int win_get(void *base, uint32_t offset, void *dst, uint16_t len)
{
	CHECK(!mapped_now);
	return kres_span_mem.get(base, offset, dst, len);
}

static int win_put(void *base, uint32_t offset, const void *src,
		   uint16_t len)
{
	CHECK(!mapped_now);
	return kres_span_mem.put(base, offset, src, len);
}

static uint8_t *win_map(void *base, uint32_t offset, uint16_t *len)
{
	uint32_t end = (offset / window + 1u) * window;

	CHECK(!mapped_now && *len != 0u && offset < memory_bytes);
	if (end > memory_bytes) {
		end = memory_bytes;
	}
	if (end - offset < *len) {
		*len = (uint16_t)(end - offset);
	}
	mapped_now = 1;
	++maps;
	return (uint8_t *)base + offset;
}

static void win_unmap(void *base)
{
	(void)base;
	CHECK(mapped_now);
	mapped_now = 0;
}

static const struct kres_span span_win = { win_get, win_put, win_map,
					   win_unmap };

static int cache_on(kres_container *c, uint32_t bytes)
{
	memory = malloc(bytes != 0u ? bytes : 1u);
	CHECK(memory != NULL);
	memory_bytes = bytes;
	return kres_cache_catalog(c, window != 0u ? &span_win : &kres_span_mem,
				  memory);
}

static void cache_off(void)
{
	free(memory);
	memory = NULL;
}
#endif

/* --- the catalog cache ------------------------------------------------ */

/* The hash slots: a power of two at least twice the entries. */
static uint32_t slots_for(unsigned int n)
{
	uint32_t slots = 2u;

	while (slots < 2u * n) {
		slots <<= 1;
	}
	return slots;
}

static void cache_case(unsigned int n)
{
	kres_container c;
	kres_resource r;
	struct kres_iter it;
	struct kres_info info;
	char name[KRES_NAME_MAX + 1u];
	char previous[KRES_NAME_MAX + 1u];
	uint32_t bytes;
	unsigned int longest = 0u;
	unsigned int seen = 0u;
	unsigned int reads;
	unsigned int i;

	install();
	build("cache.kpr", n);
	for (i = 0u; i < n; ++i) {
		name_of(i, name);
		if (strlen(name) > longest) {
			longest = (unsigned int)strlen(name);
		}
	}
	CHECK_EQ(kres_open(&c, "cache.kpr", KRES_OPEN_READ), 0);
	CHECK_EQ(kres_catalog_bytes(&c, &bytes), 0);
	CHECK_EQ(bytes, n * (longest + 9u) + 2u * slots_for(n));
	CHECK_EQ(cache_on(&c, bytes), 0);

	/* No adapter read from here to the payload reads. */
	reads = mem_count_reads();
	CHECK_EQ(kres_iter_begin(&c, &it), 0);
	previous[0] = '\0';
	while (kres_iter_next(&it, &info) > 0) {
		if (seen != 0u) {
			CHECK(strcmp(previous, (const char *)info.name) < 0);
		}
		strcpy(previous, (const char *)info.name);
		++seen;
	}
	CHECK_EQ(seen, n);
	for (i = 0u; i < n; ++i) {
		name_of(i, name);
		CHECK_EQ(kres_stat(&c, name, &info), 0);
		CHECK_EQ(info.used_bytes, payload_size(i));
		CHECK_EQ(strcmp((const char *)info.name, name), 0);
	}
	CHECK_EQ(kres_get(&c, "room-", &r, KRES_OPEN_READ), -KOS_ENOENT);
	CHECK_EQ(kres_get(&c, "zzz", &r, KRES_OPEN_READ), -KOS_ENOENT);
	CHECK_EQ(kres_get(&c, "!", &r, KRES_OPEN_READ), -KOS_ENOENT);
	CHECK_EQ(kres_get(&c, "room-0-state-0.imgx", &r, KRES_OPEN_READ),
		 -KOS_ENOENT);
	CHECK_EQ(mem_count_reads(), reads);

	/* Every resource by name: no catalog read, then its bytes. */
	for (i = 0u; i < n; ++i) {
		uint8_t buf[1300];
		uint32_t size = payload_size(i);
		uint32_t j;
		int got;

		name_of(i, name);
		reads = mem_count_reads();
		got = kres_get(&c, name, &r, KRES_OPEN_READ);
		CHECK_EQ(got, 0);
		CHECK_EQ(mem_count_reads(), reads);
		if (got != 0) {
			continue;
		}
		CHECK_EQ(r.used_bytes, size);
		CHECK_EQ(r.allocated_records,
			 size == 0u ? 1u : (size + 511u) / 512u);
		if (size == 0u) {
			continue;
		}
		got = kres_read(&r, buf, sizeof(buf));
		CHECK_EQ((uint32_t)got, size);
		for (j = 0u; j < size && got == (int)size; ++j) {
			if (buf[j] != payload_byte(i, j)) {
				CHECK(buf[j] == payload_byte(i, j));
				break;
			}
		}
	}
	CHECK_EQ(kres_close(&c), 0);
	CHECK(c.catalog_span == NULL);
	cache_off();

	/* Reopened, the container reads its catalog again. */
	if (n != 0u) {
		CHECK_EQ(kres_open(&c, "cache.kpr", KRES_OPEN_READ), 0);
		reads = mem_count_reads();
		name_of(n - 1u, name);
		CHECK_EQ(kres_get(&c, name, &r, KRES_OPEN_READ), 0);
		CHECK(mem_count_reads() > reads);
		CHECK_EQ(kres_close(&c), 0);
	}
}

static void cache_refusals(void)
{
	kres_container c;
	uint32_t bytes;

	install();
	CHECK_EQ(kres_create_container("mut.kpr"), 0);
	CHECK_EQ(kres_open(&c, "mut.kpr", KRES_OPEN_READ), 0);
	CHECK_EQ(kres_catalog_bytes(&c, &bytes), -KOS_EINVAL);
	CHECK_EQ(kres_cache_catalog(&c, &kres_span_mem, &ctx), -KOS_EINVAL);
	CHECK_EQ(kres_close(&c), 0);
	CHECK_EQ(kres_catalog_bytes(&c, &bytes), -KOS_EINVAL);
	build("cache.kpr", 3u);
	CHECK_EQ(kres_open(&c, "cache.kpr", KRES_OPEN_READ), 0);
	CHECK_EQ(kres_cache_catalog(&c, NULL, &ctx), -KOS_EINVAL);
	CHECK_EQ(kres_catalog_bytes(&c, NULL), -KOS_EINVAL);
	CHECK_EQ(kres_close(&c), 0);
}

/* --- the loader ------------------------------------------------------- */

#define BIG_BYTES 10000u

static uint8_t big_byte(uint32_t j)
{
	return (uint8_t)(j * 11u + (j >> 8) + 7u);
}

static void build_big(void)
{
	uint8_t buf[BIG_BYTES];
	uint32_t j;

	for (j = 0u; j < BIG_BYTES; ++j) {
		buf[j] = big_byte(j);
	}
	CHECK_EQ(kres_build_begin("big.kpr"), 0);
	CHECK_EQ(kres_build_add("a"), 0);
	CHECK_EQ(kres_build_write("first", 5u), 5);
	CHECK_EQ(kres_build_add("big"), 0);
	CHECK_EQ(kres_build_write(buf, BIG_BYTES), (int)BIG_BYTES);
	CHECK_EQ(kres_build_end(), 0);
}

static void load_case(uint16_t step, uint32_t offset, uint32_t length)
{
	static uint8_t out[BIG_BYTES + 16u];
	kres_container c;
	kres_resource big;
	kres_resource other;
	struct kres_load l;
	uint32_t total = 0u;
	uint32_t j;
	int got;

	CHECK_EQ(kres_open(&c, "big.kpr", KRES_OPEN_READ), 0);
	CHECK_EQ(kres_get(&c, "big", &big, KRES_OPEN_READ), 0);
	CHECK_EQ(kres_get(&c, "a", &other, KRES_OPEN_READ), 0);
	CHECK_EQ(kres_seek(&big, 17u), 0);
	memset(out, 0xEE, sizeof(out));
	CHECK_EQ(kres_load_begin(&l, &big, offset, length, out), 0);
	for (;;) {
		uint8_t word[5];

		got = kres_load_step(&l, step);
		if (got <= 0) {
			break;
		}
		CHECK(got <= (int)step);
		total += (uint32_t)got;
		/* Another read between the steps. */
		CHECK_EQ(kres_seek(&other, 0u), 0);
		CHECK_EQ(kres_read(&other, word, 5u), 5);
		CHECK_EQ(memcmp(word, "first", 5u), 0);
	}
	CHECK_EQ(got, 0);
	CHECK_EQ(total, length);
	for (j = 0u; j < length; ++j) {
		if (out[j] != big_byte(offset + j)) {
			CHECK(out[j] == big_byte(offset + j));
			break;
		}
	}
	CHECK_EQ(out[length], 0xEE);
	CHECK_EQ(big.cursor, 17u);
	CHECK_EQ(kres_load_step(&l, step), 0);
	CHECK_EQ(kres_close(&c), 0);
}

/* A destination window that records its operations. */
static uint8_t window_ops[64];
static unsigned int window_count;

static int record_window(struct kres_load *l, uint8_t op, uint16_t *room)
{
	(void)l;
	if (window_count < sizeof(window_ops)) {
		window_ops[window_count] = op;
	}
	++window_count;
	if (op == KRES_WINDOW_OPEN) {
		*room = 0x7FFFu;
	}
	return 0;
}

static unsigned int window_seen(uint8_t op)
{
	unsigned int n = 0u;
	unsigned int k;

	for (k = 0u; k < window_count && k < sizeof(window_ops); ++k) {
		n += window_ops[k] == op ? 1u : 0u;
	}
	return n;
}

static void load_tests(void)
{
	static const uint16_t steps[] = { 1u, 7u, 511u, 512u, 513u, 2048u,
					  4096u };
	static uint8_t out[BIG_BYTES];
	kres_container c;
	kres_resource big;
	struct kres_load l;
	unsigned int k;

	install();
	build_big();
	for (k = 0u; k < sizeof(steps) / sizeof(steps[0]); ++k) {
		load_case(steps[k], 0u, BIG_BYTES);
	}
	load_case(4096u, 300u, 5000u);
	load_case(7u, 9999u, 1u);
	load_case(1u, 0u, 1u);

	CHECK_EQ(kres_open(&c, "big.kpr", KRES_OPEN_READ), 0);
	CHECK_EQ(kres_get(&c, "big", &big, KRES_OPEN_READ), 0);
	/* Bounds. */
	CHECK_EQ(kres_load_begin(&l, &big, 0u, 0u, out), -KOS_EINVAL);
	CHECK_EQ(kres_load_begin(&l, &big, 1u, BIG_BYTES, out), -KOS_EINVAL);
	CHECK_EQ(kres_load_begin(&l, &big, BIG_BYTES + 1u, 1u, out),
		 -KOS_EINVAL);
	CHECK_EQ(kres_load_begin(&l, &big, 0u, 1u, NULL), -KOS_EINVAL);
	CHECK_EQ(kres_load_begin(&l, &big, BIG_BYTES - 1u, 1u, out), 0);
	CHECK_EQ(kres_load_step(&l, 0u), -KOS_EINVAL);
	CHECK_EQ(kres_load_step(&l, 0x8000u), -KOS_EINVAL);
	CHECK_EQ(kres_load_step(&l, 0x7FFFu), 1);
	CHECK_EQ(out[0], big_byte(BIG_BYTES - 1u));
	/* A cancel mid-load: nothing left to step, nothing read after. */
	CHECK_EQ(kres_load_begin(&l, &big, 0u, BIG_BYTES, out), 0);
	CHECK_EQ(kres_load_step(&l, 4096u), 4096);
	CHECK_EQ(kres_load_cancel(&l), 0);
	CHECK(l.container == NULL);
	CHECK_EQ(l.left, 0u);
	{
		unsigned int reads = mem_count_reads();

		CHECK_EQ(kres_load_step(&l, 4096u), 0);
		CHECK_EQ(mem_count_reads(), reads);
	}
	/* The window: open and close around every step, end once after the
	 * step that completes the load (no release: the window may keep
	 * its destination), release at the cancel that follows. */
	CHECK_EQ(kres_load_begin(&l, &big, 0u, 3000u, out), 0);
	l.window = record_window;
	window_count = 0u;
	CHECK_EQ(kres_load_step(&l, 2048u), 2048);
	CHECK_EQ(kres_load_step(&l, 2048u), 952);
	CHECK_EQ(window_count, 5u);
	CHECK_EQ(window_seen(KRES_WINDOW_OPEN), 2u);
	CHECK_EQ(window_seen(KRES_WINDOW_CLOSE), 2u);
	CHECK_EQ(window_ops[4], KRES_WINDOW_END);
	CHECK(l.container == NULL);
	CHECK_EQ(l.left, 0u);
	CHECK(l.dst == out + 3000u);
	CHECK_EQ(kres_load_step(&l, 2048u), 0);
	CHECK_EQ(window_count, 5u);
	CHECK_EQ(kres_load_cancel(&l), 0);
	CHECK_EQ(window_count, 6u);
	CHECK_EQ(window_ops[5], KRES_WINDOW_RELEASE);
	/* A load whose container closed is refused. */
	CHECK_EQ(kres_load_begin(&l, &big, 0u, BIG_BYTES, out), 0);
	CHECK_EQ(kres_close(&c), 0);
	CHECK_EQ(kres_load_step(&l, 16u), -KOS_EINVAL);
	CHECK_EQ(kres_load_cancel(&l), 0);
}

int main(void)
{
#if defined(KRES_TEST_XMEM)
	/* The shim's objects hold 32 KiB: 700 entries of 29 bytes and
	 * 2,048 slots. */
	static const unsigned int counts[] = { 0u, 1u, 8u, 9u, 413u, 700u };
#else
	static const unsigned int counts[] = { 0u, 1u, 8u, 9u, 413u, 1024u };
#endif
	unsigned int k;

	for (k = 0u; k < sizeof(counts) / sizeof(counts[0]); ++k) {
		cache_case(counts[k]);
	}
#if !defined(KRES_TEST_XMEM)
	/* Shown in windows: records across a window's end, a window too
	 * small for a record, entries across the end, a table that shows
	 * whole and one that does not. */
	for (window = 700u; window != 0u;
	     window = window == 700u ? 8192u : 0u) {
		for (k = 1u; k < sizeof(counts) / sizeof(counts[0]); ++k) {
			cache_case(counts[k]);
		}
	}
	CHECK(maps != 0u && !mapped_now);
#endif
	cache_refusals();
	load_tests();
	TEST_DONE();
}

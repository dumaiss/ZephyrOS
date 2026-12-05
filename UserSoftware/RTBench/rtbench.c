/* RTBench: file read cost with the RT clock running.
 *
 *     rtbench FILE [RATE [GAP]]
 *
 * Reads FILE (at most 4 MiB) front to back in 512, 2048 and 4096-byte
 * read() requests while the IO controller's RT clock runs at RATE Hz
 * (default 11025; 0 leaves the clock off) with a lane gap of GAP us
 * (default 28).  A small NMI handler counts the clock's ticks, and the
 * ticks time every request, so masked sections cannot slow the clock.
 * /dev/timer times each pass as well, for comparison.
 *
 * From the 512 and 2048-byte rows it splits a read's cost into a part
 * paid once per request and a part paid per 512-byte block:
 *     t512  = request + block
 *     t2048 = request + 4 * block
 */

#include "kos.h"
#include "kos/timer.h"
#include "kos/rt.h"

#define MAX_FILE_BYTES   0x00400000ul
#define MAX_REQUEST      4096u
#define ROWS             3u
#define DEFAULT_RATE     11025u
#define DEFAULT_GAP      28u

/* The handler and its 32-bit tick counter, in the RT region. */
#define HANDLER_AT       KOS_RT_REGION_BASE
#define TICKS_AT         (KOS_RT_REGION_BASE + 0x40u)
#define TICKS_LO         ((volatile unsigned int *)TICKS_AT)
#define TICKS_HI         ((volatile unsigned int *)(TICKS_AT + 2u))

/* A 32-bit counter, one byte at a time, so the handler pushes only AF
 * (KOS_RT_STACK_MAX): push af; then for each byte: ld a,(b); inc a;
 * ld (b),a; jr nz,done; done: pop af; retn.  88 T with the NMI
 * acknowledge when the low byte does not wrap. */
#define B_L(n) ((unsigned char)((TICKS_AT + (n)) & 0xFFu))
#define B_H(n) ((unsigned char)((TICKS_AT + (n)) >> 8))
static const unsigned char handler[] = {
	0xF5,
	0x3A, B_L(0), B_H(0), 0x3C, 0x32, B_L(0), B_H(0), 0x20, 0x19,
	0x3A, B_L(1), B_H(1), 0x3C, 0x32, B_L(1), B_H(1), 0x20, 0x10,
	0x3A, B_L(2), B_H(2), 0x3C, 0x32, B_L(2), B_H(2), 0x20, 0x07,
	0x3A, B_L(3), B_H(3), 0x3C, 0x32, B_L(3), B_H(3),
	0xF1, 0xED, 0x45
};

static const unsigned int sizes[ROWS] = { 512u, 2048u, 4096u };

struct row {
	uint32_t requests;
	uint32_t total;     /* ticks (or timer counts with the clock off) */
	uint32_t worst;
	uint32_t timer;     /* /dev/timer counts for the pass */
};

static unsigned char buffer[MAX_REQUEST];
static struct row rows[ROWS];
static unsigned int rate;
static int clock_handle;

static uint32_t mul_small(uint32_t value, unsigned int factor)
{
	uint32_t result = 0u;

	while (factor != 0u) {
		if ((factor & 1u) != 0u) {
			result += value;
		}
		factor >>= 1;
		value <<= 1;
	}
	return result;
}

static uint32_t parse_u(const char *text)
{
	uint32_t value = 0u;

	while (*text >= '0' && *text <= '9') {
		value = mul_small(value, 10u) + (uint32_t)(*text - '0');
		++text;
	}
	return value;
}

static uint32_t ticks_now(void)
{
	unsigned int lo;
	unsigned int hi;

	do {
		hi = *TICKS_HI;
		lo = *TICKS_LO;
	} while (hi != *TICKS_HI);
	return ((uint32_t)hi << 16) | lo;
}

static uint32_t timer_counts(void)
{
	uint32_t now = 0u;

	(void)timer_now(clock_handle, &now);
	return now;
}

static uint32_t clock_now(void)
{
	return rate != 0u ? ticks_now() : timer_counts();
}

/* Hundredths of a millisecond. */
static uint32_t to_ms100(uint32_t counts)
{
	uint32_t whole;
	uint32_t rest;

	if (rate == 0u) {
		return (timer_us(counts) + 5u) / 10u;
	}
	whole = counts / rate;
	rest = counts - mul_small(whole, rate);
	return mul_small(mul_small(whole, 1000u), 100u) +
	       mul_small(mul_small(rest, 1000u), 100u) / rate;
}

static void print_ms(uint32_t ms100)
{
	printf("%lu.%02u", (unsigned long)(ms100 / 100u),
	       (unsigned int)(ms100 % 100u));
}

static int run_row(int file, uint32_t size, unsigned int request,
		   struct row *out)
{
	uint32_t remaining = size;
	uint32_t timer_before = timer_counts();
	int result;

	result = (int)seek((unsigned int)file, 0l, KFS_SEEK_SET);
	if (result < 0) {
		return result;
	}
	while (remaining >= request) {
		uint32_t before = clock_now();
		uint32_t spent;

		result = read((unsigned int)file, buffer, request);
		spent = clock_now() - before;
		if (result < 0) {
			return result;
		}
		if ((unsigned int)result != request) {
			return -KOS_EIO;
		}
		out->total += spent;
		if (spent > out->worst) {
			out->worst = spent;
		}
		++out->requests;
		remaining -= request;
	}
	out->timer = timer_counts() - timer_before;
	return 0;
}

static void report(void)
{
	unsigned int i;
	uint32_t per512[ROWS];

	printf("\r\nsize  requests  total ms  ms/request  ms/512B  worst ms  timer ms\r\n");
	for (i = 0u; i < ROWS; ++i) {
		const struct row *r = &rows[i];
		uint32_t mean = r->requests != 0u ? to_ms100(r->total) / r->requests : 0u;

		per512[i] = mean / (sizes[i] / 512u);
		printf("%4u  %8lu  ", sizes[i], (unsigned long)r->requests);
		print_ms(to_ms100(r->total));
		console_puts("  ");
		print_ms(mean);
		console_puts("  ");
		print_ms(per512[i]);
		console_puts("  ");
		print_ms(to_ms100(r->worst));
		console_puts("  ");
		print_ms(timer_us(r->timer) / 10u);
		console_puts("\r\n");
	}
	{
		/* t512 = a + b, t2048 = a + 4b (one request each) */
		uint32_t t512 = per512[0];
		uint32_t t2048 = mul_small(per512[1], 4u);

		if (t2048 >= t512 && mul_small(t512, 4u) >= t2048) {
			console_puts("\r\nper request ");
			print_ms((mul_small(t512, 4u) - t2048) / 3u);
			console_puts(" ms, per 512 B block ");
			print_ms((t2048 - t512) / 3u);
			console_puts(" ms\r\n");
		} else {
			console_puts("\r\nsplit: rows do not fit request + block\r\n");
		}
	}
}

int main(int argc, char **argv)
{
	struct kfs_stat info;
	unsigned int gap = DEFAULT_GAP;
	unsigned int i;
	int file;
	int result;

	if (argc < 1) {
		console_puts("usage: rtbench FILE [RATE [GAP]]\r\n");
		return 1;
	}
	rate = DEFAULT_RATE;
	if (argc > 1) {
		rate = (unsigned int)parse_u(argv[1]);
	}
	if (argc > 2) {
		gap = (unsigned int)parse_u(argv[2]);
	}
	if (rate != 0u && (rate < KOS_RT_RATE_MIN || rate > KOS_RT_RATE_MAX)) {
		printf("rtbench: rate %u out of range\r\n", rate);
		return 1;
	}
	result = stat(argv[0], &info);
	if (result < 0 || info.type != KFS_TYPE_FILE || info.size < MAX_REQUEST) {
		printf("rtbench: %s: not a file of 4 KiB or more (%d)\r\n",
		       argv[0], result);
		return 2;
	}
	if (info.size > MAX_FILE_BYTES) {
		info.size = MAX_FILE_BYTES;
	}
	clock_handle = timer_open();
	if (clock_handle < 0) {
		printf("rtbench: timer unavailable (%d)\r\n", clock_handle);
		return 2;
	}
	file = open(argv[0], KFS_O_READ);
	if (file < 0) {
		printf("rtbench: open failed (%d)\r\n", file);
		return 2;
	}
	if (rate != 0u) {
		*TICKS_LO = 0u;
		*TICKS_HI = 0u;
		memcpy((void *)HANDLER_AT, handler, sizeof handler);
		result = rt_gap(gap);
		if (result >= 0) {
			result = rt_open((void *)HANDLER_AT, rate);
		}
		if (result < 0) {
			printf("rtbench: RT clock unavailable (%d)\r\n", result);
			(void)close((unsigned int)file);
			return 2;
		}
		printf("rtbench: RT clock %u Hz, gap %u us, %lu bytes\r\n",
		       rate, gap, (unsigned long)info.size);
	} else {
		printf("rtbench: RT clock off, %lu bytes\r\n",
		       (unsigned long)info.size);
	}
	for (i = 0u; i < ROWS; ++i) {
		rows[i].requests = 0u;
		rows[i].total = 0u;
		rows[i].worst = 0u;
		rows[i].timer = 0u;
		result = run_row(file, info.size, sizes[i], &rows[i]);
		if (result < 0) {
			printf("rtbench: read failed at size %u (%d)\r\n",
			       sizes[i], result);
			break;
		}
	}
	if (rate != 0u) {
		(void)rt_close();
	}
	(void)close((unsigned int)file);
	if (result < 0) {
		return 3;
	}
	report();
	return 0;
}

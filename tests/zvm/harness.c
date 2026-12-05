/* One script interpreter for both Z-machine cores.  Built on the host
 * against libzvm's C sources (the oracle) and with SDCC against the Z80
 * assembly core (run in tests/z80sim.py).  The script is a byte stream of
 * zvm.h calls; every call appends its results to the result stream, and
 * the output and status callbacks append theirs as they happen.  The
 * stream formats are documented in tests/zvm/zvmcase.py. */
#include "zvm.h"
#if defined(__SDCC)
#define SCRIPT ((const uint8_t *)0x4800)
#define RESULT ((uint8_t *)0x5000)
#define RESULT_SIZE 0x3000u
#define STORY ((uint8_t *)0x8000)
/* Backend stubs serviced by the test (tests/zvm/target_rt.asm). */
zvm_error_t hb_read(void *user, uint32_t address, uint8_t *value);
zvm_error_t hb_write(void *user, uint32_t address, uint8_t value);
uint8_t *hb_page(void *user, uint32_t address, uint8_t write);
void hb_close(void);
void hb_dump(void);
extern volatile uint8_t hb_gen, hb_scope;
#else
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zvm_internal.h"
static uint8_t *SCRIPT, *RESULT, *STORY;
static uint8_t *memory_story;
#define RESULT_SIZE 0x100000u
static zvm_error_t hb_read(void *user, uint32_t address, uint8_t *value)
{
	(void)user;
	*value = memory_story[address];
	return ZVM_OK;
}
static zvm_error_t hb_write(void *user, uint32_t address, uint8_t value)
{
	(void)user;
	memory_story[address] = value;
	return ZVM_OK;
}
#endif

static zvm_t vm;
#if defined(__SDCC)
static uint16_t out_n;
#else
static uint32_t out_n;
#endif
static const uint8_t *sp;

static void put(uint8_t b)
{
	if (out_n < RESULT_SIZE)
		RESULT[out_n++] = b;
}
static void put16(uint16_t w)
{
	put((uint8_t)w);
	put((uint8_t)(w >> 8));
}
static void put32(uint32_t l)
{
	put16((uint16_t)l);
	put16((uint16_t)(l >> 16));
}
static uint8_t get8(void)
{
	return *sp++;
}
static uint16_t get16(void)
{
	uint16_t w = sp[0] | ((uint16_t)sp[1] << 8);
	sp += 2;
	return w;
}
static uint32_t get32(void)
{
	uint32_t l = get16();
	return l | ((uint32_t)get16() << 16);
}

static zvm_error_t output(void *user, uint8_t channel, uint8_t byte)
{
	(void)user;
	put('o');
	put(channel);
	put(byte);
	return ZVM_OK;
}
static zvm_error_t status(void *user, uint16_t location, uint16_t v1, uint16_t v2, uint8_t mode)
{
	(void)user;
	put('s');
	put16(location);
	put16(v1);
	put16(v2);
	put(mode);
	return ZVM_OK;
}

static zvm_status_t run(uint16_t budget)
{
	zvm_status_t st;
#if defined(__SDCC)
	hb_scope = 1;
	st = zvm_run(&vm, budget);
	hb_scope = 0;
	hb_gen = 0xff;
	hb_close();
#else
	st = zvm_run(&vm, budget);
#endif
	return st;
}

#if !defined(__SDCC)
/* The oracle's state: what the target test reads from the core's memory. */
static void internal(void)
{
	zvm_state_t *s = ZVM_STATE(&vm);
	uint16_t k, f;
	put16(s->sp);
	for (k = 0; k < s->sp; ++k)
		put16(s->stack[k]);
	put(s->frame_count);
	for (f = 0; f < s->frame_count; ++f) {
		zvm_frame_t *fr = &s->frames[f];
		put32(f ? fr->return_pc : 0);
		put16(fr->stack_base);
		put(fr->local_count);
		for (k = 0; k < fr->local_count; ++k)
			put16(fr->locals[k]);
		put(f ? fr->store_var : 0);
		put(f ? fr->has_store : 0);
		put(f ? fr->argument_count : 0);
	}
	put16(s->random_state);
	put16(s->pending_text);
	put16(s->pending_parse);
	put(s->input_pending);
}
#endif

static void interpret(void)
{
	uint8_t op, b, c, d, cap, len, k;
	uint16_t w, n;
	uint32_t a;
	zvm_error_t e;
	for (;;) {
		op = get8();
		if (op == '.')
			break;
		/* A run's callbacks come before its record. */
		if (op != 'R' && op != 'U')
			put(op);
		switch (op) {
		case 'I':
			a = get32();
			put(zvm_init(&vm, STORY, a));
			break;
		case 'M':
			a = get32();
			b = get8();
#if defined(__SDCC)
			put(zvm_init_memory(&vm, hb_read, hb_write, (void *)0x1234, a));
			if (b)
				put(zvm_set_page_access(&vm, hb_page, &hb_gen));
			else
				put(0);
#else
			put(zvm_init_memory(&vm, hb_read, hb_write, (void *)0x1234, a));
			put(0);
			(void)b;
#endif
			break;
		case 'V':
			b = get8();
			w = get16();
			n = get16();
#if defined(__SDCC)
			put(zvm_set_resident(&vm, b, (uint8_t *)w, n));
#else
			put(0);
			(void)b;
#endif
			break;
		case 'O':
			put(zvm_set_output_callback(&vm, get8() ? output : (zvm_output_fn)0, 0));
			break;
		case 'S':
			put(zvm_set_status_callback(&vm, get8() ? status : (zvm_status_fn)0, 0));
			break;
		case 'R':
			b = (uint8_t)run(get16());
			put(op);
			put(b);
			break;
		case 'U': {
			zvm_status_t st;
			w = get16();
			n = get16();
			do
				st = run(w);
			while (st == ZVM_YIELDED && --n);
			put(op);
			put(st);
			break;
		}
		case 'T':
			e = zvm_submit_input(&vm, (const char *)sp);
			while (*sp)
				++sp;
			++sp;
			put(e);
			break;
		case 'D': {
			uint16_t from = get16();
			n = get16();
			put16(n);
			put(zvm_status(&vm));
			put(zvm_error(&vm));
			put32(zvm_program_counter(&vm));
			put32(zvm_fault_address(&vm));
			put(zvm_fault_opcode(&vm));
			put32(zvm_previous_address(&vm));
			for (w = 0; w < n; ++w) {
				b = 0;
				put(zvm_read_byte(&vm, (uint16_t)(from + w), &b));
				put(b);
			}
			break;
		}
		case 'B':
			b = 0;
			a = get32();
			put(zvm_read_byte(&vm, a, &b));
			put(b);
			break;
		case 'W':
			w = 0;
			a = get32();
			put(zvm_read_word(&vm, a, &w));
			put16(w);
			break;
		case 'X':
			a = get32();
			put(zvm_write_byte(&vm, a, get8()));
			break;
		case 'P':
			put(zvm_stack_push(&vm, get16()));
			break;
		case 'Q':
			w = 0;
			put(zvm_stack_pop(&vm, &w));
			put16(w);
			break;
		case 'G':
			w = 0;
			put(zvm_global(&vm, get8(), &w));
			put16(w);
			break;
		case 'K':
			w = 0;
			put(zvm_zork_room(&vm, &w));
			put16(w);
			break;
		case 'L':
			b = c = d = 0;
			put(zvm_object_links(&vm, get8(), &b, &c, &d));
			put(b);
			put(c);
			put(d);
			break;
		case 'A':
			b = get8();
			c = get8();
			d = 0;
			put(zvm_object_attribute(&vm, b, c, &d));
			put(d);
			break;
		case 'Y': {
			uint8_t buf[64];
			b = get8();
			c = get8();
			cap = get8();
			len = 0;
			e = zvm_object_property(&vm, b, c, buf, cap, &len);
			put(e);
			put(len);
			if (e == ZVM_OK)
				for (k = 0; k < len; ++k)
					put(buf[k]);
			break;
		}
		case 'Z':
			put(zvm_seed_random(&vm, get16()));
			break;
		case 'C':
			put(zvm_set_story_checksum(&vm, get16()));
			break;
		case 'E':
			put(zvm_reset(&vm));
			break;
		case 'F':
			zvm_release(&vm);
			break;
		case 'N':
#if defined(__SDCC)
			hb_dump();
#else
			internal();
#endif
			break;
		default:
			put('?');
			return;
		}
	}
}

#if defined(__SDCC)
uint16_t result_n;
void main(void)
{
	sp = SCRIPT;
	interpret();
	result_n = out_n;
}
#else
static uint8_t *slurp(const char *path, long *n)
{
	FILE *f = fopen(path, "rb");
	uint8_t *p;
	if (!f)
		exit(2);
	fseek(f, 0, SEEK_END);
	*n = ftell(f);
	rewind(f);
	p = malloc(*n + 1);
	if (!p || fread(p, 1, *n, f) != (size_t)*n)
		exit(2);
	fclose(f);
	return p;
}
int main(int argc, char **argv)
{
	long n, m;
	if (argc != 3)
		return 2;
	STORY = slurp(argv[1], &n);
	memory_story = slurp(argv[1], &n);
	SCRIPT = slurp(argv[2], &m);
	RESULT = malloc(RESULT_SIZE);
	sp = SCRIPT;
	interpret();
	fwrite(RESULT, 1, out_n, stdout);
	return 0;
}
#endif

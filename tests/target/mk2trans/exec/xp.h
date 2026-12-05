/* Executable-zone proof image: the program's shared declarations
 * (test-only; tests/test_mk2_transitions.py). */

#ifndef XP_H
#define XP_H

/* Set by each target as it runs (the refusal tests check none ran). */
extern volatile unsigned char xp_ran;
extern volatile unsigned char xp_rec_entries;
extern unsigned int xp_sum_block[3];

#define XP_RAN_A 0x01u
#define XP_RAN_B 0x02u
#define XP_RAN_C 0x04u
#define XP_RAN_BANKED 0x08u

unsigned int xp_sum(unsigned int *block);

/* Veneers (xp_veneers.asm): ordinary calls to the generated names. */
void xv_anop(void);
unsigned char xv_a8(unsigned char a, unsigned int b);
unsigned int xv_a16(unsigned int a, unsigned int b);
unsigned long xv_a32(unsigned long a, unsigned char b, unsigned int c);
unsigned int xv_astk(unsigned char a, unsigned char b, unsigned char c,
		     unsigned int d);
unsigned int xv_aba(unsigned int x);
unsigned int xv_a_leaf(unsigned int x);
unsigned int xv_a_self(unsigned char n);
unsigned int xv_a_to_c(unsigned int x);
unsigned int xv_a_sys(void);
unsigned int xv_a_rec(unsigned char n);
unsigned int xv_a_data(void);
unsigned int xv_b_mid(unsigned int x);
unsigned int xv_b_rec(unsigned char n);
unsigned int xv_c_back(unsigned int x);
unsigned int xv_bad_data(unsigned int a, unsigned int b);
unsigned int xv_bad_id(unsigned int a, unsigned int b);

/* __banked definitions in permanent code (bank ordinal 0: a plain call). */
void pk_nop(void) __banked;
unsigned int pk_add(unsigned int a, unsigned int b) __banked;

/* __banked definitions in the overlays. */
void bk_nop(void) __banked;
unsigned long bk_a32(unsigned long a, unsigned char b) __banked;
unsigned int bk_b16(unsigned int a, unsigned int b) __banked;
unsigned char bk_c8(unsigned char a) __banked;
unsigned int bk_reca(unsigned char n) __banked;
unsigned int bk_recb(unsigned char n) __banked;

#endif

/* The executable-zone acceptance program's shared declarations
 * (ezaccept.c, its CODE segments ezaccept_a.c, ezaccept_b.c and
 * ezaccept_c.c; tests/test_exec_zones.py). */

#ifndef EZACCEPT_H
#define EZACCEPT_H

#include "kos.h"

/* Permanent: the sum of the first 64 bytes a zone shows. */
unsigned char ez_zone_sum(unsigned int base);

/* Permanent state the segments report into. */
extern unsigned char ez_seen_a;
extern unsigned char ez_seen_c;
extern unsigned char ez_ta;
extern unsigned char ez_tb;
extern int ez_child_status;

/* Permanent: the event handler (ezaccept_ev.c) and what it reports. */
extern struct kview handler_view;
extern volatile unsigned int deliveries;
extern volatile unsigned int handler_opened;
void on_timer(unsigned int count, unsigned int missed);

/* Segment `ova` (CODE zone exa, 8000h). */
unsigned char a_token(void);
unsigned long a_mix(unsigned char x, unsigned int y, unsigned long z);
unsigned int a_recurse(unsigned int n);
unsigned int a_sum(const unsigned char *p, unsigned int length);
int a_file_into(void *buffer, unsigned int length);
int a_child(const struct kview *v);

/* Segment `ovb` (CODE zone exa, 8000h). */
unsigned char b_token(void);
unsigned int b_recurse(unsigned int n);

/* Segment `ovc` (CODE zone exb, 6000h). */
unsigned char c_token(void);
unsigned long c_nested(unsigned long z);

#endif

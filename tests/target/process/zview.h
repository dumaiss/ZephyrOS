/* The placed data-zone probe's home-zone functions (zview_home.c, pinned
 * to the home zone at 8000h by the Makefile) and its bulk
 * (zview_bulk.asm, placed wherever it fits). */
#ifndef ZVIEW_H
#define ZVIEW_H

unsigned int home_sum(const unsigned char *p, unsigned int length);
void home_fill(unsigned char *p, unsigned char value, unsigned int length);
unsigned int bulk_mark(void);

#endif

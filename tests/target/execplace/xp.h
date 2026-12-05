/* Placement fixtures (test-only): the functions of every segment. */
#ifndef XP_H
#define XP_H

int perm_add(int a, int b);
int a_entry(int x);
int a_back(int x);
int b_entry(int x);
int c_entry(int x);
int c_banked(int x) __banked;
extern const unsigned char lvl_table[256];
extern unsigned char lvl_state[64];
extern unsigned char perm_state[32];

#endif

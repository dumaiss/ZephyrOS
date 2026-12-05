/* Permanent: calls into two overlays of one CODE zone and one of another,
 * reads a bound DATA segment (test-only fixture). */
#include "xp.h"

unsigned char perm_state[32];

int perm_add(int a, int b)
{
    return a + b + perm_state[0];
}

int main(void)
{
    int r = a_entry(1) + c_entry(2) + c_banked(3);
    return r + lvl_table[3] + lvl_state[1];
}

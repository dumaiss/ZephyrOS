/* Overlay A (zone exec): calls overlay B in the same zone, overlay C in
 * another zone and permanent code (test-only fixture). */
#include "xp.h"

int a_entry(int x)
{
    return b_entry(x) + c_entry(x) + perm_add(x, 1);
}

int a_back(int x)
{
    return x * 3;
}

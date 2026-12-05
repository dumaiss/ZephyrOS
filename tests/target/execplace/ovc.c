/* Overlay C (zone aux): calls back into overlay A of zone exec. */
#include "xp.h"

int c_entry(int x)
{
    return a_back(x) - 1;
}

/* A __banked entry: callers reach it through the SDK's banked adapter
 * with its bank ordinal, which the placer sets to this segment's. */
int c_banked(int x) __banked
{
    return x + 11;
}

/* Overlay B (zone exec, sharing it with A): calls back into A. */
#include "xp.h"

int b_entry(int x)
{
    return a_back(x) + 7;
}

/* Native CODE segment `far`: a banked entry adds two values.
 * Its loader-prepared CODE view is independent of the caller's DATA view.
 */

#include "kos.h"

int fardata_far_sum(int a, int b) __banked
{
	return a + b;
}

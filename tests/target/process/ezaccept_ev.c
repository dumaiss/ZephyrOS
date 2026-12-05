/* ezaccept's event handler, permanent: it counts deliveries and opens a
 * DATA view it leaves open (the event return closes it). */

#include "kos.h"
#include "zones.h"
#include "ezaccept.h"

struct kview handler_view;
volatile unsigned int deliveries;
volatile unsigned int handler_opened;

void on_timer(unsigned int count, unsigned int missed)
{
	(void)missed;
	deliveries += count;
	if (vopen(&handler_view) == 0) {
		++handler_opened;
	}
}

; The placed data-zone probe's bulk (zview.c): one function and 12,000
; bytes of code space behind it, more than the room below the probe's
; data zone, so the placer must keep the resident zone below the zone and
; place code in the home zone.

	.module zview_bulk

	.globl _bulk_mark

	.area _CODE

; unsigned int bulk_mark(void);  returns 5A5Ah.
_bulk_mark::
	ld	de,#0x5A5A
	ret
	.ds	12000

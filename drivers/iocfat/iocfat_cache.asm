; -----------------------------------------------------------------------------
; The IOC-FAT block cache's storage: BSS in this driver's bulk segment, which
; the packer places in driver-domain boot/bulk tier (0000h-5FFFh) and the loader
; zeroes and registers as the driver's bulk extent.  The driver never
; addresses it: it reaches the extent only through the nucleus's bulk_read,
; bulk_write and bulk_copy_out, by offset.  Layout (iocfat.c, IOCFAT_CACHE_*): 32 block
; slots of 512 bytes, then 8 file-path records of 128 bytes.
; -----------------------------------------------------------------------------

	.module iocfat_cache

	.area _FSCACHE

iocfat_cache_extent:
	.ds	32 * 512 + 8 * 128

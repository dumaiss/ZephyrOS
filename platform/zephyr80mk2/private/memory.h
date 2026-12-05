/* Layout ownership: kernel boot initializes mirrors and permanent page0/common
 * regions; lifecycle owns process images; DAT/IRQ/driver gates own reserved
 * stacks. Sizes below are reservations, not measured call-chain maxima.
 * KOS_DAT_ENTRIES is eight per context (hardware.h), sixteen slots total. */

/* Zephyr-80 Mk2 memory-map constants (C visible).
 *
 * The common page (architecture 2.7.2): DAT entries 7 and 15 name the
 * same SRAM page, so logical E000h-FFFFh is the same memory in the system
 * and the working bank. Common memory includes DAT state (see memory.inc).
 * Keep this file
 * value-identical with memory.inc (parity-tested).
 */

#ifndef ZEPHYR80MK2_MEMORY_H
#define ZEPHYR80MK2_MEMORY_H

/* The low entry stubs every page-0 image carries (0000h-00FFh). */
#define KOS_PAGE_ZERO_END           0x0100u
#define KOS_NMI_ENTRY               0x0066u
/* The view vector (RST 28h): JP kos_view_entry in every program
 * page-0 image (kernel/memory/mk2/view_ops.asm). */
#define KOS_VIEW_VECTOR             0x0028u

/* The system DAT after the boot: entry 0 the system page-0 image (a
 * caller's page 0 for a syscall crossing), entries 1-2 fixed nucleus pages,
 * entries 3-4 selected cold code (or driver domain), entries 5-6 copy windows,
 * entry 7 the common page
 * (see memory.inc). */
#define KOS_NUCLEUS_BASE            0x2000u
#define KOS_NUCLEUS_END             0xA000u
#define KOS_NUCLEUS_FIRST_ENTRY     1u
#define KOS_NUCLEUS_ENTRIES         4u
#define KOS_SYSTEM_PAGE0            0x40u
#define KOS_NUCLEUS_FIRST_PAGE      0x41u
#define KOS_COMMON_PAGE             0x7Fu

/* The ROM image: 512 KiB, 64 pages; ROM pages 00h-07h hold the linked
 * image's logical pages and cold set 1, the recovery store follows (see
 * memory.inc). */
#define KOS_ROM_IMAGE_SIZE          0x80000u
#define KOS_ROM_IMAGE_PAGES         0x08u
#define KOS_ROMFS_FIRST_PAGE        0x08u
#define KOS_ROMFS_PAGE_COUNT        36u
#define KOS_ROMFS_WINDOW_SIZE       0x2000u
#define KOS_ROMFS_CAPACITY          0x48000u
#define KOS_ROMFS_STAGING_SIZE      128u

/* The cold sets: page pairs linked at 6000h-9FFFh and mapped at system
 * entries KOS_COLD_FIRST_ENTRY-+1; set n is ROM pages
 * KOS_COLD_FIRST_ROM_PAGE + 2n, + 2n + 1, copied at boot to SRAM
 * KOS_COLD_FIRST_PAGE + 2n, + 2n + 1 (see memory.inc). */
#define KOS_COLD_SETS               2u
#define KOS_COLD_FIRST_ENTRY        3u
#define KOS_COLD_FIRST_ROM_PAGE     0x03u
#define KOS_COLD_FIRST_PAGE         0x43u

/* The driver domain: logical driver layout on up to KOS_DRIVER_DOMAIN_PAGES
 * allocated pages, its pages 3-6 mapped at system entries
 * KOS_DRIVER_DOMAIN_FIRST_ENTRY onwards for a driver's code (see
 * memory.inc). */
#define KOS_DRIVER_DOMAIN_PAGES     7u
#define KOS_DRIVER_DOMAIN_FIRST_ENTRY 3u
#define KOS_DRIVER_DOMAIN_ENTRIES   4u

/* Fixed driver-call stack below ISR stack; IPC may use per-driver private stacks. */
#define KOS_DRIVER_STACK_BASE       0x5D00u
#define KOS_DRIVER_STACK_TOP        0x5F00u
#define KOS_DRIVER_STACK_SIZE       0x0200u

/* The system bank's ISR stack: the top of logical page 2. */
#define KOS_IRQ_ISR_STACK_BASE      0x5F00u
#define KOS_IRQ_ISR_STACK_TOP       0x6000u
#define KOS_IRQ_ISR_STACK_SIZE      0x0100u

/* The common page and its packed-run ceiling. */
#define KOS_COMMON_BASE             0xE000u
#define KOS_COMMON_CEILING          0x0C00u
#define KOS_STACK_INIT_SP           0x0000u
#define KOS_GATE_STACK_SIZE         384u

/* The real-time interrupt's vector and its idle RETN. */
#define KOS_RT_VECTOR               0xEF08u
#define KOS_RT_IDLE                 0xEF0Bu

/* DAT state: the bank mirrors, the control mirror and the identity of
 * the image the working bank holds. */
#define KOS_DAT_STATE_BASE          0xEF10u
#define KOS_DAT_SYSTEM              0xEF10u
#define KOS_DAT_WORKING             0xEF18u
#define KOS_DAT_CONTROL             0xEF20u
#define KOS_DAT_CACHED              0xEF21u
#define KOS_DAT_STATE_SIZE          0x0013u

/* The nucleus's copy windows: two system entries it remaps to move bytes
 * between pages (an object, a caller's buffer, a program image) without
 * staging them.  No interrupt path uses them. */
#define KOS_DAT_COPY_SRC_ENTRY      5u
#define KOS_DAT_COPY_SRC_BASE       0xA000u
#define KOS_DAT_COPY_DST_ENTRY      6u
#define KOS_DAT_COPY_DST_BASE       0xC000u

#endif /* ZEPHYR80MK2_MEMORY_H */

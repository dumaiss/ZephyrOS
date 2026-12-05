/*
 * KonaOS platform interface.
 *
 * This header is the single platform entry point kernel code needs: public
 * fixed-width types plus the Zephyr-80 constant headers that belong under
 * platform/zephyr80mk2/ (hardware ports/registers, memory regions, IRQ/vector
 * wiring).  Kernel code must not hard-code port numbers or board constants;
 * it includes this header instead.
 */

#ifndef KONAOS_PLATFORM_H
#define KONAOS_PLATFORM_H

#include "kos/types.h"
#include "hardware.h"
#include "memory.h"
#include "irq.h"

/**
 * Kernel-only aggregate; types/constants have static header lifetime and
 * no runtime state or initialized ownership. Hardware and memory values are
 * defined in the included platform headers, not duplicated here.
 *
 * Platform constants are declarative. DAT mapping operations live in
 * kernel/memory/mk2/map_ops.inc and their C interface in pages.h.
 */

#endif /* KONAOS_PLATFORM_H */

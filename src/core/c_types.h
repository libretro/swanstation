#ifndef SWANSTATION_CORE_C_TYPES_H
#define SWANSTATION_CORE_C_TYPES_H

#include <stdint.h>

#include <retro_common_api.h>

/* Addresses on the bus are 32 bits wide. */
typedef uint32_t PhysicalMemoryAddress;
typedef uint32_t VirtualMemoryAddress;

/* Ticks of the system clock. */
typedef int32_t TickCount;

/* 33.8688 MHz, which is also what the CPU runs at. */
#define PSX_MASTER_CLOCK (44100 * 0x300)

RETRO_BEGIN_DECLS

/* The longest the CPU runs before the events do, with overclocking applied. */
TickCount system_max_slice_ticks(void);

RETRO_END_DECLS

#endif

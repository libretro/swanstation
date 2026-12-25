#ifndef SWANSTATION_CORE_C_TYPES_H
#define SWANSTATION_CORE_C_TYPES_H

#include <stdint.h>

/* Addresses on the bus are 32 bits wide. */
typedef uint32_t PhysicalMemoryAddress;
typedef uint32_t VirtualMemoryAddress;

/* Ticks of the system clock. */
typedef int32_t TickCount;

#endif

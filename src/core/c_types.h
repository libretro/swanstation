#ifndef SWANSTATION_CORE_C_TYPES_H
#define SWANSTATION_CORE_C_TYPES_H

#include <stdint.h>

#include <retro_common_api.h>

/* Addresses on the bus are 32 bits wide. */
typedef uint32_t PhysicalMemoryAddress;
typedef uint32_t VirtualMemoryAddress;

/* Ticks of the system clock. */
typedef int32_t TickCount;

/* Two ports on the console; a multitap on each makes four of one. */
#define NUM_CONTROLLER_AND_CARD_PORTS 8
#define NUM_MULTITAPS                 2

/* Save states hold these. */
enum
{
   CONTROLLER_TYPE_NONE = 0,
   CONTROLLER_TYPE_DIGITAL_CONTROLLER,
   CONTROLLER_TYPE_ANALOG_CONTROLLER,
   CONTROLLER_TYPE_ANALOG_JOYSTICK,
   CONTROLLER_TYPE_NAMCO_GUNCON,
   CONTROLLER_TYPE_PLAYSTATION_MOUSE,
   CONTROLLER_TYPE_NEGCON,
   CONTROLLER_TYPE_NEGCON_RUMBLE,
   CONTROLLER_TYPE_COUNT
};

/* What the console and the disc were made for. */
enum
{
   CONSOLE_REGION_AUTO = 0, /* only as a setting */
   CONSOLE_REGION_NTSC_J,
   CONSOLE_REGION_NTSC_U,
   CONSOLE_REGION_PAL,
   CONSOLE_REGION_COUNT
};

enum
{
   DISC_REGION_NTSC_J = 0, /* SCEI */
   DISC_REGION_NTSC_U,     /* SCEA */
   DISC_REGION_PAL,        /* SCEE */
   DISC_REGION_OTHER,
   DISC_REGION_COUNT
};

/* 33.8688 MHz, which is also what the CPU runs at. */
#define PSX_MASTER_CLOCK (44100 * 0x300)

#endif

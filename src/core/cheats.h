#ifndef SWANSTATION_CORE_CHEATS_H
#define SWANSTATION_CORE_CHEATS_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Cheat codes: GameShark ones, and the extensions of them the DuckStation
 * cheat database uses. */

/* Replaces the cheat at index, or adds one if index is their number. text is
 * a list of address and value pairs as the frontend has them, with ' ', '-',
 * ':' or '+' between any two numbers. */
void cheats_set(unsigned index, bool enabled, const char *text);
/* Without any, and with the registers cheats can use cleared. */
void cheats_clear(void);
/* Once a frame. */
void cheats_apply(void);

RETRO_END_DECLS

#endif

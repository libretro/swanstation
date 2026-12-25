#ifndef SWANSTATION_LIBRETRO_GAME_SETTINGS_H
#define SWANSTATION_LIBRETRO_GAME_SETTINGS_H

#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* What a game needs that the options may say otherwise. */
typedef struct game_settings game_settings_t;

/* Enough for what game_settings_apply() has to say. */
#define GAME_SETTINGS_MESSAGE_SIZE 1200

/* code is like "SLUS-00077". NULL for a game that needs nothing. */
const game_settings_t *game_settings_find(const char *code);
/* Changes the settings, and puts what the player will notice in message. */
void game_settings_apply(const game_settings_t *game, char *message, size_t size);

RETRO_END_DECLS

#endif

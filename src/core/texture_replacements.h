#ifndef SWANSTATION_CORE_TEXTURE_REPLACEMENTS_H
#define SWANSTATION_CORE_TEXTURE_REPLACEMENTS_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Images a player has put in place of what a game writes to VRAM: files
 * named vram-write-<hash of the pixels>, in textures/<game> next to the
 * shader caches. */

typedef struct texture_replacement
{
   uint64_t        hash[2];
   const uint32_t *pixels; /* RGBA8, once they were asked for */
   uint32_t        width;
   uint32_t        height;
   bool            load_failed; /* it is not tried again */
   char           *path;
} texture_replacement_t;

/* Looks for a game's images, and lets go of those of the last one. */
void texture_replacements_set_game(const char *code);
/* The settings are other ones, or the files are. */
void texture_replacements_reload(void);
void texture_replacements_shutdown(void);

/* The one for num_pixels 16-bit pixels, lent until one of the calls above; NULL if there is none. */
const texture_replacement_t *texture_replacements_find(const void *pixels, uint32_t num_pixels);

RETRO_END_DECLS

#endif

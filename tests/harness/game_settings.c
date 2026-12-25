/* The settings games need: what they change, that the player is told of it only
 * if it makes a difference, and that none of it is left once the options are
 * loaded for the next game. The options all have their default values. */
#include <stdio.h>
#include <string.h>

#include "core/settings.h"
#include "libretro/libretro_game_settings.h"
#include "libretro/libretro_options.h"

static int failures;

#define CHECK(cond) \
   do \
   { \
      if (!(cond)) \
      { \
         fprintf(stderr, "game settings: line %d failed: %s\n", __LINE__, #cond); \
         failures++; \
      } \
   } while (0)

const char *libretro_option_string(const char *section, const char *key, const char *default_value)
{
   (void)section;
   (void)key;
   return default_value;
}

int libretro_option_int(const char *section, const char *key, int default_value)
{
   (void)section;
   (void)key;
   return default_value;
}

float libretro_option_float(const char *section, const char *key, float default_value)
{
   (void)section;
   (void)key;
   return default_value;
}

bool libretro_option_bool(const char *section, const char *key, bool default_value)
{
   (void)section;
   (void)key;
   return default_value;
}

void host_display_get_window_size(uint32_t *width, uint32_t *height);
void host_display_get_window_size(uint32_t *width, uint32_t *height)
{
   *width  = 0;
   *height = 0;
}

int main(void)
{
   /* One of each kind: timings, timings with the GPU's, a renderer, two at once. */
   static const char *const codes[] = {"SLUS-01041", "SLPS-02376", "SCPS-10126", "SLUS-00077"};
   char     message[GAME_SETTINGS_MESSAGE_SIZE];
   Settings defaults;
   unsigned i;

   settings_load();
   memcpy(&defaults, &g_settings, sizeof(defaults));

   CHECK(!game_settings_find(""));
   CHECK(!game_settings_find("SLUS-99999"));

   for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++)
   {
      const game_settings_t *game = game_settings_find(codes[i]);
      CHECK(game != NULL);
      if (!game)
         continue;
      g_settings.gpu_renderer         = GPU_RENDERER_HARDWARE_VULKAN;
      g_settings.gpu_resolution_scale = 4;
      game_settings_apply(game, message, sizeof(message));
      switch (i)
      {
         case 0:
            CHECK(g_settings.dma_max_slice_ticks == 100 && g_settings.dma_halt_ticks == 150);
            CHECK(g_settings.cpu_recompiler_icache);
            CHECK(g_settings.gpu_resolution_scale == 4);
            break;
         case 1:
            CHECK(g_settings.dma_max_slice_ticks == 100 && g_settings.dma_halt_ticks == 200);
            CHECK(g_settings.gpu_max_run_ahead == 1);
            CHECK(message[0] == '\0');
            break;
         case 2:
            CHECK(g_settings.gpu_renderer == GPU_RENDERER_SOFTWARE);
            CHECK(strstr(message, "Software renderer") != NULL);
            game_settings_apply(game, message, sizeof(message));
            CHECK(message[0] == '\0');
            break;
         default:
            CHECK(g_settings.gpu_resolution_scale == 1);
            CHECK(strstr(message, "Upscaling disabled") != NULL && !strstr(message, "PGXP"));
            break;
      }

      settings_load();
      CHECK(memcmp(&defaults, &g_settings, sizeof(defaults)) == 0);
   }

   if (!failures)
      printf("game settings: passed\n");
   return failures != 0;
}

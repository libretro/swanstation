#ifndef SWANSTATION_CORE_HOST_INTERFACE_H
#define SWANSTATION_CORE_HOST_INTERFACE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "settings.h"

RETRO_BEGIN_DECLS

/* What the console needs of the frontend it runs in. */

#if defined(__GNUC__) && !defined(_WIN32)
#define HOST_PRINTF_FORMAT(string, first) __attribute__((format(printf, string, first)))
#else
#define HOST_PRINTF_FORMAT(string, first)
#endif

extern retro_environment_t   g_retro_environment_callback;
extern retro_video_refresh_t g_retro_video_refresh_callback;
/* The frontend does not want this frame's picture, as when it runs ahead: the
 * frame is made, but not handed over. */
extern bool g_retro_skip_video_this_frame;

/* How much larger than the console's the picture handed over is. */
#define HOST_RESOLUTION_SCALE() \
   ((g_settings.gpu_downsample_mode == GPU_DOWNSAMPLE_MODE_BOX) ? 1u : g_settings.gpu_resolution_scale)

/* On the screen for duration seconds, if the player wants to see messages. */
void host_osd_message(float duration, const char *format, ...) HOST_PRINTF_FORMAT(2, 3);
/* On the screen and in the log. */
void host_report_error(const char *format, ...) HOST_PRINTF_FORMAT(1, 2);
/* Of something that takes a while, value out of total. */
void host_show_progress(const char *message, uint32_t value, uint32_t total);

/* A game's title, from the name of its file or playlist. */
void host_game_title(const char *path, char *title, size_t size);
/* g_running_game is another one, or none. */
void host_running_game_changed(void);
/* Whether path, of that many bytes, is content the frontend handed us: the game or a disk control entry. */
bool host_is_known_media_path(const char *path, size_t length);
/* The shared card's for no name. False if the path does not fit. */
bool host_memory_card_path(const char *name, uint32_t slot, char *path, size_t size);
/* False if there is none for the region. */
bool host_load_bios_image(ConsoleRegion region, uint8_t *image);
/* The directory shader caches and texture replacements are in, with a separator at the end. False, and
 * path empty, if there is none. */
bool host_shader_cache_directory(char *path, size_t size);

/* Tells the frontend that the picture's size or rate is another one. */
bool host_update_system_av_info(bool use_resolution_scale);

RETRO_END_DECLS

#endif

#ifndef SWANSTATION_CORE_SYSTEM_H
#define SWANSTATION_CORE_SYSTEM_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/cd_image.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

/* States are around 4.3 MB, or 10.3 MB with 8 MB of RAM. */
#define SYSTEM_MAX_SAVE_STATE_SIZE (11 * 1024 * 1024)

#define SYSTEM_GAME_CODE_SIZE  256
#define SYSTEM_GAME_TITLE_SIZE 1024

enum system_status
{
   SYSTEM_STATUS_SHUTDOWN = 0,
   SYSTEM_STATUS_STARTING,
   SYSTEM_STATUS_RUNNING
};

/* The console as a whole. Only system.c changes these, and the GPU the
 * vertical frequency. */
typedef struct system_info
{
   enum system_status status;
   ConsoleRegion      region;
   TickCount          ticks_per_second; /* overclocked */
   TickCount          max_slice_ticks;  /* the longest the CPU runs before the events do, overclocked */
   uint32_t           frame_number;     /* since the start */
   float              vertical_frequency;
} system_info_t;

typedef struct running_game
{
   char *path; /* NULL if there is none */
   char  code[SYSTEM_GAME_CODE_SIZE];
   char  title[SYSTEM_GAME_TITLE_SIZE];
} running_game_t;

typedef struct system_boot_parameters
{
   const char *filename;       /* NULL starts the BIOS */
   const char *playlist_path;  /* the path the entry at playlist_index has to have; NULL if any will do */
   uint32_t    playlist_index; /* the entry to start with */
   bool        force_software_renderer;
} system_boot_parameters_t;

extern system_info_t  g_system;
extern running_game_t g_running_game;

TickCount system_scale_ticks_to_overclock(TickCount ticks);
/* Without overclocking this is ticks, and remainder is left alone. */
TickCount system_unscale_ticks_to_overclock(TickCount ticks, TickCount *remainder);
void      system_update_overclock(void);

/* The console discs of a region are for. */
ConsoleRegion system_console_region_for_disc_region(DiscRegion region);
DiscRegion    system_disc_region_for_image(cd_image_t *image);
/* Like "SLUS-00077", or a hash of the program if the disc does not name it. */
void          system_game_code_for_image(cd_image_t *image, char *code, size_t size);

bool system_boot(const system_boot_parameters_t *params);
void system_reset(void);
void system_shutdown(void);
void system_run_frame(void);
/* The GPU is done with a frame. */
void system_frame_done(void);

bool system_save_state(state_stream_t *stream);
/* With restore_on_failure, a state that fails to load leaves the running state as it was. Otherwise the console
 * is reset, so a partially loaded state cannot run. media_path, when set, replaces the media named in the state. */
bool system_load_state(state_stream_t *stream, bool is_memory_state, bool restore_on_failure,
      const char *media_path, uint32_t media_subimage_index);

/* Replaces the GPU with one for the current display, and keeps what it holds. */
bool system_recreate_gpu(GPURenderer renderer, bool update_display);

/* After the settings for them were changed. */
void system_update_controllers(void);
void system_update_controller_settings(void);
void system_reset_controllers(void);
void system_update_memory_card_types(void);
void system_update_multitaps(void);
void system_update_runahead(void);

bool system_insert_media(const char *path);
void system_remove_media(void);
void system_set_media_tray_open(bool open);
bool system_switch_media_sub_image(uint32_t index);

/* Something changed other than the input: the frames run ahead are not valid any more. */
void system_discard_runahead(void);
/* The input changed: they are to be run again. */
void system_set_runahead_replay_flag(void);

RETRO_END_DECLS

#endif

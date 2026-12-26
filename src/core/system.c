#include "system.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <encodings/rzstd.h>
#include <encodings/xxh64.h>
#include <file/file_path.h>

#include "bios.h"
#include "bus.h"
#include "cdrom.h"
#include "cheats.h"
#include "common/iso_reader.h"
#include "common/log.h"
#include "controller.h"
#include "cpu_code_cache.h"
#include "cpu_core.h"
#include "dma.h"
#include "exe_loader.h"
#include "gpu.h"
#include "host_display.h"
#include "host_interface.h"
#include "interrupt_controller.h"
#include "libcrypt_game_codes.h"
#include "libretro/libretro_audio_stream.h"
#include "libretro/libretro_options.h"
#include "mdec.h"
#include "memory_card.h"
#include "openbios.bin.h"
#include "pad.h"
#include "pgxp.h"
#include "save_state_version.h"
#include "settings.h"
#include "sio.h"
#include "spu.h"
#include "texture_replacements.h"
#include "timers.h"
#include "timing_event.h"

/* The state after one of the frames run ahead of the input. */
typedef struct runahead_state
{
   state_stream_t         *stream;
   host_display_texture_t *vram_texture; /* with a hardware renderer */
} runahead_state_t;

/* OpenBIOS has to be as long as any other BIOS. */
typedef char openbios_size_check_t[(OPENBIOS_BYTES == BIOS_SIZE) ? 1 : -1];

/* Shown when the status changes, then once per percent. */
typedef struct preload_progress
{
   const char *status;
   int         last_percent;
} preload_progress_t;

static const char s_channel[] = "System";

system_info_t g_system = {
   SYSTEM_STATUS_SHUTDOWN,
   CONSOLE_REGION_NTSC_U,
   PSX_MASTER_CLOCK,
   PSX_MASTER_CLOCK / 10,
   1,
   60.0f
};
running_game_t g_running_game;

static uint32_t s_internal_frame_number;

/* The running state while another one is loaded. */
static state_stream_t *s_backup;

/* A ring of s_runahead_frames states, the oldest at s_runahead_first. What
 * they are stored in stays when they are discarded. */
static runahead_state_t *s_runahead_states;
static uint32_t          s_runahead_frames;
static uint32_t          s_runahead_first;
static uint32_t          s_runahead_count;
static bool              s_runahead_replay_pending;

/*
 * Clock
 */

TickCount system_scale_ticks_to_overclock(TickCount ticks)
{
   if (!g_settings.cpu_overclock_active)
      return ticks;
   return (TickCount)(((uint64_t)(uint32_t)ticks * g_settings.cpu_overclock_numerator) /
         g_settings.cpu_overclock_denominator);
}

TickCount system_unscale_ticks_to_overclock(TickCount ticks, TickCount *remainder)
{
   uint64_t num;
   if (!g_settings.cpu_overclock_active)
      return ticks;
   num        = (uint32_t)ticks * (uint64_t)g_settings.cpu_overclock_denominator + (uint32_t)*remainder;
   *remainder = (TickCount)(num % g_settings.cpu_overclock_numerator);
   return (TickCount)(num / g_settings.cpu_overclock_numerator);
}

static void set_clock(void)
{
   g_system.ticks_per_second = system_scale_ticks_to_overclock(PSX_MASTER_CLOCK);
   g_system.max_slice_ticks  = system_scale_ticks_to_overclock(PSX_MASTER_CLOCK / 10);
}

void system_update_overclock(void)
{
   set_clock();
   spu_cpu_clock_changed();
   cdrom_cpu_clock_changed();
   gpu_cpu_clock_changed();
   timers_cpu_clocks_changed();
}

void system_frame_done(void)
{
   g_system.frame_number++;
   g_state.frame_done = true;
   g_state.downcount  = 0;
}

/*
 * Games
 */

static bool has_extension(const char *path, const char *a, const char *b)
{
   const char *extension = strrchr(path, '.');
   return extension && (!strcasecmp(extension, a) || !strcasecmp(extension, b));
}

/* A PlayStation program, and a Portable Sound Format file. */
#define IS_EXE_FILENAME(path) has_extension((path), ".exe", ".psexe")
#define IS_PSF_FILENAME(path) has_extension((path), ".psf", ".minipsf")

ConsoleRegion system_console_region_for_disc_region(DiscRegion region)
{
   switch (region)
   {
      case DISC_REGION_NTSC_J:
         return CONSOLE_REGION_NTSC_J;
      case DISC_REGION_PAL:
         return CONSOLE_REGION_PAL;
      default:
         return CONSOLE_REGION_NTSC_U;
   }
}

/* The value of the BOOT line of SYSTEM.CNF, which is length bytes at the
 * result. White space does not count, and is taken out of data on the way. */
static const char *find_boot_path(char *data, uint32_t size, size_t *length)
{
   size_t   out   = 0; /* in the line */
   size_t   key   = 0; /* length of what is before the first '=' */
   bool     value = false;
   uint32_t i;

   /* The last line may have no end. */
   for (i = 0; i <= size && size != 0; i++)
   {
      const char ch = (i < size) ? data[i] : '\n';
      if (ch == '\r' || ch == '\n')
      {
         data[key] = '\0';
         if (!strcasecmp(data, "boot"))
         {
            *length = out - key;
            return data + key;
         }
         out   = 0;
         key   = 0;
         value = false;
      }
      else if (ch == ' ' || (ch >= 0x09 && ch <= 0x0D))
         continue;
      else if (ch == '=' && !value)
         value = true;
      else
      {
         data[out++] = ch;
         if (!value)
            key = out;
      }
   }
   return NULL;
}

/* The name of the game's program without its directory, such as SLUS_000.77; false if there is none. */
static bool executable_name_for_image(cd_image_t *image, char *name, size_t name_size)
{
   iso_reader_t iso;
   const char  *path;
   size_t       length = 0, start = 0, i;
   uint8_t     *data   = NULL;
   uint32_t     size   = 0;

   name[0] = '\0';
   if (!iso_reader_open(&iso, image, 1) || !iso_reader_read_file(&iso, "SYSTEM.CNF", &data, &size))
      return false;

   path = find_boot_path((char*)data, size, &length);
   if (path)
   {
      /* cdrom:\SLUS_000.77;1 or cdrom:SLUS_000.77;1 */
      for (i = 0; i < length; i++)
      {
         if (path[i] == '\\')
            start = i + 1;
      }
      for (i = 0; start == 0 && i < length; i++)
      {
         if (path[length - 1 - i] == ':')
            start = length - i;
      }
      for (i = length; i > start; i--)
      {
         if (path[i - 1] == ';')
         {
            length = i - 1;
            break;
         }
      }
      length -= start;
      if (length >= name_size)
         length = name_size - 1;
      memcpy(name, path + start, length);
      name[length] = '\0';
   }
   free(data);
   return name[0] != '\0';
}

/* A disc that does not name its program runs PSX.EXE. */
static void hash_code_for_image(cd_image_t *image, char *code, size_t code_size)
{
   static const char executable[] = "PSX.EXE";
   iso_reader_t      iso;
   xxh64_state_t     state;
   uint8_t          *data = NULL;
   uint32_t          size = 0;
   uint32_t          track_length;
   uint64_t          hash;

   code[0] = '\0';
   if (!iso_reader_open(&iso, image, 1))
      return;
   if (!iso_reader_read_file(&iso, executable, &data, &size))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to read %s from disc", executable);
      return;
   }

   track_length = CD_IMAGE_TRACK(image, 1)->length;
   xxh64_reset(&state, 0x4242D00Cu);
   xxh64_update(&state, executable, sizeof(executable) - 1);
   xxh64_update(&state, data, size);
   xxh64_update(&state, iso.pvd, sizeof(iso.pvd));
   xxh64_update(&state, &track_length, sizeof(track_length));
   hash = xxh64_digest(&state);
   free(data);

   if (hash >> 32)
      snprintf(code, code_size, "HASH-%X%08X", (unsigned)(hash >> 32), (unsigned)(hash & 0xFFFFFFFFu));
   else
      snprintf(code, code_size, "HASH-%X", (unsigned)hash);
}

/* SLUS_000.77 is SLUS-00077. */
static void executable_name_to_code(char *code)
{
   char *out = code;
   for (; *code; code++)
   {
      if (*code == '.')
         continue;
      if (*code == '_')
         *out++ = '-';
      else
         *out++ = (*code >= 'a' && *code <= 'z') ? (char)(*code - 'a' + 'A') : *code;
   }
   *out = '\0';
}

void system_game_code_for_image(cd_image_t *image, char *code, size_t size)
{
   if (executable_name_for_image(image, code, size))
      executable_name_to_code(code);
   if (code[0] == '\0')
      hash_code_for_image(image, code, size);
}

static DiscRegion disc_region_from_system_area(cd_image_t *image)
{
   static const char ntsc_u[] = "          Licensed  by          Sony Computer Entertainment Amer  ica ";
   static const char ntsc_j[] = "          Licensed  by          Sony Computer Entertainment Inc.";
   static const char pal[]    = "          Licensed  by          Sony Computer Entertainment Euro pe";
   uint8_t           sector[CD_DATA_SECTOR_SIZE];

   /* The license is on sector 4 of the disc. */
   if (!cd_image_seek_track(image, 1, 4) || cd_image_read(image, CD_READ_DATA_ONLY, 1, sector) != 1)
      return DISC_REGION_OTHER;

   if (!memcmp(sector, ntsc_u, sizeof(ntsc_u) - 1))
      return DISC_REGION_NTSC_U;
   if (!memcmp(sector, ntsc_j, sizeof(ntsc_j) - 1))
      return DISC_REGION_NTSC_J;
   if (!memcmp(sector, pal, sizeof(pal) - 1))
      return DISC_REGION_PAL;
   return DISC_REGION_OTHER;
}

static DiscRegion disc_region_for_code(const char *code)
{
   static const struct
   {
      char       prefix[5];
      DiscRegion region;
   } prefixes[] = {
      {"SCES", DISC_REGION_PAL}, {"SCED", DISC_REGION_PAL}, {"SLES", DISC_REGION_PAL}, {"SLED", DISC_REGION_PAL},
      {"SCPS", DISC_REGION_NTSC_J}, {"SLPS", DISC_REGION_NTSC_J}, {"SLPM", DISC_REGION_NTSC_J},
      {"SCZS", DISC_REGION_NTSC_J}, {"PAPX", DISC_REGION_NTSC_J},
      {"SCUS", DISC_REGION_NTSC_U}, {"SLUS", DISC_REGION_NTSC_U}
   };
   unsigned i;

   for (i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
   {
      if (!strncmp(code, prefixes[i].prefix, 4) && !(code[4] >= 'A' && code[4] <= 'Z'))
         return prefixes[i].region;
   }
   return DISC_REGION_OTHER;
}

DiscRegion system_disc_region_for_image(cd_image_t *image)
{
   char       code[SYSTEM_GAME_CODE_SIZE];
   DiscRegion region = disc_region_from_system_area(image);

   if (region == DISC_REGION_OTHER && executable_name_for_image(image, code, sizeof(code)))
   {
      executable_name_to_code(code);
      region = disc_region_for_code(code);
   }
   return region;
}

/* path is NULL for no game. */
static void update_running_game(const char *path, cd_image_t *image)
{
   if (path ? (g_running_game.path && !strcmp(g_running_game.path, path)) : !g_running_game.path)
      return;

   free(g_running_game.path);
   g_running_game.path     = NULL;
   g_running_game.code[0]  = '\0';
   g_running_game.title[0] = '\0';

   if (path)
   {
      g_running_game.path = strdup(path);
      host_game_title(path, g_running_game.title, sizeof(g_running_game.title));
      if (image)
         system_game_code_for_image(image, g_running_game.code, sizeof(g_running_game.code));

      if (image && image->has_sub_images && g_settings.memory_card_use_playlist_title)
      {
         char title[SYSTEM_GAME_TITLE_SIZE];
         if (cd_image_get_metadata(image, "title", title, sizeof(title)) && title[0] != '\0')
            strlcpy(g_running_game.title, title, sizeof(g_running_game.title));
      }
   }

   texture_replacements_set_game(g_running_game.code);
   host_running_game_changed();
}

/*
 * Discs
 */

static void report_preload_progress(void *userdata, const char *status, uint32_t value, uint32_t range)
{
   preload_progress_t *progress = (preload_progress_t*)userdata;
   const int           percent  = range ? (int)(((uint64_t)value * 100u) / range) : 0;

   if (status)
      progress->status = status;
   else if (percent == progress->last_percent)
      return;

   progress->last_percent = percent;
   host_show_progress(progress->status, value, range);
}

/* error has CD_IMAGE_ERROR_SIZE bytes. */
static cd_image_t *open_cd_image(const char *path, char *error, bool check_for_patches)
{
   const bool  preload = g_settings.cdrom_load_image_to_ram;
   cd_image_t *media   = cd_image_open(path,
         (uint8_t)((g_settings.cdrom_precache_chd && !preload) ? CD_IMAGE_OPEN_PRECACHE : 0), error);

   if (!media)
      return NULL;

   if (preload)
   {
      if (media->has_sub_images && cd_image_get_sub_image_count(media) > 1)
         Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING,
               "CD image preloading not available for multi-disc image '%s'", media->filename);
      else
      {
         preload_progress_t progress;
         cd_image_t        *memory_image;
         progress.status       = "";
         progress.last_percent = -1;
         memory_image          = cd_image_create_memory_image(media, report_preload_progress, &progress);
         if (memory_image)
         {
            cd_image_destroy(media);
            media = memory_image;
         }
         else
            Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Failed to preload image '%s' to RAM", path);
      }
   }

   if (check_for_patches)
   {
      char *patch = cd_image_replace_extension(path, "ppf");
      if (patch && strcmp(patch, path) != 0 && path_is_valid(patch))
      {
         /* The patched image owns the one it wraps, and it is gone if that fails. */
         media = cd_image_overlay_ppf_patch(patch, media);
         if (!media)
         {
            Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING,
                  "Failed to apply ppf patch from '%s', using unpatched image.", patch);
            media = open_cd_image(path, error, false);
         }
      }
      free(patch);
   }
   return media;
}

#define SHOULD_LOAD_IMAGE_PATCHES() libretro_option_bool("CDROM", "LoadImagePatches", false)

/* False if the game needs its disc's sub-channel, there is none, and the player did not say to go on. */
static bool check_for_sbi_file(const cd_image_t *image)
{
   const char *code  = g_running_game.code;
   const char *title = g_running_game.title;

   if (code[0] == '\0' || !libcrypt_is_game_code(code) || !image || cd_image_has_non_standard_subchannel(image))
      return true;

   Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "SBI file missing but required for %s (%s)", code, title);

   if (libretro_option_bool("CDROM", "AllowBootingWithoutSBIFile", false))
   {
      host_osd_message(30.0f,
            "WARNING: Running libcrypt-protected game %s (%s) without an SBI file. The game will likely not "
            "run correctly. See the README for how to add an SBI file.", code, title);
      return true;
   }

   host_report_error("You are attempting to run a libcrypt protected game without an SBI file:\n\n%s: %s\n\n"
         "Your dump is incomplete, you must add the SBI file to run this game. \n\n"
         "The name of the SBI file must match the name of the disc image.", code, title);
   return false;
}

/* Starts with the entry asked for if it is still in the playlist, and with the first one otherwise. */
static void select_playlist_entry(cd_image_t *media, const system_boot_parameters_t *params, char *error)
{
   const uint32_t index = params->playlist_index;
   bool           found = media->has_sub_images && index < cd_image_get_sub_image_count(media);

   if (index == 0)
      return;

   if (found && params->playlist_path)
   {
      char *path = cd_image_copy_sub_image_metadata(media, index, "file_path");
      found      = path && !strcmp(path, params->playlist_path);
      free(path);
   }

   if (!found)
      Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Entry %u of '%s' is not '%s', starting with the first one",
            (unsigned)index + 1u, params->filename, params->playlist_path ? params->playlist_path : "");
   else if (!cd_image_switch_sub_image(media, index, error))
      host_report_error("Failed to switch to subimage %u in '%s': %s", (unsigned)index + 1u, params->filename, error);
}

/*
 * GPU
 */

static bool create_gpu(GPURenderer renderer)
{
   if (gpu_create(renderer))
      return true;

   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR,
         "Failed to initialize %s renderer, falling back to software renderer", settings_renderer_name(renderer));
   host_osd_message(30.0f, "Failed to initialize %s renderer, falling back to software renderer.",
         settings_renderer_name(renderer));
   return gpu_create(GPU_RENDERER_SOFTWARE);
}

bool system_recreate_gpu(GPURenderer renderer, bool update_display)
{
   state_wrapper_t sw;
   state_stream_t *stream = state_stream_new(0);
   bool            valid;

   system_update_runahead();

   STATE_WRAPPER_INIT(&sw, stream, false, SAVE_STATE_VERSION);
   gpu_restore_graphics_api_state();
   valid = stream && gpu_do_state(&sw, NULL, false) && timing_events_do_state(&sw);
   gpu_reset_graphics_api_state();
   if (!valid)
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to save old GPU state when switching renderers");

   gpu_destroy();
   if (!create_gpu(renderer))
   {
      state_stream_delete(stream);
      host_report_error("Failed to recreate GPU.");
      system_shutdown();
      return false;
   }

   if (valid)
   {
      state_stream_seek(stream, 0);
      sw.reading = true;
      gpu_restore_graphics_api_state();
      gpu_do_state(&sw, NULL, update_display);
      timing_events_do_state(&sw);
      gpu_reset_graphics_api_state();
   }
   state_stream_delete(stream);
   return true;
}

/*
 * Set-up
 */

static bool initialize(bool force_software_renderer)
{
   set_clock();
   g_system.frame_number       = 1;
   g_system.vertical_frequency = 60.0f;

   timing_events_initialize();
   cpu_initialize();

   if (!bus_initialize() || !create_gpu(force_software_renderer ? GPU_RENDERER_SOFTWARE : g_settings.gpu_renderer))
      return false;

   if (g_settings.gpu_pgxp_enable)
      pgxp_initialize();

   /* After the GPU, because it might take the address space fastmem wants. */
   cpu_code_cache_initialize();

   dma_initialize();
   interrupt_controller_initialize();
   cdrom_initialize();
   pad_initialize();
   timers_initialize();
   spu_initialize();
   mdec_initialize();
   sio_initialize();

   system_update_runahead();
   return true;
}

/* Finds out which console the content is for and opens it. False if it is not to be started. */
static bool boot_content(const system_boot_parameters_t *params, cd_image_t **media, bool *is_exe, bool *is_psf)
{
   char        error[CD_IMAGE_ERROR_SIZE];
   const char *filename = params->filename;
   DiscRegion  region   = DISC_REGION_OTHER;
   bool        has_bios;

   error[0] = '\0';
   *is_exe  = filename && IS_EXE_FILENAME(filename);
   *is_psf  = filename && IS_PSF_FILENAME(filename);

   if (*is_exe || *is_psf)
      region = *is_exe ? exe_region(filename) : psf_region(filename);
   else if (filename)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Loading CD image '%s'...", filename);
      *media = open_cd_image(filename, error, SHOULD_LOAD_IMAGE_PATCHES());
      if (*media)
         region = system_disc_region_for_image(*media);
      else
         /* The BIOS starts with no disc in, as it does without content. */
         Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING,
               "Failed to load CD image '%s': %s. Booting BIOS with no disc.", filename, error);
   }

   /* America's is the one for discs of any other region, and for none. */
   if (g_system.region == CONSOLE_REGION_AUTO)
      g_system.region = system_console_region_for_disc_region(region);
   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Console Region: %s (content: %s)",
         settings_console_region_display_name(g_system.region), settings_disc_region_name(region));

   /* It is read where it will be used, once there is memory for it. */
   has_bios = host_load_bios_image(g_system.region, g_bios);

   update_running_game(*media ? (*media)->filename : filename, *media);
   if (!check_for_sbi_file(*media))
      return false;
   if (*media)
      select_playlist_entry(*media, params, error);

   if (!initialize(params->force_software_renderer))
      return false;
   if (!has_bios)
   {
      size_t written = 0;
      if (rzstd_decode(g_bios, BIOS_SIZE, openbios_z, sizeof(openbios_z), &written) != RZSTD_PROCESS_END ||
            written != BIOS_SIZE)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "The OpenBIOS that is built in does not decode");
         return false;
      }
   }
   return true;
}

bool system_boot(const system_boot_parameters_t *params)
{
   cd_image_t *media  = NULL;
   bool        is_exe = false;
   bool        is_psf = false;

   g_system.status = SYSTEM_STATUS_STARTING;
   g_system.region = g_settings.region;

   if (!boot_content(params, &media, &is_exe, &is_psf))
   {
      cd_image_destroy(media);
      system_shutdown();
      return false;
   }

   system_update_controllers();
   system_update_memory_card_types();
   system_update_multitaps();
   system_reset();

   /* Programs go in after the BIOS. */
   if ((is_exe && !exe_load(params->filename)) || (is_psf && !psf_load(params->filename)))
   {
      host_report_error("Failed to load %s file '%s'", is_exe ? "EXE" : "PSF", params->filename);
      system_shutdown();
      return false;
   }

   if (media)
   {
      cdrom_insert_media(media);
      if (g_settings.bios_patch_fast_boot)
         bios_patch_fast_boot(g_bios);
   }

   g_system.status = SYSTEM_STATUS_RUNNING;
   return true;
}

void system_reset(void)
{
   if (g_system.status == SYSTEM_STATUS_SHUTDOWN)
      return;

   system_discard_runahead();
   gpu_restore_graphics_api_state();

   cpu_reset();
   cpu_code_cache_flush();
   if (g_settings.gpu_pgxp_enable)
      pgxp_initialize();

   bus_reset();
   dma_reset();
   interrupt_controller_reset();
   gpu_reset();
   cdrom_reset();
   pad_reset();
   timers_reset();
   spu_reset();
   mdec_reset();
   sio_reset();
   g_system.frame_number = 1;
   timing_events_reset();

   gpu_reset_graphics_api_state();
}

static void free_runahead_states(void)
{
   uint32_t i;
   for (i = 0; i < s_runahead_frames; i++)
   {
      state_stream_delete(s_runahead_states[i].stream);
      host_display_texture_destroy(s_runahead_states[i].vram_texture);
   }
   free(s_runahead_states);
   s_runahead_states         = NULL;
   s_runahead_frames         = 0;
   s_runahead_first          = 0;
   s_runahead_count          = 0;
   s_runahead_replay_pending = false;
}

void system_shutdown(void)
{
   if (g_system.status == SYSTEM_STATUS_SHUTDOWN)
      return;

   free_runahead_states();
   state_stream_delete(s_backup);
   s_backup = NULL;

   texture_replacements_shutdown();
   mdec_shutdown();
   spu_shutdown();
   timers_shutdown();
   pad_shutdown();
   cdrom_shutdown();
   gpu_destroy();
   dma_shutdown();
   pgxp_shutdown();
   cpu_code_cache_shutdown();
   bus_shutdown();
   cheats_clear();

   g_system.status = SYSTEM_STATUS_SHUTDOWN;
   update_running_game(NULL, NULL);
}

/*
 * Save states
 */

static bool do_state(state_wrapper_t *sw, host_display_texture_t **vram_texture, bool update_display,
      bool is_memory_state)
{
   bool     overclock_active;
   uint32_t overclock_numerator, overclock_denominator;
   bool     ok;

   if (!state_do_marker(sw, "System"))
      return false;
   STATE_DO(sw, g_system.region);
   STATE_DO(sw, g_system.frame_number);
   STATE_DO(sw, s_internal_frame_number);

   if (!state_do_marker(sw, "CPU") || !cpu_do_state(sw))
      return false;

   if (sw->reading)
   {
      if (is_memory_state)
         cpu_code_cache_invalidate_all();
      else
      {
         cpu_code_cache_flush();
         /* A state of the frames run ahead keeps the values: whether they still hold is checked before use, and
          * without them games at 30 frames a second would show imprecise ones for a frame. */
         if (g_settings.gpu_pgxp_enable)
            pgxp_reset();
      }
   }

   if (!state_do_marker(sw, "Bus") || !bus_do_state(sw))
      return false;
   if (!state_do_marker(sw, "DMA") || !dma_do_state(sw))
      return false;
   if (!state_do_marker(sw, "InterruptController") || !interrupt_controller_do_state(sw))
      return false;

   gpu_restore_graphics_api_state();
   ok = state_do_marker(sw, "GPU") && gpu_do_state(sw, vram_texture, update_display);
   gpu_reset_graphics_api_state();
   if (!ok)
      return false;

   if (!state_do_marker(sw, "CDROM") || !cdrom_do_state(sw))
      return false;
   if (!state_do_marker(sw, "Pad") || !pad_do_state(sw))
      return false;
   if (!state_do_marker(sw, "Timers") || !timers_do_state(sw))
      return false;
   if (!state_do_marker(sw, "SPU") || !spu_do_state(sw))
      return false;
   if (!state_do_marker(sw, "MDEC") || !mdec_do_state(sw))
      return false;
   if (!state_do_marker(sw, "SIO") || !sio_do_state(sw))
      return false;
   if (!state_do_marker(sw, "Events") || !timing_events_do_state(sw))
      return false;
   if (!state_do_marker(sw, "Overclock"))
      return false;

   overclock_active      = g_settings.cpu_overclock_active;
   overclock_numerator   = g_settings.cpu_overclock_numerator;
   overclock_denominator = g_settings.cpu_overclock_denominator;
   state_do_bool(sw, &overclock_active);
   STATE_DO(sw, overclock_numerator);
   STATE_DO(sw, overclock_denominator);

   if (sw->reading && (overclock_active != g_settings.cpu_overclock_active
            || (overclock_active && (g_settings.cpu_overclock_numerator != overclock_numerator
                  || g_settings.cpu_overclock_denominator != overclock_denominator))))
      system_update_overclock();

   return !sw->error;
}

static void update_per_game_memory_cards(void);

/* Takes out the disc a state wants if it is the one that is in, and opens it otherwise. */
static cd_image_t *media_for_state(const char *path)
{
   char              error[CD_IMAGE_ERROR_SIZE];
   cd_image_t       *media   = NULL;
   const cd_image_t *current = cdrom_media();

   if (current && !strcmp(current->filename, path))
      return cdrom_remove_media(false);

   /* The path comes from the state; only content the frontend gave us is opened. */
   strlcpy(error, "not part of the loaded content", sizeof(error));
   if (host_is_known_media_path(path, strlen(path)))
      media = open_cd_image(path, error, SHOULD_LOAD_IMAGE_PATCHES());
   if (!media)
      host_report_error("Failed to open CD image '%s' used by save state: %s.", path, error);
   return media;
}

/* Puts the entry a state was saved on in; an error is reported. */
static bool switch_to_state_sub_image(cd_image_t *media, const char *path, uint32_t index)
{
   char           error[CD_IMAGE_ERROR_SIZE];
   const uint32_t count = media->has_sub_images ? cd_image_get_sub_image_count(media) : 1;

   error[0] = '\0';
   if (index < count && (!media->has_sub_images || cd_image_get_current_sub_image(media) == index
            || cd_image_switch_sub_image(media, index, error)))
      return true;

   host_report_error("Failed to switch to subimage %u in CD image '%s' used by save state: %s.",
         (unsigned)index + 1u, path, error);
   return false;
}

static bool do_load_state(state_stream_t *stream, bool is_memory_state, const char *media_path,
      uint32_t media_subimage_index)
{
   save_state_header_t header;
   state_wrapper_t     sw;
   cd_image_t         *media       = NULL;
   char               *stored_path = NULL;
   bool                ok          = true;

   if (!state_stream_read(stream, &header, sizeof(header)) || header.magic != SAVE_STATE_MAGIC)
      return false;

   if (header.version < SAVE_STATE_MINIMUM_VERSION || header.version > SAVE_STATE_VERSION)
   {
      const bool old = header.version < SAVE_STATE_MINIMUM_VERSION;
      host_report_error("Save state is incompatible: %s version is %u but state is version %u.",
            old ? "minimum" : "maximum", (unsigned)(old ? SAVE_STATE_MINIMUM_VERSION : SAVE_STATE_VERSION),
            (unsigned)header.version);
      return false;
   }

   if (media_path)
      header.media_subimage_index = media_subimage_index;
   else if (header.media_filename_length > 0)
   {
      /* A path with a NUL in it is not one. */
      if (header.media_filename_length > stream->size
            || !(stored_path = (char*)malloc((size_t)header.media_filename_length + 1)))
         return false;
      stored_path[header.media_filename_length] = '\0';
      if (!state_stream_seek(stream, header.offset_to_media_filename)
            || !state_stream_read(stream, stored_path, header.media_filename_length)
            || strlen(stored_path) != header.media_filename_length)
      {
         free(stored_path);
         return false;
      }
      media_path = stored_path;
   }

   if (media_path && media_path[0] != '\0')
   {
      ok = (media = media_for_state(media_path)) != NULL;
      if (ok)
      {
         update_running_game(media_path, media);
         ok = header.version < 51 || switch_to_state_sub_image(media, media_path, header.media_subimage_index);
      }
   }
   free(stored_path);
   if (!ok)
   {
      cd_image_destroy(media);
      return false;
   }

   system_discard_runahead();

   /* Without a disc in it is still the game that was running, with its settings and memory cards. */
   cdrom_reset();
   if (media)
      cdrom_insert_media(media);
   else
      cd_image_destroy(cdrom_remove_media(false));
   if (settings_has_any_per_game_memory_cards())
      update_per_game_memory_cards();

   if (header.data_compression_type != 0)
   {
      host_report_error("Unknown save state compression type %u", (unsigned)header.data_compression_type);
      return false;
   }
   if (!state_stream_seek(stream, header.offset_to_data))
      return false;

   STATE_WRAPPER_INIT(&sw, stream, true, header.version);
   return do_state(&sw, NULL, false, is_memory_state);
}

bool system_load_state(state_stream_t *stream, bool is_memory_state, bool restore_on_failure,
      const char *media_path, uint32_t media_subimage_index)
{
   bool have_backup = false;

   if (g_system.status == SYSTEM_STATUS_SHUTDOWN)
      return false;

   /* A state rejected part way through leaves the sections before it loaded and
    * the failing one half loaded. */
   if (restore_on_failure)
   {
      if (!s_backup)
         s_backup = state_stream_new(SYSTEM_MAX_SAVE_STATE_SIZE);
      have_backup = s_backup && state_stream_seek(s_backup, 0) && system_save_state(s_backup);
   }

   if (do_load_state(stream, is_memory_state, media_path, media_subimage_index))
      return true;

   if (!have_backup || !state_stream_seek(s_backup, 0) || !do_load_state(s_backup, false, NULL, 0))
      system_reset();
   return false;
}

bool system_save_state(state_stream_t *stream)
{
   save_state_header_t header;
   state_wrapper_t     sw;
   const cd_image_t   *media  = cdrom_media();
   const size_t        start  = stream->position;
   size_t              end;

   if (g_system.status == SYSTEM_STATUS_SHUTDOWN)
      return false;

   /* The header is filled in at the end. */
   memset(&header, 0, sizeof(header));
   if (!state_stream_write(stream, &header, sizeof(header)))
      return false;

   header.magic   = SAVE_STATE_MAGIC;
   header.version = SAVE_STATE_VERSION;
   strlcpy(header.title, g_running_game.title, sizeof(header.title));
   strlcpy(header.game_code, g_running_game.code, sizeof(header.game_code));

   if (media)
   {
      header.offset_to_media_filename = (uint32_t)stream->position;
      header.media_filename_length    = (uint32_t)strlen(media->filename);
      header.media_subimage_index     = media->has_sub_images ? cd_image_get_current_sub_image(media) : 0;
      if (!state_stream_write(stream, media->filename, header.media_filename_length))
         return false;
   }

   header.offset_to_data = (uint32_t)stream->position;
   STATE_WRAPPER_INIT(&sw, stream, false, SAVE_STATE_VERSION);
   if (!do_state(&sw, NULL, false, false))
      return false;
   end                           = stream->position;
   header.data_uncompressed_size = (uint32_t)(end - header.offset_to_data);

   return state_stream_seek(stream, start) && state_stream_write(stream, &header, sizeof(header))
      && state_stream_seek(stream, end);
}

/*
 * Running
 */

static void do_run_frame(void)
{
   gpu_restore_graphics_api_state();
   cpu_execute();
   /* What the SPU still has to make, so the frontend gets all of the frame's sound. */
   spu_generate_pending_samples();
   cheats_apply();
   gpu_reset_graphics_api_state();
}

void system_discard_runahead(void)
{
   s_runahead_first = 0;
   s_runahead_count = 0;
}

void system_update_runahead(void)
{
   const uint32_t frames = g_settings.runahead_frames;

   free_runahead_states();
   if (frames == 0)
      return;

   s_runahead_states = (runahead_state_t*)calloc(frames, sizeof(*s_runahead_states));
   if (!s_runahead_states)
      return;
   s_runahead_frames = frames;
   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Runahead is active with %u frames", (unsigned)frames);
}

void system_set_runahead_replay_flag(void)
{
   if (s_runahead_count > 0)
      s_runahead_replay_pending = true;
}

/* In the place of the oldest one if there are enough. */
static void save_runahead_state(void)
{
   runahead_state_t *state;
   state_wrapper_t   sw;

   if (s_runahead_count >= s_runahead_frames)
   {
      s_runahead_first = (s_runahead_first + 1) % s_runahead_frames;
      s_runahead_count = s_runahead_frames - 1;
   }
   state = &s_runahead_states[(s_runahead_first + s_runahead_count) % s_runahead_frames];

   if (!state->stream)
      state->stream = state_stream_new(SYSTEM_MAX_SAVE_STATE_SIZE);
   else
      state_stream_seek(state->stream, 0);
   if (state->stream)
   {
      STATE_WRAPPER_INIT(&sw, state->stream, false, SAVE_STATE_VERSION);
      if (do_state(&sw, &state->vram_texture, false, true))
      {
         s_runahead_count++;
         return;
      }
   }
   Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to save runahead state.");
}

static bool load_runahead_state(runahead_state_t *state)
{
   state_wrapper_t sw;

   state_stream_seek(state->stream, 0);
   STATE_WRAPPER_INIT(&sw, state->stream, true, SAVE_STATE_VERSION);
   if (do_state(&sw, &state->vram_texture, true, true))
      return true;

   host_report_error("Failed to load memory save state, resetting.");
   system_reset();
   return false;
}

static void do_runahead(void)
{
   uint32_t frames;

   if (s_runahead_replay_pending)
   {
      /* Back to the oldest state, and run all of the frames again. */
      bool loaded;
      s_runahead_replay_pending = false;
      loaded = s_runahead_count > 0 && load_runahead_state(&s_runahead_states[s_runahead_first]);
      system_discard_runahead();
      if (!loaded)
         return;
   }

   if (s_runahead_count >= s_runahead_frames)
   {
      save_runahead_state();
      return;
   }

   /* The SPU runs on for the sake of its state; the frontend already has the sound of these frames. */
   audio_stream_set_silent(true);
   for (frames = s_runahead_frames - s_runahead_count; frames > 0; frames--)
   {
      do_run_frame();
      save_runahead_state();
   }
   audio_stream_set_silent(false);
}

void system_run_frame(void)
{
   if (s_runahead_frames > 0)
      do_runahead();
   do_run_frame();
}

/*
 * What is plugged in
 */

void system_update_controllers(void)
{
   uint32_t i;
   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      controller_t *controller = controller_create((uint32_t)g_settings.controller_types[i], i);
      if (controller)
         controller_load_settings(controller);
      pad_set_controller(i, controller);
   }
}

void system_update_controller_settings(void)
{
   uint32_t i;
   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      controller_t *controller = pad_get_controller(i);
      if (controller)
         controller_load_settings(controller);
   }
}

void system_reset_controllers(void)
{
   uint32_t i;
   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      controller_t *controller = pad_get_controller(i);
      if (controller)
         controller_reset(controller);
   }
}

/* The card a game of that name has for itself, or the shared one if it has no name or name is NULL. */
static memory_card_t *open_named_card(uint32_t slot, const char *name)
{
   char path[SYSTEM_GAME_TITLE_SIZE * 2];

   if (name && name[0] == '\0')
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING,
            "Per-game memory card cannot be used for slot %u as the running game has no name. "
            "Using shared card instead.", (unsigned)slot + 1u);
      name = NULL;
   }
   if (!host_memory_card_path(name, slot, path, sizeof(path)))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "The path of the memory card in slot %u is too long",
            (unsigned)slot + 1u);
      return memory_card_create();
   }
   return memory_card_open(path);
}

static memory_card_t *create_memory_card(uint32_t slot)
{
   char name[SYSTEM_GAME_TITLE_SIZE];

   /* There are none for sound files. */
   if (g_running_game.path && IS_PSF_FILENAME(g_running_game.path))
      return NULL;

   switch (g_settings.memory_card_types[slot])
   {
      case MEMORY_CARD_TYPE_PER_GAME:
         return open_named_card(slot, g_running_game.code);

      case MEMORY_CARD_TYPE_PER_GAME_TITLE:
         strlcpy(name, g_running_game.title, sizeof(name));
         memory_card_sanitize_game_title(name);
         return open_named_card(slot, name);

      case MEMORY_CARD_TYPE_PER_GAME_FILE_TITLE:
         name[0] = '\0';
         if (g_running_game.path)
         {
            size_t      length;
            const char *title = cd_image_file_title(g_running_game.path, &length);
            if (length >= sizeof(name))
               length = sizeof(name) - 1;
            memcpy(name, title, length);
            name[length] = '\0';
         }
         memory_card_sanitize_game_title(name);
         return open_named_card(slot, name);

      case MEMORY_CARD_TYPE_SHARED:
         return open_named_card(slot, NULL);

      case MEMORY_CARD_TYPE_NON_PERSISTENT:
      case MEMORY_CARD_TYPE_LIBRETRO:
         return memory_card_create();

      default:
         return NULL;
   }
}

/* The old card is written out before the new one is read. */
static void replace_memory_card(uint32_t slot)
{
   pad_set_memory_card(slot, NULL);
   pad_set_memory_card(slot, create_memory_card(slot));
}

void system_update_memory_card_types(void)
{
   uint32_t i;
   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
      replace_memory_card(i);
}

static void update_per_game_memory_cards(void)
{
   uint32_t i;
   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      if (MEMORY_CARD_TYPE_IS_PER_GAME(g_settings.memory_card_types[i]))
         replace_memory_card(i);
   }
}

void system_update_multitaps(void)
{
   const MultitapMode mode = g_settings.multitap_mode;
   const bool         both = mode == MULTITAP_MODE_BOTH_PORTS;

   /* The first multitap's slots come before those of the second. */
   pad_set_multitap_enable(0, both || mode == MULTITAP_MODE_PORT1_ONLY, 0);
   pad_set_multitap_enable(1, both || mode == MULTITAP_MODE_PORT2_ONLY,
         both ? 4 : ((mode == MULTITAP_MODE_PORT2_ONLY) ? 1 : 0));
}

bool system_insert_media(const char *path)
{
   char        error[CD_IMAGE_ERROR_SIZE];
   cd_image_t *image;

   error[0] = '\0';
   image    = open_cd_image(path, error, SHOULD_LOAD_IMAGE_PATCHES());
   if (!image)
   {
      host_osd_message(10.0f, "Failed to open disc image '%s': %s.", path, error);
      return false;
   }

   update_running_game(path, image);
   cdrom_insert_media(image);
   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Inserted media from %s (%s, %s)", path, g_running_game.code,
         g_running_game.title);
   host_osd_message(10.0f, "Inserted disc '%s' (%s).", g_running_game.title, g_running_game.code);

   if (settings_has_any_per_game_memory_cards())
      update_per_game_memory_cards();
   system_discard_runahead();
   return true;
}

void system_remove_media(void)
{
   cd_image_destroy(cdrom_remove_media(false));
   system_discard_runahead();
}

void system_set_media_tray_open(bool open)
{
   if (cdrom_is_shell_open() == open)
      return;
   cdrom_set_shell_open(open);
   system_discard_runahead();
}

bool system_switch_media_sub_image(uint32_t index)
{
   char        error[CD_IMAGE_ERROR_SIZE];
   cd_image_t *image = cdrom_media() ? cdrom_remove_media(true) : NULL;
   bool        switched;

   if (!image)
      return false;

   error[0] = '\0';
   switched = cd_image_switch_sub_image(image, index, error);
   if (switched)
   {
      char  playlist[SYSTEM_GAME_TITLE_SIZE];
      char *title = cd_image_copy_sub_image_metadata(image, index, "title");
      cd_image_get_metadata(image, "title", playlist, sizeof(playlist));
      host_osd_message(20.0f, "Switched to sub-image %s (%u) in '%s'.", title ? title : "", (unsigned)index + 1u,
            playlist);
      free(title);
   }
   else
      host_osd_message(10.0f, "Failed to switch to subimage %u in '%s': %s.", (unsigned)index + 1u, image->filename,
            error);

   cdrom_insert_media(image);
   if (switched)
      system_discard_runahead();
   return switched;
}

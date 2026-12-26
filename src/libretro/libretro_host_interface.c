#include "core/host_interface.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <vfs/vfs_hybrid.h>

#include "common/cd_image.h"
#include "common/log.h"
#include "common/state_wrapper.h"
#include "core/bios.h"
#include "core/bus.h"
#include "core/cdrom.h"
#include "core/cheats.h"
#include "core/controller.h"
#include "core/cpu_code_cache.h"
#include "core/dma.h"
#include "core/gpu.h"
#include "core/gte.h"
#include "core/host_display.h"
#include "core/memory_card.h"
#include "core/pad.h"
#include "core/pgxp.h"
#include "core/save_state_version.h"
#include "core/settings.h"
#include "core/system.h"
#include "core/texture_replacements.h"
#include "libretro_audio_stream.h"
#include "libretro_core_options.h"
#include "libretro_game_settings.h"
#include "libretro_input.h"
#include "libretro_options.h"
#include "version.h"

#ifdef _WIN32
#define PATH_SEPARATOR "\\"
#else
#define PATH_SEPARATOR "/"
#endif

#ifndef GIT_VERSION
#define GIT_VERSION "undefined"
#endif

#define MAX_PATH_SIZE    2048
#define MAX_MESSAGE_SIZE 2048

/* The largest picture is all of video memory, and what there is before there
 * is one is any size the console can make. */
#define MAX_PICTURE_WIDTH      1024
#define MAX_PICTURE_HEIGHT     512
#define DEFAULT_PICTURE_WIDTH  720
#define DEFAULT_PICTURE_HEIGHT 576

#define RETRO_DEVICE_PS_CONTROLLER      RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0)
#define RETRO_DEVICE_PS_DUALSHOCK       RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 0)
#define RETRO_DEVICE_PS_ANALOG_JOYSTICK RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1)
#define RETRO_DEVICE_PS_NEGCON          RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2)
#define RETRO_DEVICE_PS_NEGCON_RUMBLE   RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 3)
#define RETRO_DEVICE_PS_GUNCON          RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0)
#define RETRO_DEVICE_PS_MOUSE           RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0)

/* What follows the console in a state: the disk control's side of it. Cores
 * that do not know it stop before it. The magic is "SWANDISC". */
#define DISK_STATE_VERSION   1u
#define DISK_STATE_EJECTED   1u
#define DISK_STATE_NO_DISC   2u
#define DISK_STATE_CONTAINER 4u
#define DISK_STATE_ALL_FLAGS 7u
static const char s_disk_state_magic[8] = {'S', 'W', 'A', 'N', 'D', 'I', 'S', 'C'};

typedef struct disk_state_header
{
   char     magic[8];
   uint32_t version;
   uint32_t flags;
   uint32_t index;
   uint32_t path_length;
} disk_state_header_t;

/* Both are NULL for an entry that was added and has no image yet. */
typedef struct disk_entry
{
   char *path;
   char *label;
} disk_entry_t;

typedef struct disk_control
{
   disk_entry_t *entries;
   char         *parent_path;  /* of the file that holds the images, or lists them */
   char         *initial_path; /* what the entry to start with has to be, or NULL */
   uint32_t      count;
   uint32_t      index; /* count: no disc */
   uint32_t      initial_index;
   bool          is_container; /* the entries are parts of one file and cannot be changed */
} disk_control_t;

typedef struct hardware_context
{
   struct retro_hw_render_callback callback;
   host_display_t *idle_display; /* while the software renderer is used in its place */
   bool            valid;        /* the frontend has one, or is making one */
   bool            in_use;
   uint32_t        num_resets;
} hardware_context_t;

/* What the visibility of the options depends on. */
typedef struct option_conditions
{
   int cpu_execution_mode;
   int cpu_fastmem_mode;
   int renderer;
   int pgxp;
   int pgxp_depth_buffer;
   int multitap_mode;
   int vram_write_replacements;
   int load_image_to_ram;
   int aspect_ratio;
} option_conditions_t;

static const char s_channel[] = "HostInterface";

retro_environment_t        g_retro_environment_callback;
retro_video_refresh_t      g_retro_video_refresh_callback;
retro_audio_sample_batch_t g_retro_audio_sample_batch_callback;
retro_input_poll_t         g_retro_input_poll_callback;
retro_input_state_t        g_retro_input_state_callback;

bool g_retro_skip_video_this_frame;
bool g_retro_skip_audio_this_frame;

static disk_control_t         s_disk;
static hardware_context_t     s_hw;
static const game_settings_t *s_game_settings;

/* The device in each port, RETRO_DEVICE_*. */
static uint32_t s_devices[NUM_CONTROLLER_AND_CARD_PORTS] = {RETRO_DEVICE_JOYPAD};
static bool     s_devices_changed;

/* What the frontend was told last. */
static float s_aspect_ratio       = 4.0f / 3.0f;
static float s_vertical_frequency = 60.0f;

static unsigned s_message_interface_version;

/*
 * Messages
 */

static void show_message(float duration, const char *message)
{
   struct retro_message msg;
   if (!g_settings.display_show_osd_messages)
      return;
   msg.msg    = message;
   msg.frames = (unsigned)(duration
         * ((g_system.status == SYSTEM_STATUS_SHUTDOWN) ? 60.0f : g_system.vertical_frequency));
   g_retro_environment_callback(RETRO_ENVIRONMENT_SET_MESSAGE, &msg);
}

void host_osd_message(float duration, const char *format, ...)
{
   char    message[MAX_MESSAGE_SIZE];
   va_list ap;
   va_start(ap, format);
   vsnprintf(message, sizeof(message), format, ap);
   va_end(ap);
   show_message(duration, message);
}

void host_report_error(const char *format, ...)
{
   static const char prefix[] = "ERROR: ";
   char              message[MAX_MESSAGE_SIZE];
   va_list           ap;

   memcpy(message, prefix, sizeof(prefix));
   va_start(ap, format);
   vsnprintf(message + sizeof(prefix) - 1, sizeof(message) - (sizeof(prefix) - 1), format, ap);
   va_end(ap);
   show_message(10.0f, message);
   Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, message + sizeof(prefix) - 1);
}

static void report_message(const char *message)
{
   show_message(5.0f, message);
   Log_Write(s_channel, s_channel, LOGLEVEL_INFO, message);
}

void host_show_progress(const char *message, uint32_t value, uint32_t total)
{
   char text[256];

   if (message[0] == '\0')
      return;
   if (total > 0)
      snprintf(text, sizeof(text), "%s %u/%u", message, (unsigned)value, (unsigned)total);
   else
      strlcpy(text, message, sizeof(text));

   if (s_message_interface_version >= 1)
   {
      struct retro_message_ext msg;
      msg.msg      = text;
      msg.duration = 1000; /* the next one comes well before that */
      msg.priority = 3;    /* that of the frontend's own notifications */
      msg.level    = RETRO_LOG_INFO;
      msg.target   = RETRO_MESSAGE_TARGET_OSD;
      msg.type     = RETRO_MESSAGE_TYPE_PROGRESS;
      msg.progress = (int8_t)((total > 0 && value <= total) ? (int)(((uint64_t)value * 100u) / total) : -1);
      g_retro_environment_callback(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &msg);
   }
   else
   {
      struct retro_message msg;
      msg.msg    = text;
      msg.frames = 60;
      g_retro_environment_callback(RETRO_ENVIRONMENT_SET_MESSAGE, &msg);
   }
}

static void init_logging(void)
{
   struct retro_log_callback log;
   log.log = NULL;
   Log_SetInterface(NULL);
   if (g_retro_environment_callback(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
      Log_SetInterface(log.log);
}

/*
 * Files
 */

/* A directory the frontend has, or NULL. */
static const char *frontend_directory(unsigned command)
{
   const char *directory = NULL;
   return g_retro_environment_callback(command, &directory) ? directory : NULL;
}

void host_game_title(const char *path, char *title, size_t size)
{
   size_t      length;
   const char *name;

   if (g_settings.memory_card_use_playlist_title && !s_disk.is_container && s_disk.parent_path)
      path = s_disk.parent_path;
   name = cd_image_file_title(path, &length);
   if (length >= size)
      length = size - 1;
   memcpy(title, name, length);
   title[length] = '\0';
}

bool host_memory_card_path(const char *name, uint32_t slot, char *path, size_t size)
{
   const char *directory = frontend_directory(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY);
   const int   length    = snprintf(path, size, "%s" PATH_SEPARATOR "%s_%u.mcd", directory ? directory : "saves",
         name ? name : "duckstation_shared_card", (unsigned)slot + 1u);
   return length >= 0 && (size_t)length < size;
}

bool host_shader_cache_directory(char *path, size_t size)
{
   const char *directory = frontend_directory(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY);
   int         length;

   path[0] = '\0';
   if (!directory)
      directory = frontend_directory(RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY);
   if (!directory)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING,
            "No shader cache directory available, startup will be slower.");
      return false;
   }

   length = snprintf(path, size, "%s" PATH_SEPARATOR "swanstation" PATH_SEPARATOR, directory);
   if (length < 0 || (size_t)length >= size || (!path_is_directory(path) && !path_mkdir(path)))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create shader cache directory: '%s'", path);
      path[0] = '\0';
      return false;
   }
   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Shader cache directory: '%s'", path);
   return true;
}

bool host_load_bios_image(ConsoleRegion region, uint8_t *image)
{
   char        path[MAX_PATH_SIZE];
   const char *directory = frontend_directory(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY);
   const char *key       = "PathNTSCU";
   const char *name;

   if (!directory || directory[0] == '\0')
      return false;
   if (region == CONSOLE_REGION_NTSC_J)
      key = "PathNTSCJ";
   else if (region == CONSOLE_REGION_PAL)
      key = "PathPAL";

   /* The one the player chose, or else any that fits. */
   name = libretro_option_string("BIOS", key, "");
   if (name[0] != '\0')
   {
      fill_pathname_join(path, directory, name, sizeof(path));
      if (bios_load_image(path, image))
         return true;
   }
   return bios_find_image(region, directory, image);
}

/*
 * Picture size and rate
 */

static void get_system_av_info(struct retro_system_av_info *info, bool use_resolution_scale)
{
   /* The largest size only depends on the resolution, not on how the picture is
    * scaled down: a frontend has to make its video driver anew for another
    * largest size, but not for another size that is no larger. */
   const uint32_t scale     = use_resolution_scale ? HOST_RESOLUTION_SCALE() : 1u;
   const uint32_t max_scale =
      (use_resolution_scale && g_settings.gpu_resolution_scale > 1) ? g_settings.gpu_resolution_scale : 1u;
   const uint32_t size      = g_host_display ? g_host_display->size
      : HOST_SIZE(DEFAULT_PICTURE_WIDTH, DEFAULT_PICTURE_HEIGHT);

   info->geometry.base_width   = HOST_SIZE_WIDTH(size) * scale;
   info->geometry.base_height  = HOST_SIZE_HEIGHT(size) * scale;
   info->geometry.max_width    = MAX_PICTURE_WIDTH * max_scale;
   info->geometry.max_height   = MAX_PICTURE_HEIGHT * max_scale;
   info->geometry.aspect_ratio = g_host_display ? g_host_display->aspect_ratio
      : settings_display_aspect_ratio_value();
   info->timing.fps            = (g_system.status == SYSTEM_STATUS_RUNNING) ? g_system.vertical_frequency : 60.0;
   info->timing.sample_rate    = AUDIO_STREAM_SAMPLE_RATE;
}

#define USING_HARDWARE_RENDERER() (g_settings.gpu_renderer != GPU_RENDERER_SOFTWARE)
#define AV_INFO_SIZE(info)        HOST_SIZE((info)->geometry.base_width, (info)->geometry.base_height)

bool host_update_system_av_info(bool use_resolution_scale)
{
   struct retro_system_av_info info;
   get_system_av_info(&info, use_resolution_scale);
   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info))
      return false;

   host_display_resize(g_host_display, AV_INFO_SIZE(&info));
   s_aspect_ratio       = info.geometry.aspect_ratio;
   s_vertical_frequency = (float)info.timing.fps;
   return true;
}

/* When only the size, up to the largest one, or the shape changed. */
static void update_geometry(void)
{
   struct retro_system_av_info info;
   get_system_av_info(&info, USING_HARDWARE_RENDERER());
   g_retro_environment_callback(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry);
   host_display_resize(g_host_display, AV_INFO_SIZE(&info));
   s_aspect_ratio = info.geometry.aspect_ratio;
}

static uint32_t window_size(bool use_resolution_scale)
{
   struct retro_system_av_info info;
   get_system_av_info(&info, use_resolution_scale);
   return AV_INFO_SIZE(&info);
}

static void update_crosshair(void)
{
   uint32_t i;
   bool     show = false;
   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS && !show; i++)
   {
      const controller_t *controller = pad_get_controller(i);
      show = controller && controller->type == CONTROLLER_TYPE_NAMCO_GUNCON;
   }
   host_display_show_crosshair(g_host_display, show);
}

/*
 * Hardware contexts
 */

/* GPU_RENDERER_SOFTWARE for a context no renderer uses. */
static GPURenderer renderer_for_context(unsigned type)
{
   switch (type)
   {
      case RETRO_HW_CONTEXT_OPENGL:
      case RETRO_HW_CONTEXT_OPENGL_CORE:
      case RETRO_HW_CONTEXT_OPENGLES3:
      case RETRO_HW_CONTEXT_OPENGLES_VERSION:
         return GPU_RENDERER_HARDWARE_OPENGL;
      case RETRO_HW_CONTEXT_VULKAN:
         return GPU_RENDERER_HARDWARE_VULKAN;
#ifdef __SWITCH__
      case RETRO_HW_CONTEXT_DEKO3D:
         return GPU_RENDERER_HARDWARE_DEKO3D;
#endif
#ifdef HAVE_METAL
      case RETRO_HW_CONTEXT_METAL:
         return GPU_RENDERER_HARDWARE_METAL;
#endif
#ifdef _WIN32
      case RETRO_HW_CONTEXT_D3D11:
         return GPU_RENDERER_HARDWARE_D3D11;
#ifdef USE_D3D12
      case RETRO_HW_CONTEXT_D3D12:
         return GPU_RENDERER_HARDWARE_D3D12;
#endif
#endif
      default:
         return GPU_RENDERER_SOFTWARE;
   }
}

static void switch_to_hardware_renderer(void)
{
   const uint32_t  size     = window_size(true);
   host_display_t *display  = s_hw.idle_display;
   host_display_t *previous = g_host_display;
   GPURenderer     renderer = renderer_for_context(s_hw.callback.context_type);

   s_hw.idle_display = NULL;
   if (display)
   {
      /* The window was only made anew. */
      renderer = host_display_renderer(display);
      if (!host_display_resume(display, &s_hw.callback, size))
      {
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to recreate resources after reinit");
         host_display_destroy(display);
         display = NULL;
      }
   }

   if (!display)
   {
      char shader_cache[MAX_PATH_SIZE];
      if (renderer == GPU_RENDERER_SOFTWARE)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unknown context type %u",
               (unsigned)s_hw.callback.context_type);
         return;
      }
      host_shader_cache_directory(shader_cache, sizeof(shader_cache));
      display = host_display_create_hardware(renderer, &s_hw.callback, size, shader_cache);
      if (!display)
      {
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create hardware host display");
         return;
      }
   }

   /* The old GPU draws on the old display to the end. */
   g_host_display = display;
   system_recreate_gpu(renderer, true);
   host_display_destroy(previous);
   update_crosshair();
   s_hw.in_use = true;
}

static void switch_to_software_renderer(void)
{
   host_display_t *previous = g_host_display;

   g_host_display = host_display_create_software(window_size(false));
   system_recreate_gpu(GPU_RENDERER_SOFTWARE, false);
   host_display_suspend(previous);
   update_crosshair();
   s_hw.idle_display = previous;
   s_hw.in_use       = false;
}

static void RETRO_CALLCONV context_reset(void)
{
   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Hardware context reset, type = %u",
         (unsigned)s_hw.callback.context_type);
   s_hw.valid = true;
   s_hw.num_resets++;
   /* A game that is loaded later starts with it. */
   if (g_system.status == SYSTEM_STATUS_RUNNING)
      switch_to_hardware_renderer();
}

static void RETRO_CALLCONV context_destroy(void)
{
   Log_Write(s_channel, s_channel, LOGLEVEL_INFO, "Hardware context destroyed");
   if (s_hw.in_use && g_system.status == SYSTEM_STATUS_RUNNING)
      switch_to_software_renderer();
   host_display_destroy(s_hw.idle_display);
   s_hw.idle_display = NULL;
   s_hw.in_use       = false;
   s_hw.valid        = false;
}

static void request_hardware_context(void)
{
   GPURenderer renderer  = settings_option_renderer();
   unsigned    preferred = 0;

   g_retro_environment_callback(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
   if (!strcmp(libretro_option_string("GPU", "Renderer", ""), "Auto"))
   {
      const GPURenderer preferred_renderer = renderer_for_context(preferred);
      if (preferred_renderer != GPU_RENDERER_SOFTWARE)
         renderer = preferred_renderer;
   }

   s_hw.valid = false;
   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Renderer = %s", settings_renderer_name(renderer));
   if (renderer == GPU_RENDERER_SOFTWARE)
      return;

   memset(&s_hw.callback, 0, sizeof(s_hw.callback));
   s_hw.callback.context_reset   = context_reset;
   s_hw.callback.context_destroy = context_destroy;
   s_hw.valid = host_display_request_context(renderer, &s_hw.callback,
         preferred == RETRO_HW_CONTEXT_OPENGLES2 || preferred == RETRO_HW_CONTEXT_OPENGLES_VERSION);
}

/*
 * Settings
 */

static ControllerType controller_type_for_device(uint32_t device)
{
   switch (device)
   {
      case RETRO_DEVICE_JOYPAD:
      case RETRO_DEVICE_PS_CONTROLLER:
         return CONTROLLER_TYPE_DIGITAL_CONTROLLER;
      case RETRO_DEVICE_PS_DUALSHOCK:
         return CONTROLLER_TYPE_ANALOG_CONTROLLER;
      case RETRO_DEVICE_PS_ANALOG_JOYSTICK:
         return CONTROLLER_TYPE_ANALOG_JOYSTICK;
      case RETRO_DEVICE_PS_NEGCON:
         return CONTROLLER_TYPE_NEGCON;
      case RETRO_DEVICE_PS_NEGCON_RUMBLE:
         return CONTROLLER_TYPE_NEGCON_RUMBLE;
      case RETRO_DEVICE_PS_GUNCON:
         return CONTROLLER_TYPE_NAMCO_GUNCON;
      case RETRO_DEVICE_PS_MOUSE:
         return CONTROLLER_TYPE_PLAYSTATION_MOUSE;
      default:
         return CONTROLLER_TYPE_NONE;
   }
}

static void load_settings(void)
{
   const int   overclock   = libretro_option_int("CPU", "Overclock", 100);
   const int   samples     = libretro_option_int("GPU", "MSAA", 1);
   const char *ssaa        = strstr(libretro_option_string("GPU", "MSAA", ""), "-ssaa");
   uint32_t    i;

   settings_load();

   settings_overclock_percent_to_fraction((uint32_t)((overclock > 1) ? overclock : 1),
         &g_settings.cpu_overclock_numerator, &g_settings.cpu_overclock_denominator);
   g_settings.cpu_overclock_enable = overclock != 100;
   settings_update_overclock_active();

   /* "4" or "4-ssaa" */
   g_settings.gpu_multisamples       = (uint32_t)((samples > 1) ? samples : 1);
   g_settings.gpu_per_sample_shading = ssaa && ssaa[5] == '\0';

   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
      g_settings.controller_types[i] = controller_type_for_device(s_devices[i]);
}

static void fix_incompatible_settings(void)
{
   if (g_settings.gpu_renderer == GPU_RENDERER_SOFTWARE)
      g_settings.gpu_pgxp_enable = false;

#ifndef WITH_MMAP_FASTMEM
   if (g_settings.cpu_fastmem_mode == CPU_FASTMEM_MODE_MMAP)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING,
            "mmap fastmem is not available on this platform, using LUT instead.");
      g_settings.cpu_fastmem_mode = CPU_FASTMEM_MODE_LUT;
   }
#else
   /* Accesses that turn out not to be RAM have to be rewritten. */
   if (g_settings.cpu_fastmem_mode == CPU_FASTMEM_MODE_MMAP && !g_settings.cpu_fastmem_rewrite)
      g_settings.cpu_fastmem_mode = CPU_FASTMEM_MODE_LUT;
#endif

#if defined(__ANDROID__) && defined(__arm__) && !defined(__aarch64__)
   if (g_settings.runahead_frames > 0)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING, "Runahead is not supported on 32-bit ARM for Android.");
      g_settings.runahead_frames = 0;
   }
#endif

   /* Linked blocks have to be unlinked for every state that is loaded, and
    * there may be thousands of them. */
   if (g_settings.runahead_frames > 0)
      g_settings.cpu_recompiler_block_linking = false;
}

#define CHANGED(field) (g_settings.field != old->field)

static void apply_cpu_settings(const Settings *old)
{
   if (CHANGED(cpu_overclock_active) || (g_settings.cpu_overclock_active
            && (CHANGED(cpu_overclock_numerator) || CHANGED(cpu_overclock_denominator))))
      system_update_overclock();

   if (CHANGED(cpu_execution_mode) || CHANGED(cpu_fastmem_mode) || CHANGED(cpu_fastmem_rewrite))
   {
      cpu_code_cache_reinitialize();
      cpu_clear_icache();
   }

   if (g_settings.cpu_execution_mode == CPU_EXECUTION_MODE_RECOMPILER
         && (CHANGED(cpu_recompiler_memory_exceptions) || CHANGED(cpu_recompiler_block_linking)
            || CHANGED(cpu_recompiler_icache)))
   {
      /* Memory exceptions decide whether fastmem can be used. */
      if (CHANGED(cpu_recompiler_memory_exceptions))
         cpu_code_cache_reinitialize();
      else
         cpu_code_cache_flush();

      if (CHANGED(cpu_recompiler_icache))
         cpu_clear_icache();
   }
}

static void apply_gpu_settings(const Settings *old)
{
   if (     CHANGED(gpu_resolution_scale) || CHANGED(gpu_multisamples) || CHANGED(gpu_per_sample_shading)
         || CHANGED(gpu_use_thread) || CHANGED(gpu_use_software_renderer_for_readbacks) || CHANGED(gpu_fifo_size)
         || CHANGED(gpu_max_run_ahead) || CHANGED(gpu_true_color) || CHANGED(gpu_scaled_dithering)
         || CHANGED(gpu_texture_filter) || CHANGED(gpu_disable_interlacing) || CHANGED(gpu_force_ntsc_timings)
         || CHANGED(gpu_24bit_chroma_smoothing) || CHANGED(gpu_downsample_mode) || CHANGED(display_crop_mode)
         || CHANGED(display_aspect_ratio) || CHANGED(gpu_pgxp_enable) || CHANGED(gpu_pgxp_texture_correction)
         || CHANGED(gpu_pgxp_color_correction) || CHANGED(gpu_pgxp_depth_buffer)
         || CHANGED(display_active_start_offset) || CHANGED(display_active_end_offset)
         || CHANGED(display_line_start_offset) || CHANGED(display_line_end_offset))
      gpu_update_settings();

   if (CHANGED(gpu_widescreen_hack) || CHANGED(display_aspect_ratio)
         || (g_settings.display_aspect_ratio == DISPLAY_ASPECT_RATIO_CUSTOM
            && (CHANGED(display_aspect_ratio_custom_numerator) || CHANGED(display_aspect_ratio_custom_denominator))))
      gte_update_aspect_ratio();

   if (CHANGED(gpu_pgxp_enable) || (g_settings.gpu_pgxp_enable
            && (CHANGED(gpu_pgxp_culling) || CHANGED(gpu_pgxp_vertex_cache) || CHANGED(gpu_pgxp_cpu))))
   {
      if (SETTINGS_USING_CODE_CACHE())
         cpu_code_cache_flush();
      if (old->gpu_pgxp_enable)
         pgxp_shutdown();
      if (g_settings.gpu_pgxp_enable)
         pgxp_initialize();
   }

   if (CHANGED(enable_vram_write_replacements) || CHANGED(preload_textures))
      texture_replacements_reload();
}

/* Has the running console go by the settings, which were those of old before. */
static void apply_settings(const Settings *old)
{
   if (g_system.status == SYSTEM_STATUS_RUNNING)
   {
      system_discard_runahead();
      apply_cpu_settings(old);
      apply_gpu_settings(old);

      if (CHANGED(cdrom_readahead_sectors))
         cdrom_set_readahead_sectors(g_settings.cdrom_readahead_sectors);
      if (memcmp(g_settings.memory_card_types, old->memory_card_types, sizeof(g_settings.memory_card_types)) != 0
            || (CHANGED(memory_card_use_playlist_title) && cdrom_media() && cdrom_media()->has_sub_images))
         system_update_memory_card_types();
      if (CHANGED(runahead_frames))
         system_update_runahead();

      dma_set_max_slice_ticks(g_settings.dma_max_slice_ticks);
      dma_set_halt_ticks(g_settings.dma_halt_ticks);

      if (memcmp(g_settings.controller_types, old->controller_types, sizeof(g_settings.controller_types)) != 0)
      {
         system_update_controllers();
         system_reset_controllers();
         update_crosshair();
      }
      else
         system_update_controller_settings();

      if (CHANGED(multitap_mode))
         system_update_multitaps();
      if (CHANGED(display_aspect_ratio))
         update_geometry();
   }

   if (CHANGED(log_level))
      Log_SetFilterLevel(g_settings.log_level);
}

/* A change that waits until the core is started again. */
#define POSTPONE_CHANGE(field, message) \
   do \
   { \
      if (CHANGED(field)) \
      { \
         report_message(message); \
         g_settings.field = old->field; \
      } \
   } while (0)

static void postpone_changes(const Settings *old)
{
   POSTPONE_CHANGE(gpu_renderer, "Renderer switch pending, please restart the core to apply.");
   POSTPONE_CHANGE(memory_card_types[0],
         "Changing memory card 1 type will apply on core reload, to prevent save loss.");
   POSTPONE_CHANGE(gpu_use_software_renderer_for_readbacks, g_settings.gpu_use_software_renderer_for_readbacks
         ? "Enabling of software renderer for readbacks pending. Please restart the core to apply."
         : "Disabling of software renderer for readbacks pending. Please restart the core to apply.");
   POSTPONE_CHANGE(audio_fast_hook, "Changing audio hook will apply on core reload.");
}

static void update_settings(void)
{
   Settings old = g_settings;

   load_settings();
   if (g_settings.apply_game_settings && s_game_settings)
   {
      char message[GAME_SETTINGS_MESSAGE_SIZE];
      game_settings_apply(s_game_settings, message, sizeof(message));
      if (g_system.status == SYSTEM_STATUS_STARTING && message[0] != '\0')
         show_message(5.0f, message);
   }

   if (g_system.status == SYSTEM_STATUS_RUNNING)
      postpone_changes(&old);
   fix_incompatible_settings();

   if (g_system.status == SYSTEM_STATUS_RUNNING && USING_HARDWARE_RENDERER())
   {
      if (g_settings.gpu_resolution_scale != old.gpu_resolution_scale)
      {
         const uint32_t num_resets = s_hw.num_resets;
         report_message("Resolution changed, updating system AV info...");
         host_update_system_av_info(true);
         if (!s_hw.valid)
            request_hardware_context();
         else if (!s_hw.in_use)
            switch_to_hardware_renderer();
         /* A frontend that made the context anew has the GPU at the new resolution already. */
         if (s_hw.num_resets != num_resets)
            old.gpu_resolution_scale = g_settings.gpu_resolution_scale;
      }
      else if (g_settings.gpu_downsample_mode != old.gpu_downsample_mode)
         update_geometry();
   }

   apply_settings(&old);
}

void host_running_game_changed(void)
{
   const game_settings_t *settings = game_settings_find(g_running_game.code);
   if (settings == s_game_settings)
      return;
   if (settings)
      Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Game settings found for %s", g_running_game.code);
   s_game_settings = settings;
   update_settings();
}

/*
 * Core options
 */

static void show_option(bool visible, const char *key)
{
   struct retro_core_option_display display;
   display.key     = key;
   display.visible = visible;
   g_retro_environment_callback(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
}

static void show_controller_option(bool visible, uint32_t port, const char *name)
{
   char key[64];
   snprintf(key, sizeof(key), "swanstation_Controller%u_%s", (unsigned)port + 1u, name);
   show_option(visible, key);
}

/* Only shows the options that do something. False if there is no change, which is not looked at with force. */
static bool update_option_display(bool force)
{
   static option_conditions_t previous;
   option_conditions_t        now;
   GPURenderer                renderer = settings_option_renderer();
   const bool                 hardware = renderer != GPU_RENDERER_SOFTWARE;
   bool                       recompiler, guncon;
   uint32_t                   i;

   now.cpu_execution_mode      = settings_option_cpu_execution_mode();
   now.cpu_fastmem_mode        = settings_option_cpu_fastmem_mode();
   now.renderer                = renderer;
   now.pgxp                    = hardware && libretro_option_bool("GPU", "PGXPEnable", false);
   now.pgxp_depth_buffer       = now.pgxp && libretro_option_bool("GPU", "PGXPDepthBuffer", false);
   now.multitap_mode           = settings_option_multitap_mode();
   now.vram_write_replacements = hardware
      && libretro_option_bool("TextureReplacements", "EnableVRAMWriteReplacements", false);
   now.load_image_to_ram       = libretro_option_bool("CDROM", "LoadImageToRAM", false);
   now.aspect_ratio            = settings_option_display_aspect_ratio();
   if (!force && !memcmp(&now, &previous, sizeof(now)))
      return false;
   previous = now;

   recompiler = now.cpu_execution_mode == CPU_EXECUTION_MODE_RECOMPILER;
   show_option(recompiler, "swanstation_CPU_RecompilerICache");
   show_option(recompiler, "swanstation_CPU_RecompilerBlockLinking");
   show_option(recompiler, "swanstation_CPU_FastmemMode");
   show_option(recompiler && now.cpu_fastmem_mode == CPU_FASTMEM_MODE_MMAP, "swanstation_CPU_FastmemRewrite");

   show_option(hardware, "swanstation_GPU_UseSoftwareRendererForReadbacks");
   show_option(hardware, "swanstation_GPU_MSAA");
   show_option(hardware, "swanstation_GPU_TrueColor");
   show_option(hardware, "swanstation_GPU_ScaledDithering");
   show_option(hardware, "swanstation_GPU_ChromaSmoothing24Bit");
   show_option(hardware, "swanstation_GPU_TextureFilter");
   show_option(hardware, "swanstation_GPU_DownsampleMode");
   show_option(hardware, "swanstation_GPU_ResolutionScale");
   show_option(hardware, "swanstation_TextureReplacements_EnableVRAMWriteReplacements");
   show_option(hardware, "swanstation_GPU_PGXPEnable");
   show_option(!hardware, "swanstation_GPU_UseThread");

   show_option(now.pgxp, "swanstation_GPU_PGXPCulling");
   show_option(now.pgxp, "swanstation_GPU_PGXPTextureCorrection");
   show_option(now.pgxp, "swanstation_GPU_PGXPDepthBuffer");
   show_option(now.pgxp, "swanstation_GPU_PGXPVertexCache");
   show_option(now.pgxp, "swanstation_GPU_PGXPCPU");
   show_option(now.pgxp, "swanstation_GPU_PGXPPreserveProjFP");
   show_option(now.pgxp, "swanstation_GPU_PGXPTolerance");
   show_option(now.pgxp && renderer != GPU_RENDERER_HARDWARE_OPENGL, "swanstation_GPU_PGXPColorCorrection");
   show_option(now.pgxp_depth_buffer, "swanstation_GPU_PGXPDepthClearThreshold");

   show_option(now.vram_write_replacements, "swanstation_TextureReplacements_PreloadTextures");
   show_option(!now.load_image_to_ram, "swanstation_CDROM_PreCacheCHD");

   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      const uint32_t ports     = (now.multitap_mode == MULTITAP_MODE_BOTH_PORTS) ? NUM_CONTROLLER_AND_CARD_PORTS
         : ((now.multitap_mode == MULTITAP_MODE_DISABLED) ? 2 : 5);
      const uint32_t device    = (i < ports) ? s_devices[i] : RETRO_DEVICE_NONE;
      const bool     dualshock = device == RETRO_DEVICE_PS_DUALSHOCK;
      const bool     negcon    = device == RETRO_DEVICE_PS_NEGCON || device == RETRO_DEVICE_PS_NEGCON_RUMBLE;
      const bool     analog    = dualshock || negcon || device == RETRO_DEVICE_PS_ANALOG_JOYSTICK;

      show_controller_option(analog, i, "AxisScale");
      show_controller_option(analog, i, "VibrationBias");
      show_controller_option(dualshock, i, "AnalogDPadInDigitalMode");
      show_controller_option(dualshock, i, "ForceAnalog");
      show_controller_option(negcon, i, "SteeringDeadzone");
      show_controller_option(negcon, i, "TwistResponse");
      show_controller_option(device == RETRO_DEVICE_PS_GUNCON, i, "XScale");
      show_controller_option(device == RETRO_DEVICE_PS_GUNCON, i, "YScale");
   }

   guncon = s_devices[0] == RETRO_DEVICE_PS_GUNCON || s_devices[1] == RETRO_DEVICE_PS_GUNCON;
   show_option(guncon, "swanstation_Controller_ShowCrosshair");
   show_option(!guncon, "swanstation_Display_AspectRatio");
   show_option(!guncon && now.aspect_ratio == DISPLAY_ASPECT_RATIO_CUSTOM,
         "swanstation_Display_CustomAspectRatioNumerator");
   show_option(!guncon && now.aspect_ratio == DISPLAY_ASPECT_RATIO_CUSTOM,
         "swanstation_Display_CustomAspectRatioDenominator");
   return true;
}

static bool RETRO_CALLCONV update_option_display_callback(void)
{
   return update_option_display(false);
}

/*
 * Disk control
 */

static void clear_disk_entry(disk_entry_t *entry)
{
   free(entry->path);
   free(entry->label);
   entry->path  = NULL;
   entry->label = NULL;
}

static void reset_disk_control(void)
{
   uint32_t i;
   for (i = 0; i < s_disk.count; i++)
      clear_disk_entry(&s_disk.entries[i]);
   free(s_disk.entries);
   free(s_disk.parent_path);
   free(s_disk.initial_path);
   memset(&s_disk, 0, sizeof(s_disk));
}

/* An empty entry at the end, or NULL. */
static disk_entry_t *add_disk_entry(void)
{
   disk_entry_t *entries = (disk_entry_t*)realloc(s_disk.entries, (s_disk.count + 1) * sizeof(*entries));
   if (!entries)
      return NULL;
   s_disk.entries = entries;
   entries       += s_disk.count++;
   entries->path  = NULL;
   entries->label = NULL;
   return entries;
}

/* Owns both from then on. False, with nothing changed, if either is missing or empty. */
static bool set_disk_entry(disk_entry_t *entry, char *path, char *label)
{
   if (!entry || !path || !label || path[0] == '\0' || label[0] == '\0')
   {
      free(path);
      free(label);
      return false;
   }
   clear_disk_entry(entry);
   entry->path  = path;
   entry->label = label;
   return true;
}

static char *copy_file_title(const char *path)
{
   size_t      length;
   const char *name  = cd_image_file_title(path, &length);
   char       *title = (char*)malloc(length + 1);
   if (title)
   {
      memcpy(title, name, length);
      title[length] = '\0';
   }
   return title;
}

/* The entries for the content that was loaded. */
static bool list_disks(void)
{
   const cd_image_t *media = cdrom_media();
   uint32_t          i;

   if (!media)
      return true;
   if (!media->has_sub_images)
      return set_disk_entry(add_disk_entry(), strdup(media->filename), copy_file_title(media->filename));

   {
      const char    *extension = strrchr(media->filename, '.');
      const uint32_t count     = cd_image_get_sub_image_count(media);
      s_disk.is_container      = !extension || strcasecmp(extension, ".m3u") != 0;
      s_disk.index             = cd_image_get_current_sub_image(media);
      s_disk.parent_path       = strdup(media->filename);
      for (i = 0; i < count; i++)
      {
         if (!set_disk_entry(add_disk_entry(), cd_image_copy_sub_image_metadata(media, i, "file_path"),
                  cd_image_copy_sub_image_metadata(media, i, "title")))
            return false;
      }
   }
   return s_disk.parent_path != NULL;
}

/* path does not have to end after length bytes. */
static bool is_same_path(const char *path, size_t length, const char *other)
{
   return other && strlen(other) == length && !memcmp(path, other, length);
}

/* Moves path to the name of the file. */
static size_t file_name_length(const char **path, size_t length)
{
   size_t i;
   for (i = length; i > 0; i--)
   {
      if ((*path)[i - 1] == '/'
#ifdef _WIN32
            || (*path)[i - 1] == '\\'
#endif
         )
         break;
   }
   *path += i;
   return length - i;
}

static bool is_same_file_name(const char *path, size_t length, const char *other)
{
   size_t other_length;
   if (!other)
      return false;
   length       = file_name_length(&path, length);
   other_length = file_name_length(&other, strlen(other));
   return length == other_length && !memcmp(path, other, length);
}

/* The entry with that path, or else the only one with that file name, for content that was moved. The
 * preferred one comes first if there are more. False if there is none. */
static bool find_disk_entry(const char *path, size_t length, uint32_t preferred, uint32_t *index)
{
   uint32_t i;
   bool     found = false;

   if (length == 0)
      return false;
   if (preferred < s_disk.count && is_same_path(path, length, s_disk.entries[preferred].path))
   {
      *index = preferred;
      return true;
   }
   for (i = 0; i < s_disk.count; i++)
   {
      if (is_same_path(path, length, s_disk.entries[i].path))
      {
         *index = i;
         return true;
      }
   }
   for (i = 0; i < s_disk.count; i++)
   {
      if (is_same_file_name(path, length, s_disk.entries[i].path))
      {
         if (found)
            return false;
         found  = true;
         *index = i;
      }
   }
   return found;
}

bool host_is_known_media_path(const char *path, size_t length)
{
   uint32_t i;
   if (length == 0)
      return false;
   /* A playlist whose images were swapped one by one still names itself in older states. */
   if (is_same_path(path, length, s_disk.parent_path))
      return true;
   for (i = 0; i < s_disk.count; i++)
   {
      if (is_same_path(path, length, s_disk.entries[i].path))
         return true;
   }
   return false;
}

static bool RETRO_CALLCONV disk_set_eject_state(bool ejected)
{
   if (g_system.status == SYSTEM_STATUS_SHUTDOWN)
      return false;
   if (cdrom_is_shell_open() == ejected)
      return true;

   if (ejected)
      system_remove_media();
   else if (s_disk.index < s_disk.count)
   {
      const char *path = s_disk.is_container ? s_disk.parent_path : s_disk.entries[s_disk.index].path;
      if (!path || !system_insert_media(path))
         return false;
      if (s_disk.is_container && !system_switch_media_sub_image(s_disk.index))
      {
         system_remove_media();
         return false;
      }
   }
   system_set_media_tray_open(ejected);
   return true;
}

static bool RETRO_CALLCONV disk_get_eject_state(void)
{
   return g_system.status != SYSTEM_STATUS_SHUTDOWN && cdrom_is_shell_open();
}

/* Entries are changed with the tray open. */
#define CAN_CHANGE_DISK() (g_system.status != SYSTEM_STATUS_SHUTDOWN && cdrom_is_shell_open())

static unsigned RETRO_CALLCONV disk_get_image_index(void)
{
   return s_disk.index;
}

static bool RETRO_CALLCONV disk_set_image_index(unsigned index)
{
   if (!CAN_CHANGE_DISK() || (index < s_disk.count && !s_disk.entries[index].path))
      return false;
   s_disk.index = (index < s_disk.count) ? index : s_disk.count;
   return true;
}

static unsigned RETRO_CALLCONV disk_get_num_images(void)
{
   return s_disk.count;
}

static bool RETRO_CALLCONV disk_replace_image_index(unsigned index, const struct retro_game_info *info)
{
   const char *extension;

   if (!CAN_CHANGE_DISK() || index >= s_disk.count || s_disk.is_container)
      return false;

   if (!info)
   {
      clear_disk_entry(&s_disk.entries[index]);
      s_disk.count--;
      memmove(&s_disk.entries[index], &s_disk.entries[index + 1], (s_disk.count - index) * sizeof(*s_disk.entries));
      if (index == s_disk.index)
         s_disk.index = s_disk.count;
      else if (index < s_disk.index)
         s_disk.index--;
      return true;
   }

   /* An entry is one disc, not another playlist. */
   if (!info->path || !(extension = strrchr(info->path, '.')) || !strcasecmp(extension, ".m3u"))
      return false;
   return set_disk_entry(&s_disk.entries[index], strdup(info->path), copy_file_title(info->path));
}

static bool RETRO_CALLCONV disk_add_image_index(void)
{
   const bool no_disc = s_disk.index == s_disk.count;
   if (g_system.status == SYSTEM_STATUS_SHUTDOWN || s_disk.is_container || !add_disk_entry())
      return false;
   if (no_disc)
      s_disk.index = s_disk.count;
   return true;
}

/* Checked against the playlist once that is open. */
static bool RETRO_CALLCONV disk_set_initial_image(unsigned index, const char *path)
{
   free(s_disk.initial_path);
   s_disk.initial_path  = (path && path[0] != '\0') ? strdup(path) : NULL;
   s_disk.initial_index = index;
   return true;
}

/* A path that is cut off names another file, so it has to fit. */
static bool RETRO_CALLCONV disk_get_image_path(unsigned index, char *path, size_t size)
{
   return path && index < s_disk.count && s_disk.entries[index].path && strlen(s_disk.entries[index].path) < size
      && strlcpy(path, s_disk.entries[index].path, size) > 0;
}

static bool RETRO_CALLCONV disk_get_image_label(unsigned index, char *label, size_t size)
{
   return label && size > 0 && index < s_disk.count && s_disk.entries[index].label
      && strlcpy(label, s_disk.entries[index].label, size) > 0;
}

static void init_disk_control(void)
{
   static struct retro_disk_control_ext_callback ext = {
      disk_set_eject_state, disk_get_eject_state, disk_get_image_index, disk_set_image_index, disk_get_num_images,
      disk_replace_image_index, disk_add_image_index, disk_set_initial_image, disk_get_image_path,
      disk_get_image_label
   };
   static struct retro_disk_control_callback basic = {
      disk_set_eject_state, disk_get_eject_state, disk_get_image_index, disk_set_image_index, disk_get_num_images,
      disk_replace_image_index, disk_add_image_index
   };
   unsigned version = 0;

   if (g_retro_environment_callback(RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION, &version) && version >= 1
         && g_retro_environment_callback(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &ext))
      return;
   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, &basic))
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING, "Failed to set disk control interface");
}

/*
 * Save states
 */

/* What a state says is in the drive. */
typedef struct state_media
{
   char       *copy;      /* of a path that was looked up, for the caller to free() */
   const char *path;      /* "" for nothing; NULL to go by what the console's part of the state says */
   uint32_t    sub_image; /* in path */
   uint32_t    index;     /* of the disk control entry */
} state_media_t;

static void use_disk_entry(state_media_t *media, uint32_t index)
{
   media->index     = index;
   media->path      = s_disk.is_container ? s_disk.parent_path : s_disk.entries[index].path;
   media->sub_image = s_disk.is_container ? index : 0;
}

static bool find_media_for_disk_state(const uint8_t *data, size_t size, bool state_has_media, state_media_t *media)
{
   disk_state_header_t header;
   const char         *path = (const char*)data + sizeof(header);
   bool                no_disc, ejected;
   uint32_t            index = 0;

   if (size < sizeof(header))
      return false;
   memcpy(&header, data, sizeof(header));
   if (header.version != DISK_STATE_VERSION || (header.flags & ~DISK_STATE_ALL_FLAGS) != 0
         || header.path_length > size - sizeof(header))
      return false;

   no_disc = (header.flags & DISK_STATE_NO_DISC) != 0;
   ejected = (header.flags & DISK_STATE_EJECTED) != 0;
   if (no_disc != (header.path_length == 0) || state_has_media != (!no_disc && !ejected))
      return false;

   media->path = "";
   if (no_disc)
   {
      media->index = s_disk.count;
      return true;
   }

   if (((header.flags & DISK_STATE_CONTAINER) != 0) != s_disk.is_container
         || !find_disk_entry(path, header.path_length, header.index, &index))
      return false;
   if (ejected)
      media->index = index;
   else
      use_disk_entry(media, index);
   return true;
}

/* For a state without the disk control's part. */
static bool find_media_for_old_state(const char *path, size_t length, uint32_t sub_image, state_media_t *media)
{
   uint32_t index;

   if (is_same_file_name(path, length, s_disk.parent_path))
   {
      if (s_disk.is_container)
      {
         if (sub_image >= s_disk.count)
            return false;
         use_disk_entry(media, sub_image);
         return true;
      }

      /* Of a playlist, whose entries may have been changed since. */
      {
         cd_image_t *playlist = cd_image_open(s_disk.parent_path, 0, NULL);
         if (playlist && playlist->has_sub_images && sub_image < cd_image_get_sub_image_count(playlist))
            media->copy = cd_image_copy_sub_image_metadata(playlist, sub_image, "file_path");
         cd_image_destroy(playlist);
         if (!media->copy)
            return false;
         path   = media->copy;
         length = strlen(path);
      }
   }
   else if (sub_image != 0 || s_disk.is_container)
      return false;

   if (!find_disk_entry(path, length, sub_image, &index))
      return false;
   use_disk_entry(media, index);
   return true;
}

RETRO_API size_t retro_serialize_size(void)
{
   return SYSTEM_MAX_SAVE_STATE_SIZE;
}

RETRO_API bool retro_serialize(void *data, size_t size)
{
   disk_state_header_t header;
   state_stream_t      stream;
   const bool          no_disc = s_disk.index >= s_disk.count || !s_disk.entries[s_disk.index].path;
   const char         *path    = no_disc ? "" : s_disk.entries[s_disk.index].path;

   if (!data || (uint32_t)size != size)
      return false;
   state_stream_init_fixed(&stream, data, size);
   if (!system_save_state(&stream))
      return false;

   memcpy(header.magic, s_disk_state_magic, sizeof(header.magic));
   header.version     = DISK_STATE_VERSION;
   header.flags       = (cdrom_is_shell_open() ? DISK_STATE_EJECTED : 0) | (no_disc ? DISK_STATE_NO_DISC : 0)
      | (s_disk.is_container ? DISK_STATE_CONTAINER : 0);
   header.index       = s_disk.index;
   header.path_length = (uint32_t)strlen(path);
   return state_stream_write(&stream, &header, sizeof(header)) && state_stream_write(&stream, path, header.path_length);
}

RETRO_API bool retro_unserialize(const void *data, size_t size)
{
   save_state_header_t header;
   state_stream_t      stream;
   state_media_t       media;
   const uint8_t      *bytes   = (const uint8_t*)data;
   int                 context = RETRO_SAVESTATE_CONTEXT_NORMAL;
   bool                is_memory_state, ok = true;
   uint64_t            end;

   if (!data || size < sizeof(header) || (uint32_t)size != size)
      return false;
   memcpy(&header, data, sizeof(header));
   if (header.magic != SAVE_STATE_MAGIC || header.data_compression_type != 0)
      return false;
   end = (uint64_t)header.offset_to_data + header.data_uncompressed_size;
   if (end > size)
      return false;

   media.copy      = NULL;
   media.path      = NULL;
   media.sub_image = 0;
   media.index     = s_disk.index;
   if (size - end >= sizeof(s_disk_state_magic) && !memcmp(bytes + end, s_disk_state_magic, sizeof(s_disk_state_magic)))
      ok = find_media_for_disk_state(bytes + end, (size_t)(size - end), header.media_filename_length != 0, &media);
   else if (header.media_filename_length != 0)
      ok = (uint64_t)header.offset_to_media_filename + header.media_filename_length <= size
         && find_media_for_old_state((const char*)bytes + header.offset_to_media_filename,
               header.media_filename_length, header.media_subimage_index, &media);

   if (ok)
   {
      /* States from this very process, as when the frontend runs ahead, leave the compiled code as it is. They and
       * netplay's come every frame, and are not worth a copy of the running state in case one does not load. */
      if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context))
         context = RETRO_SAVESTATE_CONTEXT_NORMAL;
      is_memory_state = context == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
         || context == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY;

      state_stream_init_read_only(&stream, data, size);
      ok = system_load_state(&stream, is_memory_state,
            !is_memory_state && context != RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY, media.path, media.sub_image);
      if (ok)
         s_disk.index = media.index;
   }
   free(media.copy);
   return ok;
}

/*
 * The core
 */

RETRO_API unsigned retro_api_version(void)
{
   return RETRO_API_VERSION;
}

RETRO_API void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
#if defined(_DEBUGFAST)
   info->library_name     = "SwanStation DebugFast";
#elif defined(_DEBUG)
   info->library_name     = "SwanStation Debug";
#else
   info->library_name     = "SwanStation";
#endif
   info->library_version  = "1.0.0 " GIT_VERSION;
   info->valid_extensions = "exe|psexe|cue|bin|img|iso|chd|pbp|ecm|mds|psf|m3u";
   info->need_fullpath    = true;
}

RETRO_API void retro_set_environment(retro_environment_t callback)
{
   static const struct retro_controller_description pads[] = {
      {"Digital Controller (Gamepad)", RETRO_DEVICE_JOYPAD},
      {"Analog Controller (DualShock)", RETRO_DEVICE_PS_DUALSHOCK},
      {"Analog Joystick", RETRO_DEVICE_PS_ANALOG_JOYSTICK},
      {"NeGcon", RETRO_DEVICE_PS_NEGCON},
      {"NeGcon Rumble", RETRO_DEVICE_PS_NEGCON_RUMBLE},
      {"Namco GunCon", RETRO_DEVICE_PS_GUNCON},
      {"PlayStation Mouse", RETRO_DEVICE_PS_MOUSE},
      {NULL, 0}
   };
   static const struct retro_controller_description multitap_pads[] = {
      {"Digital Controller (Gamepad)", RETRO_DEVICE_JOYPAD},
      {"Analog Controller (DualShock)", RETRO_DEVICE_PS_DUALSHOCK},
      {"Analog Joystick", RETRO_DEVICE_PS_ANALOG_JOYSTICK},
      {"NeGcon", RETRO_DEVICE_PS_NEGCON},
      {"NeGcon Rumble", RETRO_DEVICE_PS_NEGCON_RUMBLE},
      {"PlayStation Mouse", RETRO_DEVICE_PS_MOUSE},
      {NULL, 0}
   };
   static const struct retro_controller_description second_multitap_pads[] = {
      {"Digital Controller (Gamepad)", RETRO_DEVICE_JOYPAD},
      {"Analog Controller (DualShock)", RETRO_DEVICE_PS_DUALSHOCK},
      {"Analog Joystick", RETRO_DEVICE_PS_ANALOG_JOYSTICK},
      {"PlayStation Mouse", RETRO_DEVICE_PS_MOUSE},
      {NULL, 0}
   };
   static const struct retro_controller_info ports[] = {
      {pads, 7}, {pads, 7}, {multitap_pads, 6}, {multitap_pads, 6},
      {second_multitap_pads, 4}, {second_multitap_pads, 4}, {second_multitap_pads, 4}, {second_multitap_pads, 4},
      {NULL, 0}
   };
   struct retro_core_options_update_display_callback update_display;
   struct retro_log_callback                         log;
   bool                                              has_categories = false;
   bool                                              no_game        = true;

   g_retro_environment_callback = callback;
   libretro_set_core_options(callback, &has_categories);
   /* Which starts the BIOS. */
   callback(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
   update_display.callback = update_option_display_callback;
   callback(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK, &update_display);
   callback(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports);
   init_logging();

   /* Local files are opened directly, so they can be mapped; the frontend's
    * file system is used for the rest, and where a local open fails. */
   log.log = NULL;
   callback(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log);
   vfs_hybrid_init(callback, log.log);
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t callback)
{
   g_retro_video_refresh_callback = callback;
}

/* All sound goes out in batches. */
RETRO_API void retro_set_audio_sample(retro_audio_sample_t callback)
{
   (void)callback;
}

RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t callback)
{
   g_retro_audio_sample_batch_callback = callback;
}

RETRO_API void retro_set_input_poll(retro_input_poll_t callback)
{
   g_retro_input_poll_callback = callback;
}

RETRO_API void retro_set_input_state(retro_input_state_t callback)
{
   g_retro_input_state_callback = callback;
}

RETRO_API void retro_init(void)
{
   reset_disk_control();
   init_logging();
   libretro_input_init();
   init_disk_control();

   s_message_interface_version = 0;
   g_retro_environment_callback(RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION, &s_message_interface_version);

   load_settings();
   fix_incompatible_settings();
   Log_SetFilterLevel(g_settings.log_level);
}

static void destroy_system(void)
{
   system_shutdown();
   host_display_destroy(g_host_display);
   g_host_display = NULL;
   host_display_destroy(s_hw.idle_display);
   s_hw.idle_display = NULL;
}

RETRO_API void retro_deinit(void)
{
   destroy_system();
   reset_disk_control();
   Log_SetInterface(NULL);
}

RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device)
{
   if (port < NUM_CONTROLLER_AND_CARD_PORTS && s_devices[port] != device)
   {
      s_devices[port]   = device;
      s_devices_changed = true;
   }
   update_option_display(true);
}

static void set_input_descriptors(void)
{
   static const struct
   {
      unsigned    device;
      unsigned    index;
      unsigned    id;
      const char *description;
   } inputs[] = {
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Cross"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Circle"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "Triangle"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Square"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L1"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "L2"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "L3"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R1"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "R2"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "R3"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select"},
      {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start"},
      {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Left Analog X"},
      {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Left Analog Y"},
      {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "Right Analog X"},
      {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "Right Analog Y"}
   };
#define NUM_INPUTS (sizeof(inputs) / sizeof(inputs[0]))
   struct retro_input_descriptor descriptors[NUM_CONTROLLER_AND_CARD_PORTS * NUM_INPUTS + 1];
   struct retro_input_descriptor *out = descriptors;
   unsigned port, i;

   for (port = 0; port < NUM_CONTROLLER_AND_CARD_PORTS; port++)
   {
      for (i = 0; i < NUM_INPUTS; i++, out++)
      {
         out->port        = port;
         out->device      = inputs[i].device;
         out->index       = inputs[i].index;
         out->id          = inputs[i].id;
         out->description = inputs[i].description;
      }
   }
   memset(out, 0, sizeof(*out));
   g_retro_environment_callback(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, descriptors);
#undef NUM_INPUTS
}

RETRO_API bool retro_load_game(const struct retro_game_info *game)
{
   system_boot_parameters_t params;
   ConsoleRegion            region;
   char                    *initial_path = s_disk.initial_path;
   bool                     booted;

   params.filename                = (game && game->path && game->path[0] != '\0') ? game->path : NULL;
   params.playlist_path           = initial_path;
   params.playlist_index          = s_disk.initial_index;
   params.force_software_renderer = !s_hw.valid;

   s_disk.initial_path = NULL;
   reset_disk_control();
   set_input_descriptors();

   /* The hardware renderer comes later, once there is a context. */
   g_host_display = host_display_create_software(window_size(false));
   audio_stream_reset();
   booted = system_boot(&params);
   free(initial_path);
   if (!booted)
   {
      host_report_error("System failed to boot. The log may contain more information.");
      destroy_system();
      return false;
   }
   update_crosshair();

   if (USING_HARDWARE_RENDERER())
   {
      if (!s_hw.valid)
         request_hardware_context();
      else
         switch_to_hardware_renderer();
   }

   if (!list_disks())
   {
      destroy_system();
      return false;
   }

   /* Only the BIOS of the console's own region matters. */
   region = g_system.region;
   if (region != CONSOLE_REGION_NTSC_J)
      show_option(false, "swanstation_BIOS_PathNTSCJ");
   if (region != CONSOLE_REGION_NTSC_U)
      show_option(false, "swanstation_BIOS_PathNTSCU");
   if (region != CONSOLE_REGION_PAL)
      show_option(false, "swanstation_BIOS_PathPAL");
   return true;
}

RETRO_API bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t count)
{
   (void)type;
   (void)info;
   (void)count;
   return false;
}

RETRO_API void retro_unload_game(void)
{
   destroy_system();
}

RETRO_API void retro_reset(void)
{
   system_reset();
}

RETRO_API void retro_get_system_av_info(struct retro_system_av_info *info)
{
   get_system_av_info(info, USING_HARDWARE_RENDERER());
   s_aspect_ratio       = info->geometry.aspect_ratio;
   s_vertical_frequency = (float)info->timing.fps;
}

RETRO_API unsigned retro_get_region(void)
{
   return (g_system.region == CONSOLE_REGION_PAL) ? RETRO_REGION_PAL : RETRO_REGION_NTSC;
}

RETRO_API void retro_run(void)
{
   int  av_enable = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;
   bool changed   = false;

   if (g_system.status != SYSTEM_STATUS_RUNNING)
      return;

   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av_enable))
      av_enable = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;
   g_retro_skip_video_this_frame = !(av_enable & RETRO_AV_ENABLE_VIDEO);
   g_retro_skip_audio_this_frame = !(av_enable & RETRO_AV_ENABLE_AUDIO);

   if ((g_retro_environment_callback(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &changed) && changed) || s_devices_changed)
   {
      s_devices_changed = false;
      update_settings();
   }

   libretro_input_update();
   system_run_frame();

   /* The rate the sound is resampled for only goes along with all of it. */
   if (g_system.vertical_frequency != s_vertical_frequency)
      host_update_system_av_info(USING_HARDWARE_RENDERER());
   else if (g_host_display->aspect_ratio != s_aspect_ratio)
      update_geometry();

   host_display_render(g_host_display);
   if (g_settings.audio_fast_hook)
      audio_stream_upload();
}

#define HAS_SAVE_RAM() \
   (g_system.status != SYSTEM_STATUS_SHUTDOWN && g_settings.memory_card_types[0] == MEMORY_CARD_TYPE_LIBRETRO)

RETRO_API void *retro_get_memory_data(unsigned id)
{
   if (id == RETRO_MEMORY_SYSTEM_RAM)
      return (g_system.status != SYSTEM_STATUS_SHUTDOWN) ? g_ram : NULL;
   if (id == RETRO_MEMORY_SAVE_RAM && HAS_SAVE_RAM())
   {
      memory_card_t *card = pad_get_memory_card(0);
      return card ? card->data : NULL;
   }
   return NULL;
}

RETRO_API size_t retro_get_memory_size(unsigned id)
{
   if (id == RETRO_MEMORY_SYSTEM_RAM)
      return g_ram_size;
   if (id == RETRO_MEMORY_SAVE_RAM && HAS_SAVE_RAM())
      return MEMORY_CARD_DATA_SIZE;
   return 0;
}

RETRO_API void retro_cheat_reset(void)
{
   cheats_clear();
}

RETRO_API void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
   cheats_set(index, enabled, code);
}

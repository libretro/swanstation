#ifndef SWANSTATION_CORE_SETTINGS_H
#define SWANSTATION_CORE_SETTINGS_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/log.h"

RETRO_BEGIN_DECLS

/* Direct3D 11 is the faster one on Windows. */
#ifdef _WIN32
#define DEFAULT_GPU_RENDERER       GPU_RENDERER_HARDWARE_D3D11
#elif defined(__SWITCH__)
#define DEFAULT_GPU_RENDERER       GPU_RENDERER_HARDWARE_DEKO3D
#else
#define DEFAULT_GPU_RENDERER       GPU_RENDERER_HARDWARE_OPENGL
#endif

#ifdef WITH_RECOMPILER
#define DEFAULT_CPU_EXECUTION_MODE CPU_EXECUTION_MODE_RECOMPILER
#ifdef WITH_MMAP_FASTMEM
#define DEFAULT_CPU_FASTMEM_MODE   CPU_FASTMEM_MODE_MMAP
#else
#define DEFAULT_CPU_FASTMEM_MODE   CPU_FASTMEM_MODE_LUT
#endif
#else
#define DEFAULT_CPU_EXECUTION_MODE CPU_EXECUTION_MODE_CACHED_INTERPRETER
#define DEFAULT_CPU_FASTMEM_MODE   CPU_FASTMEM_MODE_DISABLED
#endif

#define DEFAULT_DISPLAY_ASPECT_RATIO DISPLAY_ASPECT_RATIO_AUTO
#define DEFAULT_MULTITAP_MODE        MULTITAP_MODE_DISABLED

typedef struct settings
{
   /* These have values from the start. The first four only change for games
    * that need it, not with an option. */
   TickCount dma_max_slice_ticks;
   TickCount dma_halt_ticks;
   uint32_t  gpu_fifo_size;
   TickCount gpu_max_run_ahead;
   uint32_t  cpu_overclock_numerator;
   uint32_t  cpu_overclock_denominator;
   uint32_t  gpu_resolution_scale;
   uint32_t  gpu_multisamples;
   uint32_t  cdrom_read_speedup;
   uint32_t  cdrom_seek_speedup;
   uint32_t  cdrom_readahead_sectors;
   uint32_t  controller_analog_combo;
   GPURenderer   gpu_renderer;
   enum LogLevel log_level;

   ConsoleRegion           region;
   CPUExecutionMode        cpu_execution_mode;
   CPUFastmemMode          cpu_fastmem_mode;
   GPUTextureFilter        gpu_texture_filter;
   GPUDownsampleMode       gpu_downsample_mode;
   GPUShaderPrecompileMode gpu_shader_precompile_mode;
   DisplayCropMode         display_crop_mode;
   DisplayAspectRatio      display_aspect_ratio;
   MultitapMode            multitap_mode;
   ControllerType          controller_types[NUM_CONTROLLER_AND_CARD_PORTS];
   MemoryCardType          memory_card_types[NUM_CONTROLLER_AND_CARD_PORTS];

   uint32_t runahead_frames;
   float    gpu_pgxp_tolerance;
   float    gpu_pgxp_depth_clear_threshold;
   uint16_t display_aspect_ratio_custom_numerator;
   uint16_t display_aspect_ratio_custom_denominator;
   int16_t  display_active_start_offset;
   int16_t  display_active_end_offset;
   int8_t   display_line_start_offset;
   int8_t   display_line_end_offset;

   bool apply_game_settings;
   bool enable_8mb_ram;
   bool bios_patch_fast_boot;
   bool audio_fast_hook;
   bool use_old_mdec_routines;

   bool cpu_overclock_enable;
   bool cpu_overclock_active;
   bool cpu_recompiler_memory_exceptions;
   bool cpu_recompiler_block_linking;
   bool cpu_recompiler_icache;
   bool cpu_fastmem_rewrite;

   bool gpu_use_thread;
   bool gpu_use_software_renderer_for_readbacks;
   bool gpu_per_sample_shading;
   bool gpu_true_color;
   bool gpu_scaled_dithering;
   bool gpu_disable_interlacing;
   bool gpu_force_ntsc_timings;
   bool gpu_widescreen_hack;
   bool gpu_24bit_chroma_smoothing;
   bool gpu_pgxp_enable;
   bool gpu_pgxp_culling;
   bool gpu_pgxp_texture_correction;
   bool gpu_pgxp_color_correction;
   bool gpu_pgxp_vertex_cache;
   bool gpu_pgxp_cpu;
   bool gpu_pgxp_preserve_proj_fp;
   bool gpu_pgxp_depth_buffer;
   bool display_force_4_3_for_24bit;
   bool display_show_osd_messages;

   bool cdrom_region_check;
   bool cdrom_load_image_to_ram;
   bool cdrom_precache_chd;
   bool cdrom_mute_cd_audio;

   bool controller_enable_rumble;
   bool controller_show_crosshair;
   bool memory_card_use_playlist_title;

   bool enable_vram_write_replacements;
   bool preload_textures;
} Settings;

extern Settings g_settings;

#define SETTINGS_USING_CODE_CACHE() (g_settings.cpu_execution_mode != CPU_EXECUTION_MODE_INTERPRETER)
#define SETTINGS_USING_RECOMPILER() (g_settings.cpu_execution_mode == CPU_EXECUTION_MODE_RECOMPILER)
#define SETTINGS_USING_FASTMEM() \
   (g_settings.cpu_fastmem_mode != CPU_FASTMEM_MODE_DISABLED && SETTINGS_USING_RECOMPILER() && \
    !g_settings.cpu_recompiler_memory_exceptions)
#define SETTINGS_USING_PGXP_DEPTH_BUFFER() (g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_depth_buffer)
#define SETTINGS_USING_PGXP_CPU_MODE()     (g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_cpu)
#define SETTINGS_PGXP_MODE() \
   (!g_settings.gpu_pgxp_enable ? PGXP_MODE_DISABLED : g_settings.gpu_pgxp_cpu ? PGXP_MODE_CPU : PGXP_MODE_MEMORY)
#define SETTINGS_SET_PGXP_DEPTH_CLEAR_THRESHOLD(value) \
   (g_settings.gpu_pgxp_depth_clear_threshold = (value) / 4096.0f)

#define MEMORY_CARD_TYPE_IS_PER_GAME(type) \
   ((type) == MEMORY_CARD_TYPE_PER_GAME || (type) == MEMORY_CARD_TYPE_PER_GAME_TITLE || \
    (type) == MEMORY_CARD_TYPE_PER_GAME_FILE_TITLE)

/* Takes the frontend's options over. The overclock is left to the caller. */
void settings_load(void);

void settings_overclock_percent_to_fraction(uint32_t percent, uint32_t *numerator, uint32_t *denominator);
/* After any of the overclock settings was changed. */
void settings_update_overclock_active(void);
bool settings_has_any_per_game_memory_cards(void);
/* Width by height, -1 if it is up to the game. */
float settings_display_aspect_ratio_value(void);

/* What an option is set to now, whatever the settings are. */
CPUExecutionMode   settings_option_cpu_execution_mode(void);
CPUFastmemMode     settings_option_cpu_fastmem_mode(void);
GPURenderer        settings_option_renderer(void);
DisplayAspectRatio settings_option_display_aspect_ratio(void);
MultitapMode       settings_option_multitap_mode(void);

const char *settings_renderer_name(GPURenderer renderer);
const char *settings_console_region_name(ConsoleRegion region);
const char *settings_console_region_display_name(ConsoleRegion region);
const char *settings_disc_region_name(DiscRegion region);
const char *settings_disc_region_display_name(DiscRegion region);

RETRO_END_DECLS

#endif

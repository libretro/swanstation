#include "settings.h"

#include <string.h>

#include <compat/posix_string.h>

#include "c_bridge.h"
#include "host_display.h"
#include "libretro/libretro_options.h"

#define ARRAY_COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define CLAMP(value, low, high) (((value) < (low)) ? (low) : (((value) > (high)) ? (high) : (value)))

/* The value of an option whose values have names, or the default. */
#define NAMED_OPTION(type, section, key, names, default_value) \
   ((type)find_name(names, ARRAY_COUNT(names), libretro_option_string(section, key, NULL), default_value))

/* In the order of their enums. */
static const char *const s_console_region_names[]    = {"Auto", "NTSC-J", "NTSC-U", "PAL"};
static const char *const s_console_region_display_names[] = {
   "Auto-Detect", "NTSC-J (Japan)", "NTSC-U/C (US, Canada)", "PAL (Europe, Australia)"
};
static const char *const s_disc_region_names[]       = {"NTSC-J", "NTSC-U", "PAL", "Other"};
static const char *const s_disc_region_display_names[] = {
   "NTSC-J (Japan)", "NTSC-U/C (US, Canada)", "PAL (Europe, Australia)", "Other"
};
static const char *const s_cpu_execution_mode_names[] = {"Interpreter", "CachedInterpreter", "Recompiler"};
static const char *const s_cpu_fastmem_mode_names[]  = {"Disabled", "MMap", "LUT"};
static const char *const s_renderer_names[] = {
#ifdef _WIN32
   "D3D11",
   "D3D12",
#endif
   "Vulkan",
   "OpenGL",
#ifdef __SWITCH__
   "Deko3D",
#endif
#ifdef HAVE_METAL
   "Metal",
#endif
   "Software"
};
static const char *const s_texture_filter_names[] = {
   "Nearest", "Bilinear", "BilinearBinAlpha", "JINC2", "JINC2BinAlpha", "xBR", "xBRBinAlpha"
};
static const char *const s_downsample_mode_names[]   = {"Disabled", "Box", "Adaptive"};
static const char *const s_shader_precompile_mode_names[] = {"Disabled", "Enabled", "Lazy"};
static const char *const s_display_crop_mode_names[] = {"None", "Overscan", "Borders"};
static const char *const s_display_aspect_ratio_names[] = {
   "Auto (Game Native)", "Auto (Match Window)", "Custom", "4:3", "16:9", "19:9", "20:9", "PAR 1:1", "Native"
};
static const char *const s_memory_card_type_names[] = {
   "None", "Shared", "PerGame", "PerGameTitle", "PerGameFileTitle", "NonPersistent", "Libretro"
};
static const char *const s_multitap_mode_names[]     = {"Disabled", "Port1Only", "Port2Only", "BothPorts"};
static const char *const s_log_level_names[] = {
   "None", "Error", "Warning", "Perf", "Info", "Verbose", "Dev", "Profile", "Debug", "Trace"
};

#define DEFAULT_DMA_MAX_SLICE_TICKS 1000
#define DEFAULT_DMA_HALT_TICKS      100
#define DEFAULT_GPU_FIFO_SIZE       128
#define DEFAULT_GPU_MAX_RUN_AHEAD   128

Settings g_settings = {
   DEFAULT_DMA_MAX_SLICE_TICKS,
   DEFAULT_DMA_HALT_TICKS,
   DEFAULT_GPU_FIFO_SIZE,
   DEFAULT_GPU_MAX_RUN_AHEAD,
   1,    /* cpu_overclock_numerator */
   1,    /* cpu_overclock_denominator */
   1,    /* gpu_resolution_scale */
   1,    /* gpu_multisamples */
   1,    /* cdrom_read_speedup */
   1,    /* cdrom_seek_speedup */
   8,    /* cdrom_readahead_sectors */
   1,    /* controller_analog_combo */
   GPU_RENDERER_SOFTWARE,
   LOGLEVEL_INFO
};

static int find_name(const char *const *names, size_t count, const char *name, int default_value)
{
   size_t i;
   if (name)
   {
      for (i = 0; i < count; i++)
      {
         if (strcasecmp(names[i], name) == 0)
            return (int)i;
      }
   }
   return default_value;
}

CPUExecutionMode settings_option_cpu_execution_mode(void)
{
   return NAMED_OPTION(CPUExecutionMode, "CPU", "ExecutionMode", s_cpu_execution_mode_names,
         DEFAULT_CPU_EXECUTION_MODE);
}

CPUFastmemMode settings_option_cpu_fastmem_mode(void)
{
   return NAMED_OPTION(CPUFastmemMode, "CPU", "FastmemMode", s_cpu_fastmem_mode_names, DEFAULT_CPU_FASTMEM_MODE);
}

GPURenderer settings_option_renderer(void)
{
   return NAMED_OPTION(GPURenderer, "GPU", "Renderer", s_renderer_names, DEFAULT_GPU_RENDERER);
}

DisplayAspectRatio settings_option_display_aspect_ratio(void)
{
   return NAMED_OPTION(DisplayAspectRatio, "Display", "AspectRatio", s_display_aspect_ratio_names,
         DEFAULT_DISPLAY_ASPECT_RATIO);
}

MultitapMode settings_option_multitap_mode(void)
{
   return NAMED_OPTION(MultitapMode, "ControllerPorts", "MultitapMode", s_multitap_mode_names,
         DEFAULT_MULTITAP_MODE);
}

void settings_load(void)
{
   Settings *s = &g_settings;
   int value;

   /* No option says these, but the game before may have. */
   s->dma_max_slice_ticks              = DEFAULT_DMA_MAX_SLICE_TICKS;
   s->dma_halt_ticks                   = DEFAULT_DMA_HALT_TICKS;
   s->gpu_fifo_size                    = DEFAULT_GPU_FIFO_SIZE;
   s->gpu_max_run_ahead                = DEFAULT_GPU_MAX_RUN_AHEAD;
   s->cpu_recompiler_memory_exceptions = false;

   s->region              = NAMED_OPTION(ConsoleRegion, "Console", "Region", s_console_region_names,
         CONSOLE_REGION_AUTO);
   s->enable_8mb_ram      = libretro_option_bool("Console", "Enable8MBRAM", false);
   s->apply_game_settings = libretro_option_bool("Main", "ApplyGameSettings", true);
   s->runahead_frames     = (uint32_t)libretro_option_int("Main", "RunaheadFrameCount", 0);
   s->audio_fast_hook     = libretro_option_bool("Audio", "FastHook", true);

   s->cpu_execution_mode           = settings_option_cpu_execution_mode();
   s->cpu_recompiler_block_linking = libretro_option_bool("CPU", "RecompilerBlockLinking", true);
   s->cpu_recompiler_icache        = libretro_option_bool("CPU", "RecompilerICache", false);
   s->cpu_fastmem_mode             = settings_option_cpu_fastmem_mode();
   s->cpu_fastmem_rewrite          = libretro_option_bool("CPU", "FastmemRewrite", false);

   s->gpu_renderer         = settings_option_renderer();
   s->gpu_resolution_scale = (uint32_t)libretro_option_int("GPU", "ResolutionScale", 1);
   s->gpu_use_thread       = libretro_option_bool("GPU", "UseThread", true);
   s->gpu_use_software_renderer_for_readbacks =
      libretro_option_bool("GPU", "UseSoftwareRendererForReadbacks", false);
   s->gpu_true_color       = libretro_option_bool("GPU", "TrueColor", false);
   s->gpu_scaled_dithering = libretro_option_bool("GPU", "ScaledDithering", false);
   s->gpu_texture_filter   = NAMED_OPTION(GPUTextureFilter, "GPU", "TextureFilter", s_texture_filter_names,
         GPU_TEXTURE_FILTER_NEAREST);
   s->gpu_downsample_mode  = NAMED_OPTION(GPUDownsampleMode, "GPU", "DownsampleMode", s_downsample_mode_names,
         GPU_DOWNSAMPLE_MODE_DISABLED);
   s->gpu_shader_precompile_mode = NAMED_OPTION(GPUShaderPrecompileMode, "GPU", "ShaderPrecompile",
         s_shader_precompile_mode_names, GPU_SHADER_PRECOMPILE_MODE_LAZY);
   s->gpu_disable_interlacing     = libretro_option_bool("GPU", "DisableInterlacing", true);
   s->gpu_force_ntsc_timings      = libretro_option_bool("GPU", "ForceNTSCTimings", false);
   s->gpu_widescreen_hack         = libretro_option_bool("GPU", "WidescreenHack", false);
   s->gpu_24bit_chroma_smoothing  = libretro_option_bool("GPU", "ChromaSmoothing24Bit", false);
   s->gpu_pgxp_enable             = libretro_option_bool("GPU", "PGXPEnable", false);
   s->gpu_pgxp_culling            = libretro_option_bool("GPU", "PGXPCulling", true);
   s->gpu_pgxp_texture_correction = libretro_option_bool("GPU", "PGXPTextureCorrection", true);
   s->gpu_pgxp_color_correction   = libretro_option_bool("GPU", "PGXPColorCorrection", false);
   s->gpu_pgxp_vertex_cache       = libretro_option_bool("GPU", "PGXPVertexCache", false);
   s->gpu_pgxp_cpu                = libretro_option_bool("GPU", "PGXPCPU", false);
   s->gpu_pgxp_preserve_proj_fp   = libretro_option_bool("GPU", "PGXPPreserveProjFP", false);
   s->gpu_pgxp_tolerance          = libretro_option_float("GPU", "PGXPTolerance", -1.0f);
   s->gpu_pgxp_depth_buffer       = libretro_option_bool("GPU", "PGXPDepthBuffer", false);
   SETTINGS_SET_PGXP_DEPTH_CLEAR_THRESHOLD(libretro_option_float("GPU", "PGXPDepthClearThreshold", 300.0f));

   s->display_crop_mode    = NAMED_OPTION(DisplayCropMode, "Display", "CropMode", s_display_crop_mode_names,
         DISPLAY_CROP_MODE_OVERSCAN);
   s->display_aspect_ratio = settings_option_display_aspect_ratio();
   value = libretro_option_int("Display", "CustomAspectRatioNumerator", 4);
   s->display_aspect_ratio_custom_numerator   = (uint16_t)CLAMP(value, 1, 0xFFFF);
   value = libretro_option_int("Display", "CustomAspectRatioDenominator", 3);
   s->display_aspect_ratio_custom_denominator = (uint16_t)CLAMP(value, 1, 0xFFFF);
   s->display_force_4_3_for_24bit = libretro_option_bool("Display", "Force4_3For24Bit", false);
   s->display_active_start_offset = (int16_t)libretro_option_int("Display", "ActiveStartOffset", 0);
   s->display_active_end_offset   = (int16_t)libretro_option_int("Display", "ActiveEndOffset", 0);
   s->display_line_start_offset   = (int8_t)libretro_option_int("Display", "LineStartOffset", 0);
   s->display_line_end_offset     = (int8_t)libretro_option_int("Display", "LineEndOffset", 0);
   s->display_show_osd_messages   = libretro_option_bool("Display", "ShowOSDMessages", true);

   s->cdrom_readahead_sectors = (uint8_t)libretro_option_int("CDROM", "ReadaheadSectors", 8);
   s->cdrom_region_check      = libretro_option_bool("CDROM", "RegionCheck", false);
   s->cdrom_load_image_to_ram = libretro_option_bool("CDROM", "LoadImageToRAM", false);
   s->cdrom_precache_chd      = libretro_option_bool("CDROM", "PreCacheCHD", false);
   s->cdrom_mute_cd_audio     = libretro_option_bool("CDROM", "MuteCDAudio", false);
   s->cdrom_read_speedup      = (uint32_t)libretro_option_int("CDROM", "ReadSpeedup", 1);
   s->cdrom_seek_speedup      = (uint32_t)libretro_option_int("CDROM", "SeekSpeedup", 1);

   s->use_old_mdec_routines   = libretro_option_bool("Hacks", "OldMDECRoutines", true);

   /* Android only makes options up when they are first looked at. */
#ifdef __ANDROID__
   s->bios_patch_fast_boot    = libretro_option_bool("BIOS", "PatchFastBoot", true);
#else
   s->bios_patch_fast_boot    = libretro_option_bool("BIOS", "PatchFastBoot", false);
#endif

   s->controller_analog_combo   = (uint32_t)libretro_option_int("Controller", "AnalogCombo", 1);
   s->controller_enable_rumble  = libretro_option_bool("Controller", "EnableRumble", true);
   s->controller_show_crosshair = libretro_option_bool("Controller", "ShowCrosshair", true);
   s->multitap_mode             = settings_option_multitap_mode();

   s->memory_card_types[0] = NAMED_OPTION(MemoryCardType, "MemoryCards", "Card1Type", s_memory_card_type_names,
         MEMORY_CARD_TYPE_LIBRETRO);
   s->memory_card_types[1] = NAMED_OPTION(MemoryCardType, "MemoryCards", "Card2Type", s_memory_card_type_names,
         MEMORY_CARD_TYPE_NONE);
   s->memory_card_use_playlist_title = libretro_option_bool("MemoryCards", "UsePlaylistTitle", true);

   s->log_level = NAMED_OPTION(enum LogLevel, "Logging", "LogLevel", s_log_level_names, LOGLEVEL_INFO);

   s->enable_vram_write_replacements = libretro_option_bool("TextureReplacements",
         "EnableVRAMWriteReplacements", false);
   s->preload_textures = libretro_option_bool("TextureReplacements", "PreloadTextures", false);
}

void settings_overclock_percent_to_fraction(uint32_t percent, uint32_t *numerator, uint32_t *denominator)
{
   uint32_t a = percent;
   uint32_t b = 100;

   while (b != 0)
   {
      const uint32_t remainder = a % b;
      a = b;
      b = remainder;
   }

   *numerator   = percent / a;
   *denominator = 100 / a;
}

void settings_update_overclock_active(void)
{
   g_settings.cpu_overclock_active = g_settings.cpu_overclock_enable &&
      (g_settings.cpu_overclock_numerator != 1 || g_settings.cpu_overclock_denominator != 1);
}

bool settings_has_any_per_game_memory_cards(void)
{
   unsigned i;
   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      if (     g_settings.memory_card_types[i] == MEMORY_CARD_TYPE_PER_GAME
            || g_settings.memory_card_types[i] == MEMORY_CARD_TYPE_PER_GAME_TITLE)
         return true;
   }
   return false;
}

float settings_display_aspect_ratio_value(void)
{
   uint32_t window;

   switch (g_settings.display_aspect_ratio)
   {
      case DISPLAY_ASPECT_RATIO_MATCH_WINDOW:
         window = host_display_window_size();
         return (HOST_SIZE_WIDTH(window) && HOST_SIZE_HEIGHT(window))
            ? ((float)HOST_SIZE_WIDTH(window) / (float)HOST_SIZE_HEIGHT(window)) : -1.0f;
      case DISPLAY_ASPECT_RATIO_CUSTOM:
         return (float)g_settings.display_aspect_ratio_custom_numerator /
            (float)g_settings.display_aspect_ratio_custom_denominator;
      case DISPLAY_ASPECT_RATIO_R4_3:
         return 4.0f / 3.0f;
      case DISPLAY_ASPECT_RATIO_R16_9:
         return 16.0f / 9.0f;
      case DISPLAY_ASPECT_RATIO_R19_9:
         return 19.0f / 9.0f;
      case DISPLAY_ASPECT_RATIO_R20_9:
         return 20.0f / 9.0f;
      default:
         return -1.0f;
   }
}

const char *settings_renderer_name(GPURenderer renderer)
{
   return s_renderer_names[renderer];
}

const char *settings_console_region_name(ConsoleRegion region)
{
   return s_console_region_names[region];
}

const char *settings_console_region_display_name(ConsoleRegion region)
{
   return s_console_region_display_names[region];
}

const char *settings_disc_region_name(DiscRegion region)
{
   return s_disc_region_names[region];
}

const char *settings_disc_region_display_name(DiscRegion region)
{
   return s_disc_region_display_names[region];
}

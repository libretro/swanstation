#ifndef SWANSTATION_CORE_C_TYPES_H
#define SWANSTATION_CORE_C_TYPES_H

#include <stdint.h>

#include <retro_common_api.h>

/* Addresses on the bus are 32 bits wide. */
typedef uint32_t PhysicalMemoryAddress;
typedef uint32_t VirtualMemoryAddress;

/* Ticks of the system clock. */
typedef int32_t TickCount;

/* Two ports on the console; a multitap on each makes four of one. */
#define NUM_CONTROLLER_AND_CARD_PORTS 8
#define NUM_MULTITAPS                 2

/* Save states hold these. */
typedef enum
{
   CONTROLLER_TYPE_NONE = 0,
   CONTROLLER_TYPE_DIGITAL_CONTROLLER,
   CONTROLLER_TYPE_ANALOG_CONTROLLER,
   CONTROLLER_TYPE_ANALOG_JOYSTICK,
   CONTROLLER_TYPE_NAMCO_GUNCON,
   CONTROLLER_TYPE_PLAYSTATION_MOUSE,
   CONTROLLER_TYPE_NEGCON,
   CONTROLLER_TYPE_NEGCON_RUMBLE,
   CONTROLLER_TYPE_COUNT
} ControllerType;

/* What the console and the disc were made for. */
typedef enum
{
   CONSOLE_REGION_AUTO = 0, /* only as a setting */
   CONSOLE_REGION_NTSC_J,
   CONSOLE_REGION_NTSC_U,
   CONSOLE_REGION_PAL,
   CONSOLE_REGION_COUNT
} ConsoleRegion;

typedef enum
{
   DISC_REGION_NTSC_J = 0,      /* SCEI */
   DISC_REGION_NTSC_U,      /* SCEA */
   DISC_REGION_PAL,             /* SCEE */
   DISC_REGION_OTHER,
   DISC_REGION_COUNT
} DiscRegion;

typedef enum
{
   CPU_EXECUTION_MODE_INTERPRETER = 0,
   CPU_EXECUTION_MODE_CACHED_INTERPRETER,
   CPU_EXECUTION_MODE_RECOMPILER,
   CPU_EXECUTION_MODE_COUNT
} CPUExecutionMode;

/* How generated code reaches RAM. */
typedef enum
{
   CPU_FASTMEM_MODE_DISABLED = 0,
   CPU_FASTMEM_MODE_MMAP,
   CPU_FASTMEM_MODE_LUT,
   CPU_FASTMEM_MODE_COUNT
} CPUFastmemMode;

typedef enum
{
   PGXP_MODE_DISABLED = 0,
   PGXP_MODE_MEMORY,
   PGXP_MODE_CPU
} PGXPMode;

typedef enum
{
#ifdef _WIN32
   GPU_RENDERER_HARDWARE_D3D11,
   GPU_RENDERER_HARDWARE_D3D12,
#endif
   GPU_RENDERER_HARDWARE_VULKAN,
   GPU_RENDERER_HARDWARE_OPENGL,
#ifdef __SWITCH__
   GPU_RENDERER_HARDWARE_DEKO3D,
#endif
#ifdef HAVE_METAL
   GPU_RENDERER_HARDWARE_METAL,
#endif
   GPU_RENDERER_SOFTWARE,
   GPU_RENDERER_COUNT
} GPURenderer;

typedef enum
{
   GPU_TEXTURE_FILTER_NEAREST = 0,
   GPU_TEXTURE_FILTER_BILINEAR,
   GPU_TEXTURE_FILTER_BILINEAR_BIN_ALPHA,
   GPU_TEXTURE_FILTER_JINC2,
   GPU_TEXTURE_FILTER_JINC2_BIN_ALPHA,
   GPU_TEXTURE_FILTER_XBR,
   GPU_TEXTURE_FILTER_XBR_BIN_ALPHA,
   GPU_TEXTURE_FILTER_COUNT
} GPUTextureFilter;

typedef enum
{
   GPU_DOWNSAMPLE_MODE_DISABLED = 0,
   GPU_DOWNSAMPLE_MODE_BOX,
   GPU_DOWNSAMPLE_MODE_ADAPTIVE,
   GPU_DOWNSAMPLE_MODE_COUNT
} GPUDownsampleMode;

/* When batch shaders and pipelines are built. There are 144 of them with
 * Direct3D 11 and OpenGL and up to 2160 with Vulkan, of which most games use
 * few. Disabled builds one when a draw first needs it, which hitches then;
 * Enabled builds them all at the start, where the frontend waits for seconds;
 * Lazy builds them in the background and any that is needed earlier at once.
 * Lazy is the default. */
typedef enum
{
   GPU_SHADER_PRECOMPILE_MODE_DISABLED = 0,
   GPU_SHADER_PRECOMPILE_MODE_ENABLED,
   GPU_SHADER_PRECOMPILE_MODE_LAZY,
   GPU_SHADER_PRECOMPILE_MODE_COUNT
} GPUShaderPrecompileMode;

typedef enum
{
   DISPLAY_CROP_MODE_NONE = 0,
   DISPLAY_CROP_MODE_OVERSCAN,
   DISPLAY_CROP_MODE_BORDERS,
   DISPLAY_CROP_MODE_COUNT
} DisplayCropMode;

typedef enum
{
   DISPLAY_ASPECT_RATIO_AUTO = 0,
   DISPLAY_ASPECT_RATIO_MATCH_WINDOW,
   DISPLAY_ASPECT_RATIO_CUSTOM,
   DISPLAY_ASPECT_RATIO_R4_3,
   DISPLAY_ASPECT_RATIO_R16_9,
   DISPLAY_ASPECT_RATIO_R19_9,
   DISPLAY_ASPECT_RATIO_R20_9,
   DISPLAY_ASPECT_RATIO_PAR1_1,
   DISPLAY_ASPECT_RATIO_NATIVE,
   DISPLAY_ASPECT_RATIO_COUNT
} DisplayAspectRatio;

typedef enum
{
   MEMORY_CARD_TYPE_NONE = 0,
   MEMORY_CARD_TYPE_SHARED,
   MEMORY_CARD_TYPE_PER_GAME,
   MEMORY_CARD_TYPE_PER_GAME_TITLE,
   MEMORY_CARD_TYPE_PER_GAME_FILE_TITLE,
   MEMORY_CARD_TYPE_NON_PERSISTENT,
   MEMORY_CARD_TYPE_LIBRETRO,
   MEMORY_CARD_TYPE_COUNT
} MemoryCardType;

typedef enum
{
   MULTITAP_MODE_DISABLED = 0,
   MULTITAP_MODE_PORT1_ONLY,
   MULTITAP_MODE_PORT2_ONLY,
   MULTITAP_MODE_BOTH_PORTS,
   MULTITAP_MODE_COUNT
} MultitapMode;

typedef enum
{
   MEMORY_ACCESS_SIZE_BYTE = 0,
   MEMORY_ACCESS_SIZE_HALFWORD,
   MEMORY_ACCESS_SIZE_WORD
} MemoryAccessSize;

typedef enum
{
   MEMORY_ACCESS_TYPE_READ = 0,
   MEMORY_ACCESS_TYPE_WRITE
} MemoryAccessType;

/* Pages of the CPU's memory, as the host maps and protects them. */
#define HOST_PAGE_SIZE        4096u
#define HOST_PAGE_OFFSET_MASK (HOST_PAGE_SIZE - 1u)

/* 33.8688 MHz, which is also what the CPU runs at. */
#define PSX_MASTER_CLOCK (44100 * 0x300)

#endif

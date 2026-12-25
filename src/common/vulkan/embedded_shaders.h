#ifndef SWANSTATION_VULKAN_EMBEDDED_SHADERS_H
#define SWANSTATION_VULKAN_EMBEDDED_SHADERS_H

#include "context.h"

RETRO_BEGIN_DECLS

/* The renderer's shaders as SPIR-V, made from data/shaders/vulkan by
 * tools/regen_vulkan_spirv.py. What settings change in one without changing
 * its interface is a specialization constant. */

typedef struct vulkan_shader
{
   const uint32_t *code;
   uint32_t        size; /* in bytes */
} vulkan_shader_t;

typedef enum
{
   VULKAN_SHADER_ADAPTIVE_DOWNSAMPLE_BLUR_FS = 0,
   VULKAN_SHADER_ADAPTIVE_DOWNSAMPLE_COMPOSITE_FS,
   VULKAN_SHADER_ADAPTIVE_DOWNSAMPLE_MIP_FS,
   VULKAN_SHADER_BOX_SAMPLE_DOWNSAMPLE_FS,
   VULKAN_SHADER_DISPLAY_FS,
   VULKAN_SHADER_DISPLAY_MSAA_FS,
   VULKAN_SHADER_PRESENT_CURSOR_FS,
   VULKAN_SHADER_PRESENT_DISPLAY_FS,
   VULKAN_SHADER_PRESENT_FULLSCREEN_VS,
   VULKAN_SHADER_SCREEN_QUAD_VS,
   VULKAN_SHADER_UV_QUAD_VS,
   VULKAN_SHADER_VRAM_COPY_FS,
   VULKAN_SHADER_VRAM_FILL_FS,
   VULKAN_SHADER_VRAM_READBACK_FS,
   VULKAN_SHADER_VRAM_READBACK_MSAA_FS,
   VULKAN_SHADER_VRAM_UPDATE_DEPTH_FS,
   VULKAN_SHADER_VRAM_UPDATE_DEPTH_MSAA_FS,
   VULKAN_SHADER_VRAM_WRITE_SSBO_FS,
   VULKAN_SHADER_VRAM_WRITE_TEXBUF_FS,
   VULKAN_SHADER_COUNT
} vulkan_shader_id_t;

extern const vulkan_shader_t g_vulkan_shaders[VULKAN_SHADER_COUNT];

/* Where in a pixel what a batch interpolates is taken: its middle, a place that is covered, or each sample. */
typedef enum
{
   VULKAN_INTERPOLATE_CENTER = 0,
   VULKAN_INTERPOLATE_CENTROID,
   VULKAN_INTERPOLATE_SAMPLE,
   VULKAN_INTERPOLATE_COUNT
} vulkan_interpolation_t;

typedef enum
{
   VULKAN_BATCH_UNTEXTURED = 0,
   VULKAN_BATCH_NEAREST,
   VULKAN_BATCH_BILINEAR,
   VULKAN_BATCH_JINC2,
   VULKAN_BATCH_XBR,
   VULKAN_BATCH_COUNT
} vulkan_batch_kind_t;

/* [textured][interpolation][colors without perspective] */
extern const vulkan_shader_t g_vulkan_batch_vertex_shaders[2][VULKAN_INTERPOLATE_COUNT][2];
/* [kind][interpolation][colors without perspective][a second source to blend with] */
extern const vulkan_shader_t g_vulkan_batch_fragment_shaders[VULKAN_BATCH_COUNT][VULKAN_INTERPOLATE_COUNT][2][2];

/* NULL if the driver has none of it. */
VkShaderModule vulkan_shader_module(const vulkan_shader_t *shader);

RETRO_END_DECLS

#endif

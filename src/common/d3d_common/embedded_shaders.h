#ifndef SWANSTATION_D3D_COMMON_EMBEDDED_SHADERS_H
#define SWANSTATION_D3D_COMMON_EMBEDDED_SHADERS_H

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The shaders of the Direct3D 11 and 12 renderers as DXBC, made from
 * data/shaders/d3d_common by tools/regen_d3d_common_dxbc.py. */

typedef struct d3d_shader
{
   const uint8_t *code;
   uint32_t       size;
} d3d_shader_t;

/* Where in a pixel what a batch interpolates is taken: its middle, a place that is covered, or each sample. */
typedef enum
{
   D3D_INTERPOLATE_CENTER = 0,
   D3D_INTERPOLATE_CENTROID,
   D3D_INTERPOLATE_SAMPLE,
   D3D_INTERPOLATE_COUNT
} d3d_interpolation_t;

#define D3D_NUM_TEXTURE_FILTERS  7u  /* as in GPUTextureFilter */
#define D3D_NUM_TEXTURE_KINDS    6u  /* 16 bits, 4 and 8 with a palette, each also with the texture's own colours */
#define D3D_NUM_SAMPLE_COUNTS    6u  /* 1 to 32 */
#define D3D_NUM_BOX_SCALES       15u /* from 2 on */
#define D3D_NUM_COMPOSITE_SCALES 4u  /* 2, 4, 8 and 16 */

/* Over the whole viewport, with coordinates from 0 to 1 or from the uniforms */
extern const d3d_shader_t g_d3d_screen_vertex_shader;
extern const d3d_shader_t g_d3d_screen_uv_vertex_shader;
/* [textured] */
extern const d3d_shader_t g_d3d_batch_vertex_shaders[2];

/* [interpolation][colours without perspective][a second source to blend with] */
extern const d3d_shader_t g_d3d_untextured_shaders[D3D_INTERPOLATE_COUNT][2][2];
/* [filter][kind], and then the same */
extern const d3d_shader_t
   g_d3d_textured_shaders[D3D_NUM_TEXTURE_FILTERS][D3D_NUM_TEXTURE_KINDS][D3D_INTERPOLATE_COUNT][2][2];

extern const d3d_shader_t g_d3d_copy_shader;
/* [PGXP depth] for all of these, and for the first also [wrapped][interlaced] */
extern const d3d_shader_t g_d3d_vram_fill_shaders[2][2][2];
extern const d3d_shader_t g_d3d_vram_copy_shaders[2];
extern const d3d_shader_t g_d3d_vram_write_shaders[2];
/* [multisampled] */
extern const d3d_shader_t g_d3d_vram_update_depth_shaders[2];
extern const d3d_shader_t g_d3d_vram_read_shaders[D3D_NUM_SAMPLE_COUNTS];
/* [16 bits, 24 bits, 24 bits with smooth chroma][gpu_hw_interlaced_mode_t] */
extern const d3d_shader_t g_d3d_display_shaders[3][3][D3D_NUM_SAMPLE_COUNTS];
extern const d3d_shader_t g_d3d_box_downsample_shaders[D3D_NUM_BOX_SCALES];
/* [the first one] */
extern const d3d_shader_t g_d3d_adaptive_mip_shaders[2];
extern const d3d_shader_t g_d3d_adaptive_blur_shader;
extern const d3d_shader_t g_d3d_adaptive_composite_shaders[D3D_NUM_COMPOSITE_SCALES];

RETRO_END_DECLS

#endif

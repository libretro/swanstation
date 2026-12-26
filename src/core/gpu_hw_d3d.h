#ifndef SWANSTATION_CORE_GPU_HW_D3D_H
#define SWANSTATION_CORE_GPU_HW_D3D_H

#include "common/d3d_common/embedded_shaders.h"
#include "gpu_hw.h"

RETRO_BEGIN_DECLS

/* What the Direct3D 11 and 12 renderers draw with; the shaders are the
 * same for both. */

/* What is drawn over an area of VRAM or a picture, each with a pixel shader of its own */
#define GPU_HW_D3D_FILL(wrapped, interlaced) (((wrapped) ? 2u : 0u) + ((interlaced) ? 1u : 0u))
#define GPU_HW_D3D_COPY                      4u
#define GPU_HW_D3D_WRITE                     5u
#define GPU_HW_D3D_REPLACEMENT               6u
#define GPU_HW_D3D_UPDATE_DEPTH              7u
#define GPU_HW_D3D_READ                      8u
#define GPU_HW_D3D_DISPLAY(is_24bit, mode)   (9u + ((is_24bit) ? 3u : 0u) + (unsigned)(mode))
#define GPU_HW_D3D_DOWNSAMPLE_BOX            15u
#define GPU_HW_D3D_DOWNSAMPLE_FIRST          16u /* these are for the adaptive kind */
#define GPU_HW_D3D_DOWNSAMPLE_NEXT           17u
#define GPU_HW_D3D_DOWNSAMPLE_BLUR           18u
#define GPU_HW_D3D_DOWNSAMPLE_COMPOSITE      19u
#define GPU_HW_D3D_COUNT                     20u

/* These take their coordinates from the uniforms. */
#define GPU_HW_D3D_TAKES_UV(draw) ((draw) >= GPU_HW_D3D_DOWNSAMPLE_FIRST && (draw) <= GPU_HW_D3D_DOWNSAMPLE_BLUR)

/* The one for the settings in effect */
const d3d_shader_t *gpu_hw_d3d_shader(unsigned draw);
/* Whether the downsampling mode in effect has no use for it */
bool gpu_hw_d3d_is_unused(unsigned draw);

/* How a batch blends */
typedef enum
{
   GPU_HW_D3D_BLEND_NONE = 0,
   GPU_HW_D3D_BLEND_ADD,
   GPU_HW_D3D_BLEND_SUBTRACT,
   GPU_HW_D3D_BLEND_COUNT
} gpu_hw_d3d_blend_t;

gpu_hw_d3d_blend_t gpu_hw_d3d_blend(GPUTextureFilter filter, gpu_hw_render_mode_t mode,
      GPUTransparencyMode transparency);

/* What the depth of a batch's pixels has to be */
typedef enum
{
   GPU_HW_D3D_DEPTH_ALWAYS = 0,
   GPU_HW_D3D_DEPTH_MASK, /* where nothing is masked */
   GPU_HW_D3D_DEPTH_PGXP,
   GPU_HW_D3D_DEPTH_COUNT
} gpu_hw_d3d_depth_t;

#define GPU_HW_D3D_BATCH_DEPTH() \
   (g_gpu_hw.batch.use_depth_buffer ? GPU_HW_D3D_DEPTH_PGXP : \
    g_gpu_hw.batch.check_mask ? GPU_HW_D3D_DEPTH_MASK : GPU_HW_D3D_DEPTH_ALWAYS)
/* For fills, copies and writes: with PGXP's depths there are none for the mask bit. */
#define GPU_HW_D3D_CHECKED_DEPTH(check_mask) \
   (((check_mask) && !g_gpu_hw.pgxp_depth_buffer) ? GPU_HW_D3D_DEPTH_MASK : GPU_HW_D3D_DEPTH_ALWAYS)

/* The texture modes that differ: 6 kinds of textures, and none */
#define GPU_HW_D3D_UNTEXTURED     D3D_NUM_TEXTURE_KINDS
#define GPU_HW_D3D_NUM_TEXTURINGS (D3D_NUM_TEXTURE_KINDS + 1u)
unsigned gpu_hw_d3d_texturing(GPUTextureMode mode);

/* dual: with a second source to blend with, as every blend mode but none needs */
const d3d_shader_t *gpu_hw_d3d_batch_shader(GPUTextureFilter filter, unsigned texturing, bool dual);

RETRO_END_DECLS

#endif

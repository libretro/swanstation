#include "gpu_hw_d3d.h"

/* Where the shaders for a number of samples or a scale that is a power of two are */
static unsigned log2_of(uint32_t value)
{
   unsigned result = 0;
   while (value >>= 1)
      result++;
   return result;
}

const d3d_shader_t *gpu_hw_d3d_shader(unsigned draw)
{
   const unsigned pgxp    = g_gpu_hw.pgxp_depth_buffer;
   const unsigned samples = log2_of(g_gpu_hw.multisamples);

   switch (draw)
   {
      case GPU_HW_D3D_FILL(false, false):
      case GPU_HW_D3D_FILL(false, true):
      case GPU_HW_D3D_FILL(true, false):
      case GPU_HW_D3D_FILL(true, true):
         return &g_d3d_vram_fill_shaders[pgxp][draw >> 1][draw & 1u];
      case GPU_HW_D3D_COPY:
         return &g_d3d_vram_copy_shaders[pgxp];
      case GPU_HW_D3D_WRITE:
         return &g_d3d_vram_write_shaders[pgxp];
      case GPU_HW_D3D_REPLACEMENT:
         return &g_d3d_copy_shader;
      case GPU_HW_D3D_UPDATE_DEPTH:
         return &g_d3d_vram_update_depth_shaders[samples > 0];
      case GPU_HW_D3D_READ:
         return &g_d3d_vram_read_shaders[samples];
      case GPU_HW_D3D_DOWNSAMPLE_BOX:
         return &g_d3d_box_downsample_shaders[g_gpu_hw.resolution_scale - 2u];
      case GPU_HW_D3D_DOWNSAMPLE_FIRST:
      case GPU_HW_D3D_DOWNSAMPLE_NEXT:
         return &g_d3d_adaptive_mip_shaders[draw == GPU_HW_D3D_DOWNSAMPLE_FIRST];
      case GPU_HW_D3D_DOWNSAMPLE_BLUR:
         return &g_d3d_adaptive_blur_shader;
      case GPU_HW_D3D_DOWNSAMPLE_COMPOSITE:
         return &g_d3d_adaptive_composite_shaders[log2_of(g_gpu_hw.resolution_scale) - 1u];
      default: /* GPU_HW_D3D_DISPLAY */
      {
         const unsigned display = draw - GPU_HW_D3D_DISPLAY(false, 0);
         const unsigned kind    = (display < 3u) ? 0u : (g_gpu_hw.chroma_smoothing ? 2u : 1u);
         return &g_d3d_display_shaders[kind][display % 3u][samples];
      }
   }
}

bool gpu_hw_d3d_is_unused(unsigned draw)
{
   if (draw < GPU_HW_D3D_DOWNSAMPLE_BOX)
      return false;
   return g_gpu_hw.downsample_mode !=
      ((draw == GPU_HW_D3D_DOWNSAMPLE_BOX) ? GPU_DOWNSAMPLE_MODE_BOX : GPU_DOWNSAMPLE_MODE_ADAPTIVE);
}

gpu_hw_d3d_blend_t gpu_hw_d3d_blend(GPUTextureFilter filter, gpu_hw_render_mode_t mode,
      GPUTransparencyMode transparency)
{
   const bool transparent = transparency != GPU_TRANSPARENCY_MODE_DISABLED &&
      (mode == GPU_HW_RENDER_TRANSPARENT_AND_OPAQUE || mode == GPU_HW_RENDER_ONLY_TRANSPARENT);

   /* The edges of what is filtered are blended whatever the mode. */
   if (!transparent && filter == GPU_TEXTURE_FILTER_NEAREST)
      return GPU_HW_D3D_BLEND_NONE;
   return (transparent && transparency == GPU_TRANSPARENCY_MODE_B_MINUS_F) ? GPU_HW_D3D_BLEND_SUBTRACT
      : GPU_HW_D3D_BLEND_ADD;
}

unsigned gpu_hw_d3d_texturing(GPUTextureMode mode)
{
   static const uint8_t kinds[4] = { 2, 4, 0, 0 }; /* a palette of 16, of 256, and none */
   const unsigned       value    = (unsigned)mode;

   if (mode == GPU_TEXTURE_MODE_DISABLED)
      return GPU_HW_D3D_UNTEXTURED;
   return kinds[value & 3u] + ((value & GPU_TEXTURE_MODE_RAW_BIT) ? 1u : 0u);
}

const d3d_shader_t *gpu_hw_d3d_batch_shader(GPUTextureFilter filter, unsigned texturing, bool dual)
{
   const d3d_interpolation_t interpolation  = g_gpu_hw.per_sample_shading ? D3D_INTERPOLATE_SAMPLE
      : ((g_gpu_hw.multisamples > 1) ? D3D_INTERPOLATE_CENTROID : D3D_INTERPOLATE_CENTER);
   const unsigned            no_perspective = g_gpu_hw.disable_color_perspective;

   if (texturing == GPU_HW_D3D_UNTEXTURED)
      return &g_d3d_untextured_shaders[interpolation][no_perspective][dual];
   return &g_d3d_textured_shaders[filter][texturing][interpolation][no_perspective][dual];
}

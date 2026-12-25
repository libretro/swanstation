#include "embedded_shaders.h"

#include <string.h>

#include "embedded_spirv/adaptive_downsample_blur_fs.inc"
#include "embedded_spirv/adaptive_downsample_composite_fs.inc"
#include "embedded_spirv/adaptive_downsample_mip_fs.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_centroid_noperp_dual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_centroid_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_centroid_persp_dual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_centroid_persp_nodual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_none_noperp_dual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_none_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_none_persp_dual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_none_persp_nodual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_sample_noperp_dual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_sample_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_sample_persp_dual.inc"
#include "embedded_spirv/batch_textured_bilinear_fs_sample_persp_nodual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_centroid_noperp_dual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_centroid_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_centroid_persp_dual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_centroid_persp_nodual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_none_noperp_dual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_none_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_none_persp_dual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_none_persp_nodual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_sample_noperp_dual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_sample_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_sample_persp_dual.inc"
#include "embedded_spirv/batch_textured_jinc2_fs_sample_persp_nodual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_centroid_noperp_dual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_centroid_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_centroid_persp_dual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_centroid_persp_nodual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_none_noperp_dual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_none_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_none_persp_dual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_none_persp_nodual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_sample_noperp_dual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_sample_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_sample_persp_dual.inc"
#include "embedded_spirv/batch_textured_nearest_fs_sample_persp_nodual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_centroid_noperp_dual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_centroid_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_centroid_persp_dual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_centroid_persp_nodual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_none_noperp_dual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_none_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_none_persp_dual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_none_persp_nodual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_sample_noperp_dual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_sample_noperp_nodual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_sample_persp_dual.inc"
#include "embedded_spirv/batch_textured_xbr_fs_sample_persp_nodual.inc"
#include "embedded_spirv/batch_untextured_fs_centroid_noperp_dual.inc"
#include "embedded_spirv/batch_untextured_fs_centroid_noperp_nodual.inc"
#include "embedded_spirv/batch_untextured_fs_centroid_persp_dual.inc"
#include "embedded_spirv/batch_untextured_fs_centroid_persp_nodual.inc"
#include "embedded_spirv/batch_untextured_fs_none_noperp_dual.inc"
#include "embedded_spirv/batch_untextured_fs_none_noperp_nodual.inc"
#include "embedded_spirv/batch_untextured_fs_none_persp_dual.inc"
#include "embedded_spirv/batch_untextured_fs_none_persp_nodual.inc"
#include "embedded_spirv/batch_untextured_fs_sample_noperp_dual.inc"
#include "embedded_spirv/batch_untextured_fs_sample_noperp_nodual.inc"
#include "embedded_spirv/batch_untextured_fs_sample_persp_dual.inc"
#include "embedded_spirv/batch_untextured_fs_sample_persp_nodual.inc"
#include "embedded_spirv/batch_vs_textured_centroid_noperp.inc"
#include "embedded_spirv/batch_vs_textured_centroid_persp.inc"
#include "embedded_spirv/batch_vs_textured_none_noperp.inc"
#include "embedded_spirv/batch_vs_textured_none_persp.inc"
#include "embedded_spirv/batch_vs_textured_sample_noperp.inc"
#include "embedded_spirv/batch_vs_textured_sample_persp.inc"
#include "embedded_spirv/batch_vs_untextured_centroid_noperp.inc"
#include "embedded_spirv/batch_vs_untextured_centroid_persp.inc"
#include "embedded_spirv/batch_vs_untextured_none_noperp.inc"
#include "embedded_spirv/batch_vs_untextured_none_persp.inc"
#include "embedded_spirv/batch_vs_untextured_sample_noperp.inc"
#include "embedded_spirv/batch_vs_untextured_sample_persp.inc"
#include "embedded_spirv/box_sample_downsample_fs.inc"
#include "embedded_spirv/display_fs.inc"
#include "embedded_spirv/display_msaa_fs.inc"
#include "embedded_spirv/present_cursor_fs.inc"
#include "embedded_spirv/present_display_fs.inc"
#include "embedded_spirv/present_fullscreen_vs.inc"
#include "embedded_spirv/screen_quad_vs.inc"
#include "embedded_spirv/uv_quad_vs.inc"
#include "embedded_spirv/vram_copy_fs.inc"
#include "embedded_spirv/vram_fill_fs.inc"
#include "embedded_spirv/vram_readback_fs.inc"
#include "embedded_spirv/vram_readback_msaa_fs.inc"
#include "embedded_spirv/vram_update_depth_fs.inc"
#include "embedded_spirv/vram_update_depth_msaa_fs.inc"
#include "embedded_spirv/vram_write_ssbo_fs.inc"
#include "embedded_spirv/vram_write_texbuf_fs.inc"

#define SHADER(name) { k_##name, sizeof(k_##name) }

/* In the order of vulkan_shader_id_t */
const vulkan_shader_t g_vulkan_shaders[VULKAN_SHADER_COUNT] =
{
   SHADER(adaptive_downsample_blur_fs),
   SHADER(adaptive_downsample_composite_fs),
   SHADER(adaptive_downsample_mip_fs),
   SHADER(box_sample_downsample_fs),
   SHADER(display_fs),
   SHADER(display_msaa_fs),
   SHADER(present_cursor_fs),
   SHADER(present_display_fs),
   SHADER(present_fullscreen_vs),
   SHADER(screen_quad_vs),
   SHADER(uv_quad_vs),
   SHADER(vram_copy_fs),
   SHADER(vram_fill_fs),
   SHADER(vram_readback_fs),
   SHADER(vram_readback_msaa_fs),
   SHADER(vram_update_depth_fs),
   SHADER(vram_update_depth_msaa_fs),
   SHADER(vram_write_ssbo_fs),
   SHADER(vram_write_texbuf_fs)
};

#define VERTEX_SHADERS(kind) \
   { \
      { SHADER(batch_vs_##kind##_none_persp),     SHADER(batch_vs_##kind##_none_noperp)     }, \
      { SHADER(batch_vs_##kind##_centroid_persp), SHADER(batch_vs_##kind##_centroid_noperp) }, \
      { SHADER(batch_vs_##kind##_sample_persp),   SHADER(batch_vs_##kind##_sample_noperp)   } \
   }

const vulkan_shader_t g_vulkan_batch_vertex_shaders[2][VULKAN_INTERPOLATE_COUNT][2] =
{
   VERTEX_SHADERS(untextured),
   VERTEX_SHADERS(textured)
};

#define FRAGMENT_SHADERS_OF(name) \
   { \
      { SHADER(name##_persp_nodual),  SHADER(name##_persp_dual)  }, \
      { SHADER(name##_noperp_nodual), SHADER(name##_noperp_dual) } \
   }
#define FRAGMENT_SHADERS(kind) \
   { \
      FRAGMENT_SHADERS_OF(batch_##kind##_fs_none), \
      FRAGMENT_SHADERS_OF(batch_##kind##_fs_centroid), \
      FRAGMENT_SHADERS_OF(batch_##kind##_fs_sample) \
   }

const vulkan_shader_t g_vulkan_batch_fragment_shaders[VULKAN_BATCH_COUNT][VULKAN_INTERPOLATE_COUNT][2][2] =
{
   FRAGMENT_SHADERS(untextured),
   FRAGMENT_SHADERS(textured_nearest),
   FRAGMENT_SHADERS(textured_bilinear),
   FRAGMENT_SHADERS(textured_jinc2),
   FRAGMENT_SHADERS(textured_xbr)
};

VkShaderModule vulkan_shader_module(const vulkan_shader_t *shader)
{
   VkShaderModuleCreateInfo info;
   VkShaderModule           module;

   memset(&info, 0, sizeof(info));
   info.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   info.codeSize = shader->size;
   info.pCode    = shader->code;
   if (!vulkan_check(vkCreateShaderModule(g_vulkan.device, &info, NULL, &module), "vkCreateShaderModule"))
      return VK_NULL_HANDLE;
   return module;
}

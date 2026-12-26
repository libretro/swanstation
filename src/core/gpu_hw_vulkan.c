#include "gpu_hw.h"

#include <stddef.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "common/log.h"
#include "common/thread_priority.h"
#include "common/vulkan/buffer.h"
#include "common/vulkan/context.h"
#include "common/vulkan/embedded_shaders.h"
#include "common/vulkan/pipeline.h"
#include "common/vulkan/texture.h"
#include "gpu_backend.h"
#include "host_interface.h"
#include "texture_replacements.h"

static const char s_channel[] = "GPU_HW_Vulkan";

#define COLOR_FORMAT VK_FORMAT_R8G8B8A8_UNORM
/* With PGXP's depth mode it holds a W that was worked out to be more precise than 16 bits, and every device can draw
 * to this one. */
#define DEPTH_FORMAT VK_FORMAT_D32_SFLOAT

#define PUSH_CONSTANTS_SIZE     64u
#define REPLACEMENT_BUFFER_SIZE (64u * 1024u * 1024u)
/* What is read back has two pixels in one of these. */
#define READBACK_WIDTH          (VRAM_WIDTH / 2u)
#define MAX_MIP_LEVELS          8u

/* Specialization constants of the shaders */
#define CONSTANT_RESOLUTION_SCALE 0u
#define CONSTANT_MULTISAMPLES     1u
#define CONSTANT_PGXP_DEPTH       3u
#define CONSTANT_FIRST            100u /* what a shader has besides counts from here */

/* A pipeline of a batch is made when it is first used, or before that by the worker, so the two may be at the same
 * one. The first to have it puts it there. */
#if defined(RETRO_ATOMIC_BACKEND_CXX11) || !defined(RETRO_ATOMIC_LOCK_FREE) || !defined(RETRO_ATOMIC_HAS_CAS)
#error "swanstation needs a lock-free retro_atomic backend other than std::atomic (RETRO_ATOMIC_FORCE_*)"
#endif
#if VK_USE_64_BIT_PTR_DEFINES
#if !defined(RETRO_ATOMIC_HAS_PTR)
#error "swanstation needs a retro_atomic backend with pointers"
#endif
typedef retro_atomic_ptr_t pipeline_slot_t;
#define SLOT_LOAD(slot)              ((VkPipeline)retro_atomic_load_acquire_ptr(slot))
#define SLOT_PUBLISH(slot, pipeline) retro_atomic_cas_ptr(slot, NULL, (void*)(pipeline))
#define SLOT_TAKE(slot)              ((VkPipeline)retro_atomic_exchange_ptr(slot, NULL))
#else
#if !defined(RETRO_ATOMIC_HAS_64)
#error "swanstation needs a retro_atomic backend with 64 bits"
#endif
typedef retro_atomic_64_t pipeline_slot_t;
#define SLOT_LOAD(slot)              ((VkPipeline)retro_atomic_load_acquire_64(slot))
#define SLOT_PUBLISH(slot, pipeline) retro_atomic_cas_64(slot, 0, (int64_t)(pipeline))
#define SLOT_TAKE(slot)              ((VkPipeline)retro_atomic_exchange_64(slot, 0))
#endif

/* How a batch blends */
typedef enum
{
   BLEND_NONE = 0,
   BLEND_ADD,
   BLEND_ADD_HALF, /* the same for a device without a second source, which has the factor in the pipeline */
   BLEND_SUBTRACT,
   BLEND_COUNT
} blend_mode_t;

typedef enum
{
   DEPTH_ALWAYS = 0,
   DEPTH_MASK, /* where nothing is masked */
   DEPTH_PGXP,
   DEPTH_COUNT
} depth_mode_t;

#define NUM_TEXTURE_MODES ((unsigned)GPU_TEXTURE_MODE_DISABLED + 1u)

/* A pipeline of a batch, of those the settings that need others for all allow */
typedef struct batch_key
{
   GPUTextureFilter filter;
   bool             true_color;
   bool             scaled_dithering;
   depth_mode_t     depth;
   blend_mode_t     blend;
   GPUTextureMode   texture_mode;
   bool             dithering;
   bool             interlacing;
} batch_key_t;

#define NUM_BATCH_PIPELINES \
   ((unsigned)GPU_TEXTURE_FILTER_COUNT * 2u * 2u * DEPTH_COUNT * BLEND_COUNT * NUM_TEXTURE_MODES * 2u * 2u)

/* The other pipelines */
#define PIPELINE_FILL(wrapped, interlaced) (((wrapped) ? 2u : 0u) + ((interlaced) ? 1u : 0u))
#define PIPELINE_COPY(check_mask)          (4u + ((check_mask) ? 1u : 0u))
#define PIPELINE_WRITE(check_mask)         (6u + ((check_mask) ? 1u : 0u))
#define PIPELINE_UPDATE_DEPTH              8u
#define PIPELINE_READ                      9u
#define PIPELINE_DISPLAY(is_24bit, mode)   (10u + ((is_24bit) ? (unsigned)GPU_HW_INTERLACED_COUNT : 0u) + (unsigned)(mode))
#define PIPELINE_DOWNSAMPLE_BOX            16u
#define PIPELINE_DOWNSAMPLE_FIRST          17u /* these are for the adaptive kind */
#define PIPELINE_DOWNSAMPLE_NEXT           18u
#define PIPELINE_DOWNSAMPLE_BLUR           19u
#define PIPELINE_DOWNSAMPLE_COMPOSITE      20u
#define NUM_PIPELINES                      21u

typedef struct downsample_level
{
   VkImageView     view;
   VkFramebuffer   framebuffer;
   VkDescriptorSet set; /* stays */
} downsample_level_t;

static struct
{
   bool                  use_storage_buffer; /* for pixels on the way to VRAM, instead of a texel buffer */

   VkDescriptorSetLayout batch_set_layout;
   VkDescriptorSetLayout texture_set_layout;
   VkDescriptorSetLayout write_set_layout;
   VkDescriptorSetLayout composite_set_layout;
   VkPipelineLayout      batch_layout;
   VkPipelineLayout      fill_layout;
   VkPipelineLayout      texture_layout;
   VkPipelineLayout      write_layout;
   VkPipelineLayout      downsample_layout;
   VkPipelineLayout      composite_layout;
   VkSampler             point_sampler;
   VkSampler             linear_sampler;
   VkSampler             trilinear_sampler;

   VkDescriptorPool      pool;
   VkDescriptorSet       batch_set;     /* uniforms and vram_read */
   VkDescriptorSet       write_set;     /* the upload buffer */
   VkDescriptorSet       vram_read_set;
   VkDescriptorSet       vram_set;
   VkDescriptorSet       display_set;
   VkDescriptorSet       composite_set; /* downsample and downsample_weight */

   vulkan_texture_t      vram;          /* its framebuffer has vram_depth */
   vulkan_texture_t      vram_depth;    /* and this one has only that */
   vulkan_texture_t      vram_read;     /* what textures come from */
   vulkan_texture_t      readback;
   vulkan_buffer_t       readback_buffer;
   vulkan_texture_t      display;
   vulkan_texture_t      downsample;
   vulkan_texture_t      downsample_weight;
   downsample_level_t    levels[MAX_MIP_LEVELS];
   vulkan_texture_t      replacement;

   VkRenderPass          vram_pass;
   VkRenderPass          update_depth_pass;
   VkRenderPass          readback_pass;
   VkRenderPass          display_load_pass;
   VkRenderPass          display_discard_pass;
   VkRenderPass          downsample_pass;
   VkRenderPass          downsample_weight_pass;
   VkRenderPass          current_pass; /* NULL outside of one */

   vulkan_stream_t       vertex_stream;
   vulkan_stream_t       uniform_stream;
   vulkan_stream_t       upload_stream;
   vulkan_stream_t       replacement_stream; /* once there is one */
   VkBufferView          upload_view;
   uint32_t              uniform_offset;

   VkShaderModule        batch_vertex_modules[2];                        /* textured */
   VkShaderModule        batch_fragment_modules[VULKAN_BATCH_COUNT][2];  /* with a second source */
   VkShaderModule        screen_vertex_module;
   VkShaderModule        screen_uv_vertex_module;
   VkPipeline            pipelines[NUM_PIPELINES];
   pipeline_slot_t       batch_pipelines[NUM_BATCH_PIPELINES];
   VkPipeline            bound_pipeline; /* NULL if that is not known */

   sthread_t            *worker;
   retro_atomic_int_t    worker_quit;
   VkPipelineCache       worker_cache;
   bool                  all_compiled; /* what the worker does; only it sets this while it runs */
} s_vk;

/* Render passes */

static void end_pass(void)
{
   if (s_vk.current_pass == VK_NULL_HANDLE)
      return;
   vkCmdEndRenderPass(g_vulkan.commands);
   s_vk.current_pass = VK_NULL_HANDLE;
}

/* The area is set as the viewport and the scissor too. */
static void begin_pass(VkRenderPass pass, VkFramebuffer framebuffer, uint32_t x, uint32_t y, uint32_t width,
      uint32_t height)
{
   static const VkClearValue clear = { { { 0.0f, 0.0f, 0.0f, 0.0f } } };
   VkRenderPassBeginInfo     info;

   info.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   info.pNext                    = NULL;
   info.renderPass               = pass;
   info.framebuffer              = framebuffer;
   info.renderArea.offset.x      = (int32_t)x;
   info.renderArea.offset.y      = (int32_t)y;
   info.renderArea.extent.width  = width;
   info.renderArea.extent.height = height;
   info.clearValueCount          = 1; /* the passes that load do not look at it */
   info.pClearValues             = &clear;
   vkCmdBeginRenderPass(g_vulkan.commands, &info, VK_SUBPASS_CONTENTS_INLINE);
   s_vk.current_pass = pass;
   vulkan_set_viewport_and_scissor(x, y, width, height);
}

/* Leaves the viewport and the scissor alone. */
static void begin_vram_pass(void)
{
   VkRenderPassBeginInfo info;

   if (s_vk.current_pass == s_vk.vram_pass)
      return;
   end_pass();
   memset(&info, 0, sizeof(info));
   info.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   info.renderPass               = s_vk.vram_pass;
   info.framebuffer              = s_vk.vram.framebuffer;
   info.renderArea.extent.width  = s_vk.vram.width;
   info.renderArea.extent.height = s_vk.vram.height;
   vkCmdBeginRenderPass(g_vulkan.commands, &info, VK_SUBPASS_CONTENTS_INLINE);
   s_vk.current_pass = s_vk.vram_pass;
}

/* State */

static void set_scissor(void)
{
   gpu_rect_t scissor;
   gpu_hw_scissor(&scissor);
   vulkan_set_scissor(scissor.left, scissor.top, scissor.right - scissor.left, scissor.bottom - scissor.top);
}

static void bind_batch_set(void)
{
   vkCmdBindDescriptorSets(g_vulkan.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, s_vk.batch_layout, 0, 1,
         &s_vk.batch_set, 1, &s_vk.uniform_offset);
}

/* What batches need, after something else was drawn */
static void restore_batch_state(void)
{
   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   vulkan_set_viewport(0, 0, s_vk.vram.width, s_vk.vram.height);
   bind_batch_set();
   set_scissor();
}

/* The same in a command buffer that is new to this */
static void restore_api_state(void)
{
   static const VkDeviceSize offset = 0;
   s_vk.bound_pipeline = VK_NULL_HANDLE;
   vkCmdBindVertexBuffers(g_vulkan.commands, 0, 1, &s_vk.vertex_stream.base.buffer, &offset);
   restore_batch_state();
}

static void reset_api_state(void)
{
   end_pass();
   if (g_gpu.display->texture == &s_vk.vram)
      vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   /* The next command buffer has none. */
   g_gpu_hw.uniforms_dirty = true;
}

static void submit(bool wait)
{
   end_pass();
   vulkan_submit(wait);
   g_gpu_hw.uniforms_dirty = true;
   restore_api_state();
}

static void bind_pipeline(VkPipeline pipeline)
{
   if (s_vk.bound_pipeline == pipeline)
      return;
   s_vk.bound_pipeline = pipeline;
   vkCmdBindPipeline(g_vulkan.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
}

/* Pipelines */

static VkShaderModule get_module(VkShaderModule *module, const vulkan_shader_t *shader)
{
   if (*module == VK_NULL_HANDLE)
      *module = vulkan_shader_module(shader);
   return *module;
}

static VkPipeline make_pipeline(unsigned index)
{
   const bool              several   = g_gpu_hw.multisamples > 1;
   const VkBool32          pgxp      = g_gpu_hw.pgxp_depth_buffer;
   vulkan_shader_id_t      fragment  = VULKAN_SHADER_COUNT;
   bool                    takes_uv  = false;
   VkPipeline              pipeline  = VK_NULL_HANDLE;
   vulkan_constants_t     *constants;
   vulkan_pipeline_state_t state;

   vulkan_pipeline_state_init(&state, s_vk.texture_layout, s_vk.vram_pass, VK_NULL_HANDLE);
   constants = &state.fragment_constants;
   if (index <= PIPELINE_WRITE(true))
   {
      /* These draw to VRAM, with depths for the mask bit. */
      state.samples = g_gpu_hw.multisamples;
      state.depth   = true;
      vulkan_constants_add(constants, CONSTANT_PGXP_DEPTH, pgxp);
   }
   switch (index)
   {
      case PIPELINE_FILL(false, false):
      case PIPELINE_FILL(false, true):
      case PIPELINE_FILL(true, false):
      case PIPELINE_FILL(true, true):
         fragment     = VULKAN_SHADER_VRAM_FILL_FS;
         state.layout = s_vk.fill_layout;
         vulkan_constants_add(constants, CONSTANT_FIRST, index & 1u);              /* interlaced */
         vulkan_constants_add(constants, CONSTANT_FIRST + 1u, (index >> 1) & 1u); /* wrapped */
         break;
      case PIPELINE_COPY(false):
      case PIPELINE_COPY(true):
         fragment       = VULKAN_SHADER_VRAM_COPY_FS;
         state.depth_op = (index == PIPELINE_COPY(true)) ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_ALWAYS;
         vulkan_constants_add(constants, CONSTANT_RESOLUTION_SCALE, g_gpu_hw.resolution_scale);
         break;
      case PIPELINE_WRITE(false):
      case PIPELINE_WRITE(true):
         fragment       = s_vk.use_storage_buffer ? VULKAN_SHADER_VRAM_WRITE_SSBO_FS
            : VULKAN_SHADER_VRAM_WRITE_TEXBUF_FS;
         state.layout   = s_vk.write_layout;
         state.depth_op = (index == PIPELINE_WRITE(true)) ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_ALWAYS;
         vulkan_constants_add(constants, CONSTANT_RESOLUTION_SCALE, g_gpu_hw.resolution_scale);
         break;
      case PIPELINE_UPDATE_DEPTH:
         fragment        = several ? VULKAN_SHADER_VRAM_UPDATE_DEPTH_MSAA_FS : VULKAN_SHADER_VRAM_UPDATE_DEPTH_FS;
         state.pass      = s_vk.update_depth_pass;
         state.samples   = g_gpu_hw.multisamples;
         state.depth     = true;
         state.no_colors = true;
         break;
      case PIPELINE_READ:
         fragment   = several ? VULKAN_SHADER_VRAM_READBACK_MSAA_FS : VULKAN_SHADER_VRAM_READBACK_FS;
         state.pass = s_vk.readback_pass;
         vulkan_constants_add(constants, CONSTANT_RESOLUTION_SCALE, g_gpu_hw.resolution_scale);
         if (several)
            vulkan_constants_add(constants, CONSTANT_MULTISAMPLES, g_gpu_hw.multisamples);
         break;
      case PIPELINE_DOWNSAMPLE_BOX:
         fragment   = VULKAN_SHADER_BOX_SAMPLE_DOWNSAMPLE_FS;
         state.pass = s_vk.downsample_pass;
         vulkan_constants_add(constants, CONSTANT_RESOLUTION_SCALE, g_gpu_hw.resolution_scale);
         break;
      case PIPELINE_DOWNSAMPLE_FIRST:
      case PIPELINE_DOWNSAMPLE_NEXT:
         fragment     = VULKAN_SHADER_ADAPTIVE_DOWNSAMPLE_MIP_FS;
         takes_uv     = true;
         state.layout = s_vk.downsample_layout;
         state.pass   = s_vk.downsample_pass;
         vulkan_constants_add(constants, CONSTANT_FIRST, index == PIPELINE_DOWNSAMPLE_FIRST);
         break;
      case PIPELINE_DOWNSAMPLE_BLUR:
         fragment     = VULKAN_SHADER_ADAPTIVE_DOWNSAMPLE_BLUR_FS;
         takes_uv     = true;
         state.layout = s_vk.downsample_layout;
         state.pass   = s_vk.downsample_weight_pass;
         break;
      case PIPELINE_DOWNSAMPLE_COMPOSITE:
         fragment     = VULKAN_SHADER_ADAPTIVE_DOWNSAMPLE_COMPOSITE_FS;
         takes_uv     = true;
         state.layout = s_vk.composite_layout;
         state.pass   = s_vk.display_load_pass;
         vulkan_constants_add(constants, CONSTANT_RESOLUTION_SCALE, g_gpu_hw.resolution_scale);
         break;
      default: /* PIPELINE_DISPLAY */
      {
         const unsigned display = index - PIPELINE_DISPLAY(false, 0);
         const unsigned mode    = display % GPU_HW_INTERLACED_COUNT;
         fragment   = several ? VULKAN_SHADER_DISPLAY_MSAA_FS : VULKAN_SHADER_DISPLAY_FS;
         state.pass = s_vk.display_load_pass;
         vulkan_constants_add(constants, CONSTANT_RESOLUTION_SCALE, g_gpu_hw.resolution_scale);
         if (several)
            vulkan_constants_add(constants, CONSTANT_MULTISAMPLES, g_gpu_hw.multisamples);
         vulkan_constants_add(constants, CONSTANT_FIRST, display >= GPU_HW_INTERLACED_COUNT); /* 24-bit */
         vulkan_constants_add(constants, CONSTANT_FIRST + 1u, mode != GPU_HW_INTERLACED_NONE);
         vulkan_constants_add(constants, CONSTANT_FIRST + 2u, mode == GPU_HW_INTERLACED_INTERLEAVED);
         vulkan_constants_add(constants, CONSTANT_FIRST + 3u, g_gpu_hw.chroma_smoothing);
         break;
      }
   }

   state.vertex = takes_uv
      ? get_module(&s_vk.screen_uv_vertex_module, &g_vulkan_shaders[VULKAN_SHADER_UV_QUAD_VS])
      : get_module(&s_vk.screen_vertex_module, &g_vulkan_shaders[VULKAN_SHADER_SCREEN_QUAD_VS]);
   if (state.vertex == VK_NULL_HANDLE)
      return VK_NULL_HANDLE;
   state.fragment = vulkan_shader_module(&g_vulkan_shaders[fragment]);
   if (state.fragment == VK_NULL_HANDLE)
      return VK_NULL_HANDLE;
   pipeline = vulkan_pipeline_create(&state, g_vulkan_pipeline_cache);
   vkDestroyShaderModule(g_vulkan.device, state.fragment, NULL);
   return pipeline;
}

static VkPipeline get_pipeline(unsigned index)
{
   if (s_vk.pipelines[index] == VK_NULL_HANDLE)
      s_vk.pipelines[index] = make_pipeline(index);
   return s_vk.pipelines[index];
}

/* What there is to draw with it does not come out if there cannot be one. */
static bool use_pipeline(unsigned index)
{
   const VkPipeline pipeline = get_pipeline(index);
   if (pipeline == VK_NULL_HANDLE)
      return false;
   bind_pipeline(pipeline);
   return true;
}

/* Over the viewport, with constants for the shader and a set, which can be NULL */
static void draw_screen(unsigned index, VkPipelineLayout layout, VkShaderStageFlags stages, const void *constants,
      uint32_t constants_size, VkDescriptorSet set)
{
   if (!use_pipeline(index))
      return;
   if (constants)
      vkCmdPushConstants(g_vulkan.commands, layout, stages, 0, constants_size, constants);
   if (set != VK_NULL_HANDLE)
      vkCmdBindDescriptorSets(g_vulkan.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
   vkCmdDraw(g_vulkan.commands, 3, 1, 0, 0);
}

static blend_mode_t blend_mode(GPUTextureFilter filter, gpu_hw_render_mode_t mode, GPUTransparencyMode transparency)
{
   const bool transparent = transparency != GPU_TRANSPARENCY_MODE_DISABLED &&
      (mode == GPU_HW_RENDER_TRANSPARENT_AND_OPAQUE || mode == GPU_HW_RENDER_ONLY_TRANSPARENT);

   /* The edges of what is filtered are blended whatever the mode. */
   if (!transparent && filter == GPU_TEXTURE_FILTER_NEAREST)
      return BLEND_NONE;
   if (transparent && transparency == GPU_TRANSPARENCY_MODE_B_MINUS_F)
      return BLEND_SUBTRACT;
   if (!g_gpu_hw.supports_dual_source_blend && transparency == GPU_TRANSPARENCY_MODE_HALF_B_PLUS_HALF_F)
      return BLEND_ADD_HALF;
   return BLEND_ADD;
}

static VkPipeline make_batch_pipeline(const batch_key_t *key, VkPipelineCache cache)
{
   static const VkVertexInputBindingDescription vertex =
   {
      0, sizeof(gpu_hw_vertex_t), VK_VERTEX_INPUT_RATE_VERTEX
   };
   static const VkVertexInputAttributeDescription attributes[5] =
   {
      { 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(gpu_hw_vertex_t, x)         },
      { 1, 0, VK_FORMAT_R32G32B32_SFLOAT,    offsetof(gpu_hw_vertex_t, r)         },
      { 2, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(gpu_hw_vertex_t, u)         },
      { 3, 0, VK_FORMAT_R32_UINT,            offsetof(gpu_hw_vertex_t, texpage)   },
      { 4, 0, VK_FORMAT_R8G8B8A8_UNORM,      offsetof(gpu_hw_vertex_t, uv_limits) }
   };
   /* Untextured, textured */
   static const VkPipelineVertexInputStateCreateInfo inputs[2] =
   {
      { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 1, &vertex, 2, attributes },
      { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 1, &vertex, 5, attributes }
   };
   static const VkCompareOp depth_ops[DEPTH_COUNT] =
   {
      VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL
   };
   const bool              textured     = key->texture_mode != GPU_TEXTURE_MODE_DISABLED;
   const unsigned          texture_mode = (unsigned)key->texture_mode & ~(unsigned)GPU_TEXTURE_MODE_RAW_BIT;
   const bool              dual         = key->blend != BLEND_NONE && g_gpu_hw.supports_dual_source_blend;
   vulkan_batch_kind_t     kind         = VULKAN_BATCH_UNTEXTURED;
   bool                    binary_alpha = false;
   vulkan_constants_t     *constants;
   vulkan_pipeline_state_t state;

   if (textured)
   {
      switch (key->filter)
      {
         case GPU_TEXTURE_FILTER_BILINEAR_BIN_ALPHA:
         case GPU_TEXTURE_FILTER_BILINEAR:
            kind = VULKAN_BATCH_BILINEAR;
            break;
         case GPU_TEXTURE_FILTER_JINC2_BIN_ALPHA:
         case GPU_TEXTURE_FILTER_JINC2:
            kind = VULKAN_BATCH_JINC2;
            break;
         case GPU_TEXTURE_FILTER_XBR_BIN_ALPHA:
         case GPU_TEXTURE_FILTER_XBR:
            kind = VULKAN_BATCH_XBR;
            break;
         default:
            kind = VULKAN_BATCH_NEAREST;
            break;
      }
      binary_alpha = key->filter != GPU_TEXTURE_FILTER_NEAREST && !GPU_HW_FILTER_BLENDS(key->filter);
   }

   vulkan_pipeline_state_init(&state, s_vk.batch_layout, s_vk.vram_pass, s_vk.batch_vertex_modules[textured]);
   state.fragment = s_vk.batch_fragment_modules[kind][dual];
   vulkan_constants_add(&state.vertex_constants, CONSTANT_RESOLUTION_SCALE, g_gpu_hw.resolution_scale);
   constants = &state.fragment_constants;
   vulkan_constants_add(constants, CONSTANT_RESOLUTION_SCALE, g_gpu_hw.resolution_scale);
   vulkan_constants_add(constants, 103, key->dithering);
   vulkan_constants_add(constants, 104, key->interlacing);
   vulkan_constants_add(constants, 105, key->scaled_dithering);
   vulkan_constants_add(constants, 106, key->true_color);
   vulkan_constants_add(constants, 107, texture_mode == GPU_TEXTURE_MODE_PALETTE_4BIT);
   vulkan_constants_add(constants, 108, texture_mode == GPU_TEXTURE_MODE_PALETTE_8BIT);
   vulkan_constants_add(constants, 109, textured && ((unsigned)key->texture_mode & GPU_TEXTURE_MODE_RAW_BIT) != 0);
   vulkan_constants_add(constants, 110, binary_alpha);

   state.input          = &inputs[textured];
   state.samples        = g_gpu_hw.multisamples;
   state.sample_shading = g_gpu_hw.per_sample_shading;
   state.depth          = true;
   state.depth_op       = depth_ops[key->depth];
   if (key->blend != BLEND_NONE)
   {
      vulkan_pipeline_state_blend(&state, VK_BLEND_FACTOR_ONE,
            dual ? VK_BLEND_FACTOR_SRC1_ALPHA : VK_BLEND_FACTOR_CONSTANT_ALPHA, key->blend == BLEND_SUBTRACT);
      state.blend_alpha = (key->blend == BLEND_ADD_HALF) ? GPU_HW_HALF_B() : 1.0f;
   }
   return vulkan_pipeline_create(&state, cache);
}

static VkPipeline get_batch_pipeline(const batch_key_t *key, VkPipelineCache cache)
{
   pipeline_slot_t *slot;
   VkPipeline       pipeline;
   unsigned         index = (unsigned)key->filter;

   index = index * 2u + key->true_color;
   index = index * 2u + key->scaled_dithering;
   index = index * (unsigned)DEPTH_COUNT + (unsigned)key->depth;
   index = index * (unsigned)BLEND_COUNT + (unsigned)key->blend;
   index = index * NUM_TEXTURE_MODES + (unsigned)key->texture_mode;
   index = index * 2u + key->dithering;
   index = index * 2u + key->interlacing;
   slot  = &s_vk.batch_pipelines[index];
   if ((pipeline = SLOT_LOAD(slot)) != VK_NULL_HANDLE)
      return pipeline;
   if ((pipeline = make_batch_pipeline(key, cache)) == VK_NULL_HANDLE || SLOT_PUBLISH(slot, pipeline))
      return pipeline;
   vkDestroyPipeline(g_vulkan.device, pipeline, NULL);
   return SLOT_LOAD(slot);
}

/* These two are the same as others. */
static GPUTextureMode plain_texture_mode(GPUTextureMode mode)
{
   if (mode == GPU_TEXTURE_MODE_RESERVED_DIRECT_16BIT)
      return GPU_TEXTURE_MODE_DIRECT_16BIT;
   if (mode == GPU_TEXTURE_MODE_RESERVED_RAW_DIRECT_16BIT)
      return GPU_TEXTURE_MODE_RAW_DIRECT_16BIT;
   return mode;
}

/* All that batches can come to use with a filter, up to when quit is set */
static bool compile_batch_pipelines(GPUTextureFilter filter, bool true_color, bool scaled_dithering,
      VkPipelineCache cache, retro_atomic_int_t *quit)
{
   batch_key_t key;
   unsigned    mode, transparency, texture_mode, depth, flags;

   key.filter           = filter;
   key.true_color       = true_color;
   key.scaled_dithering = scaled_dithering;
   for (mode = 0; mode < GPU_HW_RENDER_MODE_COUNT; mode++)
      for (texture_mode = 0; texture_mode < NUM_TEXTURE_MODES; texture_mode++)
      {
         if (!gpu_hw_is_batch_shader_used((gpu_hw_render_mode_t)mode, (GPUTextureMode)texture_mode,
                  g_gpu_hw.supports_dual_source_blend))
            continue;
         key.texture_mode = plain_texture_mode((GPUTextureMode)texture_mode);
         for (transparency = 0; transparency <= (unsigned)GPU_TRANSPARENCY_MODE_DISABLED; transparency++)
         {
            key.blend = blend_mode(filter, (gpu_hw_render_mode_t)mode, (GPUTransparencyMode)transparency);
            for (depth = 0; depth < DEPTH_COUNT; depth++)
               for (flags = 0; flags < 4; flags++)
               {
                  key.depth       = (depth_mode_t)depth;
                  key.dithering   = (flags & 2u) != 0;
                  key.interlacing = (flags & 1u) != 0;
                  if (quit && retro_atomic_load_acquire_int(quit))
                     return false;
                  if (get_batch_pipeline(&key, cache) == VK_NULL_HANDLE && !quit)
                     return false;
               }
         }
      }
   return true;
}

/* The worker makes the pipelines of batches for every filter, from the one in use on, so that it does not take a
 * while when a game first uses one, or the filter changes. */
static void run_worker(void *data)
{
   const unsigned first            = (unsigned)g_gpu_hw.texture_filter;
   const bool     true_color       = g_gpu_hw.true_color;
   const bool     scaled_dithering = g_gpu_hw.scaled_dithering;
   unsigned       i;

   (void)data;
   thread_lower_priority();
   for (i = 0; i < (unsigned)GPU_TEXTURE_FILTER_COUNT; i++)
   {
      const GPUTextureFilter filter = (GPUTextureFilter)((first + i) % (unsigned)GPU_TEXTURE_FILTER_COUNT);
      if (!g_gpu_hw.supports_dual_source_blend && GPU_HW_FILTER_BLENDS(filter))
         continue;
      if (!compile_batch_pipelines(filter, true_color, scaled_dithering, s_vk.worker_cache, &s_vk.worker_quit))
         return;
   }
   s_vk.all_compiled = true;
}

static void start_worker(void)
{
   if (s_vk.worker || s_vk.all_compiled)
      return;
   retro_atomic_store_release_int(&s_vk.worker_quit, 0);
   s_vk.worker_cache = vulkan_pipeline_cache_split();
   s_vk.worker       = sthread_create(run_worker, NULL);
   if (s_vk.worker)
      return;
   vulkan_pipeline_cache_join(s_vk.worker_cache);
   s_vk.worker_cache = VK_NULL_HANDLE;
}

static void stop_worker(void)
{
   if (!s_vk.worker)
      return;
   retro_atomic_store_release_int(&s_vk.worker_quit, 1);
   sthread_join(s_vk.worker);
   s_vk.worker = NULL;
   vulkan_pipeline_cache_join(s_vk.worker_cache);
   s_vk.worker_cache = VK_NULL_HANDLE;
}

static bool compile_batch_modules(void)
{
   const vulkan_interpolation_t interpolation  = g_gpu_hw.per_sample_shading ? VULKAN_INTERPOLATE_SAMPLE
      : ((g_gpu_hw.multisamples > 1) ? VULKAN_INTERPOLATE_CENTROID : VULKAN_INTERPOLATE_CENTER);
   const unsigned               no_perspective = g_gpu_hw.disable_color_perspective;
   unsigned                     kind, dual;

   for (kind = 0; kind < 2; kind++)
      if (get_module(&s_vk.batch_vertex_modules[kind],
               &g_vulkan_batch_vertex_shaders[kind][interpolation][no_perspective]) == VK_NULL_HANDLE)
         return false;
   for (kind = 0; kind < VULKAN_BATCH_COUNT; kind++)
      for (dual = 0; dual <= (unsigned)g_gpu_hw.supports_dual_source_blend; dual++)
         if (get_module(&s_vk.batch_fragment_modules[kind][dual],
                  &g_vulkan_batch_fragment_shaders[kind][interpolation][no_perspective][dual]) == VK_NULL_HANDLE)
            return false;
   return true;
}

/* Those that are not there and that the settings want to be before they are used. The worker does not run. */
static bool compile_pipelines(void)
{
   const GPUShaderPrecompileMode mode = g_settings.gpu_shader_precompile_mode;
   unsigned                      i;

   if (!compile_batch_modules())
      return false;
   for (i = 0; i < NUM_PIPELINES; i++)
   {
      /* What changing the settings itself draws with is always there: a driver of NVIDIA's had wrong pictures after
       * that where these were made in the same command buffer. */
      const bool needed = i == PIPELINE_WRITE(false) || i == PIPELINE_WRITE(true) || i == PIPELINE_UPDATE_DEPTH ||
         i == PIPELINE_READ;
      if (mode == GPU_SHADER_PRECOMPILE_MODE_DISABLED && !needed)
         continue;
      if (i == PIPELINE_DOWNSAMPLE_BOX && g_gpu_hw.downsample_mode != GPU_DOWNSAMPLE_MODE_BOX)
         continue;
      if (i > PIPELINE_DOWNSAMPLE_BOX && g_gpu_hw.downsample_mode != GPU_DOWNSAMPLE_MODE_ADAPTIVE)
         continue;
      if (get_pipeline(i) == VK_NULL_HANDLE)
         return false;
   }
   if (mode == GPU_SHADER_PRECOMPILE_MODE_ENABLED && !compile_batch_pipelines(g_gpu_hw.texture_filter,
            g_gpu_hw.true_color, g_gpu_hw.scaled_dithering, g_vulkan_pipeline_cache, NULL))
      return false;
   if (mode != GPU_SHADER_PRECOMPILE_MODE_DISABLED)
      start_worker();
   return true;
}

static void destroy_some_pipelines(unsigned first, unsigned count)
{
   for (; count > 0; first++, count--)
   {
      vkDestroyPipeline(g_vulkan.device, s_vk.pipelines[first], NULL);
      s_vk.pipelines[first] = VK_NULL_HANDLE;
   }
}

static void destroy_module(VkShaderModule *module)
{
   vkDestroyShaderModule(g_vulkan.device, *module, NULL);
   *module = VK_NULL_HANDLE;
}

static void destroy_pipelines(void)
{
   unsigned i;

   stop_worker();
   s_vk.all_compiled = false;
   destroy_some_pipelines(0, NUM_PIPELINES);
   for (i = 0; i < NUM_BATCH_PIPELINES; i++)
      if (SLOT_LOAD(&s_vk.batch_pipelines[i]) != VK_NULL_HANDLE)
         vkDestroyPipeline(g_vulkan.device, SLOT_TAKE(&s_vk.batch_pipelines[i]), NULL);
   for (i = 0; i < 2; i++)
      destroy_module(&s_vk.batch_vertex_modules[i]);
   for (i = 0; i < 2u * VULKAN_BATCH_COUNT; i++)
      destroy_module(&s_vk.batch_fragment_modules[i / 2u][i % 2u]);
   destroy_module(&s_vk.screen_vertex_module);
   destroy_module(&s_vk.screen_uv_vertex_module);
}

/* What stays the same whatever the settings */

static bool create_layouts(void)
{
#define FRAGMENT_TEXTURE(binding) \
   { binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL }
   static const VkDescriptorSetLayoutBinding batch[2] =
   {
      {
         0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
         NULL
      },
      FRAGMENT_TEXTURE(1)
   };
   static const VkDescriptorSetLayoutBinding textures[2] = { FRAGMENT_TEXTURE(1), FRAGMENT_TEXTURE(2) };
   static const VkDescriptorSetLayoutBinding write[2]    =
   {
      { 0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
      { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,       1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL }
   };
   const VkShaderStageFlags fragment = VK_SHADER_STAGE_FRAGMENT_BIT;
   const VkShaderStageFlags both     = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

   s_vk.batch_set_layout     = vulkan_set_layout_create(batch, 2);
   s_vk.texture_set_layout   = vulkan_set_layout_create(textures, 1);
   s_vk.write_set_layout     = vulkan_set_layout_create(&write[s_vk.use_storage_buffer], 1);
   s_vk.composite_set_layout = vulkan_set_layout_create(textures, 2);
   if (     s_vk.batch_set_layout == VK_NULL_HANDLE || s_vk.texture_set_layout == VK_NULL_HANDLE
         || s_vk.write_set_layout == VK_NULL_HANDLE || s_vk.composite_set_layout == VK_NULL_HANDLE)
      return false;
   s_vk.batch_layout      = vulkan_pipeline_layout_create(s_vk.batch_set_layout, 0, 0);
   s_vk.fill_layout       = vulkan_pipeline_layout_create(VK_NULL_HANDLE, fragment, PUSH_CONSTANTS_SIZE);
   s_vk.texture_layout    = vulkan_pipeline_layout_create(s_vk.texture_set_layout, fragment, PUSH_CONSTANTS_SIZE);
   s_vk.write_layout      = vulkan_pipeline_layout_create(s_vk.write_set_layout, fragment, PUSH_CONSTANTS_SIZE);
   s_vk.downsample_layout = vulkan_pipeline_layout_create(s_vk.texture_set_layout, both, PUSH_CONSTANTS_SIZE);
   s_vk.composite_layout  = vulkan_pipeline_layout_create(s_vk.composite_set_layout, both, PUSH_CONSTANTS_SIZE);
   s_vk.point_sampler     = vulkan_sampler_create(VK_FILTER_NEAREST, false, VK_SAMPLER_ADDRESS_MODE_REPEAT);
   s_vk.linear_sampler    = vulkan_sampler_create(VK_FILTER_LINEAR, false, VK_SAMPLER_ADDRESS_MODE_REPEAT);
   s_vk.trilinear_sampler = vulkan_sampler_create(VK_FILTER_LINEAR, true, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
   return s_vk.batch_layout != VK_NULL_HANDLE && s_vk.fill_layout != VK_NULL_HANDLE
      && s_vk.texture_layout != VK_NULL_HANDLE && s_vk.write_layout != VK_NULL_HANDLE
      && s_vk.downsample_layout != VK_NULL_HANDLE && s_vk.composite_layout != VK_NULL_HANDLE
      && s_vk.point_sampler != VK_NULL_HANDLE && s_vk.linear_sampler != VK_NULL_HANDLE
      && s_vk.trilinear_sampler != VK_NULL_HANDLE;
#undef FRAGMENT_TEXTURE
}

static bool create_sets(void)
{
   static const VkDescriptorPoolSize sizes[4] =
   {
      { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1                   },
      { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6u + MAX_MIP_LEVELS },
      { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,   1                   },
      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1                   }
   };
   unsigned i;

   if ((s_vk.pool = vulkan_descriptor_pool_create(sizes, 4, 6u + MAX_MIP_LEVELS)) == VK_NULL_HANDLE)
      return false;
   s_vk.batch_set     = vulkan_descriptor_set_allocate(s_vk.pool, s_vk.batch_set_layout);
   s_vk.write_set     = vulkan_descriptor_set_allocate(s_vk.pool, s_vk.write_set_layout);
   s_vk.vram_read_set = vulkan_descriptor_set_allocate(s_vk.pool, s_vk.texture_set_layout);
   s_vk.vram_set      = vulkan_descriptor_set_allocate(s_vk.pool, s_vk.texture_set_layout);
   s_vk.display_set   = vulkan_descriptor_set_allocate(s_vk.pool, s_vk.texture_set_layout);
   s_vk.composite_set = vulkan_descriptor_set_allocate(s_vk.pool, s_vk.composite_set_layout);
   for (i = 0; i < MAX_MIP_LEVELS; i++)
      if ((s_vk.levels[i].set = vulkan_descriptor_set_allocate(s_vk.pool, s_vk.texture_set_layout)) == VK_NULL_HANDLE)
         return false;
   return s_vk.batch_set != VK_NULL_HANDLE && s_vk.write_set != VK_NULL_HANDLE && s_vk.vram_read_set != VK_NULL_HANDLE
      && s_vk.vram_set != VK_NULL_HANDLE && s_vk.display_set != VK_NULL_HANDLE && s_vk.composite_set != VK_NULL_HANDLE;
}

static bool create_buffers(void)
{
   VkDescriptorBufferInfo buffers[2];
   VkWriteDescriptorSet   writes[2];
   unsigned               i;

   if (     !vulkan_stream_create(&s_vk.vertex_stream, GPU_HW_VERTEX_BUFFER_SIZE, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)
         || !vulkan_stream_create(&s_vk.uniform_stream, GPU_HW_UNIFORM_BUFFER_SIZE,
               VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)
         || !vulkan_stream_create(&s_vk.upload_stream, GPU_HW_UPLOAD_BUFFER_SIZE,
               s_vk.use_storage_buffer ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT)
         || !vulkan_buffer_create(&s_vk.readback_buffer, VRAM_WIDTH * VRAM_HEIGHT * (uint32_t)sizeof(uint16_t),
               VK_BUFFER_USAGE_TRANSFER_DST_BIT, true))
      return false;

   if (!s_vk.use_storage_buffer)
   {
      VkBufferViewCreateInfo info;
      memset(&info, 0, sizeof(info));
      info.sType  = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
      info.buffer = s_vk.upload_stream.base.buffer;
      info.format = VK_FORMAT_R16_UINT;
      info.range  = GPU_HW_UPLOAD_BUFFER_SIZE;
      if (!vulkan_check(vkCreateBufferView(g_vulkan.device, &info, NULL, &s_vk.upload_view), "vkCreateBufferView"))
      {
         s_vk.upload_view = VK_NULL_HANDLE;
         return false;
      }
   }

   memset(writes, 0, sizeof(writes));
   buffers[0].buffer = s_vk.uniform_stream.base.buffer;
   buffers[0].range  = sizeof(gpu_hw_batch_uniforms_t);
   buffers[1].buffer = s_vk.upload_stream.base.buffer;
   buffers[1].range  = GPU_HW_UPLOAD_BUFFER_SIZE;
   for (i = 0; i < 2; i++)
   {
      buffers[i].offset         = 0;
      writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet          = i ? s_vk.write_set : s_vk.batch_set;
      writes[i].descriptorCount = 1;
      writes[i].descriptorType  = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
      writes[i].pBufferInfo     = &buffers[i];
   }
   if (!s_vk.use_storage_buffer)
   {
      writes[1].descriptorType   = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
      writes[1].pBufferInfo      = NULL;
      writes[1].pTexelBufferView = &s_vk.upload_view;
   }
   vkUpdateDescriptorSets(g_vulkan.device, 2, writes, 0, NULL);
   return true;
}

/* Textures. All of these are made and destroyed while the GPU does nothing and nothing is recorded that has to do
 * with them. */

static void destroy_downsample_textures(void)
{
   unsigned i;
   for (i = 0; i < MAX_MIP_LEVELS; i++)
   {
      vkDestroyFramebuffer(g_vulkan.device, s_vk.levels[i].framebuffer, NULL);
      vkDestroyImageView(g_vulkan.device, s_vk.levels[i].view, NULL);
      s_vk.levels[i].framebuffer = VK_NULL_HANDLE;
      s_vk.levels[i].view        = VK_NULL_HANDLE;
   }
   vulkan_texture_destroy(&s_vk.downsample, false);
   vulkan_texture_destroy(&s_vk.downsample_weight, false);
}

static bool create_downsample_level(unsigned index)
{
   downsample_level_t     *level = &s_vk.levels[index];
   VkImageViewCreateInfo   view;
   VkFramebufferCreateInfo info;

   memset(&view, 0, sizeof(view));
   view.sType                         = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view.image                         = s_vk.downsample.image;
   view.viewType                      = VK_IMAGE_VIEW_TYPE_2D;
   view.format                        = COLOR_FORMAT;
   view.subresourceRange.aspectMask   = VK_IMAGE_ASPECT_COLOR_BIT;
   view.subresourceRange.baseMipLevel = index;
   view.subresourceRange.levelCount   = 1;
   view.subresourceRange.layerCount   = 1;
   if (!vulkan_check(vkCreateImageView(g_vulkan.device, &view, NULL, &level->view), "vkCreateImageView"))
   {
      level->view = VK_NULL_HANDLE;
      return false;
   }
   memset(&info, 0, sizeof(info));
   info.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   info.renderPass      = s_vk.downsample_pass;
   info.attachmentCount = 1;
   info.pAttachments    = &level->view;
   info.width           = s_vk.downsample.width >> index;
   info.height          = s_vk.downsample.height >> index;
   info.layers          = 1;
   if (!vulkan_check(vkCreateFramebuffer(g_vulkan.device, &info, NULL, &level->framebuffer), "vkCreateFramebuffer"))
   {
      level->framebuffer = VK_NULL_HANDLE;
      return false;
   }
   vulkan_descriptor_set_texture(level->set, 1, level->view, s_vk.point_sampler);
   return true;
}

static bool create_downsample_textures(void)
{
   const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
   uint32_t                levels, i;

   if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_DISABLED)
      return true;
   s_vk.downsample_pass = vulkan_render_pass(COLOR_FORMAT, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT,
         VK_ATTACHMENT_LOAD_OP_CLEAR);
   if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_BOX)
      return vulkan_texture_create(&s_vk.downsample, VRAM_WIDTH, GPU_MAX_DISPLAY_HEIGHT, 1, 1, COLOR_FORMAT, usage) &&
         vulkan_texture_create_framebuffer(&s_vk.downsample, s_vk.downsample_pass, NULL);

   levels = gpu_hw_adaptive_mip_levels();
   if (levels > MAX_MIP_LEVELS)
      levels = MAX_MIP_LEVELS;
   s_vk.downsample_weight_pass = vulkan_render_pass(VK_FORMAT_R8_UNORM, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT,
         VK_ATTACHMENT_LOAD_OP_CLEAR);
   if (     s_vk.downsample_pass == VK_NULL_HANDLE
         || !vulkan_texture_create(&s_vk.downsample, s_vk.vram.width, s_vk.vram.height, levels, 1, COLOR_FORMAT,
               usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
         || !vulkan_texture_create(&s_vk.downsample_weight, VRAM_WIDTH, VRAM_HEIGHT, 1, 1, VK_FORMAT_R8_UNORM, usage)
         || !vulkan_texture_create_framebuffer(&s_vk.downsample_weight, s_vk.downsample_weight_pass, NULL))
      return false;
   for (i = 0; i < levels; i++)
      if (!create_downsample_level(i))
         return false;
   vulkan_texture_transition(&s_vk.downsample, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   vulkan_descriptor_set_texture(s_vk.composite_set, 1, s_vk.downsample.view, s_vk.trilinear_sampler);
   vulkan_descriptor_set_texture(s_vk.composite_set, 2, s_vk.downsample_weight.view, s_vk.linear_sampler);
   return true;
}

static void destroy_framebuffer(void)
{
   destroy_downsample_textures();
   vulkan_texture_destroy(&s_vk.vram, false);
   vulkan_texture_destroy(&s_vk.vram_depth, false);
   vulkan_texture_destroy(&s_vk.vram_read, false);
   vulkan_texture_destroy(&s_vk.readback, false);
   vulkan_texture_destroy(&s_vk.display, false);
}

static void clear_display(void)
{
   static const VkClearColorValue black = { { 0.0f, 0.0f, 0.0f, 1.0f } };
   end_pass();
   host_display_clear_texture(g_gpu.display);
   vulkan_texture_clear(&s_vk.display, &black);
   vulkan_texture_transition(&s_vk.display, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static bool create_framebuffer(void)
{
   const VkImageUsageFlags     usage   = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   const VkSampleCountFlagBits one     = VK_SAMPLE_COUNT_1_BIT;
   const uint32_t              scale   = g_gpu_hw.resolution_scale;
   const uint32_t              samples = g_gpu_hw.multisamples;
   const uint32_t              width   = VRAM_WIDTH * scale;
   const uint32_t              height  = VRAM_HEIGHT * scale;
   const uint32_t              display_width = (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
      ? (uint32_t)VRAM_WIDTH : (uint32_t)GPU_MAX_DISPLAY_WIDTH;

   destroy_framebuffer();
   s_vk.vram_pass            = vulkan_render_pass(COLOR_FORMAT, DEPTH_FORMAT, (VkSampleCountFlagBits)samples,
         VK_ATTACHMENT_LOAD_OP_LOAD);
   s_vk.update_depth_pass    = vulkan_render_pass(VK_FORMAT_UNDEFINED, DEPTH_FORMAT, (VkSampleCountFlagBits)samples,
         VK_ATTACHMENT_LOAD_OP_DONT_CARE);
   s_vk.readback_pass        = vulkan_render_pass(COLOR_FORMAT, VK_FORMAT_UNDEFINED, one,
         VK_ATTACHMENT_LOAD_OP_DONT_CARE);
   s_vk.display_load_pass    = vulkan_render_pass(COLOR_FORMAT, VK_FORMAT_UNDEFINED, one, VK_ATTACHMENT_LOAD_OP_LOAD);
   s_vk.display_discard_pass = s_vk.readback_pass;
   if (     s_vk.display_load_pass == VK_NULL_HANDLE
         || !vulkan_texture_create(&s_vk.vram, width, height, 1, samples, COLOR_FORMAT, usage)
         || !vulkan_texture_create(&s_vk.vram_depth, width, height, 1, samples, DEPTH_FORMAT,
               VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
         || !vulkan_texture_create(&s_vk.vram_read, width, height, 1, 1, COLOR_FORMAT,
               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
         || !vulkan_texture_create(&s_vk.readback, READBACK_WIDTH, VRAM_HEIGHT, 1, 1, COLOR_FORMAT,
               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
         || !vulkan_texture_create(&s_vk.display, display_width * scale, GPU_MAX_DISPLAY_HEIGHT * scale, 1, 1,
               COLOR_FORMAT, usage)
         || !vulkan_texture_create_framebuffer(&s_vk.vram, s_vk.vram_pass, &s_vk.vram_depth)
         || !vulkan_texture_create_framebuffer(&s_vk.vram_depth, s_vk.update_depth_pass, NULL)
         || !vulkan_texture_create_framebuffer(&s_vk.readback, s_vk.readback_pass, NULL)
         || !vulkan_texture_create_framebuffer(&s_vk.display, s_vk.display_load_pass, NULL)
         || !create_downsample_textures())
      return false;

   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   vulkan_texture_transition(&s_vk.vram_depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
   vulkan_texture_transition(&s_vk.vram_read, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   vulkan_descriptor_set_texture(s_vk.batch_set, 1, s_vk.vram_read.view, s_vk.point_sampler);
   vulkan_descriptor_set_texture(s_vk.vram_read_set, 1, s_vk.vram_read.view, s_vk.point_sampler);
   vulkan_descriptor_set_texture(s_vk.vram_set, 1, s_vk.vram.view, s_vk.point_sampler);
   vulkan_descriptor_set_texture(s_vk.display_set, 1, s_vk.display.view, s_vk.point_sampler);
   clear_display();
   gpu_hw_set_all_dirty();
   return true;
}

/* The same at the largest scale there is enough memory for */
static bool create_largest_framebuffer(void)
{
   const uint32_t wanted = g_gpu_hw.resolution_scale;

   while (!create_framebuffer())
   {
      /* Some of it may be there, and have been recorded. */
      vulkan_submit(true);
      if (g_gpu_hw.resolution_scale == 1)
         return false;
      if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
         g_gpu_hw.resolution_scale /= 2u;
      else
         g_gpu_hw.resolution_scale--;
      g_gpu_hw.downsample_mode = gpu_hw_downsample_mode(g_gpu_hw.resolution_scale);
   }
   if (g_gpu_hw.resolution_scale == wanted)
      return true;
   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "There is not enough memory for a scale of %u, using %u",
         (unsigned)wanted, (unsigned)g_gpu_hw.resolution_scale);
   g_gpu_hw.uniforms.resolution_scale = g_gpu_hw.resolution_scale;
   g_gpu_hw.uniforms_dirty            = true;
   return true;
}

static void clear_depth(float depth)
{
   static const VkImageSubresourceRange whole = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
   VkClearDepthStencilValue             value;

   value.depth   = depth;
   value.stencil = 0;
   end_pass();
   vulkan_texture_transition(&s_vk.vram_depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vkCmdClearDepthStencilImage(g_vulkan.commands, s_vk.vram_depth.image, s_vk.vram_depth.layout, &value, 1, &whole);
   vulkan_texture_transition(&s_vk.vram_depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
   g_gpu_hw.last_depth_z = 1.0f;
}

static void clear_depth_buffer(void)
{
   clear_depth(1.0f);
}

static void reset(bool clear_vram)
{
   static const VkClearColorValue black = { { 0.0f, 0.0f, 0.0f, 0.0f } };

   gpu_hw_reset(clear_vram);
   end_pass();
   if (!clear_vram)
      return;
   vulkan_texture_clear(&s_vk.vram, &black);
   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   clear_depth(g_gpu_hw.pgxp_depth_buffer ? 1.0f : 0.0f);
}

/* VRAM */

/* All of VRAM to or from a texture of the same kind */
static bool do_vram_texture(bool reading, host_display_texture_t **texture)
{
   const uint32_t    size    = HOST_SIZE(s_vk.vram.width, s_vk.vram.height);
   const uint32_t    samples = (uint32_t)s_vk.vram.samples;
   vulkan_texture_t *copy, *from, *to;

   if (!*texture || (*texture)->size != size || (*texture)->samples != samples)
   {
      if (reading)
         return false;
      host_display_texture_destroy(*texture);
      if (!(*texture = host_display_texture_create(g_gpu.display, size, samples, NULL)))
         return false;
   }
   copy = (vulkan_texture_t*)(*texture)->handle;
   from = reading ? copy : &s_vk.vram;
   to   = reading ? &s_vk.vram : copy;
   end_pass();
   vulkan_texture_transition(from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vulkan_texture_transition(to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vulkan_texture_copy(from, 0, 0, to, 0, 0, s_vk.vram.width, s_vk.vram.height);
   vulkan_texture_transition(copy, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   return true;
}

static void update_vram_read_texture(void)
{
   const gpu_rect_t *dirty  = &g_gpu_hw.dirty_rect;
   const uint32_t    scale  = g_gpu_hw.resolution_scale;
   const uint32_t    x      = dirty->left * scale;
   const uint32_t    y      = dirty->top * scale;
   const uint32_t    width  = (dirty->right - dirty->left) * scale;
   const uint32_t    height = (dirty->bottom - dirty->top) * scale;

   end_pass();
   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vulkan_texture_transition(&s_vk.vram_read, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   if (s_vk.vram.samples == VK_SAMPLE_COUNT_1_BIT)
      vulkan_texture_copy(&s_vk.vram, x, y, &s_vk.vram_read, x, y, width, height);
   else
   {
      VkImageResolve region;
      memset(&region, 0, sizeof(region));
      region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      region.srcSubresource.layerCount = 1;
      region.srcOffset.x               = (int32_t)x;
      region.srcOffset.y               = (int32_t)y;
      region.dstSubresource            = region.srcSubresource;
      region.dstOffset                 = region.srcOffset;
      region.extent.width              = width;
      region.extent.height             = height;
      region.extent.depth              = 1;
      vkCmdResolveImage(g_vulkan.commands, s_vk.vram.image, s_vk.vram.layout, s_vk.vram_read.image,
            s_vk.vram_read.layout, 1, &region);
   }
   vulkan_texture_transition(&s_vk.vram_read, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}

static void update_depth_buffer_from_mask(void)
{
   if (g_gpu_hw.pgxp_depth_buffer)
      return;
   end_pass();
   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   begin_pass(s_vk.update_depth_pass, s_vk.vram_depth.framebuffer, 0, 0, s_vk.vram.width, s_vk.vram.height);
   draw_screen(PIPELINE_UPDATE_DEPTH, s_vk.texture_layout, 0, NULL, 0, s_vk.vram_set);
   end_pass();
   restore_batch_state();
}

static void read_vram(uint32_t position, uint32_t size)
{
   gpu_hw_read_uniforms_t uniforms;
   gpu_rect_t             bounds;
   VkBufferImageCopy      region;
   VkBufferMemoryBarrier  barrier;
   const uint8_t         *from;
   uint16_t              *to;
   uint32_t               pitch, row;

   if (g_gpu.software_readbacks)
   {
      gpu_backend_sync(false);
      return;
   }

   gpu_hw_read_bounds(&bounds, position, size);
   uniforms.base_x           = bounds.left;
   uniforms.base_y           = bounds.top;
   uniforms.width            = bounds.right - bounds.left;
   uniforms.height           = bounds.bottom - bounds.top;
   uniforms.resolution_scale = g_gpu_hw.resolution_scale;
   uniforms.average          = GPU_HW_AVERAGES_READS();

   end_pass();
   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   vulkan_texture_transition(&s_vk.readback, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   begin_pass(s_vk.readback_pass, s_vk.readback.framebuffer, 0, 0, uniforms.width / 2u, uniforms.height);
   draw_screen(PIPELINE_READ, s_vk.texture_layout, VK_SHADER_STAGE_FRAGMENT_BIT, &uniforms, sizeof(uniforms),
         s_vk.vram_set);
   end_pass();

   /* Without gaps, and for the CPU to see */
   vulkan_texture_transition(&s_vk.readback, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   memset(&region, 0, sizeof(region));
   region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.layerCount = 1;
   region.imageExtent.width           = uniforms.width / 2u;
   region.imageExtent.height          = uniforms.height;
   region.imageExtent.depth           = 1;
   vkCmdCopyImageToBuffer(g_vulkan.commands, s_vk.readback.image, s_vk.readback.layout, s_vk.readback_buffer.buffer, 1,
         &region);
   memset(&barrier, 0, sizeof(barrier));
   barrier.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
   barrier.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
   barrier.dstAccessMask       = VK_ACCESS_HOST_READ_BIT;
   barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.buffer              = s_vk.readback_buffer.buffer;
   barrier.size                = VK_WHOLE_SIZE;
   vkCmdPipelineBarrier(g_vulkan.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1,
         &barrier, 0, NULL);
   submit(true);
   vulkan_buffer_invalidate(&s_vk.readback_buffer);

   from  = s_vk.readback_buffer.data;
   to    = &g_vram[bounds.top * VRAM_WIDTH + bounds.left];
   pitch = uniforms.width * (uint32_t)sizeof(uint16_t);
   if (uniforms.width == VRAM_WIDTH)
      memcpy(to, from, (size_t)pitch * uniforms.height);
   else
      for (row = 0; row < uniforms.height; row++, from += pitch, to += VRAM_WIDTH)
         memcpy(to, from, pitch);
}

static void set_transfer_viewport(uint32_t position, uint32_t size)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;
   gpu_rect_t     bounds;
   gpu_hw_transfer_bounds(&bounds, position, size);
   vulkan_set_viewport_and_scissor(bounds.left * scale, bounds.top * scale, (bounds.right - bounds.left) * scale,
         (bounds.bottom - bounds.top) * scale);
}

static void fill_vram(uint32_t position, uint32_t size, uint32_t color)
{
   gpu_hw_fill_uniforms_t uniforms;

   gpu_hw_begin_fill(position, size, color);
   gpu_hw_fill_uniforms(&uniforms, position, size, color);
   begin_vram_pass();
   set_transfer_viewport(position, size);
   draw_screen(PIPELINE_FILL(GPU_HW_IS_WRAPPED(position, size), GPU_IS_INTERLACED_RENDERING_ENABLED()),
         s_vk.fill_layout, VK_SHADER_STAGE_FRAGMENT_BIT, &uniforms, sizeof(uniforms), VK_NULL_HANDLE);
   restore_batch_state();
}

/* The same as vulkan_stream_reserve(), after submitting what uses too much of it. */
static uint8_t *reserve(vulkan_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space)
{
   uint8_t *data = vulkan_stream_reserve(stream, size, alignment, space);
   if (data)
      return data;
   submit(false);
   return vulkan_stream_reserve(stream, size, alignment, space);
}

static bool draw_replacement(const texture_replacement_t *replacement, uint32_t position, uint32_t size)
{
   const uint32_t scale     = g_gpu_hw.resolution_scale;
   const uint32_t num_bytes = replacement->width * replacement->height * (uint32_t)sizeof(uint32_t);
   uint32_t       space;
   uint8_t       *data;
   VkImageBlit    region;

   if (s_vk.replacement_stream.base.buffer == VK_NULL_HANDLE &&
         !vulkan_stream_create(&s_vk.replacement_stream, REPLACEMENT_BUFFER_SIZE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
      return false;
   if ((s_vk.replacement.width < replacement->width || s_vk.replacement.height < replacement->height) &&
         !vulkan_texture_create(&s_vk.replacement, replacement->width, replacement->height, 1, 1, COLOR_FORMAT,
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
      return false;
   if (!(data = reserve(&s_vk.replacement_stream, num_bytes, sizeof(uint32_t), &space)))
      return false;
   memcpy(data, replacement->pixels, num_bytes);

   end_pass();
   vulkan_texture_upload(&s_vk.replacement, s_vk.replacement_stream.base.buffer, s_vk.replacement_stream.position,
         replacement->width, replacement->height);
   vulkan_stream_commit(&s_vk.replacement_stream, num_bytes);
   vulkan_texture_transition(&s_vk.replacement, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   memset(&region, 0, sizeof(region));
   region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.srcSubresource.layerCount = 1;
   region.srcOffsets[1].x           = (int32_t)replacement->width;
   region.srcOffsets[1].y           = (int32_t)replacement->height;
   region.srcOffsets[1].z           = 1;
   region.dstSubresource            = region.srcSubresource;
   region.dstOffsets[0].x           = (int32_t)(GPU_XY_W(position) * scale);
   region.dstOffsets[0].y           = (int32_t)(GPU_XY_H(position) * scale);
   region.dstOffsets[1].x           = (int32_t)((GPU_XY_W(position) + GPU_XY_W(size)) * scale);
   region.dstOffsets[1].y           = (int32_t)((GPU_XY_H(position) + GPU_XY_H(size)) * scale);
   region.dstOffsets[1].z           = 1;
   vkCmdBlitImage(g_vulkan.commands, s_vk.replacement.image, s_vk.replacement.layout, s_vk.vram.image,
         s_vk.vram.layout, 1, &region, VK_FILTER_LINEAR);
   vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   g_gpu_hw.mask_depth_stale = true;
   return true;
}

static void update_vram(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask)
{
   const uint32_t               num_pixels = GPU_XY_W(size) * GPU_XY_H(size);
   const uint32_t               num_bytes  = num_pixels * (uint32_t)sizeof(uint16_t);
   const texture_replacement_t *replacement;
   gpu_hw_write_uniforms_t      uniforms;
   uint32_t                     space;
   uint8_t                     *to;

   gpu_hw_begin_write(position, size, data, set_mask, check_mask);
   /* A blit cannot go to a multisampled image, or over the edge of one. */
   if (!check_mask && g_gpu_hw.multisamples == 1 && !GPU_HW_IS_WRAPPED(position, size) &&
         (replacement = texture_replacements_find(data, num_pixels)) &&
         draw_replacement(replacement, position, size))
      return;

   if (!(to = reserve(&s_vk.upload_stream, num_bytes, sizeof(uint32_t), &space)))
      return;
   memcpy(to, data, num_bytes);
   gpu_hw_write_uniforms(&uniforms, position, size, s_vk.upload_stream.position / (uint32_t)sizeof(uint16_t),
         set_mask);
   vulkan_stream_commit(&s_vk.upload_stream, num_bytes);
   begin_vram_pass();
   set_transfer_viewport(position, size);
   draw_screen(PIPELINE_WRITE(check_mask && !g_gpu_hw.pgxp_depth_buffer), s_vk.write_layout,
         VK_SHADER_STAGE_FRAGMENT_BIT, &uniforms, sizeof(uniforms), s_vk.write_set);
   restore_batch_state();
}

static void copy_vram(uint32_t source, uint32_t destination, uint32_t size)
{
   if (gpu_hw_begin_copy(source, destination, size, g_gpu_hw.multisamples > 1, false))
   {
      gpu_hw_copy_uniforms_t uniforms;
      gpu_hw_copy_uniforms(&uniforms, source, destination, size);
      begin_vram_pass();
      set_transfer_viewport(destination, size);
      draw_screen(PIPELINE_COPY(GPU_HW_IS_CHECKING_MASK() && !g_gpu_hw.pgxp_depth_buffer), s_vk.texture_layout,
            VK_SHADER_STAGE_FRAGMENT_BIT, &uniforms, sizeof(uniforms), s_vk.vram_read_set);
      restore_batch_state();
   }
   else
   {
      const uint32_t scale = g_gpu_hw.resolution_scale;
      end_pass();
      vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_GENERAL);
      vulkan_texture_copy(&s_vk.vram, GPU_XY_W(source) * scale, GPU_XY_H(source) * scale, &s_vk.vram,
            GPU_XY_W(destination) * scale, GPU_XY_H(destination) * scale, GPU_XY_W(size) * scale,
            GPU_XY_H(size) * scale);
      vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   }
}

/* Batches */

static void map_vertices(uint32_t count)
{
   uint32_t space = 0;
   g_gpu_hw.vertices     = (gpu_hw_vertex_t*)reserve(&s_vk.vertex_stream, count * (uint32_t)sizeof(gpu_hw_vertex_t),
         sizeof(gpu_hw_vertex_t), &space);
   g_gpu_hw.vertices_end = g_gpu_hw.vertices + space / sizeof(gpu_hw_vertex_t);
   g_gpu_hw.base_vertex  = s_vk.vertex_stream.position / (uint32_t)sizeof(gpu_hw_vertex_t);
}

static void unmap_vertices(uint32_t used)
{
   vulkan_stream_commit(&s_vk.vertex_stream, used * (uint32_t)sizeof(gpu_hw_vertex_t));
}

static void upload_batch_uniforms(void)
{
   const uint32_t alignment = (uint32_t)g_vulkan.properties.limits.minUniformBufferOffsetAlignment;
   const uint64_t counter   = vulkan_counter();
   uint32_t       space;
   uint8_t       *to        = reserve(&s_vk.uniform_stream, sizeof(g_gpu_hw.uniforms), alignment ? alignment : 1u,
         &space);

   /* The vertices these are for are used by the next command buffer then, not by the one they were written during. */
   if (vulkan_counter() != counter)
      s_vk.vertex_stream.counter = vulkan_counter();
   memcpy(to, &g_gpu_hw.uniforms, sizeof(g_gpu_hw.uniforms));
   s_vk.uniform_offset = s_vk.uniform_stream.position;
   vulkan_stream_commit(&s_vk.uniform_stream, sizeof(g_gpu_hw.uniforms));
   bind_batch_set();
}

static void draw_batch(gpu_hw_render_mode_t mode, uint32_t base_vertex, uint32_t count)
{
   batch_key_t key;
   VkPipeline  pipeline;

   key.filter           = g_gpu_hw.texture_filter;
   key.true_color       = g_gpu_hw.true_color;
   key.scaled_dithering = g_gpu_hw.scaled_dithering;
   key.depth            = g_gpu_hw.batch.use_depth_buffer ? DEPTH_PGXP
      : (g_gpu_hw.batch.check_mask ? DEPTH_MASK : DEPTH_ALWAYS);
   key.blend            = blend_mode(g_gpu_hw.texture_filter, mode, g_gpu_hw.batch.transparency_mode);
   key.texture_mode     = plain_texture_mode(g_gpu_hw.batch.texture_mode);
   key.dithering        = g_gpu_hw.batch.dithering;
   key.interlacing      = g_gpu_hw.batch.interlacing;
   if ((pipeline = get_batch_pipeline(&key, g_vulkan_pipeline_cache)) == VK_NULL_HANDLE)
      return;
   begin_vram_pass();
   bind_pipeline(pipeline);
   vkCmdDraw(g_vulkan.commands, count, 1, base_vertex, 0);
}

/* The picture */

static void show_texture(vulkan_texture_t *texture, uint32_t left, uint32_t top, uint32_t width, uint32_t height)
{
   gpu_hw_set_display_texture(texture, texture->width, texture->height, (int32_t)left, (int32_t)top, (int32_t)width,
         (int32_t)height);
}

/* The average of each block of pixels */
static void show_box_downsampled(vulkan_texture_t *source, uint32_t left, uint32_t top, uint32_t width,
      uint32_t height)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;

   left   /= scale;
   top    /= scale;
   width  /= scale;
   height /= scale;
   vulkan_texture_transition(source, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   vulkan_texture_transition(&s_vk.downsample, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   begin_pass(s_vk.downsample_pass, s_vk.downsample.framebuffer, left, top, width, height);
   draw_screen(PIPELINE_DOWNSAMPLE_BOX, s_vk.texture_layout, 0, NULL, 0,
         (source == &s_vk.vram) ? s_vk.vram_set : s_vk.display_set);
   end_pass();
   vulkan_texture_transition(&s_vk.downsample, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   show_texture(&s_vk.downsample, left, top, width, height);
}

/* From a level, or from the one before it, to a framebuffer that is as large as the level */
static void draw_downsample_level(unsigned pipeline, VkRenderPass pass, VkFramebuffer framebuffer, uint32_t level,
      uint32_t from_level, const uint32_t area[4])
{
   const uint32_t              full_width  = s_vk.downsample.width >> level;
   const uint32_t              full_height = s_vk.downsample.height >> level;
   gpu_hw_smoothing_uniforms_t uniforms;

   gpu_hw_smoothing_uniforms(&uniforms, level, area[0], area[1], area[2], area[3], s_vk.downsample.width,
         s_vk.downsample.height);
   begin_pass(pass, framebuffer, 0, 0, full_width, full_height);
   vulkan_set_viewport_and_scissor(area[0] >> level, area[1] >> level, area[2] >> level, area[3] >> level);
   draw_screen(pipeline, s_vk.downsample_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, &uniforms,
         sizeof(uniforms), s_vk.levels[from_level].set);
   end_pass();
}

/* Smaller and smaller, and then for each place the size that goes with how much there is to see */
static void show_adaptive_downsampled(vulkan_texture_t *source, uint32_t left, uint32_t top, uint32_t width,
      uint32_t height)
{
   const VkImageLayout sampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   const VkImageLayout drawn   = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   const VkImageLayout copied  = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
   const uint32_t      last    = s_vk.downsample.levels - 1u;
   vulkan_texture_t    level0  = s_vk.downsample;
   uint32_t            area[4];
   uint32_t            level;

   area[0] = left;
   area[1] = top;
   area[2] = width;
   area[3] = height;
   vulkan_texture_transition(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vulkan_texture_transition_levels(&s_vk.downsample, 0, 1, sampled, copied);
   level0.layout = copied;
   vulkan_texture_copy(source, left, top, &level0, left, top, width, height);
   vulkan_texture_transition_levels(&s_vk.downsample, 0, 1, copied, sampled);

   for (level = 1; level <= last; level++)
   {
      vulkan_texture_transition_levels(&s_vk.downsample, level, 1, sampled, drawn);
      draw_downsample_level((level == 1) ? PIPELINE_DOWNSAMPLE_FIRST : PIPELINE_DOWNSAMPLE_NEXT, s_vk.downsample_pass,
            s_vk.levels[level].framebuffer, level, level - 1u, area);
      vulkan_texture_transition_levels(&s_vk.downsample, level, 1, drawn, sampled);
   }
   vulkan_texture_transition(&s_vk.downsample_weight, drawn);
   draw_downsample_level(PIPELINE_DOWNSAMPLE_BLUR, s_vk.downsample_weight_pass, s_vk.downsample_weight.framebuffer,
         last, last, area);
   vulkan_texture_transition(&s_vk.downsample_weight, sampled);

   vulkan_texture_transition(&s_vk.display, drawn);
   begin_pass(s_vk.display_load_pass, s_vk.display.framebuffer, left, top, width, height);
   draw_screen(PIPELINE_DOWNSAMPLE_COMPOSITE, s_vk.composite_layout, 0, NULL, 0, s_vk.composite_set);
   end_pass();
   vulkan_texture_transition(&s_vk.display, sampled);
   show_texture(&s_vk.display, left, top, width, height);
}

static void show(vulkan_texture_t *source, uint32_t left, uint32_t top, uint32_t width, uint32_t height)
{
   if (!GPU_HW_IS_DOWNSAMPLING())
      show_texture(source, left, top, width, height);
   else if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
      show_adaptive_downsampled(source, left, top, width, height);
   else
      show_box_downsampled(source, left, top, width, height);
}

static void update_display(void)
{
   const gpu_crtc_t              *crtc       = &g_gpu.crtc;
   const bool                     is_24bit   = GPU_HW_IS_DISPLAY_24BIT();
   const gpu_hw_interlaced_mode_t interlaced = GPU_HW_INTERLACED_MODE();
   const uint32_t                 scale      = is_24bit ? 1u : g_gpu_hw.resolution_scale;
   const uint32_t                 left       = crtc->display_vram_left * scale;
   const uint32_t                 top        = crtc->display_vram_top * scale;
   const uint32_t                 width      = crtc->display_vram_width * scale;
   const uint32_t                 height     = crtc->display_vram_height * scale;

   end_pass();
   gpu_set_display_parameters();
   if (GPU_IS_DISPLAY_DISABLED())
   {
      host_display_clear_texture(g_gpu.display);
      return;
   }

   if (!is_24bit && interlaced == GPU_HW_INTERLACED_NONE && g_gpu_hw.multisamples == 1 &&
         left + width <= s_vk.vram.width && top + height <= s_vk.vram.height)
      show(&s_vk.vram, left, top, width, height);
   else
   {
      gpu_hw_display_uniforms_t uniforms;

      uniforms.field_offset     = (interlaced != GPU_HW_INTERLACED_NONE) ? crtc->interlaced_field : 0;
      uniforms.vram_x           = GPU_DISPLAY_START_X() * scale;
      uniforms.vram_y           = top + uniforms.field_offset;
      uniforms.crop_left        = GPU_DISPLAY_CROP_LEFT() * scale;
      uniforms.resolution_scale = g_gpu_hw.resolution_scale;
      uniforms.pad              = 0;
      vulkan_texture_transition(&s_vk.display, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      vulkan_texture_transition(&s_vk.vram, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      /* The other field stays. */
      begin_pass((interlaced != GPU_HW_INTERLACED_NONE) ? s_vk.display_load_pass : s_vk.display_discard_pass,
            s_vk.display.framebuffer, 0, 0, width, height);
      draw_screen(PIPELINE_DISPLAY(is_24bit, interlaced), s_vk.texture_layout, VK_SHADER_STAGE_FRAGMENT_BIT, &uniforms,
            sizeof(uniforms), s_vk.vram_set);
      end_pass();
      vulkan_texture_transition(&s_vk.display, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      show(&s_vk.display, 0, 0, width, height);
   }
   restore_batch_state();
}

/* Settings */

static void update_settings(void)
{
   const uint32_t whole = GPU_XY(VRAM_WIDTH, VRAM_HEIGHT);
   uint32_t       changed, scale;

   /* It uses the settings. */
   stop_worker();
   changed = gpu_hw_update_settings();
   scale   = g_gpu_hw.resolution_scale;

   /* With the textures and pipelines from before, which are at the old scale. */
   if (changed & GPU_HW_CHANGED_FRAMEBUFFER)
   {
      restore_api_state();
      read_vram(0, whole);
   }
   host_display_clear_texture(g_gpu.display);
   end_pass();
   vulkan_submit(true);

   if (changed & GPU_HW_CHANGED_FRAMEBUFFER)
   {
      if (!create_largest_framebuffer())
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the framebuffer");
   }
   else if (changed & GPU_HW_CHANGED_DOWNSAMPLING)
   {
      destroy_downsample_textures();
      if (!create_downsample_textures())
      {
         destroy_downsample_textures();
         g_gpu_hw.downsample_mode = GPU_DOWNSAMPLE_MODE_DISABLED;
      }
   }

   /* The filter, true colour and dithering have batch pipelines each, and those from before are kept. */
   if ((changed & (GPU_HW_CHANGED_SCALE | GPU_HW_CHANGED_SHADERS)) || g_gpu_hw.resolution_scale != scale)
      destroy_pipelines();
   else if (changed & GPU_HW_CHANGED_CHROMA)
      destroy_some_pipelines(PIPELINE_DISPLAY(false, 0), 2u * GPU_HW_INTERLACED_COUNT);
   if (changed & GPU_HW_CHANGED_COLOR)
      s_vk.all_compiled = false;
   if (!compile_pipelines())
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to compile the pipelines");

   if (changed & GPU_HW_CHANGED_FRAMEBUFFER)
   {
      restore_api_state();
      update_vram(0, whole, g_vram, false, false);
      update_depth_buffer_from_mask();
      update_display();
      reset_api_state();
   }
}

static void find_capabilities(void)
{
   const VkPhysicalDeviceLimits *limits = &g_vulkan.properties.limits;
   VkImageFormatProperties       color, depth;

   memset(&color, 0, sizeof(color));
   memset(&depth, 0, sizeof(depth));
   vkGetPhysicalDeviceImageFormatProperties(g_vulkan.gpu, COLOR_FORMAT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0, &color);
   vkGetPhysicalDeviceImageFormatProperties(g_vulkan.gpu, DEPTH_FORMAT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0, &depth);
   /* The bits are the counts. */
   g_gpu_hw.multisample_counts                 = limits->framebufferColorSampleCounts &
      limits->framebufferDepthSampleCounts & color.sampleCounts & depth.sampleCounts;
   g_gpu_hw.max_resolution_scale               = limits->maxImageDimension2D / VRAM_WIDTH;
   g_gpu_hw.supports_dual_source_blend         = g_vulkan.features.dualSrcBlend != VK_FALSE;
   g_gpu_hw.supports_per_sample_shading        = g_vulkan.features.sampleRateShading != VK_FALSE;
   g_gpu_hw.supports_adaptive_downsampling     = true;
   g_gpu_hw.supports_disable_color_perspective = true;
#ifdef __APPLE__
   /* MoltenVK does not see that part of a texel buffer has changed. */
   s_vk.use_storage_buffer = true;
#else
   s_vk.use_storage_buffer = limits->maxTexelBufferElements < GPU_HW_UPLOAD_BUFFER_SIZE / sizeof(uint16_t);
#endif
}

static const gpu_hw_driver_t s_driver =
{
   update_vram_read_texture,
   update_depth_buffer_from_mask,
   clear_depth_buffer,
   set_scissor,
   map_vertices,
   unmap_vertices,
   upload_batch_uniforms,
   draw_batch
};

static bool initialize(void)
{
   memset(&s_vk, 0, sizeof(s_vk));
   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_VULKAN)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The display is not a Vulkan one");
      return false;
   }
   find_capabilities();
   gpu_hw_initialize(&s_driver);
   if (!create_layouts() || !create_sets() || !create_buffers() || !create_largest_framebuffer())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the framebuffer or the buffers");
      return false;
   }
   if (!compile_pipelines())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to compile the pipelines");
      return false;
   }
   update_depth_buffer_from_mask();
   restore_api_state();
   return true;
}

static void destroy(void)
{
   gpu_hw_destroy();
   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_VULKAN)
      return;

   reset_api_state();
   vulkan_submit(true);
   destroy_pipelines();
   destroy_framebuffer();
   vulkan_texture_destroy(&s_vk.replacement, false);
   vkDestroyBufferView(g_vulkan.device, s_vk.upload_view, NULL);
   vulkan_stream_destroy(&s_vk.vertex_stream);
   vulkan_stream_destroy(&s_vk.uniform_stream);
   vulkan_stream_destroy(&s_vk.upload_stream);
   vulkan_stream_destroy(&s_vk.replacement_stream);
   vulkan_buffer_destroy(&s_vk.readback_buffer, false);
   vkDestroyDescriptorPool(g_vulkan.device, s_vk.pool, NULL);
   vkDestroySampler(g_vulkan.device, s_vk.point_sampler, NULL);
   vkDestroySampler(g_vulkan.device, s_vk.linear_sampler, NULL);
   vkDestroySampler(g_vulkan.device, s_vk.trilinear_sampler, NULL);
   vkDestroyPipelineLayout(g_vulkan.device, s_vk.batch_layout, NULL);
   vkDestroyPipelineLayout(g_vulkan.device, s_vk.fill_layout, NULL);
   vkDestroyPipelineLayout(g_vulkan.device, s_vk.texture_layout, NULL);
   vkDestroyPipelineLayout(g_vulkan.device, s_vk.write_layout, NULL);
   vkDestroyPipelineLayout(g_vulkan.device, s_vk.downsample_layout, NULL);
   vkDestroyPipelineLayout(g_vulkan.device, s_vk.composite_layout, NULL);
   vkDestroyDescriptorSetLayout(g_vulkan.device, s_vk.batch_set_layout, NULL);
   vkDestroyDescriptorSetLayout(g_vulkan.device, s_vk.texture_set_layout, NULL);
   vkDestroyDescriptorSetLayout(g_vulkan.device, s_vk.write_set_layout, NULL);
   vkDestroyDescriptorSetLayout(g_vulkan.device, s_vk.composite_set_layout, NULL);
   memset(&s_vk, 0, sizeof(s_vk));
}

const gpu_renderer_t g_gpu_vulkan_renderer =
{
   initialize,
   destroy,
   reset,
   update_settings,
   do_vram_texture,
   gpu_hw_state_loaded,
   reset_api_state,
   restore_api_state,
   read_vram,
   fill_vram,
   update_vram,
   copy_vram,
   gpu_hw_draw,
   gpu_hw_flush,
   clear_display,
   update_display
};

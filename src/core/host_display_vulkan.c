#include "host_display.h"

#include <stdlib.h>
#include <string.h>

#include "common/log.h"
#include "common/vulkan/buffer.h"
#include "common/vulkan/context.h"
#include "common/vulkan/embedded_shaders.h"
#include "common/vulkan/pipeline.h"
#include "common/vulkan/texture.h"
#include "host_interface.h"

static const char s_channel[] = "GPU_HW_Vulkan";

#define FRAME_FORMAT VK_FORMAT_R8G8B8A8_UNORM

/* What is drawn: the picture, and the crosshair over it */
#define NUM_LAYERS 2u

typedef struct vulkan_display
{
   host_display_t            base;
   VkDescriptorSetLayout     set_layout;
   VkPipelineLayout          pipeline_layout;
   VkDescriptorPool          pool;
   VkRenderPass              pass;
   VkPipeline                pipelines[NUM_LAYERS];
   VkSampler                 samplers[NUM_LAYERS];
   /* Each is changed only while the GPU is not at the command buffer it is for. */
   VkDescriptorSet           sets[VULKAN_NUM_FRAMES][NUM_LAYERS];

   vulkan_texture_t          frame; /* what the frontend shows */
   struct retro_vulkan_image frame_view;

   /* For pixels from the CPU, with a part of the buffer for each command buffer */
   vulkan_texture_t          pixels_texture;
   vulkan_buffer_t           pixels_buffer;
   uint32_t                  pixels_offset;
} vulkan_display_t;

typedef struct vulkan_display_texture
{
   host_display_texture_t base;
   vulkan_texture_t       texture;
} vulkan_display_texture_t;

/* Context */

static bool create_device(struct retro_vulkan_context *context, const vulkan_device_request_t *request)
{
   if (!vulkan_context_create(request))
   {
      host_report_error("Failed to create a Vulkan device");
      return false;
   }
   context->gpu                             = g_vulkan.gpu;
   context->device                          = g_vulkan.device;
   context->queue                           = g_vulkan.queue;
   context->queue_family_index              = g_vulkan.queue_family;
   context->presentation_queue              = g_vulkan.present_queue;
   context->presentation_queue_family_index = g_vulkan.present_queue_family;
   return true;
}

static bool negotiate_device(struct retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice gpu,
      VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char **extensions,
      unsigned num_extensions, const char **layers, unsigned num_layers, const VkPhysicalDeviceFeatures *features)
{
   vulkan_device_request_t request;

   memset(&request, 0, sizeof(request));
   request.instance         = instance;
   request.gpu              = gpu;
   request.surface          = surface;
   request.get_proc_address = get_instance_proc_addr;
   request.extensions       = extensions;
   request.num_extensions   = num_extensions;
   request.layers           = layers;
   request.num_layers       = num_layers;
   request.features         = features;
   return create_device(context, &request);
}

/* The same through the frontend's wrapper, which adds the extensions and features it wants. */
static bool negotiate_device2(struct retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice gpu,
      VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
      retro_vulkan_create_device_wrapper_t create_device_wrapper, void *opaque)
{
   vulkan_device_request_t request;

   memset(&request, 0, sizeof(request));
   request.instance         = instance;
   request.gpu              = gpu;
   request.surface          = surface;
   request.get_proc_address = get_instance_proc_addr;
   request.wrapper          = create_device_wrapper;
   request.wrapper_data     = opaque;
   return create_device(context, &request);
}

static const VkApplicationInfo *application_info(void)
{
   static const VkApplicationInfo info =
   {
      VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "SwanStation", VK_MAKE_VERSION(1, 0, 0), "SwanStation",
      VK_MAKE_VERSION(1, 0, 0), VK_API_VERSION_1_0
   };
   return &info;
}

#define NEGOTIATION(version) \
   { \
      RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN, version, application_info, negotiate_device, \
      NULL, NULL, ((version) >= 2) ? negotiate_device2 : NULL \
   }

bool host_display_vulkan_request_context(struct retro_hw_render_callback *callback)
{
   static const struct retro_hw_render_context_negotiation_interface_vulkan negotiation[2] =
   {
      NEGOTIATION(1), NEGOTIATION(2)
   };
   struct retro_hw_render_context_negotiation_interface support;

   /* With version 2 it is the frontend that makes the device, and can add what it needs, for instance for low
    * latency. One from before that refuses it. */
   support.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN;
   support.interface_version = 0;
   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &support))
      support.interface_version = 0;

   callback->context_type = RETRO_HW_CONTEXT_VULKAN;
   return g_retro_environment_callback(RETRO_ENVIRONMENT_SET_HW_RENDER, callback) &&
      g_retro_environment_callback(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE,
            (void*)&negotiation[(support.interface_version >= 2) ? 1 : 0]);
}

/* The frontend can have another one each time. */
static bool find_interface(void)
{
   struct retro_hw_render_interface *iface = NULL;

   g_vulkan.frontend = NULL;
   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to get HW render interface");
      return false;
   }
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN ||
         iface->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unexpected HW interface - type %u version %u",
            (unsigned)iface->interface_type, iface->interface_version);
      return false;
   }
   g_vulkan.frontend = (const struct retro_hw_render_interface_vulkan*)iface;
   return true;
}

/* What it needs to draw */

static bool create_pipelines(vulkan_display_t *display)
{
   static const vulkan_shader_id_t fragment_shaders[NUM_LAYERS] =
   {
      VULKAN_SHADER_PRESENT_DISPLAY_FS, VULKAN_SHADER_PRESENT_CURSOR_FS
   };
   VkShaderModule vertex = vulkan_shader_module(&g_vulkan_shaders[VULKAN_SHADER_PRESENT_FULLSCREEN_VS]);
   unsigned       i;

   for (i = 0; vertex != VK_NULL_HANDLE && i < NUM_LAYERS; i++)
   {
      vulkan_pipeline_state_t state;
      vulkan_pipeline_state_init(&state, display->pipeline_layout, display->pass, vertex);
      state.fragment = vulkan_shader_module(&g_vulkan_shaders[fragment_shaders[i]]);
      if (state.fragment == VK_NULL_HANDLE)
         continue;
      if (i > 0)
         vulkan_pipeline_state_blend(&state, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, false);
      display->pipelines[i] = vulkan_pipeline_create(&state, g_vulkan_pipeline_cache);
      vkDestroyShaderModule(g_vulkan.device, state.fragment, NULL);
   }
   vkDestroyShaderModule(g_vulkan.device, vertex, NULL);
   return display->pipelines[0] != VK_NULL_HANDLE && display->pipelines[1] != VK_NULL_HANDLE;
}

static bool create_resources(vulkan_display_t *display)
{
   static const VkDescriptorPoolSize pool_size =
   {
      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VULKAN_NUM_FRAMES * NUM_LAYERS
   };
   static const VkDescriptorSetLayoutBinding binding =
   {
      0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL
   };
   unsigned i, j;

   display->pass            = vulkan_render_pass(FRAME_FORMAT, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT,
         VK_ATTACHMENT_LOAD_OP_CLEAR);
   display->set_layout      = vulkan_set_layout_create(&binding, 1);
   display->pipeline_layout = vulkan_pipeline_layout_create(display->set_layout, VK_SHADER_STAGE_VERTEX_BIT,
         4u * (uint32_t)sizeof(float));
   display->pool            = vulkan_descriptor_pool_create(&pool_size, 1, VULKAN_NUM_FRAMES * NUM_LAYERS);
   display->samplers[0]     = vulkan_sampler_create(VK_FILTER_NEAREST, false, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
   display->samplers[1]     = vulkan_sampler_create(VK_FILTER_LINEAR, false, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
   if (     display->pass == VK_NULL_HANDLE || display->set_layout == VK_NULL_HANDLE
         || display->pipeline_layout == VK_NULL_HANDLE || display->pool == VK_NULL_HANDLE
         || display->samplers[0] == VK_NULL_HANDLE || display->samplers[1] == VK_NULL_HANDLE)
      return false;
   for (i = 0; i < VULKAN_NUM_FRAMES; i++)
      for (j = 0; j < NUM_LAYERS; j++)
         if ((display->sets[i][j] = vulkan_descriptor_set_allocate(display->pool, display->set_layout)) ==
               VK_NULL_HANDLE)
            return false;
   return create_pipelines(display);
}

static void vulkan_suspend(host_display_t *base)
{
   vulkan_display_t *display = (vulkan_display_t*)base;
   unsigned          i;

   if (g_vulkan.device == VK_NULL_HANDLE)
      return;
   vulkan_wait_idle();
   for (i = 0; i < NUM_LAYERS; i++)
   {
      vkDestroyPipeline(g_vulkan.device, display->pipelines[i], NULL);
      vkDestroySampler(g_vulkan.device, display->samplers[i], NULL);
      display->pipelines[i] = VK_NULL_HANDLE;
      display->samplers[i]  = VK_NULL_HANDLE;
   }
   vkDestroyDescriptorPool(g_vulkan.device, display->pool, NULL);
   vkDestroyPipelineLayout(g_vulkan.device, display->pipeline_layout, NULL);
   vkDestroyDescriptorSetLayout(g_vulkan.device, display->set_layout, NULL);
   display->pool            = VK_NULL_HANDLE;
   display->pipeline_layout = VK_NULL_HANDLE;
   display->set_layout      = VK_NULL_HANDLE;

   /* What is recorded may be about these, and the frontend may show the last frame again. */
   vulkan_texture_destroy(&display->frame, true);
   vulkan_texture_destroy(&display->pixels_texture, true);
   vulkan_buffer_destroy(&display->pixels_buffer, true);
}

static void vulkan_destroy(host_display_t *base)
{
   vulkan_suspend(base);
   vulkan_pipeline_cache_close();
   vulkan_context_destroy();
   free(base);
}

static host_display_t *vulkan_create(struct retro_hw_render_callback *callback, const char *shader_cache)
{
   vulkan_display_t *display;

   (void)callback;
   if (g_vulkan.device == VK_NULL_HANDLE)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The frontend did not have the device made");
      return NULL;
   }
   if (!find_interface() || !(display = (vulkan_display_t*)calloc(1, sizeof(*display))))
   {
      vulkan_context_destroy();
      return NULL;
   }
   vulkan_pipeline_cache_open(shader_cache);
   if (create_resources(display))
      return &display->base;
   vulkan_destroy(&display->base);
   return NULL;
}

static bool vulkan_resume(host_display_t *base, struct retro_hw_render_callback *callback)
{
   (void)callback;
   return find_interface() && create_resources((vulkan_display_t*)base);
}

/* Textures */

static host_display_texture_t *vulkan_create_texture(host_display_t *base, uint32_t size, uint32_t samples,
      const uint32_t *pixels)
{
   const VkImageUsageFlags   usage   = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
      VK_IMAGE_USAGE_SAMPLED_BIT;
   const uint32_t            width   = HOST_SIZE_WIDTH(size);
   const uint32_t            height  = HOST_SIZE_HEIGHT(size);
   vulkan_display_texture_t *texture = (vulkan_display_texture_t*)calloc(1, sizeof(*texture));

   if (!texture)
      return NULL;
   if (!vulkan_texture_create(&texture->texture, width, height, 1, samples, FRAME_FORMAT, usage))
   {
      free(texture);
      return NULL;
   }
   if (pixels)
   {
      const uint32_t  num_bytes = width * height * (uint32_t)sizeof(uint32_t);
      vulkan_buffer_t buffer;

      memset(&buffer, 0, sizeof(buffer));
      if (!vulkan_buffer_create(&buffer, num_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false))
      {
         vulkan_texture_destroy(&texture->texture, false);
         free(texture);
         return NULL;
      }
      memcpy(buffer.data, pixels, num_bytes);
      vulkan_texture_upload(&texture->texture, buffer.buffer, 0, width, height);
      vulkan_texture_transition(&texture->texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      vulkan_buffer_destroy(&buffer, true);
   }
   texture->base.driver  = base->driver;
   texture->base.handle  = &texture->texture;
   texture->base.size    = size;
   texture->base.samples = samples;
   return &texture->base;
}

static void vulkan_destroy_texture(host_display_texture_t *base)
{
   vulkan_texture_destroy(&((vulkan_display_texture_t*)base)->texture, true);
   free(base);
}

/* Pixels from the CPU: the software renderer ends up on this display when the hardware one does not work. */

static const VkFormat s_pixel_formats[HOST_PIXEL_FORMAT_COUNT] =
{
   VK_FORMAT_UNDEFINED,
   VK_FORMAT_R8G8B8A8_UNORM,
   VK_FORMAT_B8G8R8A8_UNORM,
   VK_FORMAT_R5G6B5_UNORM_PACK16,
   VK_FORMAT_A1R5G5B5_UNORM_PACK16
};

static bool vulkan_supports_format(const host_display_t *base, host_pixel_format_t format)
{
   const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
   VkFormatProperties         properties;

   (void)base;
   if (format == HOST_PIXEL_FORMAT_UNKNOWN)
      return false;
   vkGetPhysicalDeviceFormatProperties(g_vulkan.gpu, s_pixel_formats[format], &properties);
   return (properties.optimalTilingFeatures & needed) == needed;
}

static bool vulkan_begin_pixels(host_display_t *base, host_pixel_format_t format, uint32_t size, void **pixels,
      uint32_t *pitch)
{
   vulkan_display_t *display   = (vulkan_display_t*)base;
   vulkan_texture_t *texture   = &display->pixels_texture;
   const VkFormat    vk_format = s_pixel_formats[format];
   const uint32_t    width     = HOST_SIZE_WIDTH(size);
   const uint32_t    height    = HOST_SIZE_HEIGHT(size);
   uint32_t          num_bytes;

   *pitch    = width * HOST_PIXEL_FORMAT_SIZE(format);
   num_bytes = (*pitch * height + 15u) & ~15u;
   if (display->pixels_buffer.size < num_bytes * VULKAN_NUM_FRAMES &&
         !vulkan_buffer_create(&display->pixels_buffer, num_bytes * VULKAN_NUM_FRAMES,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false))
      return false;
   if ((texture->width < width || texture->height < height || texture->format != vk_format) &&
         !vulkan_texture_create(texture, width, height, 1, 1, vk_format,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
      return false;

   /* The GPU may be at the other part. */
   display->pixels_offset = (display->pixels_buffer.size / VULKAN_NUM_FRAMES) * g_vulkan.current;
   *pixels                = display->pixels_buffer.data + display->pixels_offset;
   base->texture          = texture;
   base->texture_format   = format;
   base->texture_size     = HOST_SIZE(texture->width, texture->height);
   base->view_x           = 0;
   base->view_y           = 0;
   base->view_width       = (int32_t)width;
   base->view_height      = (int32_t)height;
   return true;
}

static void vulkan_end_pixels(host_display_t *base)
{
   vulkan_display_t *display = (vulkan_display_t*)base;

   vulkan_texture_upload(&display->pixels_texture, display->pixels_buffer.buffer, display->pixels_offset,
         (uint32_t)base->view_width, (uint32_t)base->view_height);
   vulkan_texture_transition(&display->pixels_texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/* The picture */

static bool resize_frame(vulkan_display_t *display, uint32_t width, uint32_t height)
{
   const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
      VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
   vulkan_texture_t       *frame = &display->frame;
   VkImageViewCreateInfo  *info  = &display->frame_view.create_info;

   if (frame->width == width && frame->height == height)
      return true;
   if (!vulkan_texture_create(frame, width, height, 1, 1, FRAME_FORMAT, usage))
      return false;
   if (!vulkan_texture_create_framebuffer(frame, display->pass, NULL))
   {
      vulkan_texture_destroy(frame, false);
      return false;
   }

   memset(&display->frame_view, 0, sizeof(display->frame_view));
   display->frame_view.image_view     = frame->view;
   display->frame_view.image_layout   = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   info->sType                        = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   info->image                        = frame->image;
   info->viewType                     = VK_IMAGE_VIEW_TYPE_2D;
   info->format                       = FRAME_FORMAT;
   info->components.r                 = VK_COMPONENT_SWIZZLE_R;
   info->components.g                 = VK_COMPONENT_SWIZZLE_G;
   info->components.b                 = VK_COMPONENT_SWIZZLE_B;
   info->components.a                 = VK_COMPONENT_SWIZZLE_A;
   info->subresourceRange.aspectMask  = VK_IMAGE_ASPECT_COLOR_BIT;
   info->subresourceRange.levelCount  = 1;
   info->subresourceRange.layerCount  = 1;
   return true;
}

/* The part of a texture that is in source, as x, y, width and height from 0 to 1 */
static void draw_layer(vulkan_display_t *display, unsigned layer, const vulkan_texture_t *texture,
      const float source[4])
{
   const VkDescriptorSet set = display->sets[g_vulkan.current][layer];

   vulkan_descriptor_set_texture(set, 0, texture->view, display->samplers[layer]);
   vkCmdBindPipeline(g_vulkan.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, display->pipelines[layer]);
   vkCmdPushConstants(g_vulkan.commands, display->pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
         4u * (uint32_t)sizeof(float), source);
   vkCmdBindDescriptorSets(g_vulkan.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, display->pipeline_layout, 0, 1, &set, 0,
         NULL);
   vkCmdDraw(g_vulkan.commands, 3, 1, 0, 0);
}

static void vulkan_render(host_display_t *base)
{
   static const float        whole[4]       = { 0.0f, 0.0f, 1.0f, 1.0f };
   vulkan_display_t         *display        = (vulkan_display_t*)base;
   const uint32_t            scale          = HOST_RESOLUTION_SCALE();
   const uint32_t            width          = HOST_SIZE_WIDTH(base->size) * scale;
   const uint32_t            height         = HOST_SIZE_HEIGHT(base->size) * scale;
   const float               texture_width  = (float)HOST_SIZE_WIDTH(base->texture_size);
   const float               texture_height = (float)HOST_SIZE_HEIGHT(base->texture_size);
   VkRenderPassBeginInfo     info;
   VkClearValue              black;
   float                     source[4];
   int32_t                   rect[4];

   if (g_retro_skip_video_this_frame)
      return;
   /* Without a picture, the frontend shows the last one again. */
   if (!base->texture || width == 0 || height == 0 || !resize_frame(display, width, height))
   {
      g_retro_video_refresh_callback(NULL, 0, 0, 0);
      return;
   }

   memset(&black, 0, sizeof(black));
   memset(&info, 0, sizeof(info));
   info.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   info.renderPass               = display->pass;
   info.framebuffer              = display->frame.framebuffer;
   info.renderArea.extent.width  = width;
   info.renderArea.extent.height = height;
   info.clearValueCount          = 1;
   info.pClearValues             = &black;
   vulkan_texture_transition(&display->frame, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   vkCmdBeginRenderPass(g_vulkan.commands, &info, VK_SUBPASS_CONTENTS_INLINE);

   source[0] = (float)base->view_x / texture_width;
   source[1] = (float)base->view_y / texture_height;
   source[2] = (float)base->view_width / texture_width;
   source[3] = (float)base->view_height / texture_height;
   vulkan_set_viewport_and_scissor(HOST_SIZE_WIDTH(base->active_start) * scale,
         HOST_SIZE_HEIGHT(base->active_start) * scale, HOST_SIZE_WIDTH(base->active_size) * scale,
         HOST_SIZE_HEIGHT(base->active_size) * scale);
   draw_layer(display, 0, (const vulkan_texture_t*)base->texture, source);

   if (host_display_crosshair_rect(base, HOST_SIZE(width, height), rect))
   {
      /* It can go over the edges, which the scissor cannot. */
      vulkan_set_viewport(rect[0], rect[1], (uint32_t)rect[2], (uint32_t)rect[3]);
      vulkan_set_scissor(0, 0, width, height);
      draw_layer(display, 1, (const vulkan_texture_t*)base->crosshair->handle, whole);
   }

   vkCmdEndRenderPass(g_vulkan.commands);
   vulkan_texture_transition(&display->frame, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

   g_vulkan.frontend->set_image(g_vulkan.frontend->handle, &display->frame_view, 0, NULL, VK_QUEUE_FAMILY_IGNORED);
   vulkan_submit(false);
   g_retro_video_refresh_callback(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}

const host_display_driver_t g_host_display_vulkan =
{
   GPU_RENDERER_HARDWARE_VULKAN,
   vulkan_create,
   vulkan_destroy,
   vulkan_suspend,
   vulkan_resume,
   vulkan_render,
   vulkan_create_texture,
   vulkan_destroy_texture,
   vulkan_supports_format,
   vulkan_begin_pixels,
   vulkan_end_pixels
};

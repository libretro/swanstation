#include "context.h"

#include <stdlib.h>
#include <string.h>

#include "../log.h"

static const char s_channel[] = "Vulkan";

#define MAX_QUEUE_FAMILIES 32u

vulkan_context_t g_vulkan;

void vulkan_log_failure(VkResult result, const char *what)
{
   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "%s failed (%d)", what, (int)result);
}

/* The queue is the frontend's as well. */

static void lock_queue(void)
{
   if (g_vulkan.frontend)
      g_vulkan.frontend->lock_queue(g_vulkan.frontend->handle);
}

static void unlock_queue(void)
{
   if (g_vulkan.frontend)
      g_vulkan.frontend->unlock_queue(g_vulkan.frontend->handle);
}

void vulkan_wait_idle(void)
{
   lock_queue();
   vkDeviceWaitIdle(g_vulkan.device);
   unlock_queue();
}

/* Garbage */

void vulkan_destroy_now(const vulkan_garbage_t *garbage)
{
   vkDestroyFramebuffer(g_vulkan.device, garbage->framebuffer, NULL);
   vkDestroyImageView(g_vulkan.device, garbage->view, NULL);
   vkDestroyImage(g_vulkan.device, garbage->image, NULL);
   vkDestroyBuffer(g_vulkan.device, garbage->buffer, NULL);
   vkFreeMemory(g_vulkan.device, garbage->memory, NULL);
}

void vulkan_destroy_later(const vulkan_garbage_t *garbage)
{
   vulkan_frame_t *frame = &g_vulkan.frames[g_vulkan.current];

   if (frame->garbage_count == frame->garbage_capacity)
   {
      const uint32_t    capacity = frame->garbage_capacity ? (frame->garbage_capacity * 2u) : 16u;
      vulkan_garbage_t *grown    = (vulkan_garbage_t*)realloc(frame->garbage, capacity * sizeof(*grown));
      /* It may be in use, so it is better lost. */
      if (!grown)
         return;
      frame->garbage          = grown;
      frame->garbage_capacity = capacity;
   }
   frame->garbage[frame->garbage_count++] = *garbage;
}

static void empty_garbage(vulkan_frame_t *frame)
{
   while (frame->garbage_count > 0)
      vulkan_destroy_now(&frame->garbage[--frame->garbage_count]);
}

/* Command buffers */

/* The frame was submitted. All there were before it are done, too. */
static void wait_for_frame(vulkan_frame_t *frame)
{
   if (g_vulkan.completed >= frame->counter)
      return;
   vulkan_check(vkWaitForFences(g_vulkan.device, 1, &frame->fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
   g_vulkan.completed = frame->counter;
   empty_garbage(frame);
}

void vulkan_wait_for(uint64_t counter)
{
   if (g_vulkan.completed < counter)
      wait_for_frame(&g_vulkan.frames[g_vulkan.current ^ 1u]);
}

static void begin_frame(uint32_t index, uint64_t counter)
{
   static const VkCommandBufferBeginInfo info =
   {
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL
   };
   vulkan_frame_t *frame = &g_vulkan.frames[index];

   wait_for_frame(frame);
   vulkan_check(vkResetFences(g_vulkan.device, 1, &frame->fence), "vkResetFences");
   vulkan_check(vkResetCommandPool(g_vulkan.device, frame->pool, 0), "vkResetCommandPool");
   vulkan_check(vkBeginCommandBuffer(frame->commands, &info), "vkBeginCommandBuffer");
   frame->counter    = counter;
   g_vulkan.current  = index;
   g_vulkan.commands = frame->commands;
}

void vulkan_submit(bool wait)
{
   vulkan_frame_t *frame = &g_vulkan.frames[g_vulkan.current];
   VkSubmitInfo    info;
   VkResult        result;

   vulkan_check(vkEndCommandBuffer(frame->commands), "vkEndCommandBuffer");
   memset(&info, 0, sizeof(info));
   info.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   info.commandBufferCount = 1;
   info.pCommandBuffers    = &frame->commands;
   lock_queue();
   result = vkQueueSubmit(g_vulkan.queue, 1, &info, frame->fence);
   unlock_queue();
   vulkan_check(result, "vkQueueSubmit");

   begin_frame(g_vulkan.current ^ 1u, frame->counter + 1u);
   if (wait)
      wait_for_frame(frame);
}

static bool create_frames(void)
{
   VkCommandPoolCreateInfo     pool_info;
   VkCommandBufferAllocateInfo buffer_info;
   VkFenceCreateInfo           fence_info;
   uint32_t                    i;

   memset(&pool_info, 0, sizeof(pool_info));
   memset(&buffer_info, 0, sizeof(buffer_info));
   memset(&fence_info, 0, sizeof(fence_info));
   pool_info.sType                = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.queueFamilyIndex     = g_vulkan.queue_family;
   buffer_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   buffer_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   buffer_info.commandBufferCount = 1;
   fence_info.sType               = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;

   for (i = 0; i < VULKAN_NUM_FRAMES; i++)
   {
      vulkan_frame_t *frame = &g_vulkan.frames[i];
      if (!vulkan_check(vkCreateCommandPool(g_vulkan.device, &pool_info, NULL, &frame->pool), "vkCreateCommandPool"))
         return false;
      buffer_info.commandPool = frame->pool;
      if (!vulkan_check(vkAllocateCommandBuffers(g_vulkan.device, &buffer_info, &frame->commands),
               "vkAllocateCommandBuffers") ||
            !vulkan_check(vkCreateFence(g_vulkan.device, &fence_info, NULL, &frame->fence), "vkCreateFence"))
         return false;
   }
   begin_frame(0, 1);
   return true;
}

/* Device */

static bool find_queues(VkSurfaceKHR surface)
{
   VkQueueFamilyProperties families[MAX_QUEUE_FAMILIES];
   uint32_t                count = MAX_QUEUE_FAMILIES;
   uint32_t                i;

   vkGetPhysicalDeviceQueueFamilyProperties(g_vulkan.gpu, &count, families);
   g_vulkan.queue_family         = count;
   g_vulkan.present_queue_family = count;
   for (i = 0; i < count; i++)
   {
      const bool graphics  = (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
      VkBool32   can_present = VK_FALSE;

      if (graphics)
         g_vulkan.queue_family = i;
      if (surface != VK_NULL_HANDLE)
      {
         if (!vulkan_check(vkGetPhysicalDeviceSurfaceSupportKHR(g_vulkan.gpu, i, surface, &can_present),
                  "vkGetPhysicalDeviceSurfaceSupportKHR"))
            return false;
         if (can_present)
            g_vulkan.present_queue_family = i;
      }
      /* One that does both is best. */
      if (graphics && (can_present || surface == VK_NULL_HANDLE))
         break;
   }
   /* Without a surface there is no queue to present on, only the one for graphics. */
   if (surface == VK_NULL_HANDLE)
      g_vulkan.present_queue_family = g_vulkan.queue_family;
   if (g_vulkan.queue_family < count && g_vulkan.present_queue_family < count)
      return true;
   Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "There is no queue for graphics, or none to present on");
   return false;
}

static bool create_device(const vulkan_device_request_t *request)
{
   static const float       priority  = 1.0f;
   static const char *const swapchain = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
   VkPhysicalDeviceFeatures available;
   VkDeviceQueueCreateInfo  queues[2];
   VkDeviceCreateInfo       info;
   const char             **extensions;
   uint32_t                 i;

   if (!find_queues(request->surface))
      return false;

   memset(queues, 0, sizeof(queues));
   for (i = 0; i < 2; i++)
   {
      queues[i].sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
      queues[i].queueFamilyIndex = i ? g_vulkan.present_queue_family : g_vulkan.queue_family;
      queues[i].queueCount       = 1;
      queues[i].pQueuePriorities = &priority;
   }

   /* What the frontend asks for, and what the renderer uses where it is there. */
   vkGetPhysicalDeviceFeatures(g_vulkan.gpu, &available);
   if (request->features)
      g_vulkan.features = *request->features;
   g_vulkan.features.dualSrcBlend      = available.dualSrcBlend;
   g_vulkan.features.sampleRateShading = available.sampleRateShading;

   memset(&info, 0, sizeof(info));
   info.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
   info.queueCreateInfoCount    = (g_vulkan.present_queue_family != g_vulkan.queue_family) ? 2u : 1u;
   info.pQueueCreateInfos       = queues;
   info.enabledLayerCount       = request->num_layers;
   info.ppEnabledLayerNames     = request->layers;
   info.enabledExtensionCount   = request->num_extensions;
   info.pEnabledFeatures        = &g_vulkan.features;

   if (!(extensions = (const char**)malloc((request->num_extensions + 1u) * sizeof(*extensions))))
      return false;
   info.ppEnabledExtensionNames = extensions;
   for (i = 0; i < request->num_extensions; i++)
      extensions[i] = request->extensions[i];
   if (request->surface != VK_NULL_HANDLE)
   {
      for (i = 0; i < request->num_extensions && strcmp(extensions[i], swapchain) != 0; i++)
         ;
      if (i == request->num_extensions)
         extensions[info.enabledExtensionCount++] = swapchain;
   }

   if (request->wrapper)
      g_vulkan.device = request->wrapper(g_vulkan.gpu, request->wrapper_data, &info);
   else if (!vulkan_check(vkCreateDevice(g_vulkan.gpu, &info, NULL, &g_vulkan.device), "vkCreateDevice"))
      g_vulkan.device = VK_NULL_HANDLE;
   free((void*)extensions);
   if (g_vulkan.device == VK_NULL_HANDLE)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "There is no device");
      return false;
   }

   if (!vulkan_symbol_wrapper_load_core_device_symbols(g_vulkan.device))
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to load the functions of the device");
      g_vulkan.device = VK_NULL_HANDLE;
      return false;
   }
   vkGetDeviceQueue(g_vulkan.device, g_vulkan.queue_family, 0, &g_vulkan.queue);
   if (request->surface != VK_NULL_HANDLE)
      vkGetDeviceQueue(g_vulkan.device, g_vulkan.present_queue_family, 0, &g_vulkan.present_queue);
   return true;
}

bool vulkan_context_create(const vulkan_device_request_t *request)
{
   vulkan_context_destroy();

   /* Everything comes from the frontend's loader. */
   vulkan_symbol_wrapper_init(request->get_proc_address);
   if (!vulkan_symbol_wrapper_load_core_instance_symbols(request->instance))
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to load the functions of the instance");
      return false;
   }
   if (request->surface != VK_NULL_HANDLE &&
         !VULKAN_SYMBOL_WRAPPER_LOAD_INSTANCE_EXTENSION_SYMBOL(request->instance, vkGetPhysicalDeviceSurfaceSupportKHR))
      return false;

   g_vulkan.gpu = request->gpu;
   if (g_vulkan.gpu == VK_NULL_HANDLE)
   {
      uint32_t       count  = 1;
      const VkResult result = vkEnumeratePhysicalDevices(request->instance, &count, &g_vulkan.gpu);
      if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0)
      {
         vulkan_log_failure(result, "vkEnumeratePhysicalDevices");
         g_vulkan.gpu = VK_NULL_HANDLE;
         return false;
      }
   }
   vkGetPhysicalDeviceProperties(g_vulkan.gpu, &g_vulkan.properties);
   vkGetPhysicalDeviceMemoryProperties(g_vulkan.gpu, &g_vulkan.memory);

   if (create_device(request) && create_frames())
      return true;
   vulkan_context_destroy();
   return false;
}

void vulkan_context_destroy(void)
{
   uint32_t i;

   if (g_vulkan.device != VK_NULL_HANDLE)
   {
      vulkan_wait_idle();
      for (i = 0; i < g_vulkan.num_render_passes; i++)
         vkDestroyRenderPass(g_vulkan.device, g_vulkan.render_passes[i].pass, NULL);
      for (i = 0; i < VULKAN_NUM_FRAMES; i++)
      {
         vulkan_frame_t *frame = &g_vulkan.frames[i];
         empty_garbage(frame);
         free(frame->garbage);
         vkDestroyFence(g_vulkan.device, frame->fence, NULL);
         vkDestroyCommandPool(g_vulkan.device, frame->pool, NULL);
      }
   }
   memset(&g_vulkan, 0, sizeof(g_vulkan));
}

uint32_t vulkan_find_memory(uint32_t bits, VkMemoryPropertyFlags wanted)
{
   uint32_t i;
   for (i = 0; i < g_vulkan.memory.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (g_vulkan.memory.memoryTypes[i].propertyFlags & wanted) == wanted)
         return i;
   return VK_MAX_MEMORY_TYPES;
}

/* Render passes */

VkRenderPass vulkan_render_pass(VkFormat color_format, VkFormat depth_format, VkSampleCountFlagBits samples,
      VkAttachmentLoadOp load)
{
   vulkan_render_pass_t   *entry = g_vulkan.render_passes;
   VkAttachmentDescription attachments[2];
   VkAttachmentReference   references[2];
   VkSubpassDescription    subpass;
   VkRenderPassCreateInfo  info;
   uint32_t                count = 0;
   uint32_t                i;

   for (i = 0; i < g_vulkan.num_render_passes; i++, entry++)
      if (entry->color_format == color_format && entry->depth_format == depth_format && entry->samples == samples &&
            entry->load == load)
         return entry->pass;
   if (g_vulkan.num_render_passes == VULKAN_MAX_RENDER_PASSES)
      return VK_NULL_HANDLE;

   memset(attachments, 0, sizeof(attachments));
   memset(&subpass, 0, sizeof(subpass));
   memset(&info, 0, sizeof(info));
   subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
   for (i = 0; i < 2; i++)
   {
      const VkFormat      format = i ? depth_format : color_format;
      const VkImageLayout layout = i ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
         : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      if (format == VK_FORMAT_UNDEFINED)
         continue;
      attachments[count].format         = format;
      attachments[count].samples        = samples;
      attachments[count].loadOp         = load;
      attachments[count].storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
      attachments[count].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      attachments[count].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      attachments[count].initialLayout  = layout;
      attachments[count].finalLayout    = layout;
      references[i].attachment          = count++;
      references[i].layout              = layout;
      if (i)
         subpass.pDepthStencilAttachment = &references[i];
      else
      {
         subpass.colorAttachmentCount = 1;
         subpass.pColorAttachments    = &references[i];
      }
   }
   info.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
   info.attachmentCount = count;
   info.pAttachments    = attachments;
   info.subpassCount    = 1;
   info.pSubpasses      = &subpass;
   if (!vulkan_check(vkCreateRenderPass(g_vulkan.device, &info, NULL, &entry->pass), "vkCreateRenderPass"))
      return VK_NULL_HANDLE;
   entry->color_format = color_format;
   entry->depth_format = depth_format;
   entry->samples      = samples;
   entry->load         = load;
   g_vulkan.num_render_passes++;
   return entry->pass;
}

/* State */

void vulkan_set_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
   VkRect2D scissor;
   scissor.offset.x      = (int32_t)x;
   scissor.offset.y      = (int32_t)y;
   scissor.extent.width  = width;
   scissor.extent.height = height;
   vkCmdSetScissor(g_vulkan.commands, 0, 1, &scissor);
}

void vulkan_set_viewport(int32_t x, int32_t y, uint32_t width, uint32_t height)
{
   VkViewport viewport;
   viewport.x        = (float)x;
   viewport.y        = (float)y;
   viewport.width    = (float)width;
   viewport.height   = (float)height;
   viewport.minDepth = 0.0f;
   viewport.maxDepth = 1.0f;
   vkCmdSetViewport(g_vulkan.commands, 0, 1, &viewport);
}

void vulkan_set_viewport_and_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
   vulkan_set_viewport((int32_t)x, (int32_t)y, width, height);
   vulkan_set_scissor(x, y, width, height);
}

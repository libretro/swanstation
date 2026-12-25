#ifndef SWANSTATION_VULKAN_CONTEXT_H
#define SWANSTATION_VULKAN_CONTEXT_H

#include <stdint.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>
#include <vulkan/vulkan_symbol_wrapper.h>

#ifndef HAVE_VULKAN
#define HAVE_VULKAN
#endif
#include <libretro_vulkan.h>

RETRO_BEGIN_DECLS

/* The device, which the frontend has made, and what is recorded for it:
 * one command buffer is, while the GPU is at the one before. */

#define VULKAN_NUM_FRAMES      2u
#define VULKAN_MAX_RENDER_PASSES 32u

/* Something to destroy when the GPU is done with it; NULL is fine for each. */
typedef struct vulkan_garbage
{
   VkImageView    view;
   VkImage        image;
   VkFramebuffer  framebuffer;
   VkBuffer       buffer;
   VkDeviceMemory memory;
} vulkan_garbage_t;

typedef struct vulkan_frame
{
   VkCommandPool     pool;
   VkCommandBuffer   commands;
   VkFence           fence;
   uint64_t          counter; /* its place among all there were, from 1 on */
   vulkan_garbage_t *garbage;
   uint32_t          garbage_count;
   uint32_t          garbage_capacity;
} vulkan_frame_t;

typedef struct vulkan_render_pass
{
   VkRenderPass          pass;
   VkFormat              color_format; /* VK_FORMAT_UNDEFINED for none, as for the other */
   VkFormat              depth_format;
   VkSampleCountFlagBits samples;
   VkAttachmentLoadOp    load;
} vulkan_render_pass_t;

typedef struct vulkan_context
{
   VkPhysicalDevice                 gpu;
   VkDevice                         device; /* NULL without a context */
   VkQueue                          queue;
   VkQueue                          present_queue; /* NULL without a surface */
   uint32_t                         queue_family;
   uint32_t                         present_queue_family;
   VkPhysicalDeviceProperties       properties;
   VkPhysicalDeviceMemoryProperties memory;
   VkPhysicalDeviceFeatures         features; /* what is enabled */

   /* It is locked for as long as the queue is used, once the display has it. */
   const struct retro_hw_render_interface_vulkan *frontend;

   VkCommandBuffer                  commands; /* what is recorded */
   vulkan_frame_t                   frames[VULKAN_NUM_FRAMES];
   uint32_t                         current;   /* frame */
   uint64_t                         completed; /* the last counter the GPU is known to be done with */

   vulkan_render_pass_t             render_passes[VULKAN_MAX_RENDER_PASSES];
   uint32_t                         num_render_passes;
} vulkan_context_t;

extern vulkan_context_t g_vulkan;

/* What the frontend wants of the device; the wrapper makes it, if there is one. */
typedef struct vulkan_device_request
{
   VkInstance                           instance;
   VkPhysicalDevice                     gpu; /* NULL for the first there is */
   VkSurfaceKHR                         surface;
   PFN_vkGetInstanceProcAddr            get_proc_address;
   const char                         **extensions;
   uint32_t                             num_extensions;
   const char                         **layers;
   uint32_t                             num_layers;
   const VkPhysicalDeviceFeatures      *features;
   retro_vulkan_create_device_wrapper_t wrapper;
   void                                *wrapper_data;
} vulkan_device_request_t;

/* g_vulkan is empty if it does not work. */
bool vulkan_context_create(const vulkan_device_request_t *request);
/* The device stays, it is the frontend's. */
void vulkan_context_destroy(void);

void vulkan_wait_idle(void);
/* Hands over what is recorded and starts anew, with wait only when the GPU is done with all of it. */
void vulkan_submit(bool wait);
/* Until the GPU is done with the command buffer that had this counter, which is not the current one. */
void vulkan_wait_for(uint64_t counter);
#define vulkan_counter() (g_vulkan.frames[g_vulkan.current].counter)

/* Once the GPU is done with what is recorded now. */
void vulkan_destroy_later(const vulkan_garbage_t *garbage);
void vulkan_destroy_now(const vulkan_garbage_t *garbage);

/* The first type of memory in bits with all of wanted; VK_MAX_MEMORY_TYPES if there is none. */
uint32_t vulkan_find_memory(uint32_t bits, VkMemoryPropertyFlags wanted);

/* The same one for the same things. The attachments are in the layout for it before and after. NULL if there cannot
 * be one. */
VkRenderPass vulkan_render_pass(VkFormat color_format, VkFormat depth_format, VkSampleCountFlagBits samples,
      VkAttachmentLoadOp load);

void vulkan_set_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
void vulkan_set_viewport(int32_t x, int32_t y, uint32_t width, uint32_t height);
void vulkan_set_viewport_and_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height);

/* Whether it worked; says so in the log if not. */
#define vulkan_check(result, what) ((result) == VK_SUCCESS || (vulkan_log_failure(result, what), false))
void vulkan_log_failure(VkResult result, const char *what);

RETRO_END_DECLS

#endif

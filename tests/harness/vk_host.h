#ifndef VK_HOST_H
#define VK_HOST_H

/* The Vulkan side of gl_run.c, built with GLR_WITH_VULKAN: an instance and,
 * through the core's negotiation interface, a device for it, and what it needs
 * to hand over its frames. VK_LAYER_KHRONOS_validation is enabled when it is
 * installed, with its checks of barriers, and what it reports counts as an
 * error. So does using the queue without having locked it.
 *
 * GLR_NO_TBO and GLR_NO_DUAL have the device do without large texel buffers and
 * without blending with a second source, GLR_MEMORY has it refuse to allocate
 * more than that many MiB at once, and GLR_NO_VIEWS to make a view of a buffer,
 * which leaves only the software renderer. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "libretro_vulkan.h"

#define VKH_FUNCTIONS(X) \
   X(vkEnumeratePhysicalDevices) X(vkGetDeviceProcAddr) X(vkCreateDevice) X(vkDestroyDevice) X(vkDestroyInstance) \
   X(vkGetPhysicalDeviceMemoryProperties) X(vkDeviceWaitIdle) X(vkQueueWaitIdle) X(vkCreateCommandPool) \
   X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
   X(vkQueueSubmit) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) \
   X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkCmdPipelineBarrier) \
   X(vkCmdCopyImageToBuffer) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceFeatures)
#define VKH_POINTER(name) static PFN_##name vkh_##name;
VKH_FUNCTIONS(VKH_POINTER)

static PFN_vkGetInstanceProcAddr                                          vkh_gipa;
static VkInstance                                                         vkh_instance;
static struct retro_vulkan_context                                        vkh_context;
static struct retro_hw_render_interface_vulkan                            vkh_interface;
static struct retro_vulkan_image                                          vkh_image;
static const struct retro_hw_render_context_negotiation_interface_vulkan *vkh_negotiation;
static unsigned                                                           vkh_errors;
static int                                                                vkh_locked;

static VKAPI_ATTR VkBool32 VKAPI_CALL vkh_debug(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
      VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT *data, void *user)
{
   (void)severity;
   (void)type;
   (void)user;
   if (vkh_errors++ < 8)
      fprintf(stderr, "gl_run: validation: %s\n", data->pMessage);
   return VK_FALSE;
}

static VkDevice vkh_create_device(VkPhysicalDevice gpu, void *opaque, const VkDeviceCreateInfo *info)
{
   VkDevice device = VK_NULL_HANDLE;
   (void)opaque;
   return vkh_vkCreateDevice(gpu, info, NULL, &device) == VK_SUCCESS ? device : VK_NULL_HANDLE;
}

static void vkh_set_image(void *handle, const struct retro_vulkan_image *image, uint32_t num_semaphores,
      const VkSemaphore *semaphores, uint32_t src_queue_family)
{
   (void)handle;
   (void)num_semaphores;
   (void)semaphores;
   (void)src_queue_family;
   vkh_image = *image;
}
static uint32_t vkh_sync_index(void *handle) { (void)handle; return 0; }
static uint32_t vkh_sync_index_mask(void *handle) { (void)handle; return 1; }
static void vkh_set_command_buffers(void *handle, uint32_t num, const VkCommandBuffer *cmd) { (void)handle; (void)num; (void)cmd; }
static void vkh_nothing(void *handle) { (void)handle; }

static void vkh_check_lock(int locked, const char *what)
{
   if (vkh_locked != locked && vkh_errors++ < 8)
      fprintf(stderr, "gl_run: %s while the queue is %slocked\n", what, vkh_locked ? "" : "not ");
}
static void vkh_lock_queue(void *handle)
{
   (void)handle;
   vkh_check_lock(0, "lock_queue");
   vkh_locked = 1;
}
static void vkh_unlock_queue(void *handle)
{
   (void)handle;
   vkh_check_lock(1, "unlock_queue");
   vkh_locked = 0;
}

/* What the core gets of these, so it is seen to have the queue to itself. */
static VKAPI_ATTR VkResult VKAPI_CALL vkh_core_submit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits,
      VkFence fence)
{
   vkh_check_lock(1, "vkQueueSubmit");
   return vkh_vkQueueSubmit(queue, count, submits, fence);
}
static VKAPI_ATTR VkResult VKAPI_CALL vkh_core_wait_idle(VkDevice device)
{
   vkh_check_lock(1, "vkDeviceWaitIdle");
   return vkh_vkDeviceWaitIdle(device);
}
static VKAPI_ATTR void VKAPI_CALL vkh_core_properties(VkPhysicalDevice gpu, VkPhysicalDeviceProperties *properties)
{
   vkh_vkGetPhysicalDeviceProperties(gpu, properties);
   if (getenv("GLR_NO_TBO"))
      properties->limits.maxTexelBufferElements = 65536;
}
static VKAPI_ATTR void VKAPI_CALL vkh_core_features(VkPhysicalDevice gpu, VkPhysicalDeviceFeatures *features)
{
   vkh_vkGetPhysicalDeviceFeatures(gpu, features);
   if (getenv("GLR_NO_DUAL"))
      features->dualSrcBlend = VK_FALSE;
}
static VKAPI_ATTR VkResult VKAPI_CALL vkh_core_allocate(VkDevice device, const VkMemoryAllocateInfo *info,
      const VkAllocationCallbacks *callbacks, VkDeviceMemory *memory)
{
   if (info->allocationSize > (VkDeviceSize)atoi(getenv("GLR_MEMORY")) << 20)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   return vkh_vkAllocateMemory(device, info, callbacks, memory);
}
static VKAPI_ATTR VkResult VKAPI_CALL vkh_core_no_view(VkDevice device, const VkBufferViewCreateInfo *info,
      const VkAllocationCallbacks *callbacks, VkBufferView *view)
{
   (void)device;
   (void)info;
   (void)callbacks;
   (void)view;
   return VK_ERROR_OUT_OF_HOST_MEMORY;
}
static PFN_vkVoidFunction vkh_core_function(const char *name, PFN_vkVoidFunction function)
{
   if (!strcmp(name, "vkGetPhysicalDeviceProperties"))
      return (PFN_vkVoidFunction)vkh_core_properties;
   if (!strcmp(name, "vkGetPhysicalDeviceFeatures"))
      return (PFN_vkVoidFunction)vkh_core_features;
   if (!strcmp(name, "vkAllocateMemory") && getenv("GLR_MEMORY"))
      return (PFN_vkVoidFunction)vkh_core_allocate;
   if (!strcmp(name, "vkCreateBufferView") && getenv("GLR_NO_VIEWS"))
      return (PFN_vkVoidFunction)vkh_core_no_view;
   if (!strcmp(name, "vkQueueSubmit"))
      return (PFN_vkVoidFunction)vkh_core_submit;
   if (!strcmp(name, "vkDeviceWaitIdle"))
      return (PFN_vkVoidFunction)vkh_core_wait_idle;
   return function;
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkh_core_gdpa(VkDevice device, const char *name)
{
   return vkh_core_function(name, vkh_vkGetDeviceProcAddr(device, name));
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkh_core_gipa(VkInstance instance, const char *name)
{
   if (!strcmp(name, "vkGetDeviceProcAddr"))
      return (PFN_vkVoidFunction)vkh_core_gdpa;
   return vkh_core_function(name, vkh_gipa(instance, name));
}
static void vkh_set_signal_semaphore(void *handle, VkSemaphore semaphore) { (void)handle; (void)semaphore; }

static int vkh_make_instance(void)
{
   static const char *const layer = "VK_LAYER_KHRONOS_validation";
   static const VkValidationFeatureEnableEXT barriers = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
   PFN_vkEnumerateInstanceLayerProperties enumerate_layers;
   PFN_vkCreateInstance                   create_instance;
   VkDebugUtilsMessengerCreateInfoEXT     debug;
   VkInstanceCreateInfo                   info;
   VkLayerProperties                      layers[64];
   VkApplicationInfo                      app;
   VkValidationFeaturesEXT                features;
   VkDebugUtilsMessengerEXT               messenger;
   const char                            *extensions[3];
   uint32_t                               num_layers = 64, i;
   void                                  *library    = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);

   if (!library || !(vkh_gipa = (PFN_vkGetInstanceProcAddr)dlsym(library, "vkGetInstanceProcAddr")))
      return 0;
   enumerate_layers = (PFN_vkEnumerateInstanceLayerProperties)vkh_gipa(NULL, "vkEnumerateInstanceLayerProperties");
   create_instance  = (PFN_vkCreateInstance)vkh_gipa(NULL, "vkCreateInstance");

   memset(&app, 0, sizeof(app));
   memset(&info, 0, sizeof(info));
   memset(&debug, 0, sizeof(debug));
   memset(&features, 0, sizeof(features));
   features.sType                         = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
   features.enabledValidationFeatureCount = 1;
   features.pEnabledValidationFeatures    = &barriers;
   app.sType                    = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   app.apiVersion               = VK_API_VERSION_1_1;
   extensions[0]                = "VK_KHR_surface";
   extensions[1]                = "VK_EXT_debug_utils";
   extensions[2]                = "VK_EXT_validation_features";
   info.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   info.pApplicationInfo        = &app;
   info.enabledExtensionCount   = 1;
   info.ppEnabledExtensionNames = extensions;
   debug.sType                  = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
   debug.messageSeverity        = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
   debug.messageType            = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
   debug.pfnUserCallback        = vkh_debug;
   if (!getenv("GLR_NO_VALIDATION") && enumerate_layers(&num_layers, layers) >= 0)
      for (i = 0; i < num_layers; i++)
         if (!strcmp(layers[i].layerName, layer))
         {
            info.enabledLayerCount     = 1;
            info.ppEnabledLayerNames   = &layer;
            info.enabledExtensionCount = 3;
            info.pNext                 = &features;
         }
   if (create_instance(&info, NULL, &vkh_instance) != VK_SUCCESS)
      return 0;
#define VKH_LOAD(name) if (!(vkh_##name = (PFN_##name)vkh_gipa(vkh_instance, #name))) return 0;
   VKH_FUNCTIONS(VKH_LOAD)
   if (info.enabledLayerCount)
      ((PFN_vkCreateDebugUtilsMessengerEXT)vkh_gipa(vkh_instance, "vkCreateDebugUtilsMessengerEXT"))(vkh_instance,
            &debug, NULL, &messenger);
   return 1;
}

/* The device is the core's to make, each time there is a new context. */
static int vkh_make_context(void)
{
   VkPhysicalDevice gpu;
   uint32_t         count = 1;

   if (!vkh_instance && !vkh_make_instance())
      return 0;
   memset(&vkh_context, 0, sizeof(vkh_context));
   memset(&vkh_image, 0, sizeof(vkh_image));
   if (vkh_vkEnumeratePhysicalDevices(vkh_instance, &count, &gpu) < 0 || !count || !vkh_negotiation
         || !vkh_negotiation->create_device2(&vkh_context, vkh_instance, gpu, VK_NULL_HANDLE, vkh_core_gipa,
            vkh_create_device, NULL))
      return 0;
   vkh_interface.interface_type         = RETRO_HW_RENDER_INTERFACE_VULKAN;
   vkh_interface.interface_version      = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
   vkh_interface.instance               = vkh_instance;
   vkh_interface.gpu                    = vkh_context.gpu;
   vkh_interface.device                 = vkh_context.device;
   vkh_interface.get_device_proc_addr   = vkh_core_gdpa;
   vkh_interface.get_instance_proc_addr = vkh_core_gipa;
   vkh_interface.queue                  = vkh_context.queue;
   vkh_interface.queue_index            = vkh_context.queue_family_index;
   vkh_interface.set_image              = vkh_set_image;
   vkh_interface.get_sync_index         = vkh_sync_index;
   vkh_interface.get_sync_index_mask    = vkh_sync_index_mask;
   vkh_interface.set_command_buffers    = vkh_set_command_buffers;
   vkh_interface.wait_sync_index        = vkh_nothing;
   vkh_interface.lock_queue             = vkh_lock_queue;
   vkh_interface.unlock_queue           = vkh_unlock_queue;
   vkh_interface.set_signal_semaphore   = vkh_set_signal_semaphore;
   return 1;
}

static void vkh_destroy_context(void)
{
   vkh_vkDeviceWaitIdle(vkh_context.device);
   vkh_vkDestroyDevice(vkh_context.device, NULL);
}

static void vkh_barrier(VkCommandBuffer cmd, VkImageLayout from, VkImageLayout to)
{
   VkImageMemoryBarrier barrier;
   memset(&barrier, 0, sizeof(barrier));
   barrier.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.srcAccessMask       = VK_ACCESS_MEMORY_WRITE_BIT;
   barrier.dstAccessMask       = VK_ACCESS_MEMORY_READ_BIT;
   barrier.oldLayout           = from;
   barrier.newLayout           = to;
   barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.image               = vkh_image.create_info.image;
   barrier.subresourceRange    = vkh_image.create_info.subresourceRange;
   vkh_vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL,
         0, NULL, 1, &barrier);
}

/* The last frame, with the lowest line first as OpenGL has it */
static void vkh_read_picture(unsigned width, unsigned height, unsigned char *pixels)
{
   VkDevice                         device = vkh_context.device;
   VkPhysicalDeviceMemoryProperties memory;
   VkCommandPoolCreateInfo          pool_info;
   VkCommandBufferAllocateInfo      cmd_info;
   VkCommandBufferBeginInfo         begin;
   VkBufferCreateInfo               buffer_info;
   VkMemoryAllocateInfo             alloc;
   VkMemoryRequirements             needs;
   VkBufferImageCopy                region;
   VkSubmitInfo                     submit;
   VkCommandPool                    pool;
   VkCommandBuffer                  cmd;
   VkDeviceMemory                   mem;
   VkBuffer                         buffer;
   const VkMemoryPropertyFlags      wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
   void                            *mapped = NULL;
   unsigned                         y;

   memset(&pool_info, 0, sizeof(pool_info));
   memset(&cmd_info, 0, sizeof(cmd_info));
   memset(&begin, 0, sizeof(begin));
   memset(&buffer_info, 0, sizeof(buffer_info));
   memset(&alloc, 0, sizeof(alloc));
   memset(&region, 0, sizeof(region));
   memset(&submit, 0, sizeof(submit));

   buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   buffer_info.size  = (VkDeviceSize)width * height * 4;
   buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   vkh_vkCreateBuffer(device, &buffer_info, NULL, &buffer);
   vkh_vkGetBufferMemoryRequirements(device, buffer, &needs);
   vkh_vkGetPhysicalDeviceMemoryProperties(vkh_context.gpu, &memory);
   alloc.sType          = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.allocationSize = needs.size;
   while (!(needs.memoryTypeBits & (1u << alloc.memoryTypeIndex))
         || (memory.memoryTypes[alloc.memoryTypeIndex].propertyFlags & wanted) != wanted)
      alloc.memoryTypeIndex++;
   vkh_vkAllocateMemory(device, &alloc, NULL, &mem);
   vkh_vkBindBufferMemory(device, buffer, mem, 0);

   pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.queueFamilyIndex = vkh_context.queue_family_index;
   vkh_vkCreateCommandPool(device, &pool_info, NULL, &pool);
   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.commandPool        = pool;
   cmd_info.commandBufferCount = 1;
   vkh_vkAllocateCommandBuffers(device, &cmd_info, &cmd);
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   vkh_vkBeginCommandBuffer(cmd, &begin);
   vkh_barrier(cmd, vkh_image.image_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.layerCount = 1;
   region.imageExtent.width           = width;
   region.imageExtent.height          = height;
   region.imageExtent.depth           = 1;
   vkh_vkCmdCopyImageToBuffer(cmd, vkh_image.create_info.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1,
         &region);
   vkh_barrier(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vkh_image.image_layout);
   vkh_vkEndCommandBuffer(cmd);
   submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers    = &cmd;
   vkh_vkQueueSubmit(vkh_context.queue, 1, &submit, VK_NULL_HANDLE);
   vkh_vkQueueWaitIdle(vkh_context.queue);

   vkh_vkMapMemory(device, mem, 0, VK_WHOLE_SIZE, 0, &mapped);
   for (y = 0; y < height; y++)
      memcpy(pixels + (size_t)y * width * 4, (const unsigned char*)mapped + (size_t)(height - 1 - y) * width * 4,
            (size_t)width * 4);
   vkh_vkUnmapMemory(device, mem);
   vkh_vkDestroyCommandPool(device, pool, NULL);
   vkh_vkDestroyBuffer(device, buffer, NULL);
   vkh_vkFreeMemory(device, mem, NULL);
}

static unsigned vkh_take_error(void)
{
   const unsigned errors = vkh_errors;
   vkh_errors = 0;
   return errors;
}

#endif

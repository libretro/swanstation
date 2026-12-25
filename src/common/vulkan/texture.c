#include "texture.h"

#include <string.h>

#define ASPECT_OF(texture) \
   ((VkImageAspectFlags)(((texture)->format == VK_FORMAT_D32_SFLOAT) ? VK_IMAGE_ASPECT_DEPTH_BIT \
      : VK_IMAGE_ASPECT_COLOR_BIT))

bool vulkan_texture_create(vulkan_texture_t *texture, uint32_t width, uint32_t height, uint32_t levels,
      uint32_t samples, VkFormat format, VkImageUsageFlags usage)
{
   vulkan_texture_t      made;
   VkImageCreateInfo     info;
   VkImageViewCreateInfo view;
   VkMemoryRequirements  needs;
   VkMemoryAllocateInfo  allocation;

   memset(&made, 0, sizeof(made));
   memset(&info, 0, sizeof(info));
   memset(&view, 0, sizeof(view));
   memset(&allocation, 0, sizeof(allocation));
   made.format        = format;
   made.layout        = VK_IMAGE_LAYOUT_UNDEFINED;
   made.samples       = (VkSampleCountFlagBits)samples;
   made.width         = width;
   made.height        = height;
   made.levels        = levels;
   info.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   info.imageType     = VK_IMAGE_TYPE_2D;
   info.format        = format;
   info.extent.width  = width;
   info.extent.height = height;
   info.extent.depth  = 1;
   info.mipLevels     = levels;
   info.arrayLayers   = 1;
   info.samples       = made.samples;
   info.tiling        = VK_IMAGE_TILING_OPTIMAL;
   info.usage         = usage;
   info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
   info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   if (!vulkan_check(vkCreateImage(g_vulkan.device, &info, NULL, &made.image), "vkCreateImage"))
      return false;

   vkGetImageMemoryRequirements(g_vulkan.device, made.image, &needs);
   allocation.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   allocation.allocationSize  = needs.size;
   allocation.memoryTypeIndex = vulkan_find_memory(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (allocation.memoryTypeIndex == VK_MAX_MEMORY_TYPES)
      allocation.memoryTypeIndex = vulkan_find_memory(needs.memoryTypeBits, 0);

   view.sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view.image                       = made.image;
   view.viewType                    = VK_IMAGE_VIEW_TYPE_2D;
   view.format                      = format;
   view.subresourceRange.aspectMask = ASPECT_OF(&made);
   view.subresourceRange.levelCount = levels;
   view.subresourceRange.layerCount = 1;
   if (     !vulkan_check(vkAllocateMemory(g_vulkan.device, &allocation, NULL, &made.memory), "vkAllocateMemory")
         || !vulkan_check(vkBindImageMemory(g_vulkan.device, made.image, made.memory, 0), "vkBindImageMemory")
         || !vulkan_check(vkCreateImageView(g_vulkan.device, &view, NULL, &made.view), "vkCreateImageView"))
   {
      vulkan_texture_destroy(&made, false);
      return false;
   }

   vulkan_texture_destroy(texture, true);
   *texture = made;
   return true;
}

void vulkan_texture_destroy(vulkan_texture_t *texture, bool in_use)
{
   vulkan_garbage_t garbage;

   if (texture->image == VK_NULL_HANDLE)
      return;
   memset(&garbage, 0, sizeof(garbage));
   garbage.view        = texture->view;
   garbage.image       = texture->image;
   garbage.framebuffer = texture->framebuffer;
   garbage.memory      = texture->memory;
   if (in_use)
      vulkan_destroy_later(&garbage);
   else
      vulkan_destroy_now(&garbage);
   memset(texture, 0, sizeof(*texture));
}

bool vulkan_texture_create_framebuffer(vulkan_texture_t *texture, VkRenderPass pass, const vulkan_texture_t *depth)
{
   VkFramebufferCreateInfo info;
   VkImageView             views[2];

   if (pass == VK_NULL_HANDLE)
      return false;
   views[0] = texture->view;
   if (depth)
      views[1] = depth->view;
   memset(&info, 0, sizeof(info));
   info.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   info.renderPass      = pass;
   info.attachmentCount = depth ? 2u : 1u;
   info.pAttachments    = views;
   info.width           = texture->width;
   info.height          = texture->height;
   info.layers          = 1;
   return vulkan_check(vkCreateFramebuffer(g_vulkan.device, &info, NULL, &texture->framebuffer),
         "vkCreateFramebuffer");
}

/* Which stages do something with an image in a layout, and what that is. */
static VkPipelineStageFlags find_use(VkImageLayout layout, VkAccessFlags *access)
{
   switch (layout)
   {
      case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
         *access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
         return VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
         *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
         return VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
         *access = VK_ACCESS_SHADER_READ_BIT;
         return VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
         *access = VK_ACCESS_TRANSFER_READ_BIT;
         return VK_PIPELINE_STAGE_TRANSFER_BIT;
      case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
         *access = VK_ACCESS_TRANSFER_WRITE_BIT;
         return VK_PIPELINE_STAGE_TRANSFER_BIT;
      case VK_IMAGE_LAYOUT_GENERAL:
         *access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
         return VK_PIPELINE_STAGE_TRANSFER_BIT;
      default: /* new, so there is nothing to wait for */
         *access = 0;
         return VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
   }
}

void vulkan_texture_transition_levels(const vulkan_texture_t *texture, uint32_t level, uint32_t count,
      VkImageLayout from, VkImageLayout to)
{
   VkImageMemoryBarrier barrier;
   VkPipelineStageFlags before, after;

   memset(&barrier, 0, sizeof(barrier));
   before = find_use(from, &barrier.srcAccessMask);
   after  = find_use(to, &barrier.dstAccessMask);
   barrier.sType                         = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.oldLayout                     = from;
   barrier.newLayout                     = to;
   barrier.srcQueueFamilyIndex           = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex           = VK_QUEUE_FAMILY_IGNORED;
   barrier.image                         = texture->image;
   barrier.subresourceRange.aspectMask   = ASPECT_OF(texture);
   barrier.subresourceRange.baseMipLevel = level;
   barrier.subresourceRange.levelCount   = count;
   barrier.subresourceRange.layerCount   = 1;
   vkCmdPipelineBarrier(g_vulkan.commands, before, after, 0, 0, NULL, 0, NULL, 1, &barrier);
}

void vulkan_texture_transition(vulkan_texture_t *texture, VkImageLayout layout)
{
   if (texture->layout == layout)
      return;
   vulkan_texture_transition_levels(texture, 0, texture->levels, texture->layout, layout);
   texture->layout = layout;
}

void vulkan_texture_clear(vulkan_texture_t *texture, const VkClearColorValue *color)
{
   static const VkImageSubresourceRange whole = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
   vulkan_texture_transition(texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vkCmdClearColorImage(g_vulkan.commands, texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, color, 1, &whole);
}

void vulkan_texture_upload(vulkan_texture_t *texture, VkBuffer buffer, uint32_t offset, uint32_t width,
      uint32_t height)
{
   VkBufferImageCopy region;

   memset(&region, 0, sizeof(region));
   region.bufferOffset                = offset;
   region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.layerCount = 1;
   region.imageExtent.width           = width;
   region.imageExtent.height          = height;
   region.imageExtent.depth           = 1;
   vulkan_texture_transition(texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vkCmdCopyBufferToImage(g_vulkan.commands, buffer, texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
         &region);
}

void vulkan_texture_copy(const vulkan_texture_t *from, uint32_t from_x, uint32_t from_y, const vulkan_texture_t *to,
      uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
   VkImageCopy region;

   memset(&region, 0, sizeof(region));
   region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.srcSubresource.layerCount = 1;
   region.srcOffset.x               = (int32_t)from_x;
   region.srcOffset.y               = (int32_t)from_y;
   region.dstSubresource            = region.srcSubresource;
   region.dstOffset.x               = (int32_t)x;
   region.dstOffset.y               = (int32_t)y;
   region.extent.width              = width;
   region.extent.height             = height;
   region.extent.depth              = 1;
   vkCmdCopyImage(g_vulkan.commands, from->image, from->layout, to->image, to->layout, 1, &region);
}

#ifndef SWANSTATION_VULKAN_TEXTURE_H
#define SWANSTATION_VULKAN_TEXTURE_H

#include "context.h"

RETRO_BEGIN_DECLS

typedef struct vulkan_texture
{
   VkImage               image; /* NULL for none */
   VkImageView           view;  /* of all of it */
   VkDeviceMemory        memory;
   VkFramebuffer         framebuffer; /* of level 0, or NULL */
   VkFormat              format;
   VkImageLayout         layout; /* once what is recorded is done */
   VkSampleCountFlagBits samples;
   uint32_t              width;
   uint32_t              height;
   uint32_t              levels;
} vulkan_texture_t;

/* In place of what there was, only if it works. There is nothing in it yet. */
bool vulkan_texture_create(vulkan_texture_t *texture, uint32_t width, uint32_t height, uint32_t levels,
      uint32_t samples, VkFormat format, VkImageUsageFlags usage);
/* None is fine. in_use: what was recorded has something to do with it still. */
void vulkan_texture_destroy(vulkan_texture_t *texture, bool in_use);
/* To draw to it; depth is another one to go with it, or NULL. */
bool vulkan_texture_create_framebuffer(vulkan_texture_t *texture, VkRenderPass pass, const vulkan_texture_t *depth);

/* What comes next with it as layout has it waits for what was done with it before. The general layout is for copies
 * within a texture. */
void vulkan_texture_transition(vulkan_texture_t *texture, VkImageLayout layout);
/* The same for some of the levels, which the texture knows nothing of. */
void vulkan_texture_transition_levels(const vulkan_texture_t *texture, uint32_t level, uint32_t count,
      VkImageLayout from, VkImageLayout to);

/* All of it, which has just the one level, as in a render pass; it is in the layout for a copy to it after that. */
void vulkan_texture_clear(vulkan_texture_t *texture, const VkClearColorValue *color);
/* Pixels without gaps from offset on in a buffer, to the top left. It is in the layout for a copy to it after
 * that. */
void vulkan_texture_upload(vulkan_texture_t *texture, VkBuffer buffer, uint32_t offset, uint32_t width,
      uint32_t height);
/* An area of one to the same size in another of as many samples, both in the layout for it */
void vulkan_texture_copy(const vulkan_texture_t *from, uint32_t from_x, uint32_t from_y, const vulkan_texture_t *to,
      uint32_t x, uint32_t y, uint32_t width, uint32_t height);

RETRO_END_DECLS

#endif

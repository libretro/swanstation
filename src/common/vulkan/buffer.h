#ifndef SWANSTATION_VULKAN_BUFFER_H
#define SWANSTATION_VULKAN_BUFFER_H

#include "context.h"

RETRO_BEGIN_DECLS

/* Memory that both the CPU and the GPU see */
typedef struct vulkan_buffer
{
   VkBuffer       buffer; /* NULL for none */
   VkDeviceMemory memory;
   uint8_t       *data;
   uint32_t       size;
   bool           coherent;
} vulkan_buffer_t;

/* In place of what there was, only if it works. One to read back from is cached where that is possible. */
bool vulkan_buffer_create(vulkan_buffer_t *buffer, uint32_t size, VkBufferUsageFlags usage, bool readback);
/* None is fine. in_use: what was recorded has something to do with it still. */
void vulkan_buffer_destroy(vulkan_buffer_t *buffer, bool in_use);
/* Ahead of reading what the GPU, which is done, put there. */
void vulkan_buffer_invalidate(const vulkan_buffer_t *buffer);

/* Data that is written once and used by the commands recorded next, going around in a buffer. What the two command
 * buffers use lies one after the other: the older's from oldest on, the current one's from newest on, up to where it
 * is written next. */
typedef struct vulkan_stream
{
   vulkan_buffer_t base;
   uint32_t        position;
   uint32_t        oldest;
   uint32_t        newest;
   uint64_t        counter; /* of the command buffer from newest on */
} vulkan_stream_t;

bool vulkan_stream_create(vulkan_stream_t *stream, uint32_t size, VkBufferUsageFlags usage);
#define vulkan_stream_destroy(stream) vulkan_buffer_destroy(&(stream)->base, false)
/* Room for at least size bytes, at position, which is then a multiple of alignment. NULL if what is recorded now
 * uses too much of it, and has to be submitted first. */
uint8_t *vulkan_stream_reserve(vulkan_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space);
#define vulkan_stream_commit(stream, used) ((void)((stream)->position += (used)))

RETRO_END_DECLS

#endif

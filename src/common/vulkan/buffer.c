#include "buffer.h"

#include <string.h>

/* The specification has a type of memory with both of these for every buffer. */
#define UPLOAD_MEMORY (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)

static uint32_t find_memory(uint32_t bits, bool readback, bool *coherent)
{
   *coherent = true;
   if (readback)
   {
      /* Being cached matters more than being coherent. */
      uint32_t type = vulkan_find_memory(bits, UPLOAD_MEMORY | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
      if (type != VK_MAX_MEMORY_TYPES)
         return type;
      type = vulkan_find_memory(bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
      if (type != VK_MAX_MEMORY_TYPES)
      {
         *coherent = false;
         return type;
      }
   }
   return vulkan_find_memory(bits, UPLOAD_MEMORY);
}

bool vulkan_buffer_create(vulkan_buffer_t *buffer, uint32_t size, VkBufferUsageFlags usage, bool readback)
{
   vulkan_buffer_t      made;
   VkBufferCreateInfo   info;
   VkMemoryRequirements needs;
   VkMemoryAllocateInfo allocation;
   void                *data;

   memset(&made, 0, sizeof(made));
   memset(&info, 0, sizeof(info));
   memset(&allocation, 0, sizeof(allocation));
   made.size        = size;
   info.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.size        = size;
   info.usage       = usage;
   info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   if (!vulkan_check(vkCreateBuffer(g_vulkan.device, &info, NULL, &made.buffer), "vkCreateBuffer"))
      return false;

   vkGetBufferMemoryRequirements(g_vulkan.device, made.buffer, &needs);
   allocation.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   allocation.allocationSize  = needs.size;
   allocation.memoryTypeIndex = find_memory(needs.memoryTypeBits, readback, &made.coherent);
   if (     !vulkan_check(vkAllocateMemory(g_vulkan.device, &allocation, NULL, &made.memory), "vkAllocateMemory")
         || !vulkan_check(vkBindBufferMemory(g_vulkan.device, made.buffer, made.memory, 0), "vkBindBufferMemory")
         || !vulkan_check(vkMapMemory(g_vulkan.device, made.memory, 0, VK_WHOLE_SIZE, 0, &data), "vkMapMemory"))
   {
      vulkan_buffer_destroy(&made, false);
      return false;
   }
   made.data = (uint8_t*)data;

   vulkan_buffer_destroy(buffer, true);
   *buffer = made;
   return true;
}

void vulkan_buffer_destroy(vulkan_buffer_t *buffer, bool in_use)
{
   vulkan_garbage_t garbage;

   if (buffer->buffer == VK_NULL_HANDLE)
      return;
   memset(&garbage, 0, sizeof(garbage));
   garbage.buffer = buffer->buffer;
   garbage.memory = buffer->memory; /* which unmaps it, too */
   if (in_use)
      vulkan_destroy_later(&garbage);
   else
      vulkan_destroy_now(&garbage);
   memset(buffer, 0, sizeof(*buffer));
}

void vulkan_buffer_invalidate(const vulkan_buffer_t *buffer)
{
   VkMappedMemoryRange range;

   if (buffer->coherent)
      return;
   range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
   range.pNext  = NULL;
   range.memory = buffer->memory;
   range.offset = 0;
   range.size   = VK_WHOLE_SIZE;
   vkInvalidateMappedMemoryRanges(g_vulkan.device, 1, &range);
}

/* Streams */

bool vulkan_stream_create(vulkan_stream_t *stream, uint32_t size, VkBufferUsageFlags usage)
{
   if (!vulkan_buffer_create(&stream->base, size, usage, false))
      return false;
   stream->position = 0;
   stream->oldest   = 0;
   stream->newest   = 0;
   stream->counter  = vulkan_counter();
   return true;
}

/* Places size bytes before what is in use still. */
static bool place(vulkan_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space)
{
   uint32_t start, end;

   /* Nothing is. */
   if (stream->position == stream->oldest)
   {
      stream->position = 0;
      stream->oldest   = 0;
      stream->newest   = 0;
   }
   start = ((stream->position + alignment - 1u) / alignment) * alignment;
   end   = stream->base.size;
   if (stream->position < stream->oldest)
      end = stream->oldest - 1u;
   else if (start > end || end - start < size)
   {
      start = 0;
      end   = stream->oldest ? (stream->oldest - 1u) : 0;
   }
   if (start > end || end - start < size)
      return false;
   stream->position = start;
   *space           = end - start;
   return true;
}

uint8_t *vulkan_stream_reserve(vulkan_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space)
{
   const uint64_t counter = vulkan_counter();

   if (stream->counter != counter)
   {
      /* What is from newest on is the older one's now, if it is not from before that. */
      stream->oldest  = (stream->counter == counter - 1u) ? stream->newest : stream->position;
      stream->newest  = stream->position;
      stream->counter = counter;
   }
   if (g_vulkan.completed >= counter - 1u)
      stream->oldest = stream->newest;

   if (!place(stream, size, alignment, space))
   {
      if (stream->oldest == stream->newest)
         return NULL;
      vulkan_wait_for(counter - 1u);
      stream->oldest = stream->newest;
      if (!place(stream, size, alignment, space))
         return NULL;
   }
   return stream->base.data + stream->position;
}

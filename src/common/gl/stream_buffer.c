#include "stream_buffer.h"

#include <stdlib.h>
#include <string.h>

static bool create_persistent(gl_stream_buffer_t *buffer)
{
   const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;

   if (!gl_caps.version_4_4 && !gl_caps.ARB_buffer_storage && !gl_caps.EXT_buffer_storage)
      return false;
   if (gl_caps.version_4_4 || gl_caps.ARB_buffer_storage)
      glBufferStorage(buffer->target, (GLsizeiptr)buffer->size, NULL, flags);
   else
      glBufferStorageEXT(buffer->target, (GLsizeiptr)buffer->size, NULL, flags);
   if (glGetError() != GL_NO_ERROR)
      return false;
   buffer->memory = (uint8_t*)glMapBufferRange(buffer->target, 0, (GLsizeiptr)buffer->size, flags);
   return buffer->memory != NULL;
}

bool gl_stream_buffer_create(gl_stream_buffer_t *buffer, GLenum target, uint32_t size)
{
   memset(buffer, 0, sizeof(*buffer));
   buffer->target = target;
   buffer->size   = size;

   glGetError();
   glGenBuffers(1, &buffer->id);
   glBindBuffer(target, buffer->id);
   if (create_persistent(buffer))
   {
      buffer->persistent  = true;
      buffer->block_size  = (size + GL_STREAM_BUFFER_BLOCKS - 1u) / GL_STREAM_BUFFER_BLOCKS;
      buffer->free_blocks = GL_STREAM_BUFFER_BLOCKS;
      return true;
   }

   /* The storage of the first cannot be another one. */
   glDeleteBuffers(1, &buffer->id);
   glGenBuffers(1, &buffer->id);
   glBindBuffer(target, buffer->id);
   glBufferData(target, (GLsizeiptr)size, NULL, GL_STREAM_DRAW);
   if (glGetError() == GL_NO_ERROR && (buffer->memory = (uint8_t*)malloc(size)))
      return true;
   gl_stream_buffer_destroy(buffer);
   return false;
}

void gl_stream_buffer_destroy(gl_stream_buffer_t *buffer)
{
   uint32_t i;
   for (i = 0; i < GL_STREAM_BUFFER_BLOCKS; i++)
      if (buffer->fences[i])
         glDeleteSync(buffer->fences[i]);
   if (!buffer->persistent)
      free(buffer->memory);
   /* That unmaps it, too. */
   if (buffer->id)
      glDeleteBuffers(1, &buffer->id);
   memset(buffer, 0, sizeof(*buffer));
}

static void add_fences(gl_stream_buffer_t *buffer, uint32_t position)
{
   const uint32_t end = position / buffer->block_size;
   for (; buffer->fenced_blocks < end; buffer->fenced_blocks++)
   {
      /* From the last time, if this block was left out this time. */
      if (buffer->fences[buffer->fenced_blocks])
         glDeleteSync(buffer->fences[buffer->fenced_blocks]);
      buffer->fences[buffer->fenced_blocks] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   }
}

static void wait_for_blocks(gl_stream_buffer_t *buffer, uint32_t position)
{
   uint32_t end = position / buffer->block_size + 1u;
   if (end > GL_STREAM_BUFFER_BLOCKS)
      end = GL_STREAM_BUFFER_BLOCKS;
   for (; buffer->free_blocks < end; buffer->free_blocks++)
   {
      GLsync *fence = &buffer->fences[buffer->free_blocks];
      glClientWaitSync(*fence, GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
      glDeleteSync(*fence);
      *fence = NULL;
   }
}

void *gl_stream_buffer_map(gl_stream_buffer_t *buffer, uint32_t alignment, uint32_t size, uint32_t *offset)
{
   if (!buffer->persistent)
   {
      *offset = 0;
      return buffer->memory;
   }

   buffer->position = (buffer->position + alignment - 1u) / alignment * alignment;
   add_fences(buffer, buffer->position);
   if (buffer->position + size > buffer->size)
   {
      /* Around, with nothing free any more. */
      add_fences(buffer, buffer->size);
      buffer->position      = 0;
      buffer->fenced_blocks = 0;
      buffer->free_blocks   = 0;
   }
   wait_for_blocks(buffer, buffer->position + size);
   *offset = buffer->position;
   return buffer->memory + buffer->position;
}

void gl_stream_buffer_unmap(gl_stream_buffer_t *buffer, uint32_t used)
{
   if (buffer->persistent)
   {
      buffer->position += used;
      return;
   }
   if (used == 0)
      return;
   glBindBuffer(buffer->target, buffer->id);
   glBufferData(buffer->target, (GLsizeiptr)used, buffer->memory, GL_STREAM_DRAW);
}

#ifndef SWANSTATION_GL_STREAM_BUFFER_H
#define SWANSTATION_GL_STREAM_BUFFER_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "loader.h"

RETRO_BEGIN_DECLS

#define GL_STREAM_BUFFER_BLOCKS 16u

/* Data that is written once and used by the next few commands. Where the
 * driver has buffers that stay mapped, it is written where the GPU reads it,
 * going around, with a fence for each block of it. Elsewhere, it goes to
 * memory first and then to a new buffer each time. */
typedef struct gl_stream_buffer
{
   GLenum   target;
   GLuint   id;
   uint32_t size;
   uint8_t *memory;
   bool     persistent;

   /* While it stays mapped: how far it is written, and the blocks. Those
    * before the first have a fence from this time around, or will get one;
    * those before the second are no longer in use from the last time. */
   uint32_t position;
   uint32_t block_size;
   uint32_t fenced_blocks;
   uint32_t free_blocks;
   GLsync   fences[GL_STREAM_BUFFER_BLOCKS];
} gl_stream_buffer_t;

bool gl_stream_buffer_create(gl_stream_buffer_t *buffer, GLenum target, uint32_t size);
void gl_stream_buffer_destroy(gl_stream_buffer_t *buffer);
/* At least size bytes, not more than the buffer has, at a multiple of alignment; offset is where that is in the
 * buffer. */
void *gl_stream_buffer_map(gl_stream_buffer_t *buffer, uint32_t alignment, uint32_t size, uint32_t *offset);
/* How many bytes there really are. */
#define GL_STREAM_BUFFER_SPACE(buffer) \
   ((buffer).persistent ? ((buffer).free_blocks * (buffer).block_size - (buffer).position) : (buffer).size)
/* The buffer is bound after it only if it is not one that stays mapped. */
void gl_stream_buffer_unmap(gl_stream_buffer_t *buffer, uint32_t used);

RETRO_END_DECLS

#endif

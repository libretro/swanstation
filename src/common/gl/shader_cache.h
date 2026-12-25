#ifndef SWANSTATION_GL_SHADER_CACHE_H
#define SWANSTATION_GL_SHADER_CACHE_H

#include <streams/file_stream.h>

#include "program.h"

RETRO_BEGIN_DECLS

/* Linked programs on disk, found by what their shaders are made of: an
 * index, and a file with the binaries as the driver gave them. */

typedef struct gl_shader_cache_entry
{
   uint64_t vertex_hash[2];
   uint64_t fragment_hash[2];
   uint32_t vertex_length;
   uint32_t fragment_length;
   uint32_t offset; /* in the file of binaries */
   uint32_t size;
   uint32_t format; /* the driver's */
   uint32_t reserved;
} gl_shader_cache_entry_t;

typedef struct gl_shader_cache
{
   gl_shader_cache_entry_t *entries;
   uint32_t                 count;
   uint32_t                 capacity;
   RFILE                   *index_file; /* NULL without a cache */
   RFILE                   *binary_file;
   char                    *base_path;
   uint32_t                 version;
   bool                     opened;
} gl_shader_cache_t;

/* The part of a program that is not in its shaders, done before it is linked. */
typedef void (*gl_program_prepare_t)(GLuint program);

/* base_path ends with a separator; there is no cache if it is empty. It is
 * made anew for another version. Does nothing if it is open. */
void gl_shader_cache_open(gl_shader_cache_t *cache, const char *base_path, bool is_gles, uint32_t version);
void gl_shader_cache_close(gl_shader_cache_t *cache);

/* From the cache, or compiled and linked, and into the cache; 0 if that fails. prepare may be NULL. */
GLuint gl_shader_cache_get_program(gl_shader_cache_t *cache, const char *vertex, uint32_t vertex_length,
      const char *fragment, uint32_t fragment_length, gl_program_prepare_t prepare);

RETRO_END_DECLS

#endif

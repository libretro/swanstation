#include "shader_cache.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/xxh3.h>

#include "../log.h"

static const char s_channel[] = "GL::ShaderCache";

/* Version 6: no geometry shaders in the index. */
#define FILE_VERSION 6u
#define MAX_PATH_SIZE 2048

static bool make_path(char *path, const char *base_path, const char *name)
{
   if (strlen(base_path) + strlen(name) >= MAX_PATH_SIZE)
      return false;
   strcpy(path, base_path);
   strcat(path, name);
   return true;
}

static void close_files(gl_shader_cache_t *cache)
{
   if (cache->index_file)
      filestream_close(cache->index_file);
   if (cache->binary_file)
      filestream_close(cache->binary_file);
   cache->index_file  = NULL;
   cache->binary_file = NULL;
   cache->count       = 0;
}

static gl_shader_cache_entry_t *add_entry(gl_shader_cache_t *cache)
{
   if (cache->count == cache->capacity)
   {
      const uint32_t           capacity = cache->capacity ? cache->capacity * 2u : 64u;
      gl_shader_cache_entry_t *entries  =
         (gl_shader_cache_entry_t*)realloc(cache->entries, capacity * sizeof(*entries));
      if (!entries)
         return NULL;
      cache->entries  = entries;
      cache->capacity = capacity;
   }
   return &cache->entries[cache->count++];
}

static bool create_files(gl_shader_cache_t *cache)
{
   char     index_path[MAX_PATH_SIZE];
   char     binary_path[MAX_PATH_SIZE];
   uint32_t head[2];

   if (!make_path(index_path, cache->base_path, "gl_programs.idx") ||
         !make_path(binary_path, cache->base_path, "gl_programs.bin"))
      return false;

   head[0]            = FILE_VERSION;
   head[1]            = cache->version;
   cache->index_file  = filestream_open(index_path, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   cache->binary_file = filestream_open(binary_path, RETRO_VFS_FILE_ACCESS_READ_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (cache->index_file && cache->binary_file &&
         filestream_write(cache->index_file, head, sizeof(head)) == (int64_t)sizeof(head))
      return true;

   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create '%s'", index_path);
   close_files(cache);
   filestream_delete(index_path);
   return false;
}

static bool open_files(gl_shader_cache_t *cache)
{
   char     index_path[MAX_PATH_SIZE];
   char     binary_path[MAX_PATH_SIZE];
   uint32_t head[2];
   int64_t  binary_size;

   if (!make_path(index_path, cache->base_path, "gl_programs.idx") ||
         !make_path(binary_path, cache->base_path, "gl_programs.bin"))
      return false;

   cache->index_file = filestream_open(index_path,
         RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!cache->index_file)
      return false;
   if (filestream_read(cache->index_file, head, sizeof(head)) != (int64_t)sizeof(head) || head[0] != FILE_VERSION ||
         head[1] != cache->version)
   {
      close_files(cache);
      return false;
   }
   cache->binary_file = filestream_open(binary_path,
         RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!cache->binary_file)
   {
      close_files(cache);
      return false;
   }

   binary_size = filestream_get_size(cache->binary_file);
   for (;;)
   {
      gl_shader_cache_entry_t  entry;
      gl_shader_cache_entry_t *added;
      const int64_t            size = filestream_read(cache->index_file, &entry, sizeof(entry));
      if (size == 0)
         break;
      if (size != (int64_t)sizeof(entry) || (int64_t)entry.offset + entry.size > binary_size ||
            !(added = add_entry(cache)))
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "'%s' is damaged", index_path);
         close_files(cache);
         return false;
      }
      *added = entry;
   }
   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Read %u entries from '%s'", (unsigned)cache->count, index_path);
   return true;
}

void gl_shader_cache_open(gl_shader_cache_t *cache, const char *base_path, bool is_gles, uint32_t version)
{
   GLint formats = 0;

   if (cache->opened)
      return;
   cache->opened = true;

   /* Some say they have the extension and then have no format. */
   if (is_gles || gl_caps.ARB_get_program_binary)
      glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
   if (formats <= 0)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING,
            "Your GL driver does not support program binaries. Hopefully it has a built-in cache, otherwise startup "
            "will be slow due to compiling shaders.");
      return;
   }
   if (base_path[0] == '\0' || !(cache->base_path = (char*)malloc(strlen(base_path) + 1)))
      return;
   strcpy(cache->base_path, base_path);
   cache->version = version;
   if (!open_files(cache))
      create_files(cache);
}

void gl_shader_cache_close(gl_shader_cache_t *cache)
{
   close_files(cache);
   free(cache->entries);
   free(cache->base_path);
   memset(cache, 0, sizeof(*cache));
}

/* The program as it was saved; 0 if that fails, as after a driver update. */
static GLuint load_program(gl_shader_cache_t *cache, const gl_shader_cache_entry_t *entry)
{
   GLuint program = 0;
   GLint  linked  = GL_FALSE;
   void  *binary  = malloc(entry->size);

   if (binary && filestream_seek(cache->binary_file, entry->offset, RETRO_VFS_SEEK_POSITION_START) == 0 &&
         filestream_read(cache->binary_file, binary, entry->size) == (int64_t)entry->size)
   {
      program = glCreateProgram();
      glProgramBinary(program, (GLenum)entry->format, binary, (GLsizei)entry->size);
      glGetProgramiv(program, GL_LINK_STATUS, &linked);
      if (!linked)
      {
         /* A format the driver no longer has is an error, too. */
         glGetError();
         glDeleteProgram(program);
         program = 0;
      }
   }
   free(binary);
   return program;
}

static void save_program(gl_shader_cache_t *cache, gl_shader_cache_entry_t *key, GLuint program)
{
   gl_shader_cache_entry_t *added;
   GLint                    size   = 0;
   GLenum                   format = 0;
   int64_t                  offset;
   void                    *binary;

   glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &size);
   if (size <= 0 || !(binary = malloc((size_t)size)))
      return;
   glGetProgramBinary(program, size, &size, &format, binary);

   filestream_seek(cache->binary_file, 0, RETRO_VFS_SEEK_POSITION_END);
   offset      = filestream_tell(cache->binary_file);
   key->offset = (uint32_t)offset;
   key->size   = (uint32_t)size;
   key->format = (uint32_t)format;
   if (size > 0 && offset >= 0 && offset + size <= (int64_t)0xFFFFFFFFu &&
         filestream_write(cache->binary_file, binary, size) == size && filestream_flush(cache->binary_file) == 0 &&
         filestream_write(cache->index_file, key, sizeof(*key)) == (int64_t)sizeof(*key) &&
         filestream_flush(cache->index_file) == 0)
   {
      if ((added = add_entry(cache)))
         *added = *key;
   }
   else
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to save a program");
   free(binary);
}

GLuint gl_shader_cache_get_program(gl_shader_cache_t *cache, const char *vertex, uint32_t vertex_length,
      const char *fragment, uint32_t fragment_length, gl_program_prepare_t prepare)
{
   gl_shader_cache_entry_t key;
   GLuint                  program;

   if (cache->index_file)
   {
      uint32_t i;

      memset(&key, 0, sizeof(key));
      xxh3_128(vertex, vertex_length, 0, &key.vertex_hash[0], &key.vertex_hash[1]);
      xxh3_128(fragment, fragment_length, 0, &key.fragment_hash[0], &key.fragment_hash[1]);
      key.vertex_length   = vertex_length;
      key.fragment_length = fragment_length;
      for (i = 0; i < cache->count; i++)
      {
         if (memcmp(&cache->entries[i], &key, offsetof(gl_shader_cache_entry_t, offset)) != 0)
            continue;
         if ((program = load_program(cache, &cache->entries[i])))
            return program;
         Log_Write(s_channel, s_channel, LOGLEVEL_WARNING,
               "A saved program does not load, maybe because of another driver or GPU. Starting the cache over.");
         close_files(cache);
         create_files(cache);
         break;
      }
   }

   if (!(program = gl_program_compile(vertex, vertex_length, fragment, fragment_length)))
      return 0;
   if (prepare)
      prepare(program);
   if (cache->index_file)
      glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
   if (!gl_program_link(program))
      return 0;
   if (cache->index_file)
      save_program(cache, &key, program);
   return program;
}

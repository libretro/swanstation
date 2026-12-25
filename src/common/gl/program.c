#include "program.h"

#include <stdio.h>
#include <stdlib.h>

#include <streams/file_stream.h>

#include "../log.h"

static const char s_channel[] = "GL";

static GLuint s_used_program;

bool gl_shaders_have_binding_layout(void)
{
   return gl_caps.es_version_3_1 || gl_caps.version_4_3 ||
      (gl_caps.ARB_explicit_attrib_location && gl_caps.ARB_explicit_uniform_location &&
       gl_caps.ARB_shading_language_420pack);
}

/* Leaves a shader that does not compile behind for a bug report. */
static void save_bad_shader(const char *source, uint32_t length, const char *message, GLint message_length)
{
   static const char tail[]  = "\n\nCompile failed, info log:\n";
   static unsigned   counter = 1;
   char              name[32];
   RFILE            *file;

   sprintf(name, "bad_shader_%u.txt", counter++);
   file = filestream_open(name, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!file)
      return;
   filestream_write(file, source, length);
   filestream_write(file, tail, sizeof(tail) - 1);
   filestream_write(file, message, message_length);
   filestream_close(file);
}

static GLuint compile_shader(GLenum type, const char *source, uint32_t length)
{
   const GLchar *sources[1];
   GLint         lengths[1];
   const GLuint  shader         = glCreateShader(type);
   GLint         compiled       = GL_FALSE;
   GLint         message_length = 0;
   char         *message;

   sources[0] = source;
   lengths[0] = (GLint)length;
   glShaderSource(shader, 1, sources, lengths);
   glCompileShader(shader);
   glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
   glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &message_length);

   if ((!compiled || message_length > 0) && (message = (char*)calloc(1, (size_t)message_length + 1)))
   {
      glGetShaderInfoLog(shader, message_length, &message_length, message);
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Shader %s:\n%s",
            compiled ? "compiled with warnings" : "failed to compile", message);
      if (!compiled)
         save_bad_shader(source, length, message, message_length);
      free(message);
   }
   if (compiled)
      return shader;
   glDeleteShader(shader);
   return 0;
}

GLuint gl_program_compile(const char *vertex, uint32_t vertex_length, const char *fragment, uint32_t fragment_length)
{
   GLuint       program         = 0;
   const GLuint vertex_shader   = compile_shader(GL_VERTEX_SHADER, vertex, vertex_length);
   const GLuint fragment_shader = vertex_shader ? compile_shader(GL_FRAGMENT_SHADER, fragment, fragment_length) : 0;

   if (fragment_shader)
   {
      program = glCreateProgram();
      glAttachShader(program, vertex_shader);
      glAttachShader(program, fragment_shader);
      glDeleteShader(fragment_shader);
   }
   /* The program keeps them for as long as it needs them. */
   if (vertex_shader)
      glDeleteShader(vertex_shader);
   return program;
}

bool gl_program_link(GLuint program)
{
   GLint linked         = GL_FALSE;
   GLint message_length = 0;
   char *message;

   glLinkProgram(program);
   glGetProgramiv(program, GL_LINK_STATUS, &linked);
   glGetProgramiv(program, GL_INFO_LOG_LENGTH, &message_length);
   if ((!linked || message_length > 0) && (message = (char*)calloc(1, (size_t)message_length + 1)))
   {
      glGetProgramInfoLog(program, message_length, &message_length, message);
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Program %s:\n%s",
            linked ? "linked with warnings" : "failed to link", message);
      free(message);
   }
   if (!linked)
      glDeleteProgram(program);
   return linked != GL_FALSE;
}

void gl_program_bind_output(GLuint program, const char *name)
{
   glBindFragDataLocation(program, 0, name);
}

void gl_program_bind_indexed_output(GLuint program, GLuint index, const char *name)
{
   /* The renderer only asks for these with one of the extensions. */
   if (gl_caps.version_3_3 || gl_caps.ARB_blend_func_extended)
      glBindFragDataLocationIndexed(program, 0, index, name);
   else
      glBindFragDataLocationIndexedEXT(program, 0, index, name);
}

void gl_program_bind_uniform_block(GLuint program, const char *name, GLuint index)
{
   const GLuint block = glGetUniformBlockIndex(program, name);
   if (block != GL_INVALID_INDEX)
      glUniformBlockBinding(program, block, index);
}

void gl_program_set_sampler(GLuint program, const char *name, GLint unit)
{
   const GLint location = glGetUniformLocation(program, name);
   if (location < 0)
      return;
   gl_program_use(program);
   glUniform1i(location, unit);
}

void gl_program_use(GLuint program)
{
   if (s_used_program == program)
      return;
   glUseProgram(program);
   s_used_program = program;
}

void gl_program_forget(void)
{
   s_used_program = 0;
}

void gl_program_delete(GLuint *program)
{
   if (*program == 0)
      return;
   glDeleteProgram(*program);
   /* Its name may be used again. */
   if (s_used_program == *program)
      s_used_program = 0;
   *program = 0;
}

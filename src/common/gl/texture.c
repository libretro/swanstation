#include "texture.h"

#include <string.h>

bool gl_texture_create(gl_texture_t *texture, uint32_t width, uint32_t height, uint32_t samples,
      GLenum internal_format, const void *pixels, GLint wrap)
{
   const GLenum target = (samples > 1) ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
   const bool   depth  = internal_format == GL_DEPTH_COMPONENT32F;
   GLuint       id;

   glGetError();
   glGenTextures(1, &id);
   glBindTexture(target, id);
   if (samples > 1)
   {
      if (gl_caps.ARB_texture_storage || gl_caps.es_version_3_1)
         glTexStorage2DMultisample(target, (GLsizei)samples, internal_format, (GLsizei)width, (GLsizei)height,
               GL_FALSE);
      else
         glTexImage2DMultisample(target, (GLsizei)samples, internal_format, (GLsizei)width, (GLsizei)height,
               GL_FALSE);
   }
   else
   {
      if ((gl_caps.ARB_texture_storage || gl_caps.es_version_3_0) && !pixels)
         glTexStorage2D(target, 1, internal_format, (GLsizei)width, (GLsizei)height);
      else
         glTexImage2D(target, 0, (GLint)internal_format, (GLsizei)width, (GLsizei)height, 0,
               depth ? GL_DEPTH_COMPONENT : GL_RGBA, depth ? GL_FLOAT : GL_UNSIGNED_BYTE, pixels);
      glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(target, GL_TEXTURE_WRAP_S, wrap);
      glTexParameteri(target, GL_TEXTURE_WRAP_T, wrap);
   }
   glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 0);

   if (glGetError() != GL_NO_ERROR)
   {
      glDeleteTextures(1, &id);
      return false;
   }

   gl_texture_destroy(texture);
   texture->id      = id;
   texture->width   = width;
   texture->height  = height;
   texture->samples = samples;
   return true;
}

bool gl_texture_create_framebuffer(gl_texture_t *texture)
{
   GLuint id;

   glGetError();
   glGenFramebuffers(1, &id);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, id);
   glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, gl_texture_target(texture), texture->id, 0);
   if (glGetError() != GL_NO_ERROR || glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
   {
      glDeleteFramebuffers(1, &id);
      return false;
   }
   if (texture->framebuffer)
      glDeleteFramebuffers(1, &texture->framebuffer);
   texture->framebuffer = id;
   return true;
}

void gl_texture_destroy(gl_texture_t *texture)
{
   if (texture->framebuffer)
      glDeleteFramebuffers(1, &texture->framebuffer);
   if (texture->id)
      glDeleteTextures(1, &texture->id);
   memset(texture, 0, sizeof(*texture));
}

#ifndef SWANSTATION_GL_TEXTURE_H
#define SWANSTATION_GL_TEXTURE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "loader.h"

RETRO_BEGIN_DECLS

typedef struct gl_texture
{
   GLuint   id; /* 0 for none */
   GLuint   framebuffer;
   uint32_t width;
   uint32_t height;
   uint32_t samples;
} gl_texture_t;

#define gl_texture_target(texture) (((texture)->samples > 1) ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D)
#define gl_texture_bind(texture)   glBindTexture(gl_texture_target(texture), (texture)->id)

/* One level of an RGBA8 or a depth format, in place of what there was only if it works. pixels may be NULL. */
bool gl_texture_create(gl_texture_t *texture, uint32_t width, uint32_t height, uint32_t samples,
      GLenum internal_format, const void *pixels, GLint wrap);
/* To draw to it, or to copy from it; it stays bound for drawing. */
bool gl_texture_create_framebuffer(gl_texture_t *texture);
void gl_texture_destroy(gl_texture_t *texture);

RETRO_END_DECLS

#endif

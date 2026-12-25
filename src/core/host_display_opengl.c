#include "host_display.h"

#include <stdlib.h>
#include <string.h>

#include "common/gl/program.h"
#include "common/gl/stream_buffer.h"
#include "common/gl/texture.h"
#include "common/log.h"
#include "gpu_hw_opengl.h"
#include "host_interface.h"

static const char s_channel[] = "GPU_HW_OpenGL";

typedef struct opengl_display
{
   host_display_t     base;
   bool               gles;
   GLuint             picture_program;
   GLuint             crosshair_program;
   GLint              picture_source; /* where in the texture the picture is, as a uniform */
   GLint              crosshair_source;
   GLuint             vertex_array;
   GLuint             nearest_sampler;
   GLuint             linear_sampler;
   GLuint             pixels_texture; /* 0 until pixels come from the CPU */
   gl_stream_buffer_t pixels;
   uint32_t           pixels_offset;
   uint32_t           pixels_size;
} opengl_display_t;

bool host_display_opengl_is_gles(const host_display_t *display)
{
   return ((const opengl_display_t*)display)->gles;
}

/* Context */

static bool try_versions(struct retro_hw_render_callback *callback, bool gles)
{
   static const uint8_t desktop[4][2] = { { 3, 3 }, { 3, 2 }, { 0, 0 }, { 0, 0 } };
   static const uint8_t es[4][2]      = { { 3, 2 }, { 3, 1 }, { 0, 0 }, { 0, 0 } };
   unsigned i;

   /* From the newest; the last one is whatever there is without a version. */
   for (i = 0; i < 3; i++)
   {
      const uint8_t *version = gles ? es[i] : desktop[i];
      callback->version_major = version[0];
      callback->version_minor = version[1];
      if (gles)
         callback->context_type = version[0] ? RETRO_HW_CONTEXT_OPENGLES_VERSION : RETRO_HW_CONTEXT_OPENGLES3;
      else
         callback->context_type = version[0] ? RETRO_HW_CONTEXT_OPENGL_CORE : RETRO_HW_CONTEXT_OPENGL;
      if (g_retro_environment_callback(RETRO_ENVIRONMENT_SET_HW_RENDER, callback))
         return true;
   }
   return false;
}

bool host_display_opengl_request_context(struct retro_hw_render_callback *callback, bool prefer_gles)
{
   callback->bottom_left_origin = true;
   if (try_versions(callback, prefer_gles) || try_versions(callback, !prefer_gles))
      return true;
   Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to set any GL HW renderer");
   return false;
}

/* What it needs to draw */

static GLuint make_program(const opengl_display_t *display, bool opaque, GLint *source)
{
   static const char vertex_main[] =
      "uniform vec4 u_src_rect;\n"
      "out vec2 v_tex0;\n"
      "void main()\n"
      "{\n"
      "  vec2 pos = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
      "  v_tex0 = u_src_rect.xy + pos * u_src_rect.zw;\n"
      "  gl_Position = vec4(pos * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);\n"
      "}\n";
   static const char fragment_head[] =
      "uniform sampler2D samp0;\n"
      "in vec2 v_tex0;\n"
      "out vec4 o_col0;\n";
   static const char opaque_main[] = "void main() { o_col0 = vec4(texture(samp0, v_tex0).rgb, 1.0); }\n";
   static const char alpha_main[]  = "void main() { o_col0 = texture(samp0, v_tex0); }\n";
   const char *head = gl_caps.version_3_3 ? "#version 330\n" : "#version 130\n";
   char        vertex[640];
   char        fragment[320];
   GLuint      program;

   if (display->gles)
      head = "#version 300 es\nprecision highp float;\nprecision highp int;\n";
   strcpy(vertex, head);
   strcat(vertex, vertex_main);
   strcpy(fragment, head);
   strcat(fragment, fragment_head);
   strcat(fragment, opaque ? opaque_main : alpha_main);

   program = gl_program_compile(vertex, (uint32_t)strlen(vertex), fragment, (uint32_t)strlen(fragment));
   if (!program)
      return 0;
   if (!display->gles)
      gl_program_bind_output(program, "o_col0");
   if (!gl_program_link(program))
      return 0;
   gl_program_set_sampler(program, "samp0", 0);
   *source = glGetUniformLocation(program, "u_src_rect");
   return program;
}

static GLuint make_sampler(GLint filter)
{
   GLuint sampler;
   glGenSamplers(1, &sampler);
   glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, filter);
   glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, filter);
   return sampler;
}

static bool create_resources(opengl_display_t *display)
{
   display->picture_program   = make_program(display, true, &display->picture_source);
   display->crosshair_program = make_program(display, false, &display->crosshair_source);
   if (!display->picture_program || !display->crosshair_program)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to make the display programs");
      return false;
   }
   glGenVertexArrays(1, &display->vertex_array);
   display->nearest_sampler = make_sampler(GL_NEAREST);
   display->linear_sampler  = make_sampler(GL_LINEAR);
   return true;
}

static void opengl_suspend(host_display_t *base)
{
   opengl_display_t *display = (opengl_display_t*)base;

   if (display->pixels.id)
      gl_stream_buffer_destroy(&display->pixels);
   /* OpenGL ignores names that are 0. */
   glDeleteTextures(1, &display->pixels_texture);
   glDeleteVertexArrays(1, &display->vertex_array);
   glDeleteSamplers(1, &display->nearest_sampler);
   glDeleteSamplers(1, &display->linear_sampler);
   gl_program_delete(&display->picture_program);
   gl_program_delete(&display->crosshair_program);
   display->pixels_texture  = 0;
   display->vertex_array    = 0;
   display->nearest_sampler = 0;
   display->linear_sampler  = 0;
}

static host_display_t *opengl_create(struct retro_hw_render_callback *callback, const char *shader_cache)
{
   const bool        gles    = callback->context_type == RETRO_HW_CONTEXT_OPENGLES3 ||
      callback->context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION;
   opengl_display_t *display;

   (void)shader_cache;
   if (!gl_loader_init(callback->get_proc_address, gles))
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to load GL functions");
      return NULL;
   }
   gl_program_forget();
   if (!(display = (opengl_display_t*)calloc(1, sizeof(*display))))
      return NULL;
   display->gles = gles;
   if (create_resources(display))
      return &display->base;
   opengl_suspend(&display->base);
   free(display);
   return NULL;
}

static void opengl_destroy(host_display_t *base)
{
   opengl_suspend(base);
   free(base);
}

static bool opengl_resume(host_display_t *base, struct retro_hw_render_callback *callback)
{
   (void)callback;
   gl_program_forget();
   return create_resources((opengl_display_t*)base);
}

/* Textures */

typedef struct opengl_texture
{
   host_display_texture_t base;
   gl_texture_t           texture;
} opengl_texture_t;

static host_display_texture_t *opengl_create_texture(host_display_t *base, uint32_t size, uint32_t samples,
      const uint32_t *pixels)
{
   opengl_texture_t *texture = (opengl_texture_t*)calloc(1, sizeof(*texture));

   if (!texture)
      return NULL;
   if (!gl_texture_create(&texture->texture, HOST_SIZE_WIDTH(size), HOST_SIZE_HEIGHT(size), samples, GL_RGBA8,
            pixels, GL_CLAMP_TO_EDGE))
   {
      free(texture);
      return NULL;
   }
   texture->base.driver  = base->driver;
   texture->base.handle  = (void*)(uintptr_t)texture->texture.id;
   texture->base.size    = size;
   texture->base.samples = samples;
   return &texture->base;
}

static void opengl_destroy_texture(host_display_texture_t *base)
{
   gl_texture_destroy(&((opengl_texture_t*)base)->texture);
   free(base);
}

/* Pixels from the CPU: the software renderer ends up on this display when the hardware one does not work. */

static const struct
{
   GLint  internal_format;
   GLenum format;
   GLenum type;
} s_pixel_formats[HOST_PIXEL_FORMAT_COUNT] =
{
   { 0,          0,       0                           },
   { GL_RGBA8,   GL_RGBA, GL_UNSIGNED_BYTE            },
   { GL_RGBA8,   GL_BGRA, GL_UNSIGNED_BYTE            },
   { GL_RGB565,  GL_RGB,  GL_UNSIGNED_SHORT_5_6_5     },
   { GL_RGB5_A1, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV }
};

static bool opengl_supports_format(const host_display_t *base, host_pixel_format_t format)
{
   if (format == HOST_PIXEL_FORMAT_UNKNOWN)
      return false;
   return !((const opengl_display_t*)base)->gles || s_pixel_formats[format].format != GL_BGRA;
}

static bool opengl_begin_pixels(host_display_t *base, host_pixel_format_t format, uint32_t size, void **pixels,
      uint32_t *pitch)
{
   opengl_display_t *display = (opengl_display_t*)base;

   *pitch               = (HOST_SIZE_WIDTH(size) * HOST_PIXEL_FORMAT_SIZE(format) + 3u) & ~3u;
   display->pixels_size = *pitch * HOST_SIZE_HEIGHT(size);
   if (display->pixels.size < display->pixels_size * 2u)
   {
      if (display->pixels.id)
         gl_stream_buffer_destroy(&display->pixels);
      if (!gl_stream_buffer_create(&display->pixels, GL_PIXEL_UNPACK_BUFFER,
               (display->pixels_size * 2u + 0x3FFFFFu) & ~0x3FFFFFu))
         return false;
      glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   }
   if (!display->pixels_texture)
      glGenTextures(1, &display->pixels_texture);

   *pixels              = gl_stream_buffer_map(&display->pixels, 4, display->pixels_size, &display->pixels_offset);
   base->texture        = (void*)(uintptr_t)display->pixels_texture;
   base->texture_format = format;
   base->texture_size   = size;
   base->view_x         = 0;
   base->view_y         = 0;
   base->view_width     = (int32_t)HOST_SIZE_WIDTH(size);
   base->view_height    = (int32_t)HOST_SIZE_HEIGHT(size);
   return true;
}

static void opengl_end_pixels(host_display_t *base)
{
   opengl_display_t *display = (opengl_display_t*)base;

   gl_stream_buffer_unmap(&display->pixels, display->pixels_size);
   glBindTexture(GL_TEXTURE_2D, display->pixels_texture);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, display->pixels.id);
   glTexImage2D(GL_TEXTURE_2D, 0, s_pixel_formats[base->texture_format].internal_format, base->view_width,
         base->view_height, 0, s_pixel_formats[base->texture_format].format,
         s_pixel_formats[base->texture_format].type, (const void*)(uintptr_t)display->pixels_offset);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   glBindTexture(GL_TEXTURE_2D, 0);
}

/* The picture */

static void draw_texture(const opengl_display_t *display, GLuint program, GLint source, void *texture,
      GLuint sampler, const float rect[4])
{
   gl_program_use(program);
   glUniform4f(source, rect[0], rect[1], rect[2], rect[3]);
   glBindTexture(GL_TEXTURE_2D, (GLuint)(uintptr_t)texture);
   glBindSampler(0, sampler);
   glBindVertexArray(display->vertex_array);
   glDrawArrays(GL_TRIANGLES, 0, 3);
   glBindSampler(0, 0);
}

static void opengl_render(host_display_t *base)
{
   static const float whole[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
   opengl_display_t  *display  = (opengl_display_t*)base;
   const uint32_t     scale    = HOST_RESOLUTION_SCALE();
   const uint32_t     width    = HOST_SIZE_WIDTH(base->size) * scale;
   const uint32_t     height   = HOST_SIZE_HEIGHT(base->size) * scale;
   const float        texture_width  = (float)HOST_SIZE_WIDTH(base->texture_size);
   const float        texture_height = (float)HOST_SIZE_HEIGHT(base->texture_size);
   float              source[4];
   int32_t            rect[4];

   if (g_retro_skip_video_this_frame)
      return;
   if (!base->texture || width == 0 || height == 0)
   {
      g_retro_video_refresh_callback(NULL, 0, 0, 0);
      return;
   }

   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)base->callback->get_current_framebuffer());
   glEnable(GL_SCISSOR_TEST);
   glScissor(0, 0, (GLsizei)width, (GLsizei)height);
   glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
   glClear(GL_COLOR_BUFFER_BIT);
   glDisable(GL_SCISSOR_TEST);
   glDisable(GL_BLEND);
   glDisable(GL_CULL_FACE);
   glDisable(GL_DEPTH_TEST);
   glDepthMask(GL_FALSE);

   /* Line 0 is the lowest. */
   source[0] = (float)base->view_x / texture_width;
   source[1] = (float)base->view_y / texture_height;
   source[2] = (float)base->view_width / texture_width;
   source[3] = (float)base->view_height / texture_height;
   glViewport((GLint)(HOST_SIZE_WIDTH(base->active_start) * scale),
         (GLint)(height - (HOST_SIZE_HEIGHT(base->active_start) + HOST_SIZE_HEIGHT(base->active_size)) * scale),
         (GLsizei)(HOST_SIZE_WIDTH(base->active_size) * scale),
         (GLsizei)(HOST_SIZE_HEIGHT(base->active_size) * scale));
   draw_texture(display, display->picture_program, display->picture_source, base->texture,
         display->nearest_sampler, source);

   if (host_display_crosshair_rect(base, HOST_SIZE(width, height), rect))
   {
      glViewport(rect[0], (GLint)height - rect[1] - rect[3], rect[2], rect[3]);
      glEnable(GL_BLEND);
      glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
      glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
      draw_texture(display, display->crosshair_program, display->crosshair_source, base->crosshair->handle,
            display->linear_sampler, whole);
   }

   g_retro_video_refresh_callback(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
   gl_program_forget();
}

const host_display_driver_t g_host_display_opengl =
{
   GPU_RENDERER_HARDWARE_OPENGL,
   opengl_create,
   opengl_destroy,
   opengl_suspend,
   opengl_resume,
   opengl_render,
   opengl_create_texture,
   opengl_destroy_texture,
   opengl_supports_format,
   opengl_begin_pixels,
   opengl_end_pixels
};

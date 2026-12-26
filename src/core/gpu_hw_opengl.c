#include "gpu_hw_opengl.h"

#include <stddef.h>
#include <string.h>

#include "common/gl/program.h"
#include "common/gl/shader_cache.h"
#include "common/gl/stream_buffer.h"
#include "common/gl/texture.h"
#include "common/log.h"
#include "gl_shaders.h"
#include "gpu_backend.h"
#include "gpu_hw.h"
#include "gpu_sw_backend.h"
#include "host_interface.h"
#include "shader_cache_version.h"
#include "texture_replacements.h"

static const char s_channel[] = "GPU_HW_OpenGL";

/* Line 0 of a texture is the lowest here, so everything is upside down in them, and this is where something that
 * ends at bottom starts. */
#define FLIP_Y(bottom) ((GLint)(s_gl.vram.height - (bottom)))

/* How pixels get to VRAM */
typedef enum
{
   UPLOAD_TEXTURE_BUFFER = 0, /* a shader reads them from a texture buffer */
   UPLOAD_STORAGE_BUFFER,     /* or a storage buffer */
   UPLOAD_COPY                /* through glTexSubImage2D, converted by the CPU */
} upload_mode_t;

/* Batch programs only depend on the filter, whether they blend with a second source, and the texture mode. */
#define NUM_TEXTURE_MODES ((unsigned)GPU_TEXTURE_MODE_DISABLED + 1u)

static struct
{
   bool               gles;
   bool               binding_layout;
   bool               have_clip_origin;
   bool               clip_origin;   /* batches' is what is set */
   upload_mode_t      upload_mode;
   uint32_t           upload_buffer_size;
   uint32_t           uniform_alignment;

   gl_texture_t       vram;
   gl_texture_t       vram_depth;
   gl_texture_t       vram_read;     /* what textures come from */
   gl_texture_t       vram_encoding; /* native size: for reading back and for UPLOAD_COPY */
   gl_texture_t       display;
   gl_texture_t       downsample;
   gl_texture_t       replacement;
   GLuint             vram_framebuffer;
   GLuint             copy_framebuffer; /* for whatever texture a copy of VRAM goes to or comes from */

   gl_stream_buffer_t vertex_buffer;
   gl_stream_buffer_t uniform_buffer;
   gl_stream_buffer_t upload_buffer;
   GLuint             upload_texture; /* the texture buffer */
   GLuint             vertex_array;
   GLuint             empty_vertex_array;

   gl_shader_cache_t  shader_cache;
   gl_shader_text_t   vertex_text;
   gl_shader_text_t   screen_vertex_text;
   gl_shader_text_t   fragment_text;
   GLuint             batch_programs[GPU_TEXTURE_FILTER_COUNT][2][NUM_TEXTURE_MODES];
   GLuint             display_programs[2][GPU_HW_INTERLACED_COUNT];
   GLuint             fill_programs[2][2]; /* wrapped, interlaced */
   GLuint             read_program;
   GLuint             write_program;
   GLuint             copy_program;
   GLuint             update_depth_program;
   GLuint             downsample_program;

   /* What is set, so that it is not set again. */
   GLenum              depth_func; /* 0: unknown */
   GPUTransparencyMode transparency_mode;
   gpu_hw_render_mode_t render_mode;
} s_gl;

/* State */

static void set_depth_func(GLenum func)
{
   if (s_gl.depth_func == func)
      return;
   glDepthFunc(func);
   s_gl.depth_func = func;
}

static void set_batch_depth_func(void)
{
   set_depth_func(g_gpu_hw.batch.use_depth_buffer ? GL_LEQUAL
         : (g_gpu_hw.batch.check_mask ? GL_GEQUAL : GL_ALWAYS));
}

static void set_blending(void)
{
   if (!GPU_HW_USES_BLENDING(s_gl.transparency_mode, s_gl.render_mode))
   {
      glDisable(GL_BLEND);
      return;
   }
   glEnable(GL_BLEND);
   glBlendEquationSeparate((s_gl.transparency_mode == GPU_TRANSPARENCY_MODE_B_MINUS_F) ? GL_FUNC_REVERSE_SUBTRACT
         : GL_FUNC_ADD, GL_FUNC_ADD);
   if (g_gpu_hw.supports_dual_source_blend)
   {
      glBlendFuncSeparate(GL_ONE, GL_SRC1_ALPHA, GL_ONE, GL_ZERO);
      return;
   }
   glBlendFuncSeparate(GL_ONE, GL_CONSTANT_ALPHA, GL_ONE, GL_ZERO);
   glBlendColor(0.0f, 0.0f, 0.0f,
         (s_gl.transparency_mode == GPU_TRANSPARENCY_MODE_HALF_B_PLUS_HALF_F) ? GPU_HW_HALF_B() : 1.0f);
}

static void set_scissor(void)
{
   gpu_rect_t scissor;
   gpu_hw_scissor(&scissor);
   glScissor((GLint)scissor.left, FLIP_Y(scissor.bottom), (GLsizei)(scissor.right - scissor.left),
         (GLsizei)(scissor.bottom - scissor.top));
}

static void set_clear_depth(float depth)
{
   if (s_gl.gles)
      glClearDepthf(depth);
   else
      glClearDepth(depth);
}

/* Batches have their own, see gl_shaders_have_clip_origin. */
static void set_clip_origin(bool batch)
{
   const GLenum origin = batch ? GL_UPPER_LEFT : GL_LOWER_LEFT;
   if (!s_gl.have_clip_origin || s_gl.clip_origin == batch)
      return;
   s_gl.clip_origin = batch;
   if (s_gl.gles)
      glClipControlEXT(origin, GL_NEGATIVE_ONE_TO_ONE);
   else
      glClipControl(origin, GL_NEGATIVE_ONE_TO_ONE);
}

static void reset_api_state(void)
{
   set_clip_origin(false);
   glEnable(GL_CULL_FACE);
   glDisable(GL_SCISSOR_TEST);
   glDisable(GL_BLEND);
   glBindVertexArray(0);
   glBindBuffer(GL_UNIFORM_BUFFER, 0);
}

/* Everything as a batch needs it */
static void restore_api_state(void)
{
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.vram_framebuffer);
   glViewport(0, 0, (GLsizei)s_gl.vram.width, (GLsizei)s_gl.vram.height);
   glDisable(GL_CULL_FACE);
   glEnable(GL_DEPTH_TEST);
   glEnable(GL_SCISSOR_TEST);
   glDepthMask(GL_TRUE);
   glBindVertexArray(s_gl.vertex_array);
   glBindBuffer(GL_UNIFORM_BUFFER, s_gl.uniform_buffer.id);
   gl_texture_bind(&s_gl.vram_read);
   set_blending();
   s_gl.depth_func = 0;
   set_batch_depth_func();
   set_scissor();
   g_gpu_hw.uniforms_dirty = true;
}

static void upload_uniforms(const void *uniforms, uint32_t size)
{
   uint32_t offset;
   memcpy(gl_stream_buffer_map(&s_gl.uniform_buffer, s_gl.uniform_alignment, size, &offset), uniforms, size);
   gl_stream_buffer_unmap(&s_gl.uniform_buffer, size);
   glBindBufferRange(GL_UNIFORM_BUFFER, GL_SHADERS_UNIFORM_BLOCK, s_gl.uniform_buffer.id, (GLintptr)offset,
         (GLsizeiptr)size);
   /* The batch's are no longer there. */
   g_gpu_hw.uniforms_dirty = true;
}

/* Draws over the viewport. */
static void draw_screen(void)
{
   set_clip_origin(false);
   glBindVertexArray(s_gl.empty_vertex_array);
   glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* Programs */

static GLuint make_program(const gl_shader_text_t *vertex, const gl_shader_text_t *fragment,
      gl_program_prepare_t prepare)
{
   GLuint program;
   if (!vertex->data || !fragment->data)
      return 0;
   program = gl_shader_cache_get_program(&s_gl.shader_cache, vertex->data, vertex->length, fragment->data,
         fragment->length, s_gl.binding_layout ? NULL : prepare);
   if (program && !s_gl.binding_layout)
   {
      gl_program_bind_uniform_block(program, "UBOBlock", GL_SHADERS_UNIFORM_BLOCK);
      gl_program_set_sampler(program, "samp0", 0);
   }
   return program;
}

static void prepare_screen_program(GLuint program)
{
   if (!s_gl.gles)
      gl_program_bind_output(program, "o_col0");
}

/* In place of the one there was; the fragment shader is in s_gl.fragment_text. */
static bool set_screen_program(GLuint *program)
{
   gl_program_delete(program);
   *program = make_program(&s_gl.screen_vertex_text, &s_gl.fragment_text, prepare_screen_program);
   return *program != 0;
}

static void prepare_batch_program(GLuint program)
{
   static const char *const attributes[5] = { "a_pos", "a_col0", "a_texcoord", "a_texpage", "a_uv_limits" };
   GLuint i;
   for (i = 0; i < 5; i++)
      glBindAttribLocation(program, i, attributes[i]);
   if (g_gpu_hw.supports_dual_source_blend)
   {
      gl_program_bind_indexed_output(program, 0, "o_col0");
      gl_program_bind_indexed_output(program, 1, "o_col1");
   }
   else if (!s_gl.gles)
      gl_program_bind_output(program, "o_col0");
}

/* There is only the frontend's context, so nothing is compiled in the background: a program is made when it is first
 * used, unless the setting says to make all of them ahead. */
static GLuint batch_program(gpu_hw_render_mode_t mode, GPUTextureMode texture_mode)
{
   const GPUTextureFilter filter      = g_gpu_hw.texture_filter;
   const bool             dual_source = GL_SHADERS_HAS_DUAL_SOURCE(mode, filter);
   GLuint                *program;

   if (texture_mode == GPU_TEXTURE_MODE_RESERVED_DIRECT_16BIT)
      texture_mode = GPU_TEXTURE_MODE_DIRECT_16BIT;
   else if (texture_mode == GPU_TEXTURE_MODE_RESERVED_RAW_DIRECT_16BIT)
      texture_mode = GPU_TEXTURE_MODE_RAW_DIRECT_16BIT;

   program = &s_gl.batch_programs[filter][dual_source][texture_mode];
   if (!*program)
   {
      gl_shader_batch_vertex(&s_gl.vertex_text, texture_mode != GPU_TEXTURE_MODE_DISABLED);
      gl_shader_batch_fragment(&s_gl.fragment_text, texture_mode, filter, dual_source);
      *program = make_program(&s_gl.vertex_text, &s_gl.fragment_text, prepare_batch_program);
   }
   return *program;
}

static bool precompile_batch_programs(void)
{
   unsigned mode, texture_mode;
   if (g_gpu_hw.shader_precompile_mode != GPU_SHADER_PRECOMPILE_MODE_ENABLED)
      return true;
   for (mode = 0; mode < GPU_HW_RENDER_MODE_COUNT; mode++)
      for (texture_mode = 0; texture_mode < NUM_TEXTURE_MODES; texture_mode++)
         if (gpu_hw_is_batch_shader_used((gpu_hw_render_mode_t)mode, (GPUTextureMode)texture_mode,
                  g_gpu_hw.supports_dual_source_blend) &&
               !batch_program((gpu_hw_render_mode_t)mode, (GPUTextureMode)texture_mode))
            return false;
   return true;
}

static bool make_display_programs(void)
{
   unsigned is_24bit, interlaced;
   for (is_24bit = 0; is_24bit < 2; is_24bit++)
      for (interlaced = 0; interlaced < GPU_HW_INTERLACED_COUNT; interlaced++)
      {
         gl_shader_display_fragment(&s_gl.fragment_text, is_24bit != 0, (gpu_hw_interlaced_mode_t)interlaced);
         if (!set_screen_program(&s_gl.display_programs[is_24bit][interlaced]))
            return false;
      }
   return true;
}

/* These have the resolution in them. */
static bool make_scale_programs(void)
{
   unsigned wrapped, interlaced;
   for (wrapped = 0; wrapped < 2; wrapped++)
      for (interlaced = 0; interlaced < 2; interlaced++)
      {
         gl_shader_vram_fill_fragment(&s_gl.fragment_text, wrapped != 0, interlaced != 0);
         if (!set_screen_program(&s_gl.fill_programs[wrapped][interlaced]))
            return false;
      }
   if (g_gpu_hw.downsample_mode != GPU_DOWNSAMPLE_MODE_BOX)
      return true;
   gl_shader_box_downsample_fragment(&s_gl.fragment_text);
   return set_screen_program(&s_gl.downsample_program);
}

static void delete_batch_programs(void)
{
   unsigned filter, dual_source, texture_mode;
   for (filter = 0; filter < GPU_TEXTURE_FILTER_COUNT; filter++)
      for (dual_source = 0; dual_source < 2; dual_source++)
         for (texture_mode = 0; texture_mode < NUM_TEXTURE_MODES; texture_mode++)
            gl_program_delete(&s_gl.batch_programs[filter][dual_source][texture_mode]);
}

static bool make_programs(void)
{
   delete_batch_programs();
   gl_shader_screen_vertex(&s_gl.screen_vertex_text);
   if (!precompile_batch_programs() || !make_display_programs() || !make_scale_programs())
      return false;

   gl_shader_vram_read_fragment(&s_gl.fragment_text);
   if (!set_screen_program(&s_gl.read_program))
      return false;
   gl_shader_vram_copy_fragment(&s_gl.fragment_text);
   if (!set_screen_program(&s_gl.copy_program))
      return false;
   gl_shader_update_depth_fragment(&s_gl.fragment_text);
   if (!set_screen_program(&s_gl.update_depth_program))
      return false;
   if (s_gl.upload_mode == UPLOAD_COPY)
      return true;
   gl_shader_vram_write_fragment(&s_gl.fragment_text, s_gl.upload_mode == UPLOAD_STORAGE_BUFFER);
   return set_screen_program(&s_gl.write_program);
}

/* Set-up */

static bool is_supported(void)
{
   if (s_gl.gles)
      return gl_caps.es_version_3_0;
   return gl_caps.version_3_0 || gl_caps.ARB_uniform_buffer_object;
}

static void find_upload_mode(void)
{
   const uint32_t vram_size = VRAM_WIDTH * VRAM_HEIGHT;

   s_gl.upload_mode        = UPLOAD_COPY;
   s_gl.upload_buffer_size = GPU_HW_UPLOAD_BUFFER_SIZE;

#ifndef __APPLE__
   /* macOS has trouble with texture buffers that change in part, and so does ANGLE. */
   if ((gl_caps.version_3_1 || gl_caps.es_version_3_2) && !strstr((const char*)glGetString(GL_RENDERER), "ANGLE"))
   {
      GLint max_texels = 0;
      glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &max_texels);
      if (max_texels >= (GLint)vram_size)
      {
         s_gl.upload_mode = UPLOAD_TEXTURE_BUFFER;
         if ((uint32_t)max_texels < GPU_HW_UPLOAD_BUFFER_SIZE / sizeof(uint16_t))
            s_gl.upload_buffer_size = (uint32_t)max_texels * (uint32_t)sizeof(uint16_t);
         return;
      }
   }
#endif

   if (gl_caps.version_4_3 || gl_caps.es_version_3_1 || gl_caps.ARB_shader_storage_buffer_object)
   {
      GLint   max_blocks = 0;
      GLint64 max_size   = 0;
      glGetIntegerv(GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS, &max_blocks);
      glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &max_size);
      if (max_blocks > 0 && max_size >= (GLint64)(vram_size * sizeof(uint16_t)))
      {
         s_gl.upload_mode = UPLOAD_STORAGE_BUFFER;
         if (max_size < (GLint64)GPU_HW_UPLOAD_BUFFER_SIZE)
            s_gl.upload_buffer_size = (uint32_t)max_size;
         return;
      }
   }
   Log_Write(s_channel, s_channel, LOGLEVEL_WARNING,
         "Texture buffers and SSBOs are not supported, VRAM writes will be slower and multisampling will be "
         "unavailable.");
}

static void find_capabilities(void)
{
   GLint    value = (GLint)VRAM_WIDTH;
   uint32_t samples;

   glGetIntegerv(GL_MAX_TEXTURE_SIZE, &value);
   g_gpu_hw.max_resolution_scale = (uint32_t)value / VRAM_WIDTH;
   if (g_gpu_hw.max_resolution_scale == 0)
      g_gpu_hw.max_resolution_scale = 1;

   value = 256;
   glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &value);
   s_gl.uniform_alignment = (uint32_t)value;

   find_upload_mode();
   value = 0;
   if (s_gl.upload_mode != UPLOAD_COPY && (gl_caps.ARB_texture_storage || gl_caps.es_version_3_2))
      glGetIntegerv(GL_MAX_SAMPLES, &value);
   /* It rounds up to one it has. */
   g_gpu_hw.multisample_counts = 0;
   for (samples = 2; samples <= (uint32_t)value; samples <<= 1)
      g_gpu_hw.multisample_counts |= samples;
   g_gpu_hw.supports_per_sample_shading = s_gl.upload_mode != UPLOAD_COPY &&
      (gl_caps.version_4_0 || gl_caps.es_version_3_2 || gl_caps.ARB_sample_shading);

   value = 0;
   glGetIntegerv(GL_MAX_DUAL_SOURCE_DRAW_BUFFERS, &value);
   /* Contexts without it do not know the name either. */
   glGetError();
   g_gpu_hw.supports_dual_source_blend = value > 0 &&
      (gl_caps.version_3_3 || gl_caps.ARB_blend_func_extended || gl_caps.EXT_blend_func_extended);

   /* That would take texture views, and GLSL ES has no noperspective. */
   g_gpu_hw.supports_adaptive_downsampling     = false;
   g_gpu_hw.supports_disable_color_perspective = false;

   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO,
         "Up to %ux resolution, sample counts 0x%X, per-sample shading %d, dual-source blending %d, upload mode %d",
         (unsigned)g_gpu_hw.max_resolution_scale, (unsigned)g_gpu_hw.multisample_counts,
         (int)g_gpu_hw.supports_per_sample_shading, (int)g_gpu_hw.supports_dual_source_blend, (int)s_gl.upload_mode);
}

static bool create_framebuffer(void)
{
   const uint32_t scale   = g_gpu_hw.resolution_scale;
   const uint32_t width   = VRAM_WIDTH * scale;
   const uint32_t height  = VRAM_HEIGHT * scale;
   const uint32_t samples = g_gpu_hw.multisamples;

   /* 32 bits of depth: with PGXP's depth mode it holds a W that was worked out to be more precise than 16. */
   if (     !gl_texture_create(&s_gl.vram, width, height, samples, GL_RGBA8, NULL, GL_REPEAT)
         || !gl_texture_create(&s_gl.vram_depth, width, height, samples, GL_DEPTH_COMPONENT32F, NULL,
               GL_CLAMP_TO_EDGE)
         || !gl_texture_create(&s_gl.vram_read, width, height, 1, GL_RGBA8, NULL, GL_REPEAT)
         || !gl_texture_create_framebuffer(&s_gl.vram_read)
         || !gl_texture_create(&s_gl.vram_encoding, VRAM_WIDTH, VRAM_HEIGHT, 1, GL_RGBA8, NULL, GL_CLAMP_TO_EDGE)
         || !gl_texture_create_framebuffer(&s_gl.vram_encoding)
         || !gl_texture_create(&s_gl.display, GPU_MAX_DISPLAY_WIDTH * scale, GPU_MAX_DISPLAY_HEIGHT * scale, 1,
               GL_RGBA8, NULL, GL_CLAMP_TO_EDGE)
         || !gl_texture_create_framebuffer(&s_gl.display))
      return false;

   if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_BOX)
   {
      if (!gl_texture_create(&s_gl.downsample, VRAM_WIDTH, GPU_MAX_DISPLAY_HEIGHT, 1, GL_RGBA8, NULL,
               GL_CLAMP_TO_EDGE) ||
            !gl_texture_create_framebuffer(&s_gl.downsample))
         return false;
   }
   else
      gl_texture_destroy(&s_gl.downsample);

   if (!s_gl.vram_framebuffer)
      glGenFramebuffers(1, &s_gl.vram_framebuffer);
   if (!s_gl.copy_framebuffer)
      glGenFramebuffers(1, &s_gl.copy_framebuffer);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.vram_framebuffer);
   glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, gl_texture_target(&s_gl.vram), s_gl.vram.id, 0);
   glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, gl_texture_target(&s_gl.vram_depth),
         s_gl.vram_depth.id, 0);
   gpu_hw_set_all_dirty();
   return true;
}

static bool create_buffers(void)
{
   static const GLenum upload_targets[3] = { GL_TEXTURE_BUFFER, GL_SHADER_STORAGE_BUFFER, GL_PIXEL_UNPACK_BUFFER };
   const GLenum        upload_target     = upload_targets[s_gl.upload_mode];
   const GLsizei       stride            = (GLsizei)sizeof(gpu_hw_vertex_t);
   GLuint              i;

   if (!gl_stream_buffer_create(&s_gl.vertex_buffer, GL_ARRAY_BUFFER, GPU_HW_VERTEX_BUFFER_SIZE))
      return false;
   glGenVertexArrays(1, &s_gl.vertex_array);
   glGenVertexArrays(1, &s_gl.empty_vertex_array);
   glBindVertexArray(s_gl.vertex_array);
   for (i = 0; i < 5; i++)
      glEnableVertexAttribArray(i);
#define ATTRIBUTE_OFFSET(member) ((const void*)offsetof(gpu_hw_vertex_t, member))
   glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, ATTRIBUTE_OFFSET(x));
   glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, ATTRIBUTE_OFFSET(r));
   glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, ATTRIBUTE_OFFSET(u));
   glVertexAttribIPointer(3, 1, GL_UNSIGNED_INT, stride, ATTRIBUTE_OFFSET(texpage));
   glVertexAttribPointer(4, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, ATTRIBUTE_OFFSET(uv_limits));
#undef ATTRIBUTE_OFFSET
   glBindVertexArray(0);

   if (!gl_stream_buffer_create(&s_gl.uniform_buffer, GL_UNIFORM_BUFFER, GPU_HW_UNIFORM_BUFFER_SIZE) ||
         !gl_stream_buffer_create(&s_gl.upload_buffer, upload_target, s_gl.upload_buffer_size))
      return false;
   if (s_gl.upload_mode == UPLOAD_TEXTURE_BUFFER)
   {
      glGenTextures(1, &s_gl.upload_texture);
      glBindTexture(GL_TEXTURE_BUFFER, s_gl.upload_texture);
      glTexBuffer(GL_TEXTURE_BUFFER, GL_R16UI, s_gl.upload_buffer.id);
   }
   glBindBuffer(upload_target, 0);
   return true;
}

static void destroy(void)
{
   unsigned i;

   gpu_hw_destroy();
   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_OPENGL)
      return;

   set_clip_origin(false);
   glUseProgram(0);
   gl_program_forget();
   delete_batch_programs();
   for (i = 0; i < 2u * GPU_HW_INTERLACED_COUNT; i++)
      gl_program_delete(&s_gl.display_programs[i / GPU_HW_INTERLACED_COUNT][i % GPU_HW_INTERLACED_COUNT]);
   for (i = 0; i < 4; i++)
      gl_program_delete(&s_gl.fill_programs[i / 2u][i % 2u]);
   gl_program_delete(&s_gl.read_program);
   gl_program_delete(&s_gl.write_program);
   gl_program_delete(&s_gl.copy_program);
   gl_program_delete(&s_gl.update_depth_program);
   gl_program_delete(&s_gl.downsample_program);
   gl_shader_cache_close(&s_gl.shader_cache);
   gl_shader_text_free(&s_gl.vertex_text);
   gl_shader_text_free(&s_gl.screen_vertex_text);
   gl_shader_text_free(&s_gl.fragment_text);

   if (s_gl.vertex_buffer.id)
      gl_stream_buffer_destroy(&s_gl.vertex_buffer);
   if (s_gl.uniform_buffer.id)
      gl_stream_buffer_destroy(&s_gl.uniform_buffer);
   if (s_gl.upload_buffer.id)
      gl_stream_buffer_destroy(&s_gl.upload_buffer);
   gl_texture_destroy(&s_gl.vram);
   gl_texture_destroy(&s_gl.vram_depth);
   gl_texture_destroy(&s_gl.vram_read);
   gl_texture_destroy(&s_gl.vram_encoding);
   gl_texture_destroy(&s_gl.display);
   gl_texture_destroy(&s_gl.downsample);
   gl_texture_destroy(&s_gl.replacement);
   if (s_gl.upload_texture)
      glDeleteTextures(1, &s_gl.upload_texture);
   if (s_gl.vertex_array)
   {
      glDeleteVertexArrays(1, &s_gl.vertex_array);
      glDeleteVertexArrays(1, &s_gl.empty_vertex_array);
   }
   if (s_gl.vram_framebuffer)
   {
      glDeleteFramebuffers(1, &s_gl.vram_framebuffer);
      glDeleteFramebuffers(1, &s_gl.copy_framebuffer);
   }
   reset_api_state();
}

static void reset(bool clear_vram)
{
   gpu_hw_reset(clear_vram);
   if (!clear_vram)
      return;
   glDisable(GL_SCISSOR_TEST);
   glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
   set_clear_depth(g_gpu_hw.pgxp_depth_buffer ? 1.0f : 0.0f);
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   glEnable(GL_SCISSOR_TEST);
   g_gpu_hw.last_depth_z = 1.0f;
}

/* VRAM */

/* From one place in a texture to one in another of the same kind, or in the same one; false if the driver cannot do
 * it without a framebuffer. */
static bool copy_image(const gl_texture_t *source, uint32_t source_x, GLint source_y, const gl_texture_t *destination,
      uint32_t x, GLint y, uint32_t width, uint32_t height)
{
   const GLenum target = gl_texture_target(source);

   if (gl_caps.version_4_3 || gl_caps.es_version_3_2)
      glCopyImageSubData(source->id, target, 0, (GLint)source_x, source_y, 0, destination->id, target, 0, (GLint)x, y,
            0, (GLsizei)width, (GLsizei)height, 1);
   else if (gl_caps.EXT_copy_image)
      glCopyImageSubDataEXT(source->id, target, 0, (GLint)source_x, source_y, 0, destination->id, target, 0, (GLint)x,
            y, 0, (GLsizei)width, (GLsizei)height, 1);
   else if (gl_caps.OES_copy_image)
      glCopyImageSubDataOES(source->id, target, 0, (GLint)source_x, source_y, 0, destination->id, target, 0, (GLint)x,
            y, 0, (GLsizei)width, (GLsizei)height, 1);
   else
      return false;
   return true;
}

/* All of VRAM to or from a texture of the same kind */
static bool do_vram_texture(bool reading, host_display_texture_t **texture)
{
   const uint32_t          size        = HOST_SIZE(s_gl.vram.width, s_gl.vram.height);
   const GLenum            target      = gl_texture_target(&s_gl.vram);
   host_display_texture_t *other       = *texture;
   const GLint             width       = (GLint)s_gl.vram.width;
   const GLint             height      = (GLint)s_gl.vram.height;
   gl_texture_t            copy        = s_gl.vram;
   GLenum                  copy_target;

   if (!other || other->size != size || other->samples != s_gl.vram.samples)
   {
      if (reading)
         return false;
      host_display_texture_destroy(other);
      other = *texture = host_display_texture_create(g_gpu.display, size, s_gl.vram.samples, NULL);
      if (!other)
         return false;
   }

   /* OpenGL ES does not blit to more than one sample. */
   copy.id = (GLuint)(uintptr_t)other->handle;
   if (copy.samples > 1 && copy_image(reading ? &copy : &s_gl.vram, 0, 0, reading ? &s_gl.vram : &copy, 0, 0,
            copy.width, copy.height))
      return true;

   copy_target = reading ? GL_READ_FRAMEBUFFER : GL_DRAW_FRAMEBUFFER;
   glBindFramebuffer(GL_READ_FRAMEBUFFER, reading ? s_gl.copy_framebuffer : s_gl.vram_framebuffer);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, reading ? s_gl.vram_framebuffer : s_gl.copy_framebuffer);
   glFramebufferTexture2D(copy_target, GL_COLOR_ATTACHMENT0, target, copy.id, 0);
   glDisable(GL_SCISSOR_TEST);
   glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   glEnable(GL_SCISSOR_TEST);
   glFramebufferTexture2D(copy_target, GL_COLOR_ATTACHMENT0, target, 0, 0);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.vram_framebuffer);
   return true;
}

static void update_vram_read_texture(void)
{
   const gpu_rect_t *dirty  = &g_gpu_hw.dirty_rect;
   const uint32_t    scale  = g_gpu_hw.resolution_scale;
   const uint32_t    x      = dirty->left * scale;
   const uint32_t    width  = (dirty->right - dirty->left) * scale;
   const uint32_t    height = (dirty->bottom - dirty->top) * scale;
   const GLint       y      = FLIP_Y(dirty->bottom * scale);
   const GLint       right  = (GLint)(x + width);
   const GLint       top    = y + (GLint)height;

   if (s_gl.vram.samples <= 1 &&
         copy_image(&s_gl.vram, x, y, &s_gl.vram_read, x, y, width, height))
      return;

   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.vram_read.framebuffer);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, s_gl.vram_framebuffer);
   glDisable(GL_SCISSOR_TEST);
   glBlitFramebuffer((GLint)x, y, right, top, (GLint)x, y, right, top, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   glEnable(GL_SCISSOR_TEST);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.vram_framebuffer);
}

static void update_depth_buffer_from_mask(void)
{
   glDisable(GL_SCISSOR_TEST);
   glDisable(GL_BLEND);
   glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
   set_depth_func(GL_ALWAYS);
   gl_texture_bind(&s_gl.vram);
   gl_program_use(s_gl.update_depth_program);
   draw_screen();
   glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
   restore_api_state();
}

/* For what is not a batch: only over pixels that are not masked, or over all. */
static void set_transfer_depth_func(bool check_mask)
{
   set_depth_func((check_mask && !g_gpu_hw.pgxp_depth_buffer) ? GL_GEQUAL : GL_ALWAYS);
}

static void clear_depth_buffer(void)
{
   glDisable(GL_SCISSOR_TEST);
   set_clear_depth(1.0f);
   glClear(GL_DEPTH_BUFFER_BIT);
   glEnable(GL_SCISSOR_TEST);
   g_gpu_hw.last_depth_z = 1.0f;
}

static void read_vram(uint32_t position, uint32_t size)
{
   gpu_hw_read_uniforms_t uniforms;
   gpu_rect_t             bounds;
   GLsizei                width, height;

   if (g_gpu.software_readbacks)
   {
      gpu_backend_sync(false);
      return;
   }

   /* Two pixels go into one of the encoding texture, and that is what they are in memory. */
   gpu_hw_read_bounds(&bounds, position, size);
   uniforms.base_x           = bounds.left;
   uniforms.base_y           = VRAM_HEIGHT - bounds.bottom;
   uniforms.width            = bounds.right - bounds.left;
   uniforms.height           = bounds.bottom - bounds.top;
   uniforms.resolution_scale = g_gpu_hw.resolution_scale;
   uniforms.average          = GPU_HW_AVERAGES_READS();
   width                     = (GLsizei)(uniforms.width / 2u);
   height                    = (GLsizei)uniforms.height;

   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.vram_encoding.framebuffer);
   gl_texture_bind(&s_gl.vram);
   gl_program_use(s_gl.read_program);
   upload_uniforms(&uniforms, sizeof(uniforms));
   glDisable(GL_BLEND);
   glDisable(GL_SCISSOR_TEST);
   glViewport(0, 0, width, height);
   draw_screen();

   glBindFramebuffer(GL_READ_FRAMEBUFFER, s_gl.vram_encoding.framebuffer);
   glPixelStorei(GL_PACK_ALIGNMENT, 2);
   glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)(VRAM_WIDTH / 2u));
   glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, &g_vram[bounds.top * VRAM_WIDTH + bounds.left]);
   glPixelStorei(GL_PACK_ALIGNMENT, 4);
   glPixelStorei(GL_PACK_ROW_LENGTH, 0);
   restore_api_state();
}

/* As the scissor or the viewport */
#define SCALED_BOUNDS(bounds, scale) \
   (GLint)((bounds).left * (scale)), FLIP_Y((bounds).bottom * (scale)), \
   (GLsizei)(((bounds).right - (bounds).left) * (scale)), (GLsizei)(((bounds).bottom - (bounds).top) * (scale))

static void fill_vram(uint32_t position, uint32_t size, uint32_t color)
{
   const bool             wrapped    = GPU_HW_IS_WRAPPED(position, size);
   const bool             interlaced = GPU_IS_INTERLACED_RENDERING_ENABLED();
   gpu_hw_fill_uniforms_t uniforms;
   gpu_rect_t             bounds;

   gpu_hw_begin_fill(position, size, color);
   gpu_hw_fill_uniforms(&uniforms, position, size, color);
   gpu_hw_transfer_bounds(&bounds, position, size);
   glScissor(SCALED_BOUNDS(bounds, g_gpu_hw.resolution_scale));

   if (!wrapped && !interlaced)
   {
      glClearColor(uniforms.fill_color[0], uniforms.fill_color[1], uniforms.fill_color[2], uniforms.fill_color[3]);
      set_clear_depth(g_gpu_hw.pgxp_depth_buffer ? 1.0f : uniforms.fill_color[3]);
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      set_scissor();
      return;
   }

   gl_program_use(s_gl.fill_programs[wrapped][interlaced]);
   upload_uniforms(&uniforms, sizeof(uniforms));
   glDisable(GL_BLEND);
   set_depth_func(GL_ALWAYS);
   draw_screen();
   restore_api_state();
}

static void draw_replacement(const texture_replacement_t *replacement, uint32_t position, uint32_t size)
{
   const uint32_t scale  = g_gpu_hw.resolution_scale;
   const GLint    left   = (GLint)(GPU_XY_W(position) * scale);
   const GLint    bottom = FLIP_Y((GPU_XY_H(position) + GPU_XY_H(size)) * scale);

   if (!gl_texture_create(&s_gl.replacement, replacement->width, replacement->height, 1, GL_RGBA8,
            replacement->pixels, GL_CLAMP_TO_EDGE) || !gl_texture_create_framebuffer(&s_gl.replacement))
      gl_texture_destroy(&s_gl.replacement);
   else
   {
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.vram_framebuffer);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, s_gl.replacement.framebuffer);
      glDisable(GL_SCISSOR_TEST);
      glBlitFramebuffer(0, (GLint)replacement->height, (GLint)replacement->width, 0, left, bottom,
            left + (GLint)(GPU_XY_W(size) * scale), bottom + (GLint)(GPU_XY_H(size) * scale), GL_COLOR_BUFFER_BIT,
            GL_LINEAR);
      glEnable(GL_SCISSOR_TEST);
   }
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.vram_framebuffer);
   gl_texture_bind(&s_gl.vram_read);
}

/* With a shader that reads them from the buffer they go to */
static void write_with_shader(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask)
{
   const uint32_t          num_bytes = GPU_XY_W(size) * GPU_XY_H(size) * (uint32_t)sizeof(uint16_t);
   gpu_hw_write_uniforms_t uniforms;
   gpu_rect_t              bounds;
   uint32_t                offset;

   memcpy(gl_stream_buffer_map(&s_gl.upload_buffer, sizeof(uint16_t), num_bytes, &offset), data, num_bytes);
   gl_stream_buffer_unmap(&s_gl.upload_buffer, num_bytes);
   glBindBuffer(s_gl.upload_buffer.target, 0);

   gl_program_use(s_gl.write_program);
   if (s_gl.upload_mode == UPLOAD_STORAGE_BUFFER)
      glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, s_gl.upload_buffer.id);
   else
      glBindTexture(GL_TEXTURE_BUFFER, s_gl.upload_texture);
   gpu_hw_write_uniforms(&uniforms, position, size, offset / (uint32_t)sizeof(uint16_t), set_mask);
   upload_uniforms(&uniforms, sizeof(uniforms));

   gpu_hw_transfer_bounds(&bounds, position, size);
   glScissor(SCALED_BOUNDS(bounds, g_gpu_hw.resolution_scale));
   glDisable(GL_BLEND);
   set_transfer_depth_func(check_mask);
   draw_screen();
   restore_api_state();
}

/* Converted, and with the lines in the order they have here */
static void write_with_copy(uint32_t position, uint32_t size, const void *data, bool set_mask)
{
   const uint32_t  width     = GPU_XY_W(size);
   const uint32_t  height    = GPU_XY_H(size);
   const uint32_t  num_bytes = width * height * (uint32_t)sizeof(uint32_t);
   const uint32_t  scale     = g_gpu_hw.resolution_scale;
   const uint16_t  mask_or   = set_mask ? 0x8000u : 0;
   const GLint     x         = (GLint)GPU_XY_W(position);
   const GLint     y         = (GLint)(VRAM_HEIGHT - GPU_XY_H(position) - height);
   const uint16_t *line      = (const uint16_t*)data + width * height;
   uint32_t       *out;
   uint32_t        offset, row, column;

   out = (uint32_t*)gl_stream_buffer_map(&s_gl.upload_buffer, sizeof(uint32_t), num_bytes, &offset);
   for (row = 0; row < height; row++)
   {
      line -= width;
      for (column = 0; column < width; column++)
      {
         const uint16_t pixel = line[column] | mask_or;
         *out++ = VRAM_RGBA5551_TO_RGBA8888(pixel);
      }
   }
   gl_stream_buffer_unmap(&s_gl.upload_buffer, num_bytes);
   g_gpu_hw.mask_depth_stale = true;

   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, s_gl.upload_buffer.id);
   gl_texture_bind((scale > 1) ? &s_gl.vram_encoding : &s_gl.vram);
   glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, (GLsizei)width, (GLsizei)height, GL_RGBA, GL_UNSIGNED_BYTE,
         (const void*)(uintptr_t)offset);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   gl_texture_bind(&s_gl.vram_read);

   if (scale > 1)
   {
      const GLint right = x + (GLint)width;
      const GLint top   = y + (GLint)height;
      glDisable(GL_SCISSOR_TEST);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, s_gl.vram_encoding.framebuffer);
      glBlitFramebuffer(x, y, right, top, x * (GLint)scale, y * (GLint)scale, right * (GLint)scale,
            top * (GLint)scale, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      glEnable(GL_SCISSOR_TEST);
   }
}

static void update_vram(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask)
{
   const texture_replacement_t *replacement;

   gpu_hw_begin_write(position, size, data, set_mask, check_mask);
   if (s_gl.upload_mode != UPLOAD_COPY)
      write_with_shader(position, size, data, set_mask, check_mask);
   else if (check_mask || GPU_HW_IS_WRAPPED(position, size))
   {
      /* The software renderer does it, in all of VRAM. */
      const uint32_t whole = GPU_XY(VRAM_WIDTH, VRAM_HEIGHT);
      read_vram(0, whole);
      if (!g_gpu.software_readbacks)
         gpu_sw_update_vram(position, size, data,
               (set_mask ? GPU_PARAM_SET_MASK : 0u) | (check_mask ? GPU_PARAM_CHECK_MASK : 0u));
      write_with_copy(0, whole, g_vram, false);
   }
   else
      write_with_copy(position, size, data, set_mask);

   /* Over the pixels it stands for, so that the mask bit is there as well. */
   /* A scaled blit cannot go to a multisampled framebuffer. */
   if (!check_mask && g_gpu_hw.multisamples == 1 &&
         (replacement = texture_replacements_find(data, GPU_XY_W(size) * GPU_XY_H(size))))
      draw_replacement(replacement, position, size);
}

static void copy_vram(uint32_t source, uint32_t destination, uint32_t size)
{
   const bool can_copy = gl_caps.version_4_3 || gl_caps.es_version_3_2 || gl_caps.EXT_copy_image || gl_caps.OES_copy_image;

   /* Without that it is a blit, for which the same framebuffer cannot be both on every driver. */
   if (gpu_hw_begin_copy(source, destination, size, false, !can_copy))
   {
      gpu_hw_copy_uniforms_t uniforms;
      gpu_rect_t             bounds;

      gpu_hw_copy_uniforms(&uniforms, source, destination, size);
      upload_uniforms(&uniforms, sizeof(uniforms));
      gpu_hw_transfer_bounds(&bounds, destination, size);
      glDisable(GL_SCISSOR_TEST);
      glDisable(GL_BLEND);
      set_transfer_depth_func(GPU_HW_IS_CHECKING_MASK());
      glViewport(SCALED_BOUNDS(bounds, g_gpu_hw.resolution_scale));
      gl_texture_bind(&s_gl.vram_read);
      gl_program_use(s_gl.copy_program);
      draw_screen();
      restore_api_state();
   }
   else
   {
      const uint32_t scale  = g_gpu_hw.resolution_scale;
      const uint32_t width  = GPU_XY_W(size) * scale;
      const uint32_t height = GPU_XY_H(size) * scale;
      const uint32_t from_x = GPU_XY_W(source) * scale;
      const uint32_t to_x   = GPU_XY_W(destination) * scale;
      const GLint    from_y = FLIP_Y((GPU_XY_H(source) + GPU_XY_H(size)) * scale);
      const GLint    to_y   = FLIP_Y((GPU_XY_H(destination) + GPU_XY_H(size)) * scale);

      if (copy_image(&s_gl.vram, from_x, from_y, &s_gl.vram, to_x, to_y, width, height))
         return;
      glDisable(GL_SCISSOR_TEST);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, s_gl.vram_read.framebuffer);
      glBlitFramebuffer((GLint)from_x, from_y, (GLint)(from_x + width), from_y + (GLint)height, (GLint)to_x, to_y,
            (GLint)(to_x + width), to_y + (GLint)height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      glEnable(GL_SCISSOR_TEST);
   }
}

/* Batches */

static void map_vertices(uint32_t count)
{
   uint32_t offset;
   g_gpu_hw.vertices     = (gpu_hw_vertex_t*)gl_stream_buffer_map(&s_gl.vertex_buffer, sizeof(gpu_hw_vertex_t),
         count * (uint32_t)sizeof(gpu_hw_vertex_t), &offset);
   g_gpu_hw.vertices_end = g_gpu_hw.vertices + GL_STREAM_BUFFER_SPACE(s_gl.vertex_buffer) / sizeof(gpu_hw_vertex_t);
   g_gpu_hw.base_vertex  = offset / (uint32_t)sizeof(gpu_hw_vertex_t);
}

static void unmap_vertices(uint32_t used)
{
   gl_stream_buffer_unmap(&s_gl.vertex_buffer, used * (uint32_t)sizeof(gpu_hw_vertex_t));
}

static void upload_batch_uniforms(void)
{
   upload_uniforms(&g_gpu_hw.uniforms, sizeof(g_gpu_hw.uniforms));
   g_gpu_hw.uniforms_dirty = false;
}

static void draw_batch(gpu_hw_render_mode_t mode, uint32_t base_vertex, uint32_t count)
{
   const GLuint program = batch_program(mode, g_gpu_hw.batch.texture_mode);
   if (!program)
      return;
   gl_program_use(program);
   if (s_gl.transparency_mode != g_gpu_hw.batch.transparency_mode || s_gl.render_mode != mode)
   {
      s_gl.transparency_mode = g_gpu_hw.batch.transparency_mode;
      s_gl.render_mode       = mode;
      set_blending();
   }
   set_batch_depth_func();
   set_clip_origin(true);
   glDrawArrays(GL_TRIANGLES, (GLint)base_vertex, (GLsizei)count);
}

/* The picture */

/* Shows width x height of a texture from left, top on, in lines of the console's order. */
static void show_texture(const gl_texture_t *texture, uint32_t left, uint32_t top, uint32_t width, uint32_t height)
{
   gpu_hw_set_display_texture((void*)(uintptr_t)texture->id, texture->width, texture->height, (int32_t)left,
         (int32_t)(texture->height - top), (int32_t)width, -(int32_t)height);
}

/* The same with the average of each block of pixels, from left and the line bottom on in the source */
static void show_downsampled(const gl_texture_t *source, uint32_t left, uint32_t bottom, uint32_t width,
      uint32_t height)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;

   left   /= scale;
   bottom /= scale;
   width  /= scale;
   height /= scale;
   glDisable(GL_BLEND);
   glDisable(GL_DEPTH_TEST);
   glDisable(GL_SCISSOR_TEST);
   glViewport((GLint)left, (GLint)bottom, (GLsizei)width, (GLsizei)height);
   gl_texture_bind(source);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.downsample.framebuffer);
   gl_program_use(s_gl.downsample_program);
   draw_screen();
   restore_api_state();
   show_texture(&s_gl.downsample, left, s_gl.downsample.height - bottom - height, width, height);
}

static void clear_display(void)
{
   host_display_clear_texture(g_gpu.display);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.display.framebuffer);
   glDisable(GL_SCISSOR_TEST);
   glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
   glClear(GL_COLOR_BUFFER_BIT);
   glEnable(GL_SCISSOR_TEST);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.vram_framebuffer);
}

static void update_display(void)
{
   const gpu_crtc_t              *crtc       = &g_gpu.crtc;
   const bool                     is_24bit   = GPU_HW_IS_DISPLAY_24BIT();
   const gpu_hw_interlaced_mode_t interlaced = GPU_HW_INTERLACED_MODE();
   const uint32_t                 scale      = is_24bit ? 1u : g_gpu_hw.resolution_scale;
   const uint32_t                 left       = crtc->display_vram_left * scale;
   const uint32_t                 top        = crtc->display_vram_top * scale;
   const uint32_t                 width      = crtc->display_vram_width * scale;
   const uint32_t                 height     = crtc->display_vram_height * scale;
   gpu_hw_display_uniforms_t      uniforms;

   gpu_set_display_parameters();
   if (GPU_IS_DISPLAY_DISABLED())
   {
      host_display_clear_texture(g_gpu.display);
      return;
   }

   if (!is_24bit && interlaced == GPU_HW_INTERLACED_NONE && s_gl.vram.samples <= 1 &&
         left + width <= s_gl.vram.width && top + height <= s_gl.vram.height)
   {
      /* Straight from VRAM */
      if (GPU_HW_IS_DOWNSAMPLING())
         show_downsampled(&s_gl.vram, left, s_gl.vram.height - top - height, width, height);
      else
         show_texture(&s_gl.vram, left, top, width, height);
      return;
   }

   uniforms.field_offset     = (interlaced != GPU_HW_INTERLACED_NONE) ? crtc->interlaced_field : 0;
   uniforms.vram_x           = GPU_DISPLAY_START_X() * scale;
   uniforms.vram_y           = s_gl.vram.height - top - uniforms.field_offset -
      ((interlaced == GPU_HW_INTERLACED_SEPARATE) ? (height / 2u) : height);
   uniforms.crop_left        = GPU_DISPLAY_CROP_LEFT() * scale;
   uniforms.resolution_scale = g_gpu_hw.resolution_scale;
   uniforms.pad              = 0;

   glDisable(GL_BLEND);
   glDisable(GL_SCISSOR_TEST);
   glDisable(GL_DEPTH_TEST);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gl.display.framebuffer);
   /* Otherwise the lines of the last field stay. */
   if (interlaced == GPU_HW_INTERLACED_NONE && (gl_caps.version_4_3 || gl_caps.es_version_3_0))
   {
      static const GLenum attachment = GL_COLOR_ATTACHMENT0;
      glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &attachment);
   }
   gl_texture_bind(&s_gl.vram);
   gl_program_use(s_gl.display_programs[is_24bit][interlaced]);
   upload_uniforms(&uniforms, sizeof(uniforms));
   glViewport(0, 0, (GLsizei)width, (GLsizei)height);
   draw_screen();
   restore_api_state();

   if (GPU_HW_IS_DOWNSAMPLING())
      show_downsampled(&s_gl.display, 0, 0, width, height);
   else
      show_texture(&s_gl.display, 0, s_gl.display.height - height, width, height);
}

static void update_settings(void)
{
   const uint32_t whole       = GPU_XY(VRAM_WIDTH, VRAM_HEIGHT);
   const uint32_t changed     = gpu_hw_update_settings();
   const bool     framebuffer = (changed & (GPU_HW_CHANGED_FRAMEBUFFER | GPU_HW_CHANGED_DOWNSAMPLING)) != 0;

   if (framebuffer)
   {
      restore_api_state();
      read_vram(0, whole);
      reset_api_state();
      host_display_clear_texture(g_gpu.display);
      create_framebuffer();
   }

   /* The batch programs of other filters stay, so that going back to one is quick. */
   if (changed & GPU_HW_CHANGED_SHADERS)
      make_programs();
   else
   {
      if (changed & GPU_HW_CHANGED_CHROMA)
         make_display_programs();
      if (changed & GPU_HW_CHANGED_FILTER)
         precompile_batch_programs();
      if (framebuffer)
         make_scale_programs();
   }

   if (framebuffer)
   {
      restore_api_state();
      update_vram(0, whole, g_vram, false, false);
      if (!g_gpu_hw.pgxp_depth_buffer)
         update_depth_buffer_from_mask();
      update_display();
      reset_api_state();
   }
}

static const gpu_hw_driver_t s_driver =
{
   update_vram_read_texture,
   update_depth_buffer_from_mask,
   clear_depth_buffer,
   set_scissor,
   map_vertices,
   unmap_vertices,
   upload_batch_uniforms,
   draw_batch
};

static bool initialize(void)
{
   char shader_cache[2048];

   memset(&s_gl, 0, sizeof(s_gl));
   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_OPENGL)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The display is not an OpenGL one");
      return false;
   }
   s_gl.gles              = host_display_opengl_is_gles(g_gpu.display);
   s_gl.binding_layout    = gl_shaders_have_binding_layout();
   s_gl.have_clip_origin  = gl_shaders_have_clip_origin();
   s_gl.transparency_mode = GPU_TRANSPARENCY_MODE_DISABLED;
   if (!is_supported())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR,
            "The driver or hardware is not recent enough: it takes OpenGL 3.1 or OpenGL ES 3.0");
      return false;
   }

   find_capabilities();
   gpu_hw_initialize(&s_driver);
   if (!create_framebuffer() || !create_buffers())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the framebuffer or the buffers");
      return false;
   }

   host_shader_cache_directory(shader_cache, sizeof(shader_cache));
   gl_shader_cache_open(&s_gl.shader_cache, shader_cache, s_gl.gles, SHADER_CACHE_VERSION);
   gl_shaders_initialize(s_gl.gles);
   if (!make_programs())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to compile the programs");
      return false;
   }
   restore_api_state();
   return true;
}

const gpu_renderer_t g_gpu_opengl_renderer =
{
   initialize,
   destroy,
   reset,
   update_settings,
   do_vram_texture,
   gpu_hw_state_loaded,
   reset_api_state,
   restore_api_state,
   read_vram,
   fill_vram,
   update_vram,
   copy_vram,
   gpu_hw_draw,
   gpu_hw_flush,
   clear_display,
   update_display
};

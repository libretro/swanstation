#ifndef SWANSTATION_CORE_GL_SHADERS_H
#define SWANSTATION_CORE_GL_SHADERS_H

#include "gpu_hw.h"

RETRO_BEGIN_DECLS

/* The shaders of the OpenGL renderer, which are put together from pieces for
 * the version of GLSL the context has and the settings in g_gpu_hw. Attributes,
 * samplers and uniform blocks have fixed places: say so in the shader where the
 * version allows it, and to the program where it does not. */

#define GL_SHADERS_UNIFORM_BLOCK 1 /* where the block is bound */

typedef struct gl_shader_text
{
   char    *data; /* NULL if there was no memory for it */
   uint32_t length;
   uint32_t capacity;
} gl_shader_text_t;

/* Whether batches are drawn with glClipControl's upper left origin. VRAM is upside down, and this has the
 * pixels on the left and top edges of a primitive as the console has them be in it, not those at the bottom. */
bool gl_shaders_have_clip_origin(void);

/* In a context that is current. */
void gl_shaders_initialize(bool gles);
void gl_shader_text_free(gl_shader_text_t *text);

/* Whether a batch's fragment shader has a second output, the source for blending. */
#define GL_SHADERS_HAS_DUAL_SOURCE(mode, filter) \
   (g_gpu_hw.supports_dual_source_blend && \
    ((mode) == GPU_HW_RENDER_TRANSPARENT_AND_OPAQUE || (mode) == GPU_HW_RENDER_ONLY_TRANSPARENT || \
     (filter) != GPU_TEXTURE_FILTER_NEAREST))

/* These replace what is in text. */
void gl_shader_batch_vertex(gl_shader_text_t *text, bool textured);
void gl_shader_batch_fragment(gl_shader_text_t *text, GPUTextureMode texture_mode, GPUTextureFilter filter,
      bool dual_source);
/* A triangle over all of the viewport, for the ones below */
void gl_shader_screen_vertex(gl_shader_text_t *text);
void gl_shader_display_fragment(gl_shader_text_t *text, bool is_24bit, gpu_hw_interlaced_mode_t interlaced);
void gl_shader_vram_read_fragment(gl_shader_text_t *text);
void gl_shader_vram_write_fragment(gl_shader_text_t *text, bool storage_buffer);
void gl_shader_vram_copy_fragment(gl_shader_text_t *text);
void gl_shader_vram_fill_fragment(gl_shader_text_t *text, bool wrapped, bool interlaced);
void gl_shader_update_depth_fragment(gl_shader_text_t *text);
void gl_shader_box_downsample_fragment(gl_shader_text_t *text);

RETRO_END_DECLS

#endif

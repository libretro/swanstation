#ifndef GPU_METAL_H
#define GPU_METAL_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <libretro.h>
#include <libretro_metal.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The Metal hardware renderer: everything that talks to the GPU. The
 * emulated GPU drives it through these calls, with the VRAM state it
 * tracks and the uniform data it already keeps.
 *
 * Sizes and positions are packed two to a word, as MTL_PAIR(x, y) or
 * MTL_PAIR(width, height). */
#define MTL_PAIR(a, b) ((((uint32_t)(a)) << 16) | ((uint32_t)(b) & 0xFFFFu))
#define MTL_PAIR_A(p)  ((uint32_t)(p) >> 16)
#define MTL_PAIR_B(p)  ((uint32_t)(p) & 0xFFFFu)

/* The native VRAM, and the largest area of it the display shows. */
#define MTL_VRAM_WIDTH         1024u
#define MTL_VRAM_HEIGHT        512u
#define MTL_MAX_DISPLAY_WIDTH  720u
#define MTL_MAX_DISPLAY_HEIGHT 576u

#define MTL_VERTEX_SIZE 44u

/* What selects the shaders, and the blend and depth state of a batch.
 * texture_mode is a GPUTextureMode value, render_mode a gpu_hw_render_mode_t one,
 * transparency a GPUTransparencyMode one, depth_test one of MTL_DEPTH_*. */
#define MTL_BATCH_KEY(texture_mode, render_mode, transparency, depth_test) \
  (((uint32_t)(texture_mode)) | (((uint32_t)(render_mode)) << 4) | (((uint32_t)(transparency)) << 6) | \
   (((uint32_t)(depth_test)) << 9))

/* The depth states: all of them but the first write the depth. */
#define MTL_DEPTH_OFF     0u
#define MTL_DEPTH_ALWAYS  1u
#define MTL_DEPTH_GEQUAL  2u
#define MTL_DEPTH_LEQUAL  3u
#define MTL_DEPTH_COUNT   4u

/* mtl_gpu_fill_vram() */
#define MTL_FILL_INTERLACED 1u
#define MTL_FILL_WRAPPED    2u
#define MTL_FILL_PGXP_DEPTH 4u

/* mtl_gpu_write_vram() and mtl_gpu_copy_vram() */
#define MTL_OP_DEPTH_TEST   1u
#define MTL_OP_PGXP_DEPTH   2u

/* mtl_display_params::flags */
#define MTL_DISPLAY_24BIT         1u
#define MTL_DISPLAY_SMOOTH_CHROMA 2u
#define MTL_DISPLAY_INTERLACED    4u
#define MTL_DISPLAY_INTERLEAVED   8u
#define MTL_DISPLAY_DOWNSAMPLE    16u

typedef struct mtl_context mtl_context_t;
typedef struct mtl_texture mtl_texture_t;
typedef struct mtl_gpu mtl_gpu_t;

/* What the framebuffer and the pipeline states are made for. */
typedef struct mtl_gpu_config
{
  uint32_t resolution_scale;
  uint32_t samples;
  uint32_t filter;         /* a GPUTextureFilter value */
  uint8_t sample_shading;  /* the fragment functions run for every sample */
  uint8_t no_perspective;  /* of the colours */
  uint8_t one_colour;      /* batches blend by the first colour alone, in two passes */
  uint8_t adaptive;        /* the downsampling is the adaptive one */
} mtl_gpu_config_t;

typedef struct mtl_display_params
{
  /* The frame handed to the frontend, and where the active display
   * area lies in it. */
  uint32_t frame_dims;
  uint32_t draw_pos;
  uint32_t draw_dims;
  /* Where the display starts in the scaled VRAM, x and y. */
  uint32_t vram_offset[2];
  uint32_t crop_left;
  uint32_t field_offset;
  /* How many frame pixels a native pixel covers a side. */
  uint32_t output_scale;
  /* The area a field covers in the field buffer, or a downsampling
   * pass in its source. */
  uint32_t source_dims;
  uint32_t flags;
} mtl_display_params_t;

/* --- Context: command buffers, memory the CPU writes, frames. One per
 * hardware context of the frontend. --- */

mtl_context_t* mtl_context_create(const struct retro_hw_render_interface_metal* iface);
void mtl_context_destroy(mtl_context_t* ctx);

/* The largest side of a texture, and the most samples a pixel. */
uint32_t mtl_context_max_texture_size(const mtl_context_t* ctx);
uint32_t mtl_context_max_samples(const mtl_context_t* ctx);
/* The most samples a pixel that are no more than wanted. */
uint32_t mtl_context_fit_samples(const mtl_context_t* ctx, uint32_t wanted);

/* An RGBA8 texture, with pixels or as a copy target. */
mtl_texture_t* mtl_texture_create(mtl_context_t* ctx, uint32_t dims, uint32_t samples, const void* pixels,
                                  uint32_t stride);
void mtl_texture_destroy(mtl_context_t* ctx, mtl_texture_t* tex);

/* A frame of RGBA8 pixels from the CPU, for when the software renderer has
 * to stand in: memory for it, *stride apart, and once it is written the
 * frame made of it. NULL when there is none. */
void* mtl_context_begin_pixels(mtl_context_t* ctx, uint32_t dims, uint32_t* stride);
void mtl_context_end_pixels(mtl_context_t* ctx);

/* Ends a frame: commits its work and, when show is set and
 * mtl_gpu_update_display() has rendered a frame since the last call, hands
 * that frame to the frontend, with the cursor drawn over it at (x, y) when
 * there is one. Returns the frame's size, or 0 when there is no new frame. */
uint32_t mtl_context_present(mtl_context_t* ctx, bool show, const mtl_texture_t* cursor, int32_t cursor_x,
                             int32_t cursor_y, uint32_t cursor_dims);

/* --- The emulated GPU's resources and operations --- */

mtl_gpu_t* mtl_gpu_create(mtl_context_t* ctx);
void mtl_gpu_destroy(mtl_gpu_t* gpu);

/* These two make what the configuration asks for where it is not there: the
 * pipeline states, all of those that can come to be used with it, and the
 * framebuffer, *replaced when it is a new one. False when Metal refuses any
 * of it, and then nothing is drawn. */
bool mtl_gpu_set_pipelines(mtl_gpu_t* gpu, const mtl_gpu_config_t* config);
bool mtl_gpu_set_framebuffer(mtl_gpu_t* gpu, const mtl_gpu_config_t* config, bool* replaced);
void mtl_gpu_clear_framebuffer(mtl_gpu_t* gpu, float depth);
void mtl_gpu_clear_depth(mtl_gpu_t* gpu);

/* Batch vertices are written where the GPU reads them. Returns where to
 * write and how many fit; base_vertex is what the draw of these vertices
 * takes. */
void* mtl_gpu_map_vertices(mtl_gpu_t* gpu, uint32_t required_vertices, uint32_t* space_vertices,
                           uint32_t* base_vertex);
void mtl_gpu_unmap_vertices(mtl_gpu_t* gpu, uint32_t used_vertices);
/* data is a gpu_hw_batch_uniforms_t. */
void mtl_gpu_set_batch_uniforms(mtl_gpu_t* gpu, const void* data);
void mtl_gpu_set_scissor(mtl_gpu_t* gpu, uint32_t pos, uint32_t dims);
void mtl_gpu_draw_batch(mtl_gpu_t* gpu, uint32_t batch_key, uint32_t base_vertex, uint32_t num_vertices);

/* fill is a gpu_hw_fill_uniforms_t; pos and dims are the scaled bounds. */
void mtl_gpu_fill_vram(mtl_gpu_t* gpu, const void* fill, uint32_t flags, uint32_t pos, uint32_t dims);
/* pixels are num_pixels 16-bit VRAM pixels, copied once into memory the
 * shader reads; write is a gpu_hw_write_uniforms_t whose buffer offset is 0. */
void mtl_gpu_write_vram(mtl_gpu_t* gpu, const void* pixels, uint32_t num_pixels, const void* write, uint32_t flags,
                        uint32_t pos, uint32_t dims);
/* copy is a gpu_hw_copy_uniforms_t. From the copy the batches sample, which has to
 * be up to date where it is read. */
void mtl_gpu_copy_vram(mtl_gpu_t* gpu, const void* copy, uint32_t flags, uint32_t pos, uint32_t dims);
/* Draws an image of RGBA8 pixels over an area. */
bool mtl_gpu_draw_image(mtl_gpu_t* gpu, const void* pixels, uint32_t image_dims, uint32_t stride, uint32_t pos,
                        uint32_t dims);
/* Brings the copy the batches sample up to date over a scaled area. */
void mtl_gpu_update_read_texture(mtl_gpu_t* gpu, uint32_t pos, uint32_t dims);
void mtl_gpu_update_depth_from_mask(mtl_gpu_t* gpu);

/* With several samples a pixel these two read the copy the batches sample. */

/* Reads a native-resolution area back into dst, rows dst_stride pixels
 * apart: the first texel of each pixel, or their average. Waits for the
 * GPU. */
void mtl_gpu_read_vram(mtl_gpu_t* gpu, uint32_t pos, uint32_t dims, uint16_t* dst, uint32_t dst_stride,
                       bool average);
void mtl_gpu_update_display(mtl_gpu_t* gpu, const mtl_display_params_t* params);

void mtl_gpu_clear_display(mtl_gpu_t* gpu);

/* Whole-VRAM copies to and from a texture of the VRAM's size and samples. */
bool mtl_gpu_save_vram(mtl_gpu_t* gpu, mtl_texture_t* tex);
bool mtl_gpu_load_vram(mtl_gpu_t* gpu, const mtl_texture_t* tex);

#ifdef __cplusplus
}
#endif

#endif

#ifndef GPU_DEKO3D_H
#define GPU_DEKO3D_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <libretro.h>
#include <libretro_deko3d.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The deko3d hardware renderer: everything that talks to the GPU. The
 * emulated GPU drives it through these calls, with the VRAM state it
 * tracks and the uniform data it already keeps.
 *
 * Sizes and positions are packed two to a word, as DK3D_PAIR(x, y) or
 * DK3D_PAIR(width, height). */
#define DK3D_PAIR(a, b) ((((uint32_t)(a)) << 16) | ((uint32_t)(b) & 0xFFFFu))
#define DK3D_PAIR_A(p)  ((uint32_t)(p) >> 16)
#define DK3D_PAIR_B(p)  ((uint32_t)(p) & 0xFFFFu)

/* The native VRAM, and the largest area of it the display shows. */
#define DK3D_VRAM_WIDTH         1024u
#define DK3D_VRAM_HEIGHT        512u
#define DK3D_MAX_DISPLAY_WIDTH  720u
#define DK3D_MAX_DISPLAY_HEIGHT 576u

/* An image is at most 16384 texels a side. */
#define DK3D_MAX_RESOLUTION_SCALE 16u

#define DK3D_VERTEX_SIZE 44u

/* What selects the shaders and the blend and depth state of a batch.
 * filter is a GPUTextureFilter value, texture_mode a GPUTextureMode one,
 * render_mode a gpu_hw_render_mode_t one, transparency a GPUTransparencyMode
 * one. depth_test is one of DK3D_DEPTH_*. */
#define DK3D_BATCH_KEY(filter, texture_mode, render_mode, transparency, depth_test, no_perspective) \
  (((uint32_t)(texture_mode)) | (((uint32_t)(filter)) << 4) | (((uint32_t)(render_mode)) << 7) | \
   (((uint32_t)(transparency)) << 9) | (((uint32_t)(depth_test)) << 12) | (((uint32_t)(no_perspective)) << 14))

#define DK3D_DEPTH_OFF     0u /* neither tested nor written */
#define DK3D_DEPTH_ALWAYS  1u
#define DK3D_DEPTH_GEQUAL  2u
#define DK3D_DEPTH_LEQUAL  3u

/* dk3d_gpu_fill_vram() */
#define DK3D_FILL_INTERLACED 1u
#define DK3D_FILL_WRAPPED    2u
#define DK3D_FILL_PGXP_DEPTH 4u

/* dk3d_gpu_write_vram() and dk3d_gpu_copy_vram_masked() */
#define DK3D_OP_DEPTH_TEST   1u
#define DK3D_OP_PGXP_DEPTH   2u

/* dk3d_display_params::flags */
#define DK3D_DISPLAY_24BIT         1u
#define DK3D_DISPLAY_SMOOTH_CHROMA 2u
#define DK3D_DISPLAY_INTERLACED    4u
#define DK3D_DISPLAY_INTERLEAVED   8u
#define DK3D_DISPLAY_DOWNSAMPLE    16u

typedef struct dk3d_context dk3d_context_t;
typedef struct dk3d_texture dk3d_texture_t;
typedef struct dk3d_gpu dk3d_gpu_t;

struct dk3d_display_params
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
};

/* Whether the frontend has the library, all of what is called of it. */
bool dk3d_library_present(void);

/* --- Context: queue, command memory, shaders. One per hardware
 * context of the frontend. --- */

dk3d_context_t* dk3d_context_create(const struct retro_hw_render_interface_deko3d* iface);
void dk3d_context_destroy(dk3d_context_t* ctx);

/* An RGBA8 image. With pixels it is read in place from memory the CPU
 * filled; without, it is a copy target of the same layout as the VRAM. */
dk3d_texture_t* dk3d_texture_create(dk3d_context_t* ctx, uint32_t dims, const void* pixels, uint32_t stride);
void dk3d_texture_destroy(dk3d_context_t* ctx, dk3d_texture_t* tex);

/* Ends a frame: submits its work and, when show is set and
 * dk3d_gpu_update_display() has rendered a frame since the last call,
 * hands that frame to the frontend, with the cursor drawn over it at
 * (x, y) when there is one. Returns the frame's size, or 0 when there
 * is no new frame to show. */
uint32_t dk3d_context_present(dk3d_context_t* ctx, bool show, const dk3d_texture_t* cursor, int32_t cursor_x,
                              int32_t cursor_y, uint32_t cursor_dims);

/* --- The emulated GPU's resources and operations --- */

dk3d_gpu_t* dk3d_gpu_create(dk3d_context_t* ctx);
void dk3d_gpu_destroy(dk3d_gpu_t* gpu);

/* The VRAM, its depth buffer, the copy batches sample and the field
 * buffer, at the given scale. Whatever was there before is released.
 * False when there is no memory for them, or none left for frames
 * frame_scale times the native size. */
bool dk3d_gpu_create_framebuffer(dk3d_gpu_t* gpu, uint32_t resolution_scale, uint32_t frame_scale);
void dk3d_gpu_clear_framebuffer(dk3d_gpu_t* gpu, float depth);
void dk3d_gpu_clear_depth(dk3d_gpu_t* gpu);

/* Binds the VRAM as the render target with the batch state. Every
 * other operation leaves the state this way, so this is for the start
 * of a frame's work. */
void dk3d_gpu_restore_state(dk3d_gpu_t* gpu);

/* Batch vertices are written straight into the vertex ring. Returns
 * where to write and how many fit; base_vertex is what the draw of
 * these vertices takes. */
void* dk3d_gpu_map_vertices(dk3d_gpu_t* gpu, uint32_t required_vertices, uint32_t* space_vertices,
                            uint32_t* base_vertex);
void dk3d_gpu_unmap_vertices(dk3d_gpu_t* gpu, uint32_t used_vertices);
void dk3d_gpu_set_batch_uniforms(dk3d_gpu_t* gpu, const void* data, uint32_t size);
void dk3d_gpu_set_scissor(dk3d_gpu_t* gpu, uint32_t pos, uint32_t dims);
void dk3d_gpu_draw_batch(dk3d_gpu_t* gpu, uint32_t batch_key, uint32_t base_vertex, uint32_t num_vertices);

/* fill is a gpu_hw_fill_uniforms_t; pos and dims are the scaled bounds. */
void dk3d_gpu_fill_vram(dk3d_gpu_t* gpu, const void* fill, uint32_t flags, uint32_t pos, uint32_t dims);
/* pixels are num_pixels 16-bit VRAM pixels, copied once into the upload
 * ring the shader reads; write is a gpu_hw_write_uniforms_t whose buffer
 * offset is 0. */
void dk3d_gpu_write_vram(dk3d_gpu_t* gpu, const void* pixels, uint32_t num_pixels, const void* write,
                         uint32_t flags, uint32_t pos, uint32_t dims);
/* copy is a gpu_hw_copy_uniforms_t. For copies that wrap, overlap or mask. */
void dk3d_gpu_copy_vram_masked(dk3d_gpu_t* gpu, const void* copy, uint32_t flags, uint32_t pos, uint32_t dims);
void dk3d_gpu_copy_vram(dk3d_gpu_t* gpu, uint32_t src_pos, uint32_t dst_pos, uint32_t dims);
/* Brings the copy the batches sample up to date over a scaled area. */
void dk3d_gpu_update_read_texture(dk3d_gpu_t* gpu, uint32_t pos, uint32_t dims);
void dk3d_gpu_update_depth_from_mask(dk3d_gpu_t* gpu);
/* Reads a native-resolution area back into dst, rows dst_stride pixels
 * apart: the first texel of each pixel, or their average. Waits for the
 * GPU. */
void dk3d_gpu_read_vram(dk3d_gpu_t* gpu, uint32_t pos, uint32_t dims, uint16_t* dst, uint32_t dst_stride,
                        bool average);

void dk3d_gpu_update_display(dk3d_gpu_t* gpu, const struct dk3d_display_params* params);
void dk3d_gpu_clear_display(dk3d_gpu_t* gpu);

/* Whole-VRAM copies to and from a texture of the VRAM's size. */
bool dk3d_gpu_save_vram(dk3d_gpu_t* gpu, dk3d_texture_t* tex);
bool dk3d_gpu_load_vram(dk3d_gpu_t* gpu, const dk3d_texture_t* tex);

#ifdef __cplusplus
}
#endif

#endif

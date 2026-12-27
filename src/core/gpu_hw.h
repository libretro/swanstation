#ifndef SWANSTATION_CORE_GPU_HW_H
#define SWANSTATION_CORE_GPU_HW_H

#include <boolean.h>
#include <retro_common_api.h>

#include "gpu.h"
#include "host_display.h"
#include "settings.h"

RETRO_BEGIN_DECLS

/* What the hardware renderers have in common: VRAM is a texture, drawn to
 * in batches of triangles, with a second copy of it to take textures from.
 * The mask bit is also in a depth buffer: a masked pixel has a depth, others
 * have 0, and each command that checks the bit has a smaller one than those
 * before it. With PGXP's depth mode that buffer has real depths instead. */

#define GPU_HW_VERTEX_BUFFER_SIZE  (4u * 1024u * 1024u)
#define GPU_HW_UNIFORM_BUFFER_SIZE (2u * 1024u * 1024u)
#define GPU_HW_UPLOAD_BUFFER_SIZE  (4u * 1024u * 1024u)

typedef enum
{
   GPU_HW_RENDER_OPAQUE = 0,             /* no blending */
   GPU_HW_RENDER_TRANSPARENT_AND_OPAQUE, /* each pixel as its texture says */
   GPU_HW_RENDER_ONLY_OPAQUE,            /* the same in two passes */
   GPU_HW_RENDER_ONLY_TRANSPARENT,
   GPU_HW_RENDER_MODE_COUNT
} gpu_hw_render_mode_t;

typedef enum
{
   GPU_HW_INTERLACED_NONE = 0,
   GPU_HW_INTERLACED_INTERLEAVED, /* a field is every other line in VRAM */
   GPU_HW_INTERLACED_SEPARATE,    /* or lies there on its own */
   GPU_HW_INTERLACED_COUNT
} gpu_hw_interlaced_mode_t;

typedef struct gpu_hw_vertex
{
   float    x;
   float    y;
   float    z;
   float    w;
   float    r;         /* from 0 to 1, with half a step more: the shaders round down */
   float    g;
   float    b;
   uint32_t texpage;   /* the draw mode, and above it the palette */
   float    u;
   float    v;
   uint32_t uv_limits; /* smallest U and V, largest U and V */
} gpu_hw_vertex_t;

/* The uniform blocks, as the shaders have them. */
typedef struct gpu_hw_batch_uniforms
{
   uint32_t texture_window_and[2];
   uint32_t texture_window_or[2];
   float    src_alpha_factor;
   float    dst_alpha_factor;
   uint32_t interlaced_displayed_field;
   uint32_t set_mask_while_drawing;
   uint32_t resolution_scale;
   uint32_t true_color;
   uint32_t scaled_dithering;
   uint32_t dithering;
   uint32_t interlacing;
   uint32_t pgxp_depth;
   uint32_t uv_limits;
   uint32_t render_mode;
} gpu_hw_batch_uniforms_t;

typedef struct gpu_hw_fill_uniforms
{
   uint32_t dst_x;
   uint32_t dst_y;
   uint32_t end_x;
   uint32_t end_y;
   float    fill_color[4];
   uint32_t interlaced_displayed_field;
} gpu_hw_fill_uniforms_t;

typedef struct gpu_hw_write_uniforms
{
   uint32_t dst_x;
   uint32_t dst_y;
   uint32_t end_x;
   uint32_t end_y;
   uint32_t width;
   uint32_t height;
   uint32_t buffer_base_offset; /* in pixels */
   uint32_t mask_or_bits;
   float    depth_value;
   uint32_t resolution_scale;
   uint32_t pad;
} gpu_hw_write_uniforms_t;

typedef struct gpu_hw_copy_uniforms
{
   uint32_t src_x;
   uint32_t src_y;
   uint32_t dst_x;
   uint32_t dst_y;
   uint32_t end_x;
   uint32_t end_y;
   uint32_t width;
   uint32_t height;
   uint32_t set_mask_bit;
   float    depth_value;
   uint32_t resolution_scale;
   uint32_t pad;
} gpu_hw_copy_uniforms_t;

typedef struct gpu_hw_read_uniforms
{
   uint32_t base_x;
   uint32_t base_y;
   uint32_t width;
   uint32_t height;
   uint32_t resolution_scale;
   uint32_t average; /* see GPU_HW_AVERAGES_READS */
} gpu_hw_read_uniforms_t;

typedef struct gpu_hw_display_uniforms
{
   uint32_t vram_x;
   uint32_t vram_y;
   uint32_t crop_left;
   uint32_t field_offset;
   uint32_t resolution_scale;
   uint32_t pad;
} gpu_hw_display_uniforms_t;

typedef struct gpu_hw_smoothing_uniforms
{
   float min_uv[2];
   float max_uv[2];
   float rcp_size[2];
} gpu_hw_smoothing_uniforms_t;

/* What the common part needs of a renderer besides what gpu.c does. */
typedef struct gpu_hw_driver
{
   /* Brings the copy textures come from up to date in dirty_rect. */
   void (*update_vram_read_texture)(void);
   /* Not called with PGXP's depth mode. */
   void (*update_depth_buffer_from_mask)(void);
   void (*clear_depth_buffer)(void);
   void (*set_scissor)(void); /* gpu_hw_scissor() */
   /* Room for at least count vertices, in g_gpu_hw.vertices, vertices_end and base_vertex. */
   void (*map_vertices)(uint32_t count);
   void (*unmap_vertices)(uint32_t used);
   void (*upload_batch_uniforms)(void);
   /* The vertices last unmapped. */
   void (*draw_batch)(gpu_hw_render_mode_t mode, uint32_t base_vertex, uint32_t count);
} gpu_hw_driver_t;

typedef struct gpu_hw_state
{
   const gpu_hw_driver_t *driver;

   /* The renderer says what it can do before gpu_hw_initialize(). */
   uint32_t max_resolution_scale;
   uint32_t multisample_counts; /* each as its own bit, 1 aside */
   bool     supports_per_sample_shading;
   bool     supports_dual_source_blend;
   bool     supports_adaptive_downsampling;
   bool     supports_disable_color_perspective;

   /* The settings in effect, which is what it can do of them. */
   uint32_t resolution_scale;
   uint32_t multisamples;
   bool     per_sample_shading;
   bool     true_color;
   bool     scaled_dithering;
   bool     chroma_smoothing;
   bool     disable_color_perspective;
   bool     using_uv_limits;
   bool     pgxp_depth_buffer;
   GPUTextureFilter        texture_filter;
   GPUDownsampleMode       downsample_mode;
   GPUShaderPrecompileMode shader_precompile_mode;

   /* The batch so far; all NULL when nothing is mapped. */
   gpu_hw_vertex_t *vertices;
   gpu_hw_vertex_t *vertices_end;
   gpu_hw_vertex_t *next_vertex;
   uint32_t         base_vertex;

   struct
   {
      GPUTextureMode      texture_mode;
      GPUTransparencyMode transparency_mode;
      bool                dithering;
      bool                interlacing;
      bool                check_mask;
      bool                use_depth_buffer; /* PGXP's */
   } batch;
   gpu_hw_batch_uniforms_t uniforms;
   bool                    uniforms_dirty;

   int32_t    current_depth; /* steps from the nearest */
   float      last_depth_z;
   /* Something wrote to VRAM without the mask bit's part of the depth buffer; it is made again from VRAM when the
    * bit is checked next. The renderers say so, except for copies they were told need no shader. */
   bool       mask_depth_stale;
   /* What was drawn since the copy for textures was last up to date, right and bottom exclusive. If that is
    * nothing, they are 0, and left and top the largest there is. */
   gpu_rect_t dirty_rect;
   /* Where the palette in use is from. While it is held that copy keeps what was there when it was loaded, and is
    * behind there if stale, which dirty_rect does not say. */
   gpu_rect_t palette_rect;
   bool       palette_held;
   bool       palette_stale;

   /* Where the vertices are that wait to be drawn, if that takes two passes; nothing is as above. */
   gpu_rect_t two_pass_rect;
} gpu_hw_state_t;

extern gpu_hw_state_t g_gpu_hw;

/* Whether the device cannot blend with two sources and draws both kinds of pixels in two passes. */
#define GPU_HW_NEEDS_TWO_PASSES() \
   (g_gpu_hw.batch.texture_mode != GPU_TEXTURE_MODE_DISABLED && \
    (g_gpu_hw.batch.transparency_mode == GPU_TRANSPARENCY_MODE_B_MINUS_F || \
     (!g_gpu_hw.supports_dual_source_blend && g_gpu_hw.batch.transparency_mode != GPU_TRANSPARENCY_MODE_DISABLED)))
/* These have edges that are partly transparent. */
#define GPU_HW_FILTER_BLENDS(filter) \
   ((filter) == GPU_TEXTURE_FILTER_BILINEAR || (filter) == GPU_TEXTURE_FILTER_JINC2 || \
    (filter) == GPU_TEXTURE_FILTER_XBR)
#define GPU_HW_USES_BLENDING(transparency, mode) \
   (GPU_HW_FILTER_BLENDS(g_gpu_hw.texture_filter) || \
    ((transparency) != GPU_TRANSPARENCY_MODE_DISABLED && (mode) != GPU_HW_RENDER_ONLY_OPAQUE))
/* Half of what is there, for a half transparent pixel. The console averages 5 bits a channel and rounds down. The
 * blend can only round to the nearest, of 8 bits: so without true color it takes this much of what is there, and the
 * batch shaders 0.22 from their half. Of any two colors 99.8% then have the console's average, where halves had 75%,
 * and of one more blended on top 98.9%. The rest are one step off, as the picture has fractions of a step. */
#define GPU_HW_HALF_B() (g_gpu_hw.true_color ? 0.5f : 0.4975f)
/* Whether the CPU gets the mean of a pixel's texels. It is as smooth as the picture is with downsampling, but what
 * the console has is one color: text, palettes and masks that were drawn are to stay as they are. */
#define GPU_HW_AVERAGES_READS() (g_gpu_hw.downsample_mode != GPU_DOWNSAMPLE_MODE_DISABLED)
#define GPU_HW_IS_DISPLAY_24BIT() ((g_gpu.stat & GPUSTAT_DISPLAY_24BIT) != 0)
#define GPU_HW_IS_CHECKING_MASK() ((g_gpu.stat & GPUSTAT_CHECK_MASK) != 0)
#define GPU_HW_IS_DOWNSAMPLING() \
   (g_gpu_hw.downsample_mode != GPU_DOWNSAMPLE_MODE_DISABLED && !GPU_HW_IS_DISPLAY_24BIT())
#define GPU_HW_INTERLACED_MODE() \
   (!GPU_IS_INTERLACED_DISPLAY_ENABLED() ? GPU_HW_INTERLACED_NONE : \
    (g_gpu.stat & GPUSTAT_VERTICAL_RESOLUTION) ? GPU_HW_INTERLACED_INTERLEAVED : GPU_HW_INTERLACED_SEPARATE)
/* The part of what is written next in the depth buffer. */
#define GPU_HW_CURRENT_DEPTH() (1.0f - ((float)g_gpu_hw.current_depth / 65535.0f))

/* Whether a batch can come to use a shader: modes that are the same as others and combinations that are not drawn
 * are left out. */
bool gpu_hw_is_batch_shader_used(gpu_hw_render_mode_t mode, GPUTextureMode texture_mode, bool dual_source_blend);

/* The common part of a renderer's initialize, destroy and reset */
void gpu_hw_initialize(const gpu_hw_driver_t *driver);
void gpu_hw_destroy(void);
void gpu_hw_reset(bool clear_vram);

/* What gpu_hw_update_settings() found to be different */
#define GPU_HW_CHANGED_FRAMEBUFFER (1u << 0) /* its size or samples */
#define GPU_HW_CHANGED_FILTER      (1u << 1) /* the texture filter */
#define GPU_HW_CHANGED_COLOR       (1u << 2) /* true colour or scaled dithering, which are also uniforms */
#define GPU_HW_CHANGED_SCALE       (1u << 3) /* the resolution, which is a uniform too */
#define GPU_HW_CHANGED_SHADERS     (1u << 4) /* something else that every shader depends on */
#define GPU_HW_CHANGED_CHROMA      (1u << 5) /* only the display's shaders depend on it */
#define GPU_HW_CHANGED_DOWNSAMPLING (1u << 6)
uint32_t gpu_hw_update_settings(void);
GPUDownsampleMode gpu_hw_downsample_mode(uint32_t resolution_scale);

/* These are a renderer's state_loaded, draw and flush. */
void gpu_hw_state_loaded(void);
void gpu_hw_draw(void);
void gpu_hw_flush(void);

/* What every renderer does ahead of its fill_vram and update_vram; the
 * software renderer that runs alongside gets them from here. */
void gpu_hw_begin_fill(uint32_t position, uint32_t size, uint32_t color);
void gpu_hw_begin_write(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask);
/* And of its copy_vram. True if it takes the shader, as it does over an edge, onto itself, with the mask bit or if
 * the renderer says so. The copy for textures is up to date for the shader, or if from_read_texture says that
 * the renderer copies from there anyway. */
bool gpu_hw_begin_copy(uint32_t source, uint32_t destination, uint32_t size, bool needs_shader,
      bool from_read_texture);

void gpu_hw_fill_uniforms(gpu_hw_fill_uniforms_t *uniforms, uint32_t position, uint32_t size, uint32_t color);
void gpu_hw_write_uniforms(gpu_hw_write_uniforms_t *uniforms, uint32_t position, uint32_t size,
      uint32_t buffer_offset, bool set_mask);
void gpu_hw_copy_uniforms(gpu_hw_copy_uniforms_t *uniforms, uint32_t source, uint32_t destination, uint32_t size);

/* Whether a transfer goes around at an edge. */
#define GPU_HW_IS_WRAPPED(position, size) \
   (GPU_XY_W(position) + GPU_XY_W(size) > VRAM_WIDTH || GPU_XY_H(position) + GPU_XY_H(size) > VRAM_HEIGHT)
/* What a transfer touches, right and bottom exclusive: all the way across where it goes over an edge. */
void gpu_hw_transfer_bounds(gpu_rect_t *bounds, uint32_t position, uint32_t size);
/* The same for reading back, which goes by two pixels at a time: it starts and ends on such a pair. */
void gpu_hw_read_bounds(gpu_rect_t *bounds, uint32_t position, uint32_t size);
/* The drawing area in the VRAM texture, right and bottom exclusive. */
void gpu_hw_scissor(gpu_rect_t *scissor);
/* All of VRAM is another one. */
void gpu_hw_set_all_dirty(void);
/* Brings the copy for textures up to date. */
/* Of all of VRAM: a palette that is held but has been written over since is lost for it. */
void gpu_hw_update_read_texture(void);

/* What is on screen next, as host_display.h has it, in RGBA8. */
void gpu_hw_set_display_texture(void *texture, uint32_t width, uint32_t height, int32_t view_x, int32_t view_y,
      int32_t view_width, int32_t view_height);

/* Adaptive downsampling */
uint32_t gpu_hw_adaptive_mip_levels(void);
void gpu_hw_smoothing_uniforms(gpu_hw_smoothing_uniforms_t *uniforms, uint32_t level, uint32_t left, uint32_t top,
      uint32_t width, uint32_t height, uint32_t texture_width, uint32_t texture_height);

/* The renderers there are */
extern const gpu_renderer_t g_gpu_opengl_renderer;
extern const gpu_renderer_t g_gpu_vulkan_renderer;
#ifdef _WIN32
extern const gpu_renderer_t g_gpu_d3d11_renderer;
extern const gpu_renderer_t g_gpu_d3d12_renderer;
#endif
#ifdef __SWITCH__
extern const gpu_renderer_t g_gpu_deko3d_renderer;
#endif
#ifdef HAVE_METAL
extern const gpu_renderer_t g_gpu_metal_renderer;
#endif

RETRO_END_DECLS

#endif

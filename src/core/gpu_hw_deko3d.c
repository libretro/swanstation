#include "gpu_hw.h"

#include <stdlib.h>
#include <string.h>

#include "common/log.h"
#include "gpu_backend.h"
#include "gpu_deko3d.h"
#include "host_interface.h"

static const char s_channel[] = "GPU_HW_Deko3D";

/* Between the emulator's display and GPU and the deko3d renderer in gpu_deko3d.c, which has everything that talks
 * to the hardware. */

/* The renderer has these in its own terms. */
typedef char vertex_size_check[(sizeof(gpu_hw_vertex_t) == DK3D_VERTEX_SIZE) ? 1 : -1];
typedef char batch_uniforms_size_check[(sizeof(gpu_hw_batch_uniforms_t) == 64) ? 1 : -1];
typedef char fill_uniforms_size_check[(sizeof(gpu_hw_fill_uniforms_t) == 36) ? 1 : -1];
typedef char write_uniforms_size_check[(sizeof(gpu_hw_write_uniforms_t) == 44) ? 1 : -1];
typedef char copy_uniforms_size_check[(sizeof(gpu_hw_copy_uniforms_t) == 48) ? 1 : -1];

/* Display */

typedef struct deko3d_display
{
   host_display_t  base;
   dk3d_context_t *context;
} deko3d_display_t;

typedef struct deko3d_texture
{
   host_display_texture_t base;
   dk3d_context_t        *context;
} deko3d_texture_t;

bool host_display_deko3d_request_context(struct retro_hw_render_callback *callback)
{
   if (!dk3d_library_present())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The frontend has no deko3d for its cores");
      return false;
   }
   callback->context_type = RETRO_HW_CONTEXT_DEKO3D;
   return g_retro_environment_callback(RETRO_ENVIRONMENT_SET_HW_RENDER, callback);
}

static host_display_t *display_create(struct retro_hw_render_callback *callback, const char *shader_cache)
{
   struct retro_hw_render_interface *iface   = NULL;
   deko3d_display_t                 *display;

   (void)callback;
   (void)shader_cache;
   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to get HW render interface");
      return NULL;
   }
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_DEKO3D ||
         iface->interface_version != RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unexpected HW interface - type %u version %u",
            (unsigned)iface->interface_type, iface->interface_version);
      return NULL;
   }

   if (!(display = (deko3d_display_t*)calloc(1, sizeof(*display))))
      return NULL;
   display->context = dk3d_context_create((const struct retro_hw_render_interface_deko3d*)iface);
   if (display->context)
      return &display->base;
   Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the deko3d queue, command memory or shaders");
   free(display);
   return NULL;
}

static void display_destroy(host_display_t *base)
{
   dk3d_context_destroy(((deko3d_display_t*)base)->context);
   free(base);
}

/* Everything the display has lives and dies with the context, and the
 * interface that was made with stays valid until the frontend destroys it. */
static void display_suspend(host_display_t *base)
{
   (void)base;
}

static bool display_resume(host_display_t *base, struct retro_hw_render_callback *callback)
{
   (void)base;
   (void)callback;
   return true;
}

static host_display_texture_t *display_create_texture(host_display_t *base, uint32_t size, uint32_t samples,
      const uint32_t *pixels)
{
   deko3d_texture_t *texture;

   if (samples != 1 || !(texture = (deko3d_texture_t*)calloc(1, sizeof(*texture))))
      return NULL;
   texture->base.driver  = base->driver;
   texture->base.size    = size;
   texture->base.samples = 1;
   texture->context      = ((deko3d_display_t*)base)->context;
   texture->base.handle  = dk3d_texture_create(texture->context,
         DK3D_PAIR(HOST_SIZE_WIDTH(size), HOST_SIZE_HEIGHT(size)), pixels,
         HOST_SIZE_WIDTH(size) * (uint32_t)sizeof(uint32_t));
   if (texture->base.handle)
      return &texture->base;
   free(texture);
   return NULL;
}

static void display_destroy_texture(host_display_texture_t *base)
{
   dk3d_texture_destroy(((deko3d_texture_t*)base)->context, (dk3d_texture_t*)base->handle);
   free(base);
}

/* Without a picture from the CPU: the software renderer has a display of its own. */
static bool display_supports_format(const host_display_t *base, host_pixel_format_t format)
{
   (void)base;
   (void)format;
   return false;
}

static bool display_begin_pixels(host_display_t *base, host_pixel_format_t format, uint32_t size, void **pixels,
      uint32_t *pitch)
{
   (void)base;
   (void)format;
   (void)size;
   (void)pixels;
   (void)pitch;
   return false;
}

static void display_end_pixels(host_display_t *base)
{
   (void)base;
}

static void display_render(host_display_t *base)
{
   const dk3d_texture_t *cursor      = NULL;
   uint32_t              cursor_dims = 0;
   uint32_t              dims;
   int32_t               rect[4];

   rect[0] = 0;
   rect[1] = 0;
   if (base->texture && host_display_crosshair_rect(base, base->texture_size, rect))
   {
      cursor      = (const dk3d_texture_t*)base->crosshair->handle;
      cursor_dims = DK3D_PAIR(rect[2], rect[3]);
   }

   /* Without a new frame the frontend shows the last one again. */
   dims = dk3d_context_present(((deko3d_display_t*)base)->context, base->texture != NULL, cursor, rect[0], rect[1],
         cursor_dims);
   if (dims == 0)
      g_retro_video_refresh_callback(NULL, 0, 0, 0);
   else
      g_retro_video_refresh_callback(RETRO_HW_FRAME_BUFFER_VALID, DK3D_PAIR_A(dims), DK3D_PAIR_B(dims), 0);
}

const host_display_driver_t g_host_display_deko3d =
{
   GPU_RENDERER_HARDWARE_DEKO3D,
   display_create,
   display_destroy,
   display_suspend,
   display_resume,
   display_render,
   display_create_texture,
   display_destroy_texture,
   display_supports_format,
   display_begin_pixels,
   display_end_pixels
};

/* GPU */

static dk3d_gpu_t *s_gpu;

/* An area as the renderer takes it */
#define BOUNDS_START(bounds, scale) DK3D_PAIR((bounds).left * (scale), (bounds).top * (scale))
#define BOUNDS_SIZE(bounds, scale) \
   DK3D_PAIR(((bounds).right - (bounds).left) * (scale), ((bounds).bottom - (bounds).top) * (scale))

/* How many times the native size the frames handed to the frontend are */
#define FRAME_SCALE() \
   ((g_gpu_hw.downsample_mode != GPU_DOWNSAMPLE_MODE_DISABLED) ? 1u : g_gpu_hw.resolution_scale)

static bool create_framebuffer(void)
{
   const uint32_t wanted_scale = g_gpu_hw.resolution_scale;

   /* Where the memory does not go round, the largest scale it does for. */
   while (!dk3d_gpu_create_framebuffer(s_gpu, g_gpu_hw.resolution_scale, FRAME_SCALE()))
   {
      if (g_gpu_hw.resolution_scale == 1)
         return false;
      g_gpu_hw.resolution_scale--;
      g_gpu_hw.downsample_mode = gpu_hw_downsample_mode(g_gpu_hw.resolution_scale);
   }
   if (g_gpu_hw.resolution_scale != wanted_scale)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "No memory for a %ux framebuffer, using %ux",
            (unsigned)wanted_scale, (unsigned)g_gpu_hw.resolution_scale);
      g_gpu_hw.uniforms.resolution_scale = g_gpu_hw.resolution_scale;
      g_gpu_hw.uniforms_dirty            = true;
   }
   gpu_hw_set_all_dirty();
   return true;
}

static void destroy(void)
{
   gpu_hw_destroy();
   dk3d_gpu_destroy(s_gpu);
   s_gpu = NULL;
}

static void reset(bool clear_vram)
{
   gpu_hw_reset(clear_vram);
   if (!clear_vram)
      return;
   dk3d_gpu_clear_framebuffer(s_gpu, g_gpu_hw.pgxp_depth_buffer ? 1.0f : 0.0f);
   g_gpu_hw.last_depth_z = 1.0f;
}

static bool do_vram_texture(bool reading, host_display_texture_t **texture)
{
   const uint32_t size = HOST_SIZE(VRAM_WIDTH * g_gpu_hw.resolution_scale, VRAM_HEIGHT * g_gpu_hw.resolution_scale);

   if (reading)
      return dk3d_gpu_load_vram(s_gpu, (const dk3d_texture_t*)(*texture)->handle);
   if (!*texture || (*texture)->size != size)
   {
      host_display_texture_destroy(*texture);
      if (!(*texture = host_display_texture_create(g_gpu.display, size, 1, NULL)))
         return false;
   }
   return dk3d_gpu_save_vram(s_gpu, (dk3d_texture_t*)(*texture)->handle);
}

static void reset_api_state(void)
{
}

static void restore_api_state(void)
{
   dk3d_gpu_restore_state(s_gpu);
}

static void map_vertices(uint32_t count)
{
   uint32_t space, base_vertex;
   g_gpu_hw.vertices     = (gpu_hw_vertex_t*)dk3d_gpu_map_vertices(s_gpu, count, &space, &base_vertex);
   g_gpu_hw.vertices_end = g_gpu_hw.vertices + space;
   g_gpu_hw.base_vertex  = base_vertex;
}

static void unmap_vertices(uint32_t used)
{
   dk3d_gpu_unmap_vertices(s_gpu, used);
}

static void upload_batch_uniforms(void)
{
   dk3d_gpu_set_batch_uniforms(s_gpu, &g_gpu_hw.uniforms, sizeof(g_gpu_hw.uniforms));
}

static void draw_batch(gpu_hw_render_mode_t mode, uint32_t base_vertex, uint32_t count)
{
   const uint32_t depth_test = g_gpu_hw.batch.use_depth_buffer ? DK3D_DEPTH_LEQUAL
      : (g_gpu_hw.batch.check_mask ? DK3D_DEPTH_GEQUAL : DK3D_DEPTH_ALWAYS);
   dk3d_gpu_draw_batch(s_gpu, DK3D_BATCH_KEY(g_gpu_hw.texture_filter, g_gpu_hw.batch.texture_mode, mode,
            g_gpu_hw.batch.transparency_mode, depth_test, g_gpu_hw.disable_color_perspective), base_vertex, count);
}

static void set_scissor(void)
{
   gpu_rect_t scissor;
   gpu_hw_scissor(&scissor);
   dk3d_gpu_set_scissor(s_gpu, BOUNDS_START(scissor, 1u), BOUNDS_SIZE(scissor, 1u));
}

static void update_vram_read_texture(void)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;
   dk3d_gpu_update_read_texture(s_gpu, BOUNDS_START(g_gpu_hw.dirty_rect, scale),
         BOUNDS_SIZE(g_gpu_hw.dirty_rect, scale));
}

static void update_depth_buffer_from_mask(void)
{
   dk3d_gpu_update_depth_from_mask(s_gpu);
}

static void clear_depth_buffer(void)
{
   dk3d_gpu_clear_depth(s_gpu);
   g_gpu_hw.last_depth_z = 1.0f;
}

static void read_vram(uint32_t position, uint32_t size)
{
   gpu_rect_t bounds;

   if (g_gpu.software_readbacks)
   {
      gpu_backend_sync(false);
      return;
   }
   gpu_hw_read_bounds(&bounds, position, size);
   dk3d_gpu_read_vram(s_gpu, BOUNDS_START(bounds, 1u), BOUNDS_SIZE(bounds, 1u),
         &g_vram[bounds.top * VRAM_WIDTH + bounds.left], VRAM_WIDTH, GPU_HW_AVERAGES_READS());
}

static void fill_vram(uint32_t position, uint32_t size, uint32_t color)
{
   const uint32_t         scale = g_gpu_hw.resolution_scale;
   gpu_hw_fill_uniforms_t uniforms;
   gpu_rect_t             bounds;
   uint32_t               flags = 0;

   gpu_hw_begin_fill(position, size, color);
   gpu_hw_fill_uniforms(&uniforms, position, size, color);
   gpu_hw_transfer_bounds(&bounds, position, size);
   if (GPU_IS_INTERLACED_RENDERING_ENABLED())
      flags |= DK3D_FILL_INTERLACED;
   if (GPU_HW_IS_WRAPPED(position, size))
      flags |= DK3D_FILL_WRAPPED;
   if (g_gpu_hw.pgxp_depth_buffer)
      flags |= DK3D_FILL_PGXP_DEPTH;
   dk3d_gpu_fill_vram(s_gpu, &uniforms, flags, BOUNDS_START(bounds, scale), BOUNDS_SIZE(bounds, scale));
}

static uint32_t transfer_flags(bool check_mask)
{
   if (g_gpu_hw.pgxp_depth_buffer)
      return DK3D_OP_PGXP_DEPTH;
   return check_mask ? DK3D_OP_DEPTH_TEST : 0;
}

static void update_vram(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask)
{
   const uint32_t          scale = g_gpu_hw.resolution_scale;
   gpu_hw_write_uniforms_t uniforms;
   gpu_rect_t              bounds;

   gpu_hw_begin_write(position, size, data, set_mask, check_mask);
   /* The pixels start at the beginning of the buffer the shader is given. */
   gpu_hw_write_uniforms(&uniforms, position, size, 0, set_mask);
   gpu_hw_transfer_bounds(&bounds, position, size);
   dk3d_gpu_write_vram(s_gpu, data, GPU_XY_W(size) * GPU_XY_H(size), &uniforms, transfer_flags(check_mask),
         BOUNDS_START(bounds, scale), BOUNDS_SIZE(bounds, scale));
}

static void copy_vram(uint32_t source, uint32_t destination, uint32_t size)
{
   const uint32_t         scale = g_gpu_hw.resolution_scale;
   gpu_hw_copy_uniforms_t uniforms;
   gpu_rect_t             bounds;

   if (!gpu_hw_begin_copy(source, destination, size, false, false))
   {
      dk3d_gpu_copy_vram(s_gpu, DK3D_PAIR(GPU_XY_W(source) * scale, GPU_XY_H(source) * scale),
            DK3D_PAIR(GPU_XY_W(destination) * scale, GPU_XY_H(destination) * scale),
            DK3D_PAIR(GPU_XY_W(size) * scale, GPU_XY_H(size) * scale));
      return;
   }
   gpu_hw_copy_uniforms(&uniforms, source, destination, size);
   gpu_hw_transfer_bounds(&bounds, destination, size);
   dk3d_gpu_copy_vram_masked(s_gpu, &uniforms, transfer_flags(GPU_HW_IS_CHECKING_MASK()),
         BOUNDS_START(bounds, scale), BOUNDS_SIZE(bounds, scale));
}

static void clear_display(void)
{
   host_display_clear_texture(g_gpu.display);
   dk3d_gpu_clear_display(s_gpu);
}

static void update_display(void)
{
   const gpu_crtc_t              *crtc         = &g_gpu.crtc;
   const bool                     is_24bit     = GPU_HW_IS_DISPLAY_24BIT();
   const gpu_hw_interlaced_mode_t interlaced   = GPU_HW_INTERLACED_MODE();
   const uint32_t                 scale        = is_24bit ? 1u : g_gpu_hw.resolution_scale;
   const uint32_t                 frame_scale  = FRAME_SCALE();
   const uint32_t                 frame_width  = crtc->display_width * frame_scale;
   const uint32_t                 frame_height = crtc->display_height * frame_scale;
   struct dk3d_display_params     params;

   gpu_set_display_parameters();
   if (GPU_IS_DISPLAY_DISABLED() || frame_width == 0 || frame_height == 0)
   {
      host_display_clear_texture(g_gpu.display);
      return;
   }

   /* The frame is the whole display at the scale the frontend was told, with the active area drawn into it.
    * Downsampling brings it down to native resolution. */
   params.frame_dims     = DK3D_PAIR(frame_width, frame_height);
   params.draw_pos       = DK3D_PAIR(crtc->display_origin_left * frame_scale, crtc->display_origin_top * frame_scale);
   params.draw_dims      = DK3D_PAIR(crtc->display_vram_width * frame_scale, crtc->display_vram_height * frame_scale);
   params.field_offset   = (interlaced != GPU_HW_INTERLACED_NONE) ? crtc->interlaced_field : 0;
   params.vram_offset[0] = GPU_DISPLAY_START_X() * scale;
   params.vram_offset[1] = crtc->display_vram_top * scale + params.field_offset;
   params.crop_left      = GPU_DISPLAY_CROP_LEFT() * scale;
   params.output_scale   = frame_scale;
   params.source_dims    = params.draw_dims;
   params.flags          = 0;
   if (is_24bit)
      params.flags |= g_gpu_hw.chroma_smoothing ? (DK3D_DISPLAY_24BIT | DK3D_DISPLAY_SMOOTH_CHROMA)
         : DK3D_DISPLAY_24BIT;
   if (interlaced != GPU_HW_INTERLACED_NONE)
      params.flags |= DK3D_DISPLAY_INTERLACED;
   if (interlaced == GPU_HW_INTERLACED_INTERLEAVED)
      params.flags |= DK3D_DISPLAY_INTERLEAVED;
   if (GPU_HW_IS_DOWNSAMPLING())
   {
      params.flags      |= DK3D_DISPLAY_DOWNSAMPLE;
      params.source_dims = DK3D_PAIR(crtc->display_vram_width * g_gpu_hw.resolution_scale,
            crtc->display_vram_height * g_gpu_hw.resolution_scale);
   }
   dk3d_gpu_update_display(s_gpu, &params);
   gpu_hw_set_display_texture(s_gpu, frame_width, frame_height, 0, 0, (int32_t)frame_width, (int32_t)frame_height);
}

static void update_settings(void)
{
   /* The shaders read the settings from the uniform block and the draw state is chosen per batch, so only a change
    * of the framebuffer itself leaves anything to do. Downsampling changes the size of the frames, which there has
    * to be memory for as well. */
   const uint32_t whole           = GPU_XY(VRAM_WIDTH, VRAM_HEIGHT);
   const uint32_t old_frame_scale = FRAME_SCALE();

   if (!(gpu_hw_update_settings() & GPU_HW_CHANGED_FRAMEBUFFER) && FRAME_SCALE() == old_frame_scale)
      return;

   restore_api_state();
   read_vram(0, whole);
   host_display_clear_texture(g_gpu.display);
   if (!create_framebuffer())
      return;
   restore_api_state();
   update_vram(0, whole, g_vram, false, false);
   if (!g_gpu_hw.pgxp_depth_buffer)
      update_depth_buffer_from_mask();
   update_display();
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
   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_DEKO3D)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The display is not a deko3d one");
      return false;
   }
   g_gpu_hw.max_resolution_scale               = DK3D_MAX_RESOLUTION_SCALE;
   g_gpu_hw.multisample_counts                 = 0;
   g_gpu_hw.supports_dual_source_blend         = true;
   g_gpu_hw.supports_per_sample_shading        = false;
   g_gpu_hw.supports_adaptive_downsampling     = false;
   g_gpu_hw.supports_disable_color_perspective = true;
   gpu_hw_initialize(&s_driver);

   s_gpu = dk3d_gpu_create(((deko3d_display_t*)g_gpu.display)->context);
   if (!s_gpu || !create_framebuffer())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the framebuffer");
      return false;
   }
   if (!g_gpu_hw.pgxp_depth_buffer)
      update_depth_buffer_from_mask();
   restore_api_state();
   return true;
}

const gpu_renderer_t g_gpu_deko3d_renderer =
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

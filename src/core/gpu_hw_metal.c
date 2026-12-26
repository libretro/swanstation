#include "gpu_hw.h"

#include <stdlib.h>
#include <string.h>

#include "common/log.h"
#include "gpu_backend.h"
#include "gpu_metal.h"
#include "host_interface.h"
#include "texture_replacements.h"

static const char s_channel[] = "GPU_HW_Metal";

/* Between the emulator's display and GPU and the Metal renderer in gpu_metal.c, which has everything that talks to
 * the GPU. */

/* The renderer has these in its own terms. */
typedef char vertex_size_check[(sizeof(gpu_hw_vertex_t) == MTL_VERTEX_SIZE) ? 1 : -1];
typedef char batch_uniforms_size_check[(sizeof(gpu_hw_batch_uniforms_t) == 64) ? 1 : -1];
typedef char fill_uniforms_size_check[(sizeof(gpu_hw_fill_uniforms_t) == 36) ? 1 : -1];
typedef char write_uniforms_size_check[(sizeof(gpu_hw_write_uniforms_t) == 44) ? 1 : -1];
typedef char copy_uniforms_size_check[(sizeof(gpu_hw_copy_uniforms_t) == 48) ? 1 : -1];

/* Display */

typedef struct metal_display
{
   host_display_t base;
   mtl_context_t *context;
} metal_display_t;

typedef struct metal_texture
{
   host_display_texture_t base;
   mtl_context_t         *context;
} metal_texture_t;

bool host_display_metal_request_context(struct retro_hw_render_callback *callback)
{
   callback->context_type = RETRO_HW_CONTEXT_METAL;
   return g_retro_environment_callback(RETRO_ENVIRONMENT_SET_HW_RENDER, callback);
}

static host_display_t *display_create(struct retro_hw_render_callback *callback, const char *shader_cache)
{
   struct retro_hw_render_interface *iface = NULL;
   metal_display_t                  *display;

   (void)callback;
   (void)shader_cache;
   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to get HW render interface");
      return NULL;
   }
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_METAL ||
         iface->interface_version < RETRO_HW_RENDER_INTERFACE_METAL_VERSION)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unexpected HW interface - type %u version %u",
            (unsigned)iface->interface_type, iface->interface_version);
      return NULL;
   }

   if (!(display = (metal_display_t*)calloc(1, sizeof(*display))))
      return NULL;
   display->context = mtl_context_create((const struct retro_hw_render_interface_metal*)iface);
   if (display->context)
      return &display->base;
   Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "No Metal device, or no memory for its buffers");
   free(display);
   return NULL;
}

static void display_destroy(host_display_t *base)
{
   mtl_context_destroy(((metal_display_t*)base)->context);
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
   metal_texture_t *texture = (metal_texture_t*)calloc(1, sizeof(*texture));

   if (!texture)
      return NULL;
   texture->base.driver  = base->driver;
   texture->base.size    = size;
   texture->base.samples = samples;
   texture->context      = ((metal_display_t*)base)->context;
   texture->base.handle  = mtl_texture_create(texture->context,
         MTL_PAIR(HOST_SIZE_WIDTH(size), HOST_SIZE_HEIGHT(size)), samples, pixels,
         HOST_SIZE_WIDTH(size) * (uint32_t)sizeof(uint32_t));
   if (texture->base.handle)
      return &texture->base;
   free(texture);
   return NULL;
}

static void display_destroy_texture(host_display_texture_t *base)
{
   mtl_texture_destroy(((metal_texture_t*)base)->context, (mtl_texture_t*)base->handle);
   free(base);
}

/* The software renderer draws here when Metal refuses the hardware one. */
static bool display_supports_format(const host_display_t *base, host_pixel_format_t format)
{
   (void)base;
   return format == HOST_PIXEL_FORMAT_RGBA8;
}

static bool display_begin_pixels(host_display_t *base, host_pixel_format_t format, uint32_t size, void **pixels,
      uint32_t *pitch)
{
   mtl_context_t *context = ((metal_display_t*)base)->context;
   /* The picture with what is around it on the console's display */
   const uint32_t full_width  = HOST_SIZE_WIDTH(base->size) - HOST_SIZE_WIDTH(base->active_size) +
      HOST_SIZE_WIDTH(size);
   const uint32_t full_height = HOST_SIZE_HEIGHT(base->size) - HOST_SIZE_HEIGHT(base->active_size) +
      HOST_SIZE_HEIGHT(size);
   uint8_t       *memory;

   if (format != HOST_PIXEL_FORMAT_RGBA8 || HOST_SIZE_WIDTH(size) == 0 || HOST_SIZE_HEIGHT(size) == 0 ||
         !(memory = (uint8_t*)mtl_context_begin_pixels(context, MTL_PAIR(full_width, full_height), pitch)))
      return false;

   host_display_clear_borders(memory, *pitch, sizeof(uint32_t), HOST_SIZE(full_width, full_height),
         base->active_start, size);
   base->texture        = context;
   base->texture_format = format;
   base->texture_size   = HOST_SIZE(full_width, full_height);
   base->view_x         = 0;
   base->view_y         = 0;
   base->view_width     = (int32_t)full_width;
   base->view_height    = (int32_t)full_height;
   *pixels = memory + HOST_SIZE_HEIGHT(base->active_start) * *pitch +
      HOST_SIZE_WIDTH(base->active_start) * sizeof(uint32_t);
   return true;
}

static void display_end_pixels(host_display_t *base)
{
   mtl_context_end_pixels(((metal_display_t*)base)->context);
}

static void display_render(host_display_t *base)
{
   const mtl_texture_t *cursor      = NULL;
   uint32_t             cursor_dims = 0;
   uint32_t             dims;
   int32_t              rect[4];

   rect[0] = 0;
   rect[1] = 0;
   if (base->texture && host_display_crosshair_rect(base, base->texture_size, rect))
   {
      cursor      = (const mtl_texture_t*)base->crosshair->handle;
      cursor_dims = MTL_PAIR(rect[2], rect[3]);
   }

   /* Without a new frame the frontend shows the last one again. */
   dims = mtl_context_present(((metal_display_t*)base)->context, base->texture != NULL, cursor, rect[0], rect[1],
         cursor_dims);
   if (dims == 0)
      g_retro_video_refresh_callback(NULL, 0, 0, 0);
   else
      g_retro_video_refresh_callback(RETRO_HW_FRAME_BUFFER_VALID, MTL_PAIR_A(dims), MTL_PAIR_B(dims), 0);
}

const host_display_driver_t g_host_display_metal =
{
   GPU_RENDERER_HARDWARE_METAL,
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

#define MIN_OF(a, b) (((a) < (b)) ? (a) : (b))

static mtl_gpu_t *s_gpu;

/* An area as the renderer takes it */
#define BOUNDS_START(bounds, scale) MTL_PAIR((bounds).left * (scale), (bounds).top * (scale))
#define BOUNDS_SIZE(bounds, scale) \
   MTL_PAIR(((bounds).right - (bounds).left) * (scale), ((bounds).bottom - (bounds).top) * (scale))

/* How many times the native size the frames handed to the frontend are. Only the box filter goes down to that. */
#define FRAME_SCALE() \
   ((g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_BOX) ? 1u : g_gpu_hw.resolution_scale)

/* Makes the pipeline states and the framebuffer the settings ask for, those of them that are not there. */
static bool configure(bool *new_framebuffer)
{
   const uint32_t   wanted_scale = g_gpu_hw.resolution_scale;
   mtl_gpu_config_t config;

   memset(&config, 0, sizeof(config));
   config.samples        = g_gpu_hw.multisamples;
   config.filter         = (uint32_t)g_gpu_hw.texture_filter;
   config.sample_shading = g_gpu_hw.per_sample_shading ? 1 : 0;
   config.no_perspective = g_gpu_hw.disable_color_perspective ? 1 : 0;
   config.one_colour     = g_gpu_hw.supports_dual_source_blend ? 0 : 1;
   if (!mtl_gpu_set_pipelines(s_gpu, &config))
      return false;

   /* Where the memory does not go round, the largest scale it does for. */
   for (;;)
   {
      config.resolution_scale = g_gpu_hw.resolution_scale;
      config.adaptive         = (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE) ? 1 : 0;
      if (mtl_gpu_set_framebuffer(s_gpu, &config, new_framebuffer))
         break;
      if (g_gpu_hw.resolution_scale == 1)
         return false;
      if (config.adaptive)
         g_gpu_hw.resolution_scale /= 2;
      else
         g_gpu_hw.resolution_scale--;
      g_gpu_hw.downsample_mode = gpu_hw_downsample_mode(g_gpu_hw.resolution_scale);
   }
   if (g_gpu_hw.resolution_scale != wanted_scale)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "No %ux framebuffer to be had, using %ux",
            (unsigned)wanted_scale, (unsigned)g_gpu_hw.resolution_scale);
      g_gpu_hw.uniforms.resolution_scale = g_gpu_hw.resolution_scale;
      g_gpu_hw.uniforms_dirty            = true;
   }
   return true;
}

static void destroy(void)
{
   gpu_hw_destroy();
   mtl_gpu_destroy(s_gpu);
   s_gpu = NULL;
}

static void reset(bool clear_vram)
{
   gpu_hw_reset(clear_vram);
   if (!clear_vram)
      return;
   mtl_gpu_clear_framebuffer(s_gpu, g_gpu_hw.pgxp_depth_buffer ? 1.0f : 0.0f);
   g_gpu_hw.last_depth_z = 1.0f;
}

static bool do_vram_texture(bool reading, host_display_texture_t **texture)
{
   const uint32_t size = HOST_SIZE(VRAM_WIDTH * g_gpu_hw.resolution_scale, VRAM_HEIGHT * g_gpu_hw.resolution_scale);

   if (reading)
      return mtl_gpu_load_vram(s_gpu, (const mtl_texture_t*)(*texture)->handle);
   if (!*texture || (*texture)->size != size || (*texture)->samples != g_gpu_hw.multisamples)
   {
      host_display_texture_destroy(*texture);
      if (!(*texture = host_display_texture_create(g_gpu.display, size, g_gpu_hw.multisamples, NULL)))
         return false;
   }
   return mtl_gpu_save_vram(s_gpu, (mtl_texture_t*)(*texture)->handle);
}

/* The renderer binds what it needs for each draw. */
static void keep_api_state(void)
{
}

static void map_vertices(uint32_t count)
{
   uint32_t space, base_vertex;
   g_gpu_hw.vertices     = (gpu_hw_vertex_t*)mtl_gpu_map_vertices(s_gpu, count, &space, &base_vertex);
   g_gpu_hw.vertices_end = g_gpu_hw.vertices + space;
   g_gpu_hw.base_vertex  = base_vertex;
}

static void unmap_vertices(uint32_t used)
{
   mtl_gpu_unmap_vertices(s_gpu, used);
}

static void upload_batch_uniforms(void)
{
   mtl_gpu_set_batch_uniforms(s_gpu, &g_gpu_hw.uniforms);
}

static void draw_batch(gpu_hw_render_mode_t mode, uint32_t base_vertex, uint32_t count)
{
   const uint32_t depth_test = g_gpu_hw.batch.use_depth_buffer ? MTL_DEPTH_LEQUAL
      : (g_gpu_hw.batch.check_mask ? MTL_DEPTH_GEQUAL : MTL_DEPTH_ALWAYS);
   mtl_gpu_draw_batch(s_gpu, MTL_BATCH_KEY(g_gpu_hw.batch.texture_mode, mode, g_gpu_hw.batch.transparency_mode,
            depth_test), base_vertex, count);
}

static void set_scissor(void)
{
   gpu_rect_t scissor;
   gpu_hw_scissor(&scissor);
   mtl_gpu_set_scissor(s_gpu, BOUNDS_START(scissor, 1u), BOUNDS_SIZE(scissor, 1u));
}

static void update_vram_read_texture(void)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;
   mtl_gpu_update_read_texture(s_gpu, BOUNDS_START(g_gpu_hw.dirty_rect, scale),
         BOUNDS_SIZE(g_gpu_hw.dirty_rect, scale));
}

static void update_depth_buffer_from_mask(void)
{
   mtl_gpu_update_depth_from_mask(s_gpu);
}

static void clear_depth_buffer(void)
{
   mtl_gpu_clear_depth(s_gpu);
   g_gpu_hw.last_depth_z = 1.0f;
}

/* With several samples a pixel, what is shown or read back comes from the copy that batches sample. */
static void prepare_picture(void)
{
   if (g_gpu_hw.multisamples > 1)
      gpu_hw_update_read_texture();
}

static void read_vram(uint32_t position, uint32_t size)
{
   gpu_rect_t bounds;

   if (g_gpu.software_readbacks)
   {
      gpu_backend_sync(false);
      return;
   }
   prepare_picture();
   gpu_hw_read_bounds(&bounds, position, size);
   mtl_gpu_read_vram(s_gpu, BOUNDS_START(bounds, 1u), BOUNDS_SIZE(bounds, 1u),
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
      flags |= MTL_FILL_INTERLACED;
   if (GPU_HW_IS_WRAPPED(position, size))
      flags |= MTL_FILL_WRAPPED;
   if (g_gpu_hw.pgxp_depth_buffer)
      flags |= MTL_FILL_PGXP_DEPTH;
   mtl_gpu_fill_vram(s_gpu, &uniforms, flags, BOUNDS_START(bounds, scale), BOUNDS_SIZE(bounds, scale));
}

static uint32_t transfer_flags(bool check_mask)
{
   if (g_gpu_hw.pgxp_depth_buffer)
      return MTL_OP_PGXP_DEPTH;
   return check_mask ? MTL_OP_DEPTH_TEST : 0;
}

static void update_vram(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask)
{
   const uint32_t               scale      = g_gpu_hw.resolution_scale;
   const uint32_t               num_pixels = GPU_XY_W(size) * GPU_XY_H(size);
   const texture_replacement_t *replacement;
   gpu_hw_write_uniforms_t      uniforms;
   gpu_rect_t                   bounds;

   gpu_hw_begin_write(position, size, data, set_mask, check_mask);
   gpu_hw_transfer_bounds(&bounds, position, size);
   if (!check_mask && !GPU_HW_IS_WRAPPED(position, size) &&
         (replacement = texture_replacements_find(data, num_pixels)) &&
         mtl_gpu_draw_image(s_gpu, replacement->pixels, MTL_PAIR(replacement->width, replacement->height),
            replacement->width * (uint32_t)sizeof(uint32_t), BOUNDS_START(bounds, scale), BOUNDS_SIZE(bounds, scale)))
      return;

   /* The pixels start at the beginning of the buffer the shader is given. */
   gpu_hw_write_uniforms(&uniforms, position, size, 0, set_mask);
   mtl_gpu_write_vram(s_gpu, data, num_pixels, &uniforms, transfer_flags(check_mask), BOUNDS_START(bounds, scale),
         BOUNDS_SIZE(bounds, scale));
}

static void copy_vram(uint32_t source, uint32_t destination, uint32_t size)
{
   const uint32_t         scale = g_gpu_hw.resolution_scale;
   gpu_hw_copy_uniforms_t uniforms;
   gpu_rect_t             bounds;

   /* Always drawn, from the copy that batches sample: an image cannot be copied to itself. */
   gpu_hw_begin_copy(source, destination, size, true, true);
   gpu_hw_copy_uniforms(&uniforms, source, destination, size);
   gpu_hw_transfer_bounds(&bounds, destination, size);
   mtl_gpu_copy_vram(s_gpu, &uniforms, transfer_flags(GPU_HW_IS_CHECKING_MASK()), BOUNDS_START(bounds, scale),
         BOUNDS_SIZE(bounds, scale));
}

static void clear_display(void)
{
   host_display_clear_texture(g_gpu.display);
   mtl_gpu_clear_display(s_gpu);
}

static void update_display(void)
{
   const gpu_crtc_t              *crtc        = &g_gpu.crtc;
   const bool                     is_24bit    = GPU_HW_IS_DISPLAY_24BIT();
   const gpu_hw_interlaced_mode_t interlaced  = GPU_HW_INTERLACED_MODE();
   const uint32_t                 scale       = is_24bit ? 1u : g_gpu_hw.resolution_scale;
   const uint32_t                 frame_scale = FRAME_SCALE();
   /* The frame is the whole display at the scale the frontend was told, with the active area drawn into it. */
   const uint32_t                 left        = MIN_OF(crtc->display_origin_left, crtc->display_width);
   const uint32_t                 top         = MIN_OF(crtc->display_origin_top, crtc->display_height);
   const uint32_t                 width       = MIN_OF(crtc->display_vram_width, crtc->display_width - left);
   const uint32_t                 height      = MIN_OF(crtc->display_vram_height, crtc->display_height - top);
   mtl_display_params_t           params;

   gpu_set_display_parameters();
   if (GPU_IS_DISPLAY_DISABLED() || width == 0 || height == 0)
   {
      host_display_clear_texture(g_gpu.display);
      return;
   }
   prepare_picture();

   params.frame_dims     = MTL_PAIR(crtc->display_width * frame_scale, crtc->display_height * frame_scale);
   params.draw_pos       = MTL_PAIR(left * frame_scale, top * frame_scale);
   params.draw_dims      = MTL_PAIR(width * frame_scale, height * frame_scale);
   params.field_offset   = (interlaced != GPU_HW_INTERLACED_NONE) ? crtc->interlaced_field : 0;
   params.vram_offset[0] = GPU_DISPLAY_START_X() * scale;
   params.vram_offset[1] = crtc->display_vram_top * scale + params.field_offset;
   params.crop_left      = GPU_DISPLAY_CROP_LEFT() * scale;
   params.output_scale   = frame_scale;
   params.source_dims    = params.draw_dims;
   params.flags          = 0;
   if (is_24bit)
      params.flags |= g_gpu_hw.chroma_smoothing ? (MTL_DISPLAY_24BIT | MTL_DISPLAY_SMOOTH_CHROMA)
         : MTL_DISPLAY_24BIT;
   if (interlaced != GPU_HW_INTERLACED_NONE)
      params.flags |= MTL_DISPLAY_INTERLACED;
   if (interlaced == GPU_HW_INTERLACED_INTERLEAVED)
      params.flags |= MTL_DISPLAY_INTERLEAVED;
   if (GPU_HW_IS_DOWNSAMPLING())
   {
      params.flags      |= MTL_DISPLAY_DOWNSAMPLE;
      params.source_dims = MTL_PAIR(width * g_gpu_hw.resolution_scale, height * g_gpu_hw.resolution_scale);
   }
   mtl_gpu_update_display(s_gpu, &params);
   gpu_hw_set_display_texture(s_gpu, crtc->display_width * frame_scale, crtc->display_height * frame_scale, 0, 0,
         (int32_t)(crtc->display_width * frame_scale), (int32_t)(crtc->display_height * frame_scale));
}

static void update_settings(void)
{
   /* What the shaders take from the uniform block is in it by the time they run. The pipeline states are made anew
    * where they are for something else, and the VRAM is kept where its image is replaced. */
   const uint32_t whole = GPU_XY(VRAM_WIDTH, VRAM_HEIGHT);
   bool           new_framebuffer;

   /* With several samples it is read from the copy, at the scale from before. */
   gpu_hw_update_read_texture();
   if (gpu_hw_update_settings() & GPU_HW_CHANGED_FRAMEBUFFER)
      read_vram(0, whole);

   host_display_clear_texture(g_gpu.display);
   if (!configure(&new_framebuffer))
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR,
            "Metal refused the pipeline states or the framebuffer of the new settings");
      return;
   }
   if (new_framebuffer)
   {
      update_vram(0, whole, g_vram, false, false);
      if (!g_gpu_hw.pgxp_depth_buffer)
         update_depth_buffer_from_mask();
   }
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
   mtl_context_t *context;
   uint32_t       samples;
   bool           new_framebuffer, configured;

   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_METAL)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The display is not a Metal one");
      return false;
   }
   context                                     = ((metal_display_t*)g_gpu.display)->context;
   g_gpu_hw.max_resolution_scale               = mtl_context_max_texture_size(context) / VRAM_WIDTH;
   g_gpu_hw.supports_dual_source_blend         = true;
   g_gpu_hw.supports_per_sample_shading        = true;
   g_gpu_hw.supports_adaptive_downsampling     = true;
   g_gpu_hw.supports_disable_color_perspective = true;
   /* A GPU may have 4 samples and not 2. */
   g_gpu_hw.multisample_counts = 0;
   for (samples = mtl_context_max_samples(context); samples > 1; samples >>= 1)
      if (mtl_context_fit_samples(context, samples) == samples)
         g_gpu_hw.multisample_counts |= samples;
   gpu_hw_initialize(&s_driver);

   s_gpu = mtl_gpu_create(context);
   configured = s_gpu && configure(&new_framebuffer);
   if (s_gpu && !configured)
   {
      /* The shaders with a second colour to blend by are AIR 2.0, which macOS before 10.13 and iOS and tvOS before
       * 11 do not take; and it is what a driver is likeliest to refuse. The others are AIR 1.8. Without it what is
       * transparent takes two passes, and the filters that blend their edges are not to be had. */
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Metal refused to blend by a second colour, trying without");
      g_gpu_hw.supports_dual_source_blend = false;
      gpu_hw_update_settings();
      configured = configure(&new_framebuffer);
   }
   if (!configured)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR,
            "Metal refused the shaders, the pipeline states or the framebuffer");
      return false;
   }
   if (!g_gpu_hw.pgxp_depth_buffer)
      update_depth_buffer_from_mask();
   return true;
}

const gpu_renderer_t g_gpu_metal_renderer =
{
   initialize,
   destroy,
   reset,
   update_settings,
   do_vram_texture,
   gpu_hw_state_loaded,
   keep_api_state,
   keep_api_state,
   read_vram,
   fill_vram,
   update_vram,
   copy_vram,
   gpu_hw_draw,
   gpu_hw_flush,
   clear_display,
   update_display
};

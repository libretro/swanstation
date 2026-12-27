#include "gpu_hw.h"

#include <math.h>
#include <string.h>

#include "gpu_backend.h"
#include "gpu_sw_backend.h"
#include "host_interface.h"
#include "pgxp.h"

gpu_hw_state_t g_gpu_hw;

#define MIN_OF(a, b) (((a) < (b)) ? (a) : (b))
#define ABS_OF(a)    (((a) < 0) ? -(a) : (a))
#define MAX_OF(a, b) (((a) > (b)) ? (a) : (b))
#define MIN_OF3(a, b, c) MIN_OF(MIN_OF(a, b), c)
#define MAX_OF3(a, b, c) MAX_OF(MAX_OF(a, b), c)

/* The last step the depth buffer has for a command that checks the mask bit. */
#define MAX_DEPTH_STEP 65534

/* A rectangle is split where its texture repeats, and at 1x before the last texel of one that is flipped. (One that
 * starts at an odd texel sees to there being room for its pieces.) */
#define MAX_RECTANGLE_VERTICES \
   (6u * 4u * (((MAX_PRIMITIVE_WIDTH + (TEXTURE_PAGE_WIDTH - 1u)) / TEXTURE_PAGE_WIDTH) + 1u) * \
    (((MAX_PRIMITIVE_HEIGHT + (TEXTURE_PAGE_HEIGHT - 1u)) / TEXTURE_PAGE_HEIGHT) + 1u))

#define RECTS_INTERSECT(a, b) \
   ((a)->left < (b)->right && (b)->left < (a)->right && (a)->top < (b)->bottom && (b)->top < (a)->bottom)

/* Settings */

/* Drawn with coordinates that are not whole, textures reach over their edges. */
#define SHOULD_USE_UV_LIMITS() \
   (g_settings.gpu_pgxp_enable || g_settings.gpu_texture_filter != GPU_TEXTURE_FILTER_NEAREST)
#define SHOULD_DISABLE_COLOR_PERSPECTIVE() \
   (g_gpu_hw.supports_disable_color_perspective && g_settings.gpu_pgxp_enable && \
    g_settings.gpu_pgxp_texture_correction && !g_settings.gpu_pgxp_color_correction)

static uint32_t wanted_resolution_scale(void)
{
   const uint32_t max   = g_gpu_hw.max_resolution_scale;
   uint32_t       scale = g_settings.gpu_resolution_scale;

   if (scale == 0)
   {
      /* What fills the window. With all borders cropped, there is no height yet when the console starts. */
      const uint32_t height = g_gpu.crtc.display_height ? g_gpu.crtc.display_height
         : (g_gpu.console_is_pal ? 288u : 240u);
      scale = (HOST_SIZE_HEIGHT(g_gpu.display->window_size) + height - 1u) / height;
      scale = MAX_OF(scale, 1u);
   }
   scale = MIN_OF(scale, max);

   /* That halves it until it is there. */
   if (g_settings.gpu_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE && g_gpu_hw.supports_adaptive_downsampling)
      while (scale & (scale - 1u))
         scale &= scale - 1u;
   return scale;
}

GPUDownsampleMode gpu_hw_downsample_mode(uint32_t resolution_scale)
{
   if (resolution_scale == 1)
      return GPU_DOWNSAMPLE_MODE_DISABLED;
   if (g_settings.gpu_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE && !g_gpu_hw.supports_adaptive_downsampling)
      return GPU_DOWNSAMPLE_MODE_BOX;
   return g_settings.gpu_downsample_mode;
}

static GPUTextureFilter wanted_texture_filter(void)
{
   const GPUTextureFilter filter = g_settings.gpu_texture_filter;
   return (!g_gpu_hw.supports_dual_source_blend && GPU_HW_FILTER_BLENDS(filter)) ? GPU_TEXTURE_FILTER_NEAREST
      : filter;
}

/* As many as there may be without going over what is asked for */
static uint32_t wanted_multisamples(void)
{
   uint32_t samples = g_settings.gpu_multisamples;
   while (samples > 1 && !(g_gpu_hw.multisample_counts & samples))
      samples >>= 1;
   return samples;
}

static void apply_settings(uint32_t resolution_scale, uint32_t multisamples)
{
   g_gpu_hw.resolution_scale          = resolution_scale;
   g_gpu_hw.multisamples              = multisamples;
   g_gpu_hw.per_sample_shading        = g_settings.gpu_per_sample_shading && g_gpu_hw.supports_per_sample_shading;
   g_gpu_hw.true_color                = g_settings.gpu_true_color;
   g_gpu_hw.scaled_dithering          = g_settings.gpu_scaled_dithering;
   g_gpu_hw.chroma_smoothing          = g_settings.gpu_24bit_chroma_smoothing;
   g_gpu_hw.disable_color_perspective = SHOULD_DISABLE_COLOR_PERSPECTIVE();
   g_gpu_hw.using_uv_limits           = SHOULD_USE_UV_LIMITS();
   g_gpu_hw.pgxp_depth_buffer         = SETTINGS_USING_PGXP_DEPTH_BUFFER();
   g_gpu_hw.texture_filter            = wanted_texture_filter();
   g_gpu_hw.downsample_mode           = gpu_hw_downsample_mode(resolution_scale);
   g_gpu_hw.shader_precompile_mode    = g_settings.gpu_shader_precompile_mode;
}

/* The ones that are settings; the rest comes with what is drawn. */
static void set_setting_uniforms(void)
{
   g_gpu_hw.uniforms.resolution_scale = g_gpu_hw.resolution_scale;
   g_gpu_hw.uniforms.true_color       = g_gpu_hw.true_color;
   g_gpu_hw.uniforms.scaled_dithering = g_gpu_hw.scaled_dithering;
   g_gpu_hw.uniforms.pgxp_depth       = g_gpu_hw.pgxp_depth_buffer;
   g_gpu_hw.uniforms.uv_limits        = g_gpu_hw.using_uv_limits;
   g_gpu_hw.uniforms_dirty            = true;
}

/* The software renderer runs alongside if VRAM is to be read back from it. */
static void update_software_renderer(bool copy_vram)
{
   const bool wanted = g_settings.gpu_use_software_renderer_for_readbacks;
   if (g_gpu.software_readbacks == wanted)
      return;

   if (!wanted)
   {
      gpu_backend_stop();
      g_gpu.software_readbacks = false;
      return;
   }

   /* It goes on from what is there. */
   if (copy_vram)
   {
      gpu_hw_flush();
      g_gpu.renderer->read_vram(0, GPU_XY(VRAM_WIDTH, VRAM_HEIGHT));
   }
   if (!gpu_backend_start(true))
      return;
   g_gpu.software_readbacks = true;
   if (copy_vram)
   {
      gpu_backend_set_drawing_area();
      gpu_load_loaded_palette();
   }
}

static void clear_batch(void)
{
   memset(&g_gpu_hw.batch, 0, sizeof(g_gpu_hw.batch));
   memset(&g_gpu_hw.uniforms, 0, sizeof(g_gpu_hw.uniforms));
   g_gpu_hw.batch.texture_mode      = GPU_TEXTURE_MODE_DISABLED;
   g_gpu_hw.batch.transparency_mode = GPU_TRANSPARENCY_MODE_DISABLED;
   g_gpu_hw.current_depth           = 1;
   set_setting_uniforms();
}

void gpu_hw_initialize(const gpu_hw_driver_t *driver)
{
   g_gpu_hw.driver = driver;
   apply_settings(wanted_resolution_scale(), wanted_multisamples());

   if (g_gpu_hw.multisamples != g_settings.gpu_multisamples)
      host_osd_message(20.0f, "%ux MSAA is not supported, using %ux instead.", (unsigned)g_settings.gpu_multisamples,
            (unsigned)g_gpu_hw.multisamples);
   if (!g_gpu_hw.per_sample_shading && g_settings.gpu_per_sample_shading)
      host_osd_message(20.0f, "SSAA is not supported, using MSAA instead.");
   if (!g_gpu_hw.supports_adaptive_downsampling && g_settings.gpu_resolution_scale > 1 &&
         g_settings.gpu_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
      host_osd_message(20.0f,
            "Adaptive downsampling is not supported with the current renderer, using box filter instead.");

   g_gpu_hw.vertices     = NULL;
   g_gpu_hw.vertices_end = NULL;
   g_gpu_hw.next_vertex  = NULL;
   g_gpu_hw.last_depth_z = 1.0f;
   clear_batch();
   gpu_hw_set_all_dirty();
   update_software_renderer(false);
}

void gpu_hw_destroy(void)
{
   if (g_gpu.software_readbacks)
      gpu_backend_stop();
   host_display_clear_texture(g_gpu.display);
}

void gpu_hw_reset(bool clear_vram)
{
   g_gpu_hw.next_vertex = g_gpu_hw.vertices;
   if (g_gpu.software_readbacks)
      gpu_backend_reset(clear_vram);
   clear_batch();
   gpu_hw_set_all_dirty();
   if (clear_vram)
      g_gpu_hw.mask_depth_stale = false;
}

uint32_t gpu_hw_update_settings(void)
{
   const gpu_hw_state_t old   = g_gpu_hw;
   const uint32_t       scale = wanted_resolution_scale();
   const uint32_t       samples = wanted_multisamples();
   uint32_t             changed = 0;

   /* What is to go on is read while its scale is still the one everything goes by. */
   if (scale != old.resolution_scale || samples != old.multisamples ||
         gpu_hw_downsample_mode(scale) != old.downsample_mode ||
         g_gpu.software_readbacks != g_settings.gpu_use_software_renderer_for_readbacks)
   {
      g_gpu.renderer->restore_api_state();
      update_software_renderer(true);
      g_gpu.renderer->read_vram(0, GPU_XY(VRAM_WIDTH, VRAM_HEIGHT));
      g_gpu.renderer->reset_api_state();
   }

   apply_settings(scale, samples);
   set_setting_uniforms();

   if (g_gpu_hw.resolution_scale != old.resolution_scale)
      changed |= GPU_HW_CHANGED_SCALE | GPU_HW_CHANGED_FRAMEBUFFER;
   if (g_gpu_hw.multisamples != old.multisamples)
      changed |= GPU_HW_CHANGED_SHADERS | GPU_HW_CHANGED_FRAMEBUFFER;
   if (     g_gpu_hw.per_sample_shading        != old.per_sample_shading
         || g_gpu_hw.pgxp_depth_buffer         != old.pgxp_depth_buffer
         || g_gpu_hw.disable_color_perspective != old.disable_color_perspective
         || g_gpu_hw.shader_precompile_mode    != old.shader_precompile_mode)
      changed |= GPU_HW_CHANGED_SHADERS;
   if (g_gpu_hw.texture_filter != old.texture_filter)
      changed |= GPU_HW_CHANGED_FILTER;
   if (g_gpu_hw.true_color != old.true_color || g_gpu_hw.scaled_dithering != old.scaled_dithering)
      changed |= GPU_HW_CHANGED_COLOR;
   if (g_gpu_hw.chroma_smoothing != old.chroma_smoothing)
      changed |= GPU_HW_CHANGED_CHROMA;
   if (g_gpu_hw.downsample_mode != old.downsample_mode)
   {
      changed |= GPU_HW_CHANGED_DOWNSAMPLING;
      /* The picture has another size with it. */
      if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE ||
            old.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
         changed |= GPU_HW_CHANGED_FRAMEBUFFER;
   }

   if (g_gpu_hw.pgxp_depth_buffer != old.pgxp_depth_buffer)
   {
      g_gpu_hw.batch.use_depth_buffer = false;
      if (g_gpu_hw.pgxp_depth_buffer)
         g_gpu_hw.driver->clear_depth_buffer();
   }

   return changed;
}

/* What was drawn over */

static void add_rect(gpu_rect_t *to, const gpu_rect_t *rect)
{
   to->left   = MIN_OF(to->left, rect->left);
   to->top    = MIN_OF(to->top, rect->top);
   to->right  = MAX_OF(to->right, rect->right);
   to->bottom = MAX_OF(to->bottom, rect->bottom);
}

static void add_dirty(const gpu_rect_t *rect)
{
   add_rect(&g_gpu_hw.dirty_rect, rect);
}

/* What is in VRAM now is the palette from the next primitive on. */
static void let_go_of_palette(void)
{
   if (g_gpu_hw.palette_stale)
      add_dirty(&g_gpu_hw.palette_rect);
   g_gpu_hw.palette_stale         = false;
   g_gpu_hw.palette_held          = false;
   g_gpu.draw_mode.palette_loaded = true;
}

void gpu_hw_set_all_dirty(void)
{
   g_gpu_hw.dirty_rect.left             = 0;
   g_gpu_hw.dirty_rect.top              = 0;
   g_gpu_hw.dirty_rect.right            = VRAM_WIDTH;
   g_gpu_hw.dirty_rect.bottom           = VRAM_HEIGHT;
   g_gpu.draw_mode.texture_page_changed = true;
   g_gpu_hw.palette_stale               = false;
   let_go_of_palette();
}

/* Whether that copy does not have what VRAM has where the palette that is held is from */
static bool is_palette_behind(void)
{
   return g_gpu_hw.palette_held &&
      (g_gpu_hw.palette_stale || RECTS_INTERSECT(&g_gpu_hw.palette_rect, &g_gpu_hw.dirty_rect));
}

static void update_read_texture_in(uint32_t left, uint32_t top, uint32_t right, uint32_t bottom)
{
   if (left >= right || top >= bottom)
      return;
   g_gpu_hw.dirty_rect.left   = left;
   g_gpu_hw.dirty_rect.top    = top;
   g_gpu_hw.dirty_rect.right  = right;
   g_gpu_hw.dirty_rect.bottom = bottom;
   g_gpu_hw.driver->update_vram_read_texture();
}

/* With all of what was drawn since but the palette that is held */
static void update_read_texture(void)
{
   const gpu_rect_t dirty = g_gpu_hw.dirty_rect;
   if (dirty.right == 0)
      return;

   if (!g_gpu_hw.palette_held || !RECTS_INTERSECT(&g_gpu_hw.palette_rect, &dirty))
      g_gpu_hw.driver->update_vram_read_texture();
   else
   {
      const gpu_rect_t *palette = &g_gpu_hw.palette_rect;
      update_read_texture_in(dirty.left, dirty.top, dirty.right, palette->top);
      update_read_texture_in(dirty.left, palette->top, MIN_OF(palette->left, dirty.right), palette->bottom);
      update_read_texture_in(MAX_OF(palette->right, dirty.left), palette->top, dirty.right, palette->bottom);
      update_read_texture_in(dirty.left, palette->bottom, dirty.right, dirty.bottom);
      g_gpu_hw.palette_stale = true;
   }
   g_gpu_hw.dirty_rect.left   = 0xFFFFFFFFu;
   g_gpu_hw.dirty_rect.top    = 0xFFFFFFFFu;
   g_gpu_hw.dirty_rect.right  = 0;
   g_gpu_hw.dirty_rect.bottom = 0;
}

void gpu_hw_update_read_texture(void)
{
   if (is_palette_behind())
      let_go_of_palette();
   update_read_texture();
}

/* Whether the texture page overlaps with rect. */
static bool is_texture_in(const gpu_rect_t *rect)
{
   static const uint16_t  page_widths[4] =
   {
      TEXTURE_PAGE_WIDTH / 4u, TEXTURE_PAGE_WIDTH / 2u, TEXTURE_PAGE_WIDTH, TEXTURE_PAGE_WIDTH
   };
   const gpu_draw_mode_t *draw_mode    = &g_gpu.draw_mode;
   const uint32_t         texture_mode = GPU_DRAW_MODE_TEXTURE_MODE(draw_mode->mode);
   gpu_rect_t             area;

   area.left   = GPU_DRAW_MODE_PAGE_X(draw_mode->mode);
   area.top    = GPU_DRAW_MODE_PAGE_Y(draw_mode->mode);
   area.right  = area.left + page_widths[texture_mode];
   area.bottom = area.top + TEXTURE_PAGE_HEIGHT;
   return RECTS_INTERSECT(&area, rect);
}

/* The one that was loaded last. What is left of another that had 256 colors, whose first 16 this has replaced, is not
 * held: they are loaded again, all of them, if the game goes back to it. */
static void hold_palette(void)
{
   const uint32_t palette = GPU_LOADED_PALETTE_FIRST(g_gpu.loaded_palette);
   const uint32_t right   = GPU_PALETTE_X(palette) +
      ((GPU_LOADED_PALETTE_REST(g_gpu.loaded_palette) == palette) ? 256u : 16u);
   g_gpu_hw.palette_rect.left   = GPU_PALETTE_X(palette);
   g_gpu_hw.palette_rect.top    = GPU_PALETTE_Y(palette);
   g_gpu_hw.palette_rect.right  = MIN_OF(right, VRAM_WIDTH);
   g_gpu_hw.palette_rect.bottom = g_gpu_hw.palette_rect.top + 1u;
   g_gpu_hw.palette_held        = true;
}

/* The copy that textures come from has what this primitive's come from. */
static void update_textures(void)
{
   gpu_draw_mode_t *draw_mode = &g_gpu.draw_mode;
   const bool       paletted  = GPU_DRAW_MODE_USES_PALETTE(draw_mode->mode);
   const bool       loads     = paletted && draw_mode->palette_loaded;
   bool             behind    = false;

   if (loads)
   {
      let_go_of_palette();
      draw_mode->palette_loaded = false;
      hold_palette();
      behind                = RECTS_INTERSECT(&g_gpu_hw.palette_rect, &g_gpu_hw.dirty_rect);
      g_gpu_hw.palette_held = false;
   }
   if (draw_mode->texture_page_changed)
   {
      draw_mode->texture_page_changed = false;
      /* Without a palette, all that is in the page is texels. There is one place for these and for what the palette
       * was, so if the game goes back to it without loading it again it is not the console's. */
      if (!paletted && is_palette_behind() && is_texture_in(&g_gpu_hw.palette_rect))
         let_go_of_palette();
      behind = behind || is_texture_in(&g_gpu_hw.dirty_rect);
   }
   if (behind)
   {
      if (g_gpu_hw.next_vertex != g_gpu_hw.vertices)
         gpu_hw_flush();
      update_read_texture();
   }
   if (loads)
      g_gpu_hw.palette_held = true;
}

/* The same for something other than a primitive: the game may go on with the texture page it has. */
static void add_dirty_transfer(const gpu_rect_t *rect)
{
   add_dirty(rect);
   if (!g_gpu.draw_mode.texture_page_changed && is_texture_in(rect))
      g_gpu.draw_mode.texture_page_changed = true;
}

/* Depth */

static void update_mask_depth(void)
{
   if (!g_gpu_hw.pgxp_depth_buffer)
      g_gpu_hw.driver->update_depth_buffer_from_mask();
   g_gpu_hw.mask_depth_stale = false;
}

/* All steps are there again, with what is masked now behind the first. */
static void reset_depth(void)
{
   gpu_hw_flush();
   update_mask_depth();
   g_gpu_hw.current_depth = 1;
}

/* What is written next stays off the masked pixels written before it. */
static void next_depth(void)
{
   if (g_gpu_hw.mask_depth_stale)
      update_mask_depth();
   if (g_gpu_hw.current_depth >= MAX_DEPTH_STEP)
      reset_depth();
   g_gpu_hw.current_depth++;
}

void gpu_hw_state_loaded(void)
{
   g_gpu_hw.next_vertex = g_gpu_hw.vertices;
   gpu_hw_set_all_dirty();
   if (g_gpu.loaded_palette != GPU_LOADED_PALETTE_NONE)
   {
      update_read_texture();
      hold_palette();
      g_gpu.draw_mode.palette_loaded = false;
   }
   reset_depth();
}

/* Transfers */

void gpu_hw_transfer_bounds(gpu_rect_t *bounds, uint32_t position, uint32_t size)
{
   bounds->left   = GPU_XY_W(position);
   bounds->top    = GPU_XY_H(position);
   bounds->right  = bounds->left + GPU_XY_W(size);
   bounds->bottom = bounds->top + GPU_XY_H(size);
   if (bounds->right > VRAM_WIDTH)
   {
      bounds->left  = 0;
      bounds->right = VRAM_WIDTH;
   }
   if (bounds->bottom > VRAM_HEIGHT)
   {
      bounds->top    = 0;
      bounds->bottom = VRAM_HEIGHT;
   }
}

void gpu_hw_read_bounds(gpu_rect_t *bounds, uint32_t position, uint32_t size)
{
   gpu_hw_transfer_bounds(bounds, position, size);
   bounds->left &= ~1u;
   bounds->right = (bounds->right + 1u) & ~1u;
}

void gpu_hw_begin_fill(uint32_t position, uint32_t size, uint32_t color)
{
   gpu_rect_t bounds;
   if (g_gpu.software_readbacks)
      gpu_backend_fill_vram(position, size, color);
   gpu_hw_transfer_bounds(&bounds, position, size);
   add_dirty_transfer(&bounds);
}

void gpu_hw_begin_write(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask)
{
   gpu_rect_t bounds;
   if (g_gpu.software_readbacks)
      gpu_backend_update_vram(position, size, data, set_mask, check_mask);
   gpu_hw_transfer_bounds(&bounds, position, size);
   add_dirty_transfer(&bounds);
   if (check_mask)
      next_depth();
}

bool gpu_hw_begin_copy(uint32_t source, uint32_t destination, uint32_t size, bool needs_shader,
      bool from_read_texture)
{
   gpu_rect_t from, to;

   if (g_gpu.software_readbacks)
      gpu_backend_copy_vram(source, destination, size);

   gpu_hw_transfer_bounds(&from, source, size);
   gpu_hw_transfer_bounds(&to, destination, size);
   needs_shader = needs_shader || (g_gpu.stat & (GPUSTAT_SET_MASK | GPUSTAT_CHECK_MASK)) != 0 ||
      GPU_HW_IS_WRAPPED(source, size) || GPU_HW_IS_WRAPPED(destination, size) || RECTS_INTERSECT(&from, &to);

   if (needs_shader || from_read_texture)
   {
      if (is_palette_behind() && RECTS_INTERSECT(&g_gpu_hw.palette_rect, &from))
         let_go_of_palette();
      if (RECTS_INTERSECT(&g_gpu_hw.dirty_rect, &from))
         update_read_texture();
   }
   add_dirty_transfer(&to);
   if (GPU_HW_IS_CHECKING_MASK())
      next_depth();
   else if (!needs_shader)
      g_gpu_hw.mask_depth_stale = true;
   return needs_shader;
}

void gpu_hw_fill_uniforms(gpu_hw_fill_uniforms_t *uniforms, uint32_t position, uint32_t size, uint32_t color)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;
   unsigned       i;

   if (!g_gpu_hw.true_color)
      color = VRAM_RGBA5551_TO_RGBA8888(VRAM_RGBA8888_TO_RGBA5551(color));
   uniforms->dst_x = GPU_XY_W(position) * scale;
   uniforms->dst_y = GPU_XY_H(position) * scale;
   uniforms->end_x = ((GPU_XY_W(position) + GPU_XY_W(size)) & VRAM_WIDTH_MASK) * scale;
   uniforms->end_y = ((GPU_XY_H(position) + GPU_XY_H(size)) & VRAM_HEIGHT_MASK) * scale;
   for (i = 0; i < 4; i++, color >>= 8)
      uniforms->fill_color[i] = (float)(color & 0xFFu) * (1.0f / 255.0f);
   uniforms->interlaced_displayed_field = g_gpu.crtc.active_line_lsb;
}

void gpu_hw_write_uniforms(gpu_hw_write_uniforms_t *uniforms, uint32_t position, uint32_t size,
      uint32_t buffer_offset, bool set_mask)
{
   uniforms->dst_x              = GPU_XY_W(position);
   uniforms->dst_y              = GPU_XY_H(position);
   uniforms->width              = GPU_XY_W(size);
   uniforms->height             = GPU_XY_H(size);
   uniforms->end_x              = (uniforms->dst_x + uniforms->width) & VRAM_WIDTH_MASK;
   uniforms->end_y              = (uniforms->dst_y + uniforms->height) & VRAM_HEIGHT_MASK;
   uniforms->buffer_base_offset = buffer_offset;
   uniforms->mask_or_bits       = set_mask ? 0x8000u : 0;
   uniforms->depth_value        = GPU_HW_CURRENT_DEPTH();
   uniforms->resolution_scale   = g_gpu_hw.resolution_scale;
   uniforms->pad                = 0;
}

void gpu_hw_copy_uniforms(gpu_hw_copy_uniforms_t *uniforms, uint32_t source, uint32_t destination, uint32_t size)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;

   uniforms->src_x            = GPU_XY_W(source) * scale;
   uniforms->src_y            = GPU_XY_H(source) * scale;
   uniforms->dst_x            = GPU_XY_W(destination) * scale;
   uniforms->dst_y            = GPU_XY_H(destination) * scale;
   uniforms->end_x            = ((GPU_XY_W(destination) + GPU_XY_W(size)) & VRAM_WIDTH_MASK) * scale;
   uniforms->end_y            = ((GPU_XY_H(destination) + GPU_XY_H(size)) & VRAM_HEIGHT_MASK) * scale;
   uniforms->width            = GPU_XY_W(size) * scale;
   uniforms->height           = GPU_XY_H(size) * scale;
   uniforms->set_mask_bit     = (g_gpu.stat & GPUSTAT_SET_MASK) != 0;
   uniforms->depth_value      = GPU_HW_CURRENT_DEPTH();
   uniforms->resolution_scale = scale;
   uniforms->pad              = 0;
}

void gpu_hw_scissor(gpu_rect_t *scissor)
{
   const gpu_rect_t *area  = &g_gpu.drawing_area;
   const uint32_t    scale = g_gpu_hw.resolution_scale;

   /* Never empty, which it is with an area that is upside down. */
   scissor->left   = area->left * scale;
   scissor->top    = area->top * scale;
   scissor->right  = MAX_OF((area->right + 1u) * scale, scissor->left + 1u);
   scissor->bottom = MAX_OF((area->bottom + 1u) * scale, scissor->top + 1u);
}

/* The batch */

bool gpu_hw_is_batch_shader_used(gpu_hw_render_mode_t mode, GPUTextureMode texture_mode, bool dual_source_blend)
{
   if (texture_mode == GPU_TEXTURE_MODE_RESERVED_DIRECT_16BIT ||
         texture_mode == GPU_TEXTURE_MODE_RESERVED_RAW_DIRECT_16BIT)
      return false;
   /* Without a texture, all pixels of a primitive are the same in this; with one, it takes two sources or passes. */
   if (texture_mode == GPU_TEXTURE_MODE_DISABLED)
      return mode != GPU_HW_RENDER_ONLY_OPAQUE && mode != GPU_HW_RENDER_ONLY_TRANSPARENT;
   return dual_source_blend || mode != GPU_HW_RENDER_TRANSPARENT_AND_OPAQUE;
}

void gpu_hw_flush(void)
{
   const gpu_hw_driver_t *driver = g_gpu_hw.driver;
   uint32_t               count;
   gpu_hw_render_mode_t   mode;

   if (!g_gpu_hw.next_vertex)
      return;
   g_gpu_hw.two_pass_rect.left   = 0xFFFFFFFFu;
   g_gpu_hw.two_pass_rect.top    = 0xFFFFFFFFu;
   g_gpu_hw.two_pass_rect.right  = 0;
   g_gpu_hw.two_pass_rect.bottom = 0;
   count = (uint32_t)(g_gpu_hw.next_vertex - g_gpu_hw.vertices);
   driver->unmap_vertices(count);
   g_gpu_hw.vertices     = NULL;
   g_gpu_hw.vertices_end = NULL;
   g_gpu_hw.next_vertex  = NULL;
   if (count == 0)
      return;
   if (g_gpu_hw.mask_depth_stale && g_gpu_hw.batch.check_mask)
      update_mask_depth();

   mode = (g_gpu_hw.batch.transparency_mode == GPU_TRANSPARENCY_MODE_DISABLED) ? GPU_HW_RENDER_OPAQUE
      : GPU_HW_RENDER_TRANSPARENT_AND_OPAQUE;
   if (GPU_HW_NEEDS_TWO_PASSES())
   {
      g_gpu_hw.uniforms.render_mode = GPU_HW_RENDER_ONLY_OPAQUE;
      driver->upload_batch_uniforms();
      driver->draw_batch(GPU_HW_RENDER_ONLY_OPAQUE, g_gpu_hw.base_vertex, count);
      mode = GPU_HW_RENDER_ONLY_TRANSPARENT;
   }
   if (g_gpu_hw.uniforms_dirty || g_gpu_hw.uniforms.render_mode != (uint32_t)mode)
   {
      g_gpu_hw.uniforms.render_mode = (uint32_t)mode;
      g_gpu_hw.uniforms_dirty       = false;
      driver->upload_batch_uniforms();
   }
   driver->draw_batch(mode, g_gpu_hw.base_vertex, count);
}

static void reserve_vertices(void)
{
   const uint32_t rc = g_gpu.render_command;
   uint32_t       count;

   switch (GPU_RC_PRIMITIVE(rc))
   {
      case GPU_PRIMITIVE_POLYGON:
         count = (rc & GPU_RC_QUAD) ? 6u : 3u;
         break;
      case GPU_PRIMITIVE_RECTANGLE:
         count = MAX_RECTANGLE_VERTICES;
         break;
      default:
         /* Lines see to there being room for the rest of them. */
         count = 6u;
         break;
   }

   if (g_gpu_hw.current_depth >= MAX_DEPTH_STEP)
      reset_depth();
   if (g_gpu_hw.next_vertex)
   {
      if ((size_t)(g_gpu_hw.vertices_end - g_gpu_hw.next_vertex) >= count)
         return;
      gpu_hw_flush();
   }
   g_gpu_hw.driver->map_vertices(count);
   g_gpu_hw.next_vertex = g_gpu_hw.vertices;
}

/* What was drawn so far used other state than what comes. */
static void break_batch(void)
{
   if (g_gpu_hw.next_vertex == g_gpu_hw.vertices)
      return;
   gpu_hw_flush();
   reserve_vertices();
}

/* Before the vertices of a primitive that is in rect. In two passes all that is opaque comes before all that is not,
 * so primitives on top of each other cannot go together. The last column and row of a rect have nothing in them (see
 * gpu_clip_to_drawing_area), and what only touches is not on top. */
static void separate_passes(const gpu_rect_t *rect)
{
   const gpu_rect_t *waiting = &g_gpu_hw.two_pass_rect;
   if (!GPU_HW_NEEDS_TWO_PASSES())
      return;
   if (rect->left + 1u < waiting->right && waiting->left < rect->right - 1u && rect->top + 1u < waiting->bottom &&
         waiting->top < rect->bottom - 1u)
      break_batch();
   add_rect(&g_gpu_hw.two_pass_rect, rect);
}

/* For a part of a primitive that may be on top of the one before it, whose masked pixels it stays off. */
static float next_part_depth(void)
{
   if (!GPU_HW_IS_CHECKING_MASK())
      return GPU_HW_CURRENT_DEPTH();
   if (g_gpu_hw.current_depth >= MAX_DEPTH_STEP)
      reserve_vertices();
   g_gpu_hw.current_depth++;
   return GPU_HW_CURRENT_DEPTH();
}

static void set_batch_depth_buffer(bool enabled)
{
   if (g_gpu_hw.batch.use_depth_buffer == enabled)
      return;
   break_batch();
   g_gpu_hw.batch.use_depth_buffer = enabled;
}

/* A primitive that is a lot farther away than the last one starts another scene. */
static void check_for_depth_clear(const gpu_hw_vertex_t *vertices, uint32_t num_vertices)
{
   float average = vertices[0].w + vertices[1].w + vertices[2].w;
   average = (num_vertices == 3) ? (average / 3.0f) : ((average + vertices[3].w) / 4.0f);
   average = MIN_OF(average, 1.0f);
   if (average - g_gpu_hw.last_depth_z >= g_settings.gpu_pgxp_depth_clear_threshold)
   {
      break_batch();
      g_gpu_hw.driver->clear_depth_buffer();
   }
   g_gpu_hw.last_depth_z = average;
}

/* Sprites drawn as quads with U or V going backwards, from Beetle PSX's gpu_polygon.cpp.
 *
 * The console takes a texel by the top left corner of a pixel. Taking it by
 * the middle comes to the same, but not where coordinates go down along X
 * or Y: there, everything is off by one. Moving them only works for quads
 * whose edges no other one shares, that is ones which are flat on the
 * screen and have U and V along X and Y. */
static void fix_flipped_quad(gpu_hw_vertex_t *v)
{
   const float   abx      = v[1].x - v[0].x;
   const float   aby      = v[1].y - v[0].y;
   const float   bcx      = v[2].x - v[1].x;
   const float   bcy      = v[2].y - v[1].y;
   const float   cax      = v[0].x - v[2].x;
   const float   cay      = v[0].y - v[2].y;
   const float   dudx     = -aby * v[2].u - bcy * v[0].u - cay * v[1].u;
   const float   dvdx     = -aby * v[2].v - bcy * v[0].v - cay * v[1].v;
   const float   dudy     = abx * v[2].u + bcx * v[0].u + cax * v[1].u;
   const float   dvdy     = abx * v[2].v + bcx * v[0].v + cax * v[1].v;
   const float   area     = bcx * cay - bcy * cax;
   const float   uv_area  = (v[1].u - v[0].u) * (v[2].v - v[0].v) - (v[2].u - v[0].u) * (v[1].v - v[0].v);
   float         scale;
   unsigned      i;

   if (area == 0.0f || uv_area == 0.0f || v[0].w != v[1].w || v[0].w != v[2].w)
      return;

   scale = 1.0f / area;
#define GOES_DOWN(along, across) ((along) * scale < 0.0f && (across) * scale == 0.0f)
   if (GOES_DOWN(dudx, dudy) || GOES_DOWN(dudy, dudx))
      for (i = 0; i < 4; i++)
         v[i].u += 1.0f;
   if (GOES_DOWN(dvdx, dvdy) || GOES_DOWN(dvdy, dvdx))
      for (i = 0; i < 4; i++)
         v[i].v += 1.0f;
#undef GOES_DOWN
}

#define UV_LIMITS(min_u, min_v, max_u, max_v) \
   ((uint32_t)(min_u) | ((uint32_t)(min_v) << 8) | ((uint32_t)(max_u) << 16) | ((uint32_t)(max_v) << 24))

static void set_uv_limits(gpu_hw_vertex_t *vertices, uint32_t num_vertices)
{
   uint32_t min_u = (uint32_t)vertices[0].u;
   uint32_t min_v = (uint32_t)vertices[0].v;
   uint32_t max_u = min_u;
   uint32_t max_v = min_v;
   uint32_t i;

   for (i = 1; i < num_vertices; i++)
   {
      const uint32_t u = (uint32_t)vertices[i].u;
      const uint32_t v = (uint32_t)vertices[i].v;
      min_u = MIN_OF(min_u, u);
      min_v = MIN_OF(min_v, v);
      max_u = MAX_OF(max_u, u);
      max_v = MAX_OF(max_v, v);
   }
   /* The last texel is not drawn. */
   if (min_u != max_u)
      max_u--;
   if (min_v != max_v)
      max_v--;
   for (i = 0; i < num_vertices; i++)
      vertices[i].uv_limits = UV_LIMITS(min_u, min_v, max_u, max_v);
}

/* A channel of a color word, for a vertex. The console starts half a step up, too. */
#define VERTEX_CHANNEL(color, shift) (((float)(((color) >> (shift)) & 0xFFu) + 0.5f) * (1.0f / 255.0f))

#define SET_VERTEX(vertex, vx, vy, vz, vcolor, vtexpage, vu, vv, vlimits) \
   do { \
      (vertex)->x         = (vx); \
      (vertex)->y         = (vy); \
      (vertex)->z         = (vz); \
      (vertex)->w         = 1.0f; \
      (vertex)->r         = VERTEX_CHANNEL(vcolor, 0); \
      (vertex)->g         = VERTEX_CHANNEL(vcolor, 8); \
      (vertex)->b         = VERTEX_CHANNEL(vcolor, 16); \
      (vertex)->texpage   = (vtexpage); \
      (vertex)->u         = (float)(vu); \
      (vertex)->v         = (float)(vv); \
      (vertex)->uv_limits = (vlimits); \
   } while (0)

/* The console steps the color and the texel through a triangle in 1/4096ths, from its leftmost vertex and rounded
 * towards 0 (see calculate_deltas and draw_triangle in gpu_sw_backend.c), so elsewhere they are not quite what the
 * vertices have. The steps are a plane still: with what that is at each vertex the GPU comes to the same. Half of the
 * smallest step on top keeps its own rounding from mattering. Only for vertices on the console's pixels, which PGXP
 * may move. A quad's triangles each have their own. colors and texcoords are NULL to leave them alone. */
static void set_console_steps(gpu_hw_vertex_t *v, const uint32_t *colors, const uint32_t *texcoords)
{
   int32_t  x[3], y[3], c0[3], c1[3], c2[3];
   int32_t  area;
   unsigned core, i;

   for (i = 0; i < 3; i++)
   {
      x[i] = (int32_t)v[i].x;
      y[i] = (int32_t)v[i].y;
      if (v[i].w != 1.0f || (float)x[i] != v[i].x || (float)y[i] != v[i].y)
         return;
   }
#define CROSS(p, q) (((p[1] - p[0]) * (q[2] - q[1])) - ((p[2] - p[1]) * (q[1] - q[0])))
   area = CROSS(x, y);
   if (!area)
      return;
   if (x[1] <= x[0])
      core = (x[2] <= x[1]) ? 2u : 1u;
   else
      core = (x[2] < x[0]) ? 2u : 0u;
/* The shaders round a color down, and a texel to the nearest, so for that the half the console starts with is there. */
#define SET_MEMBER(member, from, start, scale) \
   do \
   { \
      const int32_t along = (CROSS(from, y) * 4096) / area; \
      const int32_t down  = (CROSS(x, from) * 4096) / area; \
      for (i = 0; i < 3; i++) \
      { \
         const int32_t value = from[core] * 4096 + (start) + along * (x[i] - x[core]) + down * (y[i] - y[core]); \
         v[i].member = ((float)value + 0.5f) * (scale); \
      } \
   } while (0)
   if (colors)
   {
      for (i = 0; i < 3; i++)
      {
         c0[i] = (int32_t)(colors[i] & 0xFFu);
         c1[i] = (int32_t)((colors[i] >> 8) & 0xFFu);
         c2[i] = (int32_t)((colors[i] >> 16) & 0xFFu);
      }
      SET_MEMBER(r, c0, 2048, 1.0f / (4096.0f * 255.0f));
      SET_MEMBER(g, c1, 2048, 1.0f / (4096.0f * 255.0f));
      SET_MEMBER(b, c2, 2048, 1.0f / (4096.0f * 255.0f));
   }
   if (texcoords)
   {
      for (i = 0; i < 3; i++)
      {
         c0[i] = (int32_t)(texcoords[i] & 0xFFu);
         c1[i] = (int32_t)(texcoords[i] >> 8);
      }
      SET_MEMBER(u, c0, 0, 1.0f / 4096.0f);
      SET_MEMBER(v, c1, 0, 1.0f / 4096.0f);
      /* No texel is off, so none has to be kept from being drawn (what the console's steps lose over the largest
       * polygon is less than half a texel). */
      if (g_settings.gpu_texture_filter == GPU_TEXTURE_FILTER_NEAREST)
         for (i = 0; i < 3; i++)
            v[i].uv_limits = 0xFFFF0000u;
   }
#undef SET_MEMBER
#undef CROSS
}

static void draw_polygon(uint32_t rc, uint32_t texpage, float depth)
{
   const uint32_t  first_color  = rc & GPU_RC_COLOR_MASK;
   const bool      shaded       = (rc & GPU_RC_SHADED) != 0;
   const bool      textured     = (rc & GPU_RC_TEXTURED) != 0;
   const bool      pgxp         = g_settings.gpu_pgxp_enable;
   const bool      console_steps = (shaded || textured) && g_gpu_hw.resolution_scale == 1;
   const uint32_t  num_vertices = (rc & GPU_RC_QUAD) ? 4u : 3u;
   bool            folded       = false;
   bool            valid_w      = g_settings.gpu_pgxp_texture_correction;
   gpu_hw_vertex_t vertices[4];
   int32_t         x[4], y[4];
   uint32_t        colors[4];
   uint32_t        texcoords[4];
   uint32_t        first, i;

   for (i = 0; i < num_vertices; i++)
   {
      const uint32_t color    = (shaded && i > 0) ? (GPU_FIFO_POP() & GPU_RC_COLOR_MASK) : first_color;
      const uint64_t word     = FIFO_POP(g_gpu.fifo);
      const uint32_t position = (uint32_t)word;
      const uint32_t texcoord = textured ? (GPU_FIFO_POP() & 0xFFFFu) : 0;

      x[i]         = g_gpu.drawing_offset_x + GPU_VERTEX_X(position);
      y[i]         = g_gpu.drawing_offset_y + GPU_VERTEX_Y(position);
      colors[i]    = color;
      texcoords[i] = texcoord;
      SET_VERTEX(&vertices[i], (float)x[i], (float)y[i], depth, color, texpage, texcoord & 0xFFu, texcoord >> 8,
            0xFFFF0000u);
      /* The address the position came from leads to what the game worked out before it was rounded. */
      if (pgxp && !pgxp_get_precise_vertex((uint32_t)(word >> 32), position, x[i], y[i], &vertices[i].x,
               &vertices[i].y, &vertices[i].w))
         valid_w = false;
   }

   if (pgxp)
   {
      if (!valid_w)
      {
         set_batch_depth_buffer(false);
         for (i = 0; i < num_vertices; i++)
            vertices[i].w = 1.0f;
      }
      else if (g_settings.gpu_pgxp_depth_buffer)
      {
         const bool use_depth = g_gpu_hw.batch.transparency_mode == GPU_TRANSPARENCY_MODE_DISABLED;
         set_batch_depth_buffer(use_depth);
         if (use_depth)
            check_for_depth_clear(vertices, num_vertices);
      }
   }

   if ((rc & GPU_RC_QUAD) && g_gpu_hw.resolution_scale > 1)
      fix_flipped_quad(vertices);
   if (textured && g_gpu_hw.using_uv_limits)
      set_uv_limits(vertices, num_vertices);

   if (!GPU_IS_DRAWING_AREA_VALID())
      return;

   if (GPU_HW_NEEDS_TWO_PASSES())
   {
      gpu_rect_t all;
      int32_t    left = x[0], right = x[0], top = y[0], bottom = y[0];
      for (i = 1; i < num_vertices; i++)
      {
         left   = MIN_OF(left, x[i]);
         right  = MAX_OF(right, x[i]);
         top    = MIN_OF(top, y[i]);
         bottom = MAX_OF(bottom, y[i]);
      }
      gpu_clip_to_drawing_area(&all, left, top, right, bottom);
      separate_passes(&all);
   }
   /* The second triangle is on top of the first with both on the same side of the edge they share. */
   if (num_vertices == 4 && (GPU_HW_NEEDS_TWO_PASSES() || GPU_HW_IS_CHECKING_MASK()))
   {
      const int32_t edge_x = x[2] - x[1], edge_y = y[2] - y[1];
      const int32_t side_0 = edge_x * (y[0] - y[1]) - edge_y * (x[0] - x[1]);
      const int32_t side_3 = edge_x * (y[3] - y[1]) - edge_y * (x[3] - x[1]);
      folded = (side_0 > 0 && side_3 > 0) || (side_0 < 0 && side_3 < 0);
   }

   /* A quad is two triangles, each of which is left out if it is too large. */
   for (first = 0; first + 3u <= num_vertices; first++)
   {
      /* Of two corners that are both the leftmost it is the order that says which one the console starts from. */
      const uint32_t a     = first;
      const uint32_t b     = first + 1u;
      const uint32_t c     = first + 2u;
      const int32_t  min_x = MIN_OF3(x[a], x[b], x[c]);
      const int32_t  max_x = MAX_OF3(x[a], x[b], x[c]);
      const int32_t  min_y = MIN_OF3(y[a], y[b], y[c]);
      const int32_t  max_y = MAX_OF3(y[a], y[b], y[c]);
      gpu_rect_t     clip;

      if (max_x - min_x >= MAX_PRIMITIVE_WIDTH || max_y - min_y >= MAX_PRIMITIVE_HEIGHT)
         continue;
      gpu_clip_to_drawing_area(&clip, min_x, min_y, max_x, max_y);
      add_dirty(&clip);
      gpu_add_triangle_ticks(GPU_XY(x[a], y[a]), GPU_XY(x[b], y[b]), GPU_XY(x[c], y[c]), rc);
      if (first && folded)
      {
         const float part_depth = next_part_depth();
         for (i = 1; i < 4; i++)
            vertices[i].z = part_depth;
         if (GPU_HW_NEEDS_TWO_PASSES())
         {
            break_batch();
            add_rect(&g_gpu_hw.two_pass_rect, &clip);
         }
      }
      g_gpu_hw.next_vertex[0] = vertices[a];
      g_gpu_hw.next_vertex[1] = vertices[b];
      g_gpu_hw.next_vertex[2] = vertices[c];
      if (console_steps)
      {
         uint32_t corner_colors[3], corner_texcoords[3];
         corner_colors[0]    = colors[a];
         corner_colors[1]    = colors[b];
         corner_colors[2]    = colors[c];
         corner_texcoords[0] = texcoords[a];
         corner_texcoords[1] = texcoords[b];
         corner_texcoords[2] = texcoords[c];
         set_console_steps(g_gpu_hw.next_vertex, shaded ? corner_colors : NULL, textured ? corner_texcoords : NULL);
      }
      g_gpu_hw.next_vertex   += 3;
   }

   if (g_gpu.software_readbacks)
   {
      gpu_polygon_command_t *command = gpu_backend_new_polygon(rc);
      for (i = 0; i < num_vertices; i++)
      {
         command->vertices[i].position = GPU_XY(x[i], y[i]);
         command->vertices[i].color    = colors[i];
         command->vertices[i].texcoord = texcoords[i];
      }
      gpu_backend_push(&command->draw);
   }
}

/* Room for count more vertices within a primitive: what there is of it so far may be drawn first. */
static void need_vertices(uint32_t count)
{
   if ((size_t)(g_gpu_hw.vertices_end - g_gpu_hw.next_vertex) >= count)
      return;
   gpu_hw_flush();
   g_gpu_hw.driver->map_vertices(count);
   g_gpu_hw.next_vertex = g_gpu_hw.vertices;
}

/* A run of texels along one axis that stays within the page */
typedef struct texture_span
{
   int32_t  count;
   uint32_t low, high; /* the smallest and the largest texel */
   uint32_t from, to;  /* the coordinates at its two edges */
} texture_span_t;

/* The next of at most length texels from *first, which moves on. Drawn larger, a pixel's texel is what its
 * coordinate comes down to, so one that goes backwards starts one higher. At 1x the vertices are in the middle of
 * pixels, and it is what the coordinate is: that cannot go below the page's first texel, which is a span of its own. */
static texture_span_t next_span(uint32_t *first, int32_t length, bool flip)
{
   const bool     middle = g_gpu_hw.resolution_scale == 1;
   texture_span_t span;

   if (!flip)
   {
      span.count = MIN_OF(length, (int32_t)(TEXTURE_PAGE_WIDTH - *first));
      span.low   = *first;
      span.high  = span.low + (uint32_t)span.count - 1u;
      span.from  = span.low;
      span.to    = span.high + 1u;
      *first     = 0;
      return span;
   }
   span.count = MIN_OF(length, (int32_t)*first + 1);
   if (middle && span.count > 1 && span.count > (int32_t)*first)
      span.count--;
   span.high = *first;
   span.low  = span.high + 1u - (uint32_t)span.count;
   span.from = middle ? span.high : span.high + 1u;
   span.to   = (middle && span.low > 0) ? span.low - 1u : span.low;
   *first    = (span.low - 1u) & 0xFFu;
   return span;
}

/* The next texels one after the other, of at least one */
static texture_span_t next_run(const uint8_t *columns, int32_t length)
{
   texture_span_t span;
   int32_t        count = 1;
   while (count < length && columns[count] == columns[count - 1] + 1)
      count++;
   span.count = count;
   span.low   = columns[0];
   span.high  = span.low + (uint32_t)count - 1u;
   span.from  = span.low;
   span.to    = span.high + 1u;
   return span;
}

/* The batch's window from left to right. What is drawn so far has the one from before. */
static void set_window_across(uint32_t and_x, uint32_t or_x)
{
   gpu_hw_flush();
   g_gpu_hw.uniforms.texture_window_and[0] = and_x;
   g_gpu_hw.uniforms.texture_window_or[0]  = or_x;
   g_gpu_hw.uniforms_dirty                 = true;
   reserve_vertices();
}

static void draw_rectangle(uint32_t rc, uint32_t texpage, float depth)
{
   static const uint8_t sizes[4] = { 0, 1, 8, 16 };
   const uint32_t color    = rc & GPU_RC_COLOR_MASK;
   const uint32_t position = GPU_FIFO_POP();
   const uint32_t texcoord = (rc & GPU_RC_TEXTURED) ? (GPU_FIFO_POP() & 0xFFFFu) : 0;
   const int32_t  pos_x    = GPU_TRUNCATE_POSITION(g_gpu.drawing_offset_x + GPU_VERTEX_X(position));
   const int32_t  pos_y    = GPU_TRUNCATE_POSITION(g_gpu.drawing_offset_y + GPU_VERTEX_Y(position));
   int32_t        width    = sizes[GPU_RC_RECTANGLE_SIZE(rc)];
   int32_t        height   = width;
   int32_t        x, y;
   const bool     flip_x   = (rc & GPU_RC_TEXTURED) && (g_gpu.draw_mode.mode & GPU_DRAW_MODE_FLIP_X);
   const bool     flip_y   = (rc & GPU_RC_TEXTURED) && (g_gpu.draw_mode.mode & GPU_DRAW_MODE_FLIP_Y);
   /* The first texel; from right to left, that is an odd one. */
   const uint32_t first_u  = (texcoord & 0xFFu) | (flip_x ? 1u : 0u);
   uint32_t       first_v  = texcoord >> 8;
   /* With a filter there are no texels to repeat. */
   const bool     odd      = (rc & GPU_RC_TEXTURED) && !flip_x && (first_u & 1u) &&
      g_settings.gpu_texture_filter == GPU_TEXTURE_FILTER_NEAREST;
   const GPUTextureWindow *window = &g_gpu.draw_mode.texture_window;
   const bool     windowed = odd && window->and_x != 0xFFu;
   uint8_t        columns[VRAM_WIDTH];
   gpu_rect_t     clip;

   if (width == 0)
   {
      const uint32_t size = GPU_FIFO_POP();
      width  = (int32_t)(size & VRAM_WIDTH_MASK);
      height = (int32_t)((size >> 16) & VRAM_HEIGHT_MASK);
   }
   if (!GPU_IS_DRAWING_AREA_VALID())
      return;
   set_batch_depth_buffer(false);

   if (odd)
      gpu_odd_start_columns(columns, GPU_DRAW_MODE_TEXTURE_MODE(g_gpu.draw_mode.mode), window, first_u, 0, width);
   if (windowed)
      set_window_across(0xFFu, 0);
   gpu_clip_to_drawing_area(&clip, pos_x, pos_y, pos_x + width, pos_y + height);
   separate_passes(&clip);

   /* The texture page repeats, so it is drawn in pieces that end where the page does. */
   for (y = 0; y < height;)
   {
      const texture_span_t v     = next_span(&first_v, height - y, flip_y);
      const float          y0    = (float)(pos_y + y);
      const float          y1    = y0 + (float)v.count;
      uint32_t             u_pos = first_u;

      for (x = 0; x < width;)
      {
         const texture_span_t u      = odd ? next_run(columns + x, width - x)
            : next_span(&u_pos, width - x, flip_x);
         const float          x0     = (float)(pos_x + x);
         const float          x1     = x0 + (float)u.count;
         const uint32_t       limits = UV_LIMITS(u.low, v.low, u.high, v.high);
         gpu_hw_vertex_t     *next;

         if (odd)
            need_vertices(6);
         next = g_gpu_hw.next_vertex;
         SET_VERTEX(&next[0], x0, y0, depth, color, texpage, u.from, v.from, limits);
         SET_VERTEX(&next[1], x1, y0, depth, color, texpage, u.to, v.from, limits);
         SET_VERTEX(&next[2], x0, y1, depth, color, texpage, u.from, v.to, limits);
         SET_VERTEX(&next[3], x0, y1, depth, color, texpage, u.from, v.to, limits);
         SET_VERTEX(&next[4], x1, y0, depth, color, texpage, u.to, v.from, limits);
         SET_VERTEX(&next[5], x1, y1, depth, color, texpage, u.to, v.to, limits);
         g_gpu_hw.next_vertex = next + 6;

         x += u.count;
      }
      y += v.count;
   }
   if (windowed)
      set_window_across(window->and_x, window->or_x);

   add_dirty(&clip);
   gpu_add_rectangle_ticks(clip.right - clip.left, clip.bottom - clip.top, rc);

   if (g_gpu.software_readbacks)
   {
      gpu_rectangle_command_t *command = gpu_backend_new_rectangle(rc);
      command->position = GPU_XY(pos_x, pos_y);
      command->size     = GPU_XY(width, height);
      command->color    = color;
      command->texcoord = texcoord;
      gpu_backend_push(&command->draw);
   }
}

static void draw_flat_rectangle(int32_t left, int32_t top, int32_t right, int32_t bottom, uint32_t color, float depth)
{
   gpu_hw_vertex_t *v;

   need_vertices(6);
   v = g_gpu_hw.next_vertex;
   SET_VERTEX(&v[0], (float)left, (float)top, depth, color, 0, 0, 0, 0);
   SET_VERTEX(&v[1], (float)right, (float)top, depth, color, 0, 0, 0, 0);
   SET_VERTEX(&v[2], (float)left, (float)bottom, depth, color, 0, 0, 0, 0);
   SET_VERTEX(&v[3], (float)left, (float)bottom, depth, color, 0, 0, 0, 0);
   SET_VERTEX(&v[4], (float)right, (float)top, depth, color, 0, 0, 0, 0);
   SET_VERTEX(&v[5], (float)right, (float)bottom, depth, color, 0, 0, 0, 0);
   g_gpu_hw.next_vertex = v + 6;
}

#define LINE_XY_FRACT_BITS  32
#define LINE_RGB_FRACT_BITS 12

static int64_t line_step(int32_t delta, int32_t steps)
{
   int64_t scaled = (int64_t)((uint64_t)(int64_t)delta << LINE_XY_FRACT_BITS);

   if (scaled < 0)
      scaled -= steps - 1;
   if (scaled > 0)
      scaled += steps - 1;
   return scaled / steps;
}

/* A line's pixels as the console steps through them (gpu_sw_backend.c's draw_line), in rectangles one pixel thick:
 * each is a run of them in one row or column and of one color. clip is the part of the drawing area it is in. */
static void draw_line_pixels(int32_t x0, int32_t y0, uint32_t color0, int32_t x1, int32_t y1, uint32_t color1,
      float depth, const gpu_rect_t *clip)
{
   const int32_t length_x = ABS_OF(x1 - x0);
   const int32_t length_y = ABS_OF(y1 - y0);
   const int32_t steps    = MAX_OF(length_x, length_y);
   const bool    along_x  = length_x > length_y;
   const bool    shaded   = color0 != color1;
   int64_t       x, y, dx = 0, dy = 0;
   uint32_t      r, g, b;
   uint32_t      dr = 0, dg = 0, db = 0;
   uint32_t      run_color = 0;
   int32_t       left = 0, top = 0, right = 0, bottom = 0; /* the run, right and bottom not in it */
   int32_t       i;

   if (steps > 0)
   {
      /* From left to right. */
      if (x0 >= x1)
      {
         const int32_t  swapped_x     = x0;
         const int32_t  swapped_y     = y0;
         const uint32_t swapped_color = color0;
         x0     = x1;
         y0     = y1;
         color0 = color1;
         x1     = swapped_x;
         y1     = swapped_y;
         color1 = swapped_color;
      }
      dx = line_step(x1 - x0, steps);
      dy = line_step(y1 - y0, steps);
#define CHANNEL_STEP(shift) \
   ((uint32_t)((int32_t)((((color1 >> (shift)) & 0xFFu) - ((color0 >> (shift)) & 0xFFu)) << LINE_RGB_FRACT_BITS) / \
      steps))
      if (shaded)
      {
         dr = CHANNEL_STEP(0);
         dg = CHANNEL_STEP(8);
         db = CHANNEL_STEP(16);
      }
#undef CHANNEL_STEP
   }

   x = (int64_t)((uint64_t)(int64_t)x0 << LINE_XY_FRACT_BITS) + ((int64_t)1 << (LINE_XY_FRACT_BITS - 1)) - 1024;
   y = (int64_t)((uint64_t)(int64_t)y0 << LINE_XY_FRACT_BITS) + ((int64_t)1 << (LINE_XY_FRACT_BITS - 1)) -
      ((dy < 0) ? 1024 : 0);
   r = ((color0 & 0xFFu) << LINE_RGB_FRACT_BITS) | (1u << (LINE_RGB_FRACT_BITS - 1));
   g = (((color0 >> 8) & 0xFFu) << LINE_RGB_FRACT_BITS) | (1u << (LINE_RGB_FRACT_BITS - 1));
   b = (((color0 >> 16) & 0xFFu) << LINE_RGB_FRACT_BITS) | (1u << (LINE_RGB_FRACT_BITS - 1));

   for (i = 0; i <= steps; i++, x += dx, y += dy, r += dr, g += dg, b += db)
   {
      const int32_t  px    = (int32_t)(x >> LINE_XY_FRACT_BITS);
      const int32_t  py    = (int32_t)(y >> LINE_XY_FRACT_BITS);
      const uint32_t color = ((r >> LINE_RGB_FRACT_BITS) & 0xFFu) | (((g >> LINE_RGB_FRACT_BITS) & 0xFFu) << 8) |
         (((b >> LINE_RGB_FRACT_BITS) & 0xFFu) << 16);

      if (px < (int32_t)clip->left || px >= (int32_t)clip->right || py < (int32_t)clip->top ||
            py >= (int32_t)clip->bottom)
         continue;
      if (right > left && color == run_color && (along_x ? (py == top) : (px == left)))
      {
         if (px >= right)
            right = px + 1;
         if (py < top)
            top = py;
         if (py >= bottom)
            bottom = py + 1;
         continue;
      }
      if (right > left)
         draw_flat_rectangle(left, top, right, bottom, run_color, depth);
      left      = px;
      top       = py;
      right     = px + 1;
      bottom    = py + 1;
      run_color = color;
   }
   if (right > left)
      draw_flat_rectangle(left, top, right, bottom, run_color, depth);
}

#undef LINE_XY_FRACT_BITS
#undef LINE_RGB_FRACT_BITS

/* As a parallelogram that is one pixel wide the way the line is not longer. */
static void draw_line_segment(int32_t x0, int32_t y0, uint32_t color0, int32_t x1, int32_t y1, uint32_t color1,
      float depth)
{
   const int32_t    min_x = MIN_OF(x0, x1);
   const int32_t    max_x = MAX_OF(x0, x1);
   const int32_t    min_y = MIN_OF(y0, y1);
   const int32_t    max_y = MAX_OF(y0, y1);
   const float      dx    = (float)x1 - (float)x0;
   const float      dy    = (float)y1 - (float)y0;
   float            ax    = (float)x0;
   float            ay    = (float)y0;
   float            bx    = (float)x1;
   float            by    = (float)y1;
   float            fill_x = 1.0f;
   float            fill_y = 0.0f;
   gpu_hw_vertex_t *v;
   gpu_rect_t       clip;

   if (max_x - min_x >= MAX_PRIMITIVE_WIDTH || max_y - min_y >= MAX_PRIMITIVE_HEIGHT)
      return;
   gpu_clip_to_drawing_area(&clip, min_x, min_y, max_x, max_y);
   gpu_add_line_ticks(clip.right - clip.left, clip.bottom - clip.top);

   /* Drawn larger, or with more samples, it has pixels the console's does not. */
   if (g_gpu_hw.resolution_scale == 1 && g_gpu_hw.multisamples == 1)
   {
      add_dirty(&clip);
      draw_line_pixels(x0, y0, color0, x1, y1, color1, depth, &clip);
      return;
   }
   /* A slanting one is in half of the pixel next to it at either end. */
   gpu_clip_to_drawing_area(&clip, min_x - 1, min_y - 1, max_x + 1, max_y + 1);
   add_dirty(&clip);
   need_vertices(6);
   v = g_gpu_hw.next_vertex;

   if (x0 == x1 && y0 == y1)
   {
      /* A point */
      by    += 1.0f;
      color1 = color0;
   }
   else
   {
      const float length_x = (float)fabs(dx);
      const float length_y = (float)fabs(dy);

      /* The last pixel belongs to it, so the end that is right or below goes one step further, and it goes through the
       * middle of the pixels at both ends. */
      if (length_x > length_y)
      {
         const float slope = dy / length_x;
         fill_x = 0.0f;
         fill_y = 1.0f;
         if (dx > 0.0f)
            bx += 1.0f;
         else
            ax += 1.0f;
         ay -= 0.5f * slope;
         by += 0.5f * slope;
      }
      else
      {
         const float slope = dx / length_y;
         if (dy > 0.0f)
            by += 1.0f;
         else
            ay += 1.0f;
         ax -= 0.5f * slope;
         bx += 0.5f * slope;
      }
   }

   SET_VERTEX(&v[0], ax, ay, depth, color0, 0, 0, 0, 0);
   SET_VERTEX(&v[1], ax + fill_x, ay + fill_y, depth, color0, 0, 0, 0, 0);
   SET_VERTEX(&v[2], bx, by, depth, color1, 0, 0, 0, 0);
   SET_VERTEX(&v[3], bx + fill_x, by + fill_y, depth, color1, 0, 0, 0, 0);
   SET_VERTEX(&v[4], bx, by, depth, color1, 0, 0, 0, 0);
   SET_VERTEX(&v[5], ax + fill_x, ay + fill_y, depth, color0, 0, 0, 0, 0);
   g_gpu_hw.next_vertex = v + 6;
}

static void draw_line(uint32_t rc, float depth)
{
   const bool          polyline     = (rc & GPU_RC_POLYLINE) != 0;
   const bool          shaded       = (rc & GPU_RC_SHADED) != 0;
   const uint32_t      num_vertices = polyline ? GPU_POLYLINE_VERTEX_COUNT() : 2u;
   gpu_line_command_t *command      = NULL;
   uint32_t            words[3];
   const uint32_t     *next         = words;
   uint32_t            color        = rc & GPU_RC_COLOR_MASK;
   uint32_t            i;
   int32_t             x, y;

   set_batch_depth_buffer(false);
   if (polyline)
      next = g_gpu.blit_buffer;
   else
      for (i = 0; i < (shaded ? 3u : 2u); i++)
         words[i] = GPU_FIFO_POP();
   if (!GPU_IS_DRAWING_AREA_VALID())
      return;

   x = g_gpu.drawing_offset_x + GPU_VERTEX_X(*next);
   y = g_gpu.drawing_offset_y + GPU_VERTEX_Y(*next);
   next++;
   if (g_gpu.software_readbacks)
   {
      /* A line that is too long is not drawn on its own either. */
      command = gpu_backend_new_line(rc, num_vertices);
      command->vertices[0].position = GPU_XY(x, y);
      command->vertices[0].color    = color;
   }

   for (i = 1; i < num_vertices; i++)
   {
      const uint32_t end_color = shaded ? (*next++ & GPU_RC_COLOR_MASK) : color;
      const uint32_t position  = *next++;
      const int32_t  end_x     = g_gpu.drawing_offset_x + GPU_VERTEX_X(position);
      const int32_t  end_y     = g_gpu.drawing_offset_y + GPU_VERTEX_Y(position);

      if (i > 1)
         depth = next_part_depth();
      draw_line_segment(x, y, color, end_x, end_y, end_color, depth);
      x     = end_x;
      y     = end_y;
      color = end_color;
      if (command)
      {
         command->vertices[i].position = GPU_XY(end_x, end_y);
         command->vertices[i].color    = end_color;
      }
   }
   if (command)
      gpu_backend_push(&command->draw);
}

#define SET_UNIFORM(name, value) \
   do { \
      if (g_gpu_hw.uniforms.name != (value)) \
      { \
         g_gpu_hw.uniforms.name  = (value); \
         g_gpu_hw.uniforms_dirty = true; \
      } \
   } while (0)

void gpu_hw_draw(void)
{
   const float         alpha_factors[4][2] =
   {
      { 0.5f, GPU_HW_HALF_B() }, { 1.0f, 1.0f }, { 1.0f, 1.0f }, { 0.25f, 1.0f }
   };
   const uint32_t      rc           = g_gpu.render_command;
   const bool          dithering    = !g_gpu_hw.true_color && GPU_RC_CAN_DITHER(rc) &&
      (g_gpu.stat & GPU_DRAW_MODE_DITHER) != 0;
   const bool          interlacing  = GPU_IS_INTERLACED_RENDERING_ENABLED();
   GPUTransparencyMode transparency = GPU_TRANSPARENCY_MODE_DISABLED;
   GPUTextureMode      texture_mode = GPU_TEXTURE_MODE_DISABLED;
   uint32_t            texpage;

   if (GPU_RC_IS_TEXTURED(rc))
   {
      update_textures();
      texture_mode = (GPUTextureMode)(GPU_DRAW_MODE_TEXTURE_MODE(g_gpu.draw_mode.mode) |
            ((rc & GPU_RC_RAW_TEXTURE) ? GPU_TEXTURE_MODE_RAW_BIT : 0));
   }
   if (rc & GPU_RC_TRANSPARENT)
      transparency = (GPUTransparencyMode)GPU_DRAW_MODE_TRANSPARENCY(g_gpu.draw_mode.mode);

   if (texture_mode != g_gpu_hw.batch.texture_mode || transparency != g_gpu_hw.batch.transparency_mode ||
         dithering != g_gpu_hw.batch.dithering)
      gpu_hw_flush();
   reserve_vertices();

   if (transparency != GPU_TRANSPARENCY_MODE_DISABLED)
   {
      SET_UNIFORM(src_alpha_factor, alpha_factors[transparency][0]);
      SET_UNIFORM(dst_alpha_factor, alpha_factors[transparency][1]);
   }
   SET_UNIFORM(set_mask_while_drawing, (uint32_t)((g_gpu.stat & GPUSTAT_SET_MASK) != 0));
   SET_UNIFORM(dithering, (uint32_t)dithering);
   SET_UNIFORM(interlacing, (uint32_t)interlacing);
   if (interlacing)
      SET_UNIFORM(interlaced_displayed_field, (uint32_t)g_gpu.crtc.active_line_lsb);
   if (g_gpu.draw_mode.texture_window_changed)
   {
      const GPUTextureWindow *window = &g_gpu.draw_mode.texture_window;
      g_gpu.draw_mode.texture_window_changed = false;
      g_gpu_hw.uniforms.texture_window_and[0] = window->and_x;
      g_gpu_hw.uniforms.texture_window_and[1] = window->and_y;
      g_gpu_hw.uniforms.texture_window_or[0]  = window->or_x;
      g_gpu_hw.uniforms.texture_window_or[1]  = window->or_y;
      g_gpu_hw.uniforms_dirty                 = true;
   }

   g_gpu_hw.batch.texture_mode      = texture_mode;
   g_gpu_hw.batch.transparency_mode = transparency;
   g_gpu_hw.batch.dithering         = dithering;
   g_gpu_hw.batch.interlacing       = interlacing;
   g_gpu_hw.batch.check_mask        = GPU_HW_IS_CHECKING_MASK();

   if (g_gpu.drawing_area_changed)
   {
      g_gpu.drawing_area_changed = false;
      g_gpu_hw.driver->set_scissor();
      if (g_gpu_hw.pgxp_depth_buffer && g_gpu_hw.last_depth_z < 1.0f)
         g_gpu_hw.driver->clear_depth_buffer();
      if (g_gpu.software_readbacks)
         gpu_backend_set_drawing_area();
   }

   if (g_gpu_hw.batch.check_mask)
      g_gpu_hw.current_depth++;
   texpage = (uint32_t)g_gpu.draw_mode.mode | ((uint32_t)g_gpu.draw_mode.palette << 16);
   switch (GPU_RC_PRIMITIVE(rc))
   {
      case GPU_PRIMITIVE_POLYGON:
         draw_polygon(rc, texpage, GPU_HW_CURRENT_DEPTH());
         break;
      case GPU_PRIMITIVE_RECTANGLE:
         draw_rectangle(rc, texpage, GPU_HW_CURRENT_DEPTH());
         break;
      case GPU_PRIMITIVE_LINE:
         draw_line(rc, GPU_HW_CURRENT_DEPTH());
         break;
      default:
         break;
   }
}

/* The picture */

void gpu_hw_set_display_texture(void *texture, uint32_t width, uint32_t height, int32_t view_x, int32_t view_y,
      int32_t view_width, int32_t view_height)
{
   host_display_t *display = g_gpu.display;

   display->texture        = texture;
   display->texture_format = HOST_PIXEL_FORMAT_RGBA8;
   display->texture_size   = HOST_SIZE(width, height);
   display->view_x         = view_x;
   display->view_y         = view_y;
   display->view_width     = view_width;
   display->view_height    = view_height;
}

uint32_t gpu_hw_adaptive_mip_levels(void)
{
   uint32_t levels = 1;
   uint32_t scale;
   for (scale = g_gpu_hw.resolution_scale; scale > 1; scale >>= 1)
      levels++;
   return levels;
}

void gpu_hw_smoothing_uniforms(gpu_hw_smoothing_uniforms_t *uniforms, uint32_t level, uint32_t left, uint32_t top,
      uint32_t width, uint32_t height, uint32_t texture_width, uint32_t texture_height)
{
   uniforms->rcp_size[0] = 1.0f / (float)(texture_width >> level);
   uniforms->rcp_size[1] = 1.0f / (float)(texture_height >> level);
   uniforms->min_uv[0]   = (float)(left >> level) * uniforms->rcp_size[0];
   uniforms->min_uv[1]   = (float)(top >> level) * uniforms->rcp_size[1];
   uniforms->max_uv[0]   = (float)((left + width) >> level) * uniforms->rcp_size[0];
   uniforms->max_uv[1]   = (float)((top + height) >> level) * uniforms->rcp_size[1];
}

const gpu_renderer_t *gpu_hw_renderer(GPURenderer renderer)
{
   switch (renderer)
   {
      case GPU_RENDERER_HARDWARE_OPENGL:
         return &g_gpu_opengl_renderer;
      case GPU_RENDERER_HARDWARE_VULKAN:
         return &g_gpu_vulkan_renderer;
#ifdef _WIN32
      case GPU_RENDERER_HARDWARE_D3D11:
         return &g_gpu_d3d11_renderer;
#ifdef USE_D3D12
      case GPU_RENDERER_HARDWARE_D3D12:
         return &g_gpu_d3d12_renderer;
#endif
#endif
#ifdef __SWITCH__
      case GPU_RENDERER_HARDWARE_DEKO3D:
         return &g_gpu_deko3d_renderer;
#endif
#ifdef HAVE_METAL
      case GPU_RENDERER_HARDWARE_METAL:
         return &g_gpu_metal_renderer;
#endif
      default:
         return &g_gpu_sw_renderer;
   }
}

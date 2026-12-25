#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>

#include "common/platform.h"
#include "gpu.h"
#include "gpu_backend.h"

#if defined(CPU_X64)
#include <emmintrin.h>
#elif defined(CPU_AARCH64)
#ifdef _MSC_VER
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#endif

#define MIN_OF(a, b) (((a) < (b)) ? (a) : (b))
#define MAX_OF(a, b) (((a) > (b)) ? (a) : (b))

static host_pixel_format_t s_format_16bit;
static host_pixel_format_t s_format_24bit;

/* With interlacing, both fields as they were last shown. Made for the first
 * interlaced picture. */
static uint8_t *s_fields;
#define FIELDS_SIZE (GPU_MAX_DISPLAY_WIDTH * GPU_MAX_DISPLAY_HEIGHT * sizeof(uint32_t))

/* Lines of the display, from 15 and from 24 bits, to what the frontend
 * takes. The names give the channels from the highest bits down, so in
 * memory XBGR8888 is red first. */

#define COLOR_15BIT_TO_0RGB1555(color) \
   ((uint16_t)(((color) & 0x03E0u) | (((color) >> 10) & 0x001Fu) | (((color) & 0x001Fu) << 10)))
#define COLOR_15BIT_TO_RGB565(color) \
   ((uint16_t)((((color) & 0x03E0u) << 1) | (((color) & 0x0020u) << 1) | (((color) >> 10) & 0x001Fu) | \
               (((color) & 0x001Fu) << 11)))
#define COLOR_15BIT_TO_ABGR8888(color) \
   ((((color) & 0x001Fu) << 3) | (((color) & 0x03E0u) << 6) | (((color) & 0x7C00u) << 9) | \
    (((color) & 0x8000u) ? 0xFF000000u : 0u))
#define COLOR_15BIT_TO_XRGB8888(color) \
   ((((color) & 0x001Fu) << 19) | (((color) & 0x03E0u) << 6) | (((color) & 0x7C00u) >> 7) | 0xFF000000u)

static void line_15bit_to_0rgb1555(void *dst_, const uint16_t *src, uint32_t width)
{
   uint16_t *dst = (uint16_t*)dst_;
   uint32_t  col = 0;

#if defined(CPU_X64)
   const __m128i low = _mm_set1_epi16(0x1F);
   for (; col + 8u <= width; col += 8)
   {
      const __m128i value = _mm_loadu_si128((const __m128i*)(src + col));
      const __m128i g     = _mm_and_si128(value, _mm_set1_epi16(0x3E0));
      const __m128i b     = _mm_and_si128(_mm_srli_epi16(value, 10), low);
      const __m128i r     = _mm_slli_epi16(_mm_and_si128(value, low), 10);
      _mm_storeu_si128((__m128i*)(dst + col), _mm_or_si128(_mm_or_si128(g, b), r));
   }
#elif defined(CPU_AARCH64)
   const uint16x8_t low = vdupq_n_u16(0x1F);
   for (; col + 8u <= width; col += 8)
   {
      const uint16x8_t value = vld1q_u16(src + col);
      const uint16x8_t g     = vandq_u16(value, vdupq_n_u16(0x3E0));
      const uint16x8_t b     = vandq_u16(vshrq_n_u16(value, 10), low);
      const uint16x8_t r     = vshlq_n_u16(vandq_u16(value, low), 10);
      vst1q_u16(dst + col, vorrq_u16(vorrq_u16(g, b), r));
   }
#endif

   for (; col < width; col++)
      dst[col] = COLOR_15BIT_TO_0RGB1555((uint32_t)src[col]);
}

static void line_15bit_to_rgb565(void *dst_, const uint16_t *src, uint32_t width)
{
   uint16_t *dst = (uint16_t*)dst_;
   uint32_t  col = 0;

#if defined(CPU_X64)
   const __m128i low = _mm_set1_epi16(0x1F);
   for (; col + 8u <= width; col += 8)
   {
      const __m128i value  = _mm_loadu_si128((const __m128i*)(src + col));
      const __m128i g      = _mm_slli_epi16(_mm_and_si128(value, _mm_set1_epi16(0x3E0)), 1);
      const __m128i lowest = _mm_slli_epi16(_mm_and_si128(value, _mm_set1_epi16(0x20)), 1);
      const __m128i b      = _mm_and_si128(_mm_srli_epi16(value, 10), low);
      const __m128i r      = _mm_slli_epi16(value, 11);
      _mm_storeu_si128((__m128i*)(dst + col), _mm_or_si128(_mm_or_si128(g, lowest), _mm_or_si128(b, r)));
   }
#elif defined(CPU_AARCH64)
   const uint16x8_t low = vdupq_n_u16(0x1F);
   for (; col + 8u <= width; col += 8)
   {
      const uint16x8_t value  = vld1q_u16(src + col);
      const uint16x8_t g      = vshlq_n_u16(vandq_u16(value, vdupq_n_u16(0x3E0)), 1);
      const uint16x8_t lowest = vshlq_n_u16(vandq_u16(value, vdupq_n_u16(0x20)), 1);
      const uint16x8_t b      = vandq_u16(vshrq_n_u16(value, 10), low);
      const uint16x8_t r      = vshlq_n_u16(value, 11);
      vst1q_u16(dst + col, vorrq_u16(vorrq_u16(g, lowest), vorrq_u16(b, r)));
   }
#endif

   for (; col < width; col++)
      dst[col] = COLOR_15BIT_TO_RGB565((uint32_t)src[col]);
}

static void line_15bit_to_abgr8888(void *dst_, const uint16_t *src, uint32_t width)
{
   uint32_t *dst = (uint32_t*)dst_;
   uint32_t  col = 0;

   /* The lower and the upper halves of eight pixels, then both together. The mask bit goes to all of alpha. */
#if defined(CPU_X64)
   const __m128i five = _mm_set1_epi16(0xF8);
   for (; col + 8u <= width; col += 8)
   {
      const __m128i value = _mm_loadu_si128((const __m128i*)(src + col));
      const __m128i r     = _mm_and_si128(_mm_slli_epi16(value, 3), five);
      const __m128i g     = _mm_slli_epi16(_mm_and_si128(_mm_srli_epi16(value, 2), five), 8);
      const __m128i b     = _mm_and_si128(_mm_srli_epi16(value, 7), five);
      const __m128i a     = _mm_slli_epi16(_mm_srai_epi16(value, 15), 8);
      const __m128i lower = _mm_or_si128(r, g);
      const __m128i upper = _mm_or_si128(b, a);
      _mm_storeu_si128((__m128i*)(dst + col), _mm_unpacklo_epi16(lower, upper));
      _mm_storeu_si128((__m128i*)(dst + col + 4), _mm_unpackhi_epi16(lower, upper));
   }
#elif defined(CPU_AARCH64)
   const uint16x8_t five = vdupq_n_u16(0xF8);
   for (; col + 8u <= width; col += 8)
   {
      const uint16x8_t value = vld1q_u16(src + col);
      const uint16x8_t r     = vandq_u16(vshlq_n_u16(value, 3), five);
      const uint16x8_t g     = vshlq_n_u16(vandq_u16(vshrq_n_u16(value, 2), five), 8);
      const uint16x8_t b     = vandq_u16(vshrq_n_u16(value, 7), five);
      const uint16x8_t a     = vshlq_n_u16(vreinterpretq_u16_s16(vshrq_n_s16(vreinterpretq_s16_u16(value), 15)), 8);
      uint16x8x2_t     halves;
      halves.val[0] = vorrq_u16(r, g);
      halves.val[1] = vorrq_u16(b, a);
      vst2q_u16((uint16_t*)(dst + col), halves);
   }
#endif

   for (; col < width; col++)
      dst[col] = COLOR_15BIT_TO_ABGR8888((uint32_t)src[col]);
}

static void line_15bit_to_xrgb8888(void *dst_, const uint16_t *src, uint32_t width)
{
   uint32_t *dst = (uint32_t*)dst_;
   uint32_t  col = 0;

#if defined(CPU_X64)
   const __m128i five  = _mm_set1_epi16(0xF8);
   const __m128i alpha = _mm_set1_epi16((short)0xFF00);
   for (; col + 8u <= width; col += 8)
   {
      const __m128i value = _mm_loadu_si128((const __m128i*)(src + col));
      const __m128i r     = _mm_and_si128(_mm_slli_epi16(value, 3), five);
      const __m128i g     = _mm_slli_epi16(_mm_and_si128(_mm_srli_epi16(value, 2), five), 8);
      const __m128i b     = _mm_and_si128(_mm_srli_epi16(value, 7), five);
      const __m128i lower = _mm_or_si128(b, g);
      const __m128i upper = _mm_or_si128(r, alpha);
      _mm_storeu_si128((__m128i*)(dst + col), _mm_unpacklo_epi16(lower, upper));
      _mm_storeu_si128((__m128i*)(dst + col + 4), _mm_unpackhi_epi16(lower, upper));
   }
#elif defined(CPU_AARCH64)
   const uint16x8_t five  = vdupq_n_u16(0xF8);
   const uint16x8_t alpha = vdupq_n_u16(0xFF00);
   for (; col + 8u <= width; col += 8)
   {
      const uint16x8_t value = vld1q_u16(src + col);
      const uint16x8_t r     = vandq_u16(vshlq_n_u16(value, 3), five);
      const uint16x8_t g     = vshlq_n_u16(vandq_u16(vshrq_n_u16(value, 2), five), 8);
      const uint16x8_t b     = vandq_u16(vshrq_n_u16(value, 7), five);
      uint16x8x2_t     halves;
      halves.val[0] = vorrq_u16(b, g);
      halves.val[1] = vorrq_u16(r, alpha);
      vst2q_u16((uint16_t*)(dst + col), halves);
   }
#endif

   for (; col < width; col++)
      dst[col] = COLOR_15BIT_TO_XRGB8888((uint32_t)src[col]);
}

/* Bytes of red, green and blue */
#define LINE_24BIT_FUNCTION(name, type, value) \
   static void name(void *dst_, const uint8_t *src, uint32_t width) \
   { \
      type     *dst = (type*)dst_; \
      uint32_t  col; \
      for (col = 0; col < width; col++, src += 3) \
      { \
         const uint32_t r = src[0]; \
         const uint32_t g = src[1]; \
         const uint32_t b = src[2]; \
         dst[col] = (type)(value); \
      } \
   }
LINE_24BIT_FUNCTION(line_24bit_to_0rgb1555, uint16_t, ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3))
LINE_24BIT_FUNCTION(line_24bit_to_rgb565,   uint16_t, ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
LINE_24BIT_FUNCTION(line_24bit_to_abgr8888, uint32_t, r | (g << 8) | (b << 16) | 0xFF000000u)
LINE_24BIT_FUNCTION(line_24bit_to_xrgb8888, uint32_t, b | (g << 8) | (r << 16) | 0xFF000000u)

/* The display */

static void copy_15bit_line(void *dst, host_pixel_format_t format, uint32_t x, uint32_t y, uint32_t width)
{
   const uint16_t *line = &g_vram[(y & VRAM_HEIGHT_MASK) * VRAM_WIDTH];
   const uint16_t *src  = line + x;
   uint16_t        wrapped[GPU_MAX_DISPLAY_WIDTH];

   if (x + width > VRAM_WIDTH)
   {
      const uint32_t first = VRAM_WIDTH - x;
      memcpy(wrapped, src, first * sizeof(uint16_t));
      memcpy(wrapped + first, line, (width - first) * sizeof(uint16_t));
      src = wrapped;
   }

   switch (format)
   {
      case HOST_PIXEL_FORMAT_RGBA5551:
         line_15bit_to_0rgb1555(dst, src, width);
         break;
      case HOST_PIXEL_FORMAT_RGB565:
         line_15bit_to_rgb565(dst, src, width);
         break;
      case HOST_PIXEL_FORMAT_RGBA8:
         line_15bit_to_abgr8888(dst, src, width);
         break;
      case HOST_PIXEL_FORMAT_BGRA8:
         line_15bit_to_xrgb8888(dst, src, width);
         break;
      default:
         break;
   }
}

/* The line starts at x, and is shown from skip pixels on. */
static void copy_24bit_line(void *dst, host_pixel_format_t format, uint32_t x, uint32_t y, uint32_t skip,
      uint32_t width)
{
   const uint16_t *line = &g_vram[(y & VRAM_HEIGHT_MASK) * VRAM_WIDTH];
   uint8_t         wrapped[GPU_MAX_DISPLAY_WIDTH * 3u];
   const uint8_t  *src;
#ifndef MSB_FIRST
   const bool      in_order = x + ((skip + width) * 3u + 1u) / 2u <= VRAM_WIDTH;
#else
   const bool      in_order = false;
#endif

   if (in_order)
      src = (const uint8_t*)(line + x) + skip * 3u;
   else
   {
      /* It goes over the edge, somewhere in a pixel. */
      uint32_t       offset = skip * 3u;
      const uint32_t end    = offset + width * 3u;
      uint8_t       *out    = wrapped;
      for (; offset < end; offset++)
         *out++ = (uint8_t)(line[(x + (offset >> 1)) & VRAM_WIDTH_MASK] >> ((offset & 1u) * 8u));
      src = wrapped;
   }

   switch (format)
   {
      case HOST_PIXEL_FORMAT_RGBA5551:
         line_24bit_to_0rgb1555(dst, src, width);
         break;
      case HOST_PIXEL_FORMAT_RGB565:
         line_24bit_to_rgb565(dst, src, width);
         break;
      case HOST_PIXEL_FORMAT_RGBA8:
         line_24bit_to_abgr8888(dst, src, width);
         break;
      case HOST_PIXEL_FORMAT_BGRA8:
         line_24bit_to_xrgb8888(dst, src, width);
         break;
      default:
         break;
   }
}

static void update_display(void)
{
   const gpu_crtc_t         *crtc       = &g_gpu.crtc;
   const bool                is_24bit   = (g_gpu.stat & GPUSTAT_DISPLAY_24BIT) != 0;
   const bool                interlaced = GPU_IS_INTERLACED_DISPLAY_ENABLED();
   const host_pixel_format_t format     = is_24bit ? s_format_24bit : s_format_16bit;
   const uint32_t            pixel_size = (format == HOST_PIXEL_FORMAT_RGB565 || format == HOST_PIXEL_FORMAT_RGBA5551)
      ? 2 : 4;
   const uint32_t            width      = crtc->display_vram_width;
   const uint32_t            height     = crtc->display_vram_height;
   const uint32_t            field      = interlaced ? crtc->interlaced_field : 0;
   uint32_t                  y          = crtc->display_vram_top + field;
   uint32_t                  y_step     = 1;
   uint32_t                  rows       = height;
   uint32_t                  pitch, step;
   uint8_t                  *dst;
   void                     *pixels;

   gpu_backend_sync(true);

   host_display_set_parameters(g_gpu.display, HOST_SIZE(crtc->display_width, crtc->display_height),
         HOST_SIZE(crtc->display_origin_left, crtc->display_origin_top), HOST_SIZE(width, height),
         gpu_display_aspect_ratio());

   if (GPU_IS_DISPLAY_DISABLED())
   {
      host_display_clear_texture(g_gpu.display);
      return;
   }

   if (interlaced)
   {
      if (!s_fields && !(s_fields = (uint8_t*)calloc(1, FIELDS_SIZE)))
         return;

      /* The lines of this field go between those that the last picture left from the other. */
      pitch = is_24bit ? ((width * pixel_size + 3u) & ~3u) : (GPU_MAX_DISPLAY_WIDTH * pixel_size);
      dst   = s_fields + field * pitch;
      step  = pitch * 2u;
      rows  = height / 2u;
      if (g_gpu.stat & GPUSTAT_VERTICAL_RESOLUTION)
         y_step = 2;
   }
   else
   {
      if (!host_display_begin_pixels(g_gpu.display, format, HOST_SIZE(width, height), &pixels, &pitch))
         return;
      dst  = (uint8_t*)pixels;
      step = pitch;
   }

   for (; rows > 0; rows--, y += y_step, dst += step)
   {
      if (is_24bit)
         copy_24bit_line(dst, format, GPU_DISPLAY_START_X(), y, GPU_DISPLAY_CROP_LEFT(), width);
      else
         copy_15bit_line(dst, format, crtc->display_vram_left, y, width);
   }

   if (interlaced)
      host_display_set_pixels(g_gpu.display, format, HOST_SIZE(width, height), s_fields, pitch);
   else
      host_display_end_pixels(g_gpu.display);
}

static void clear_display(void)
{
   if (s_fields)
      memset(s_fields, 0, FIELDS_SIZE);
}

/* Primitives */

#define VERTEX_POSITION(word) \
   GPU_XY(g_gpu.drawing_offset_x + GPU_VERTEX_X(word), g_gpu.drawing_offset_y + GPU_VERTEX_Y(word))

/* None that are too large are drawn. */
static bool is_triangle_too_large(uint32_t v0, uint32_t v1, uint32_t v2)
{
   int32_t min_x = GPU_XY_X(v0), max_x = GPU_XY_X(v0);
   int32_t min_y = GPU_XY_Y(v0), max_y = GPU_XY_Y(v0);

   min_x = MIN_OF(min_x, GPU_XY_X(v1));
   max_x = MAX_OF(max_x, GPU_XY_X(v1));
   min_y = MIN_OF(min_y, GPU_XY_Y(v1));
   max_y = MAX_OF(max_y, GPU_XY_Y(v1));
   min_x = MIN_OF(min_x, GPU_XY_X(v2));
   max_x = MAX_OF(max_x, GPU_XY_X(v2));
   min_y = MIN_OF(min_y, GPU_XY_Y(v2));
   max_y = MAX_OF(max_y, GPU_XY_Y(v2));
   return max_x - min_x >= MAX_PRIMITIVE_WIDTH || max_y - min_y >= MAX_PRIMITIVE_HEIGHT;
}

static void draw_polygon(uint32_t rc)
{
   gpu_polygon_command_t *command  = gpu_backend_new_polygon(rc);
   gpu_vertex_t          *vertices = command->vertices;
   const uint32_t         count    = command->draw.num_vertices;
   uint32_t               i;

   for (i = 0; i < count; i++)
   {
      uint32_t word;
      vertices[i].color    = ((rc & GPU_RC_SHADED) && i > 0) ? (GPU_FIFO_POP() & GPU_RC_COLOR_MASK)
         : (rc & GPU_RC_COLOR_MASK);
      word                 = GPU_FIFO_POP();
      vertices[i].position = VERTEX_POSITION(word);
      vertices[i].texcoord = (rc & GPU_RC_TEXTURED) ? (GPU_FIFO_POP() & 0xFFFFu) : 0;
   }

   if (!GPU_IS_DRAWING_AREA_VALID())
      return;

   if (!is_triangle_too_large(vertices[0].position, vertices[1].position, vertices[2].position))
      gpu_add_triangle_ticks(vertices[0].position, vertices[1].position, vertices[2].position, rc);
   if ((rc & GPU_RC_QUAD) && !is_triangle_too_large(vertices[2].position, vertices[1].position, vertices[3].position))
      gpu_add_triangle_ticks(vertices[2].position, vertices[1].position, vertices[3].position, rc);

   gpu_backend_push(&command->draw);
}

static void draw_rectangle(uint32_t rc)
{
   gpu_rectangle_command_t *command = gpu_backend_new_rectangle(rc);
   const uint32_t           vertex  = GPU_FIFO_POP();
   const int32_t            x       = GPU_TRUNCATE_POSITION(g_gpu.drawing_offset_x + GPU_VERTEX_X(vertex));
   const int32_t            y       = GPU_TRUNCATE_POSITION(g_gpu.drawing_offset_y + GPU_VERTEX_Y(vertex));
   uint32_t                 texcoord = 0;
   uint32_t                 width, height;
   gpu_rect_t               clip;

   if (rc & GPU_RC_TEXTURED)
   {
      const uint32_t word   = GPU_FIFO_POP();
      command->draw.palette = (uint16_t)(word >> 16);
      texcoord              = word & 0xFFFFu;
   }

   switch (GPU_RC_RECTANGLE_SIZE(rc))
   {
      case GPU_RECTANGLE_SIZE_1X1:
         width = height = 1;
         break;
      case GPU_RECTANGLE_SIZE_8X8:
         width = height = 8;
         break;
      case GPU_RECTANGLE_SIZE_16X16:
         width = height = 16;
         break;
      default:
      {
         const uint32_t size = GPU_FIFO_POP();
         width  = size & VRAM_WIDTH_MASK;
         height = (size >> 16) & VRAM_HEIGHT_MASK;
         break;
      }
   }

   if (!GPU_IS_DRAWING_AREA_VALID())
      return;

   command->position = GPU_XY(x, y);
   command->size     = GPU_XY(width, height);
   command->color    = rc & GPU_RC_COLOR_MASK;
   command->texcoord = texcoord;

   gpu_clip_to_drawing_area(&clip, x, y, x + (int32_t)width, y + (int32_t)height);
   gpu_add_rectangle_ticks(clip.right - clip.left, clip.bottom - clip.top, rc);
   gpu_backend_push(&command->draw);
}

/* The time it takes; false if it is too large. */
static bool add_line(uint32_t v0, uint32_t v1)
{
   const int32_t x0 = GPU_XY_X(v0), y0 = GPU_XY_Y(v0);
   const int32_t x1 = GPU_XY_X(v1), y1 = GPU_XY_Y(v1);
   const int32_t min_x = MIN_OF(x0, x1), max_x = MAX_OF(x0, x1);
   const int32_t min_y = MIN_OF(y0, y1), max_y = MAX_OF(y0, y1);
   gpu_rect_t    clip;

   if (max_x - min_x >= MAX_PRIMITIVE_WIDTH || max_y - min_y >= MAX_PRIMITIVE_HEIGHT)
      return false;

   gpu_clip_to_drawing_area(&clip, min_x, min_y, max_x, max_y);
   gpu_add_line_ticks(clip.right - clip.left, clip.bottom - clip.top);
   return true;
}

static void draw_line(uint32_t rc)
{
   gpu_line_command_t *command = gpu_backend_new_line(rc, 2);
   uint32_t            word;

   word                         = GPU_FIFO_POP();
   command->vertices[0].position = VERTEX_POSITION(word);
   command->vertices[0].color    = rc & GPU_RC_COLOR_MASK;
   command->vertices[1].color    = (rc & GPU_RC_SHADED) ? (GPU_FIFO_POP() & GPU_RC_COLOR_MASK)
      : (rc & GPU_RC_COLOR_MASK);
   word                         = GPU_FIFO_POP();
   command->vertices[1].position = VERTEX_POSITION(word);

   if (GPU_IS_DRAWING_AREA_VALID() && add_line(command->vertices[0].position, command->vertices[1].position))
      gpu_backend_push(&command->draw);
}

static void draw_polyline(uint32_t rc)
{
   const uint32_t      count    = GPU_POLYLINE_VERTEX_COUNT();
   gpu_line_command_t *command  = gpu_backend_new_line(rc, count);
   gpu_line_vertex_t  *vertices = command->vertices;
   const uint32_t     *words    = g_gpu.blit_buffer;
   uint32_t            i;

   vertices[0].position = VERTEX_POSITION(words[0]);
   vertices[0].color    = rc & GPU_RC_COLOR_MASK;
   words++;
   for (i = 1; i < count; i++)
   {
      vertices[i].color    = (rc & GPU_RC_SHADED) ? (*words++ & GPU_RC_COLOR_MASK) : (rc & GPU_RC_COLOR_MASK);
      vertices[i].position = VERTEX_POSITION(*words);
      words++;
      add_line(vertices[i - 1u].position, vertices[i].position);
   }

   gpu_backend_push(&command->draw);
}

static void draw(void)
{
   const uint32_t rc = g_gpu.render_command;

   if (g_gpu.drawing_area_changed)
   {
      gpu_backend_set_drawing_area();
      g_gpu.drawing_area_changed = false;
   }

   switch (GPU_RC_PRIMITIVE(rc))
   {
      case GPU_PRIMITIVE_POLYGON:
         draw_polygon(rc);
         break;
      case GPU_PRIMITIVE_RECTANGLE:
         draw_rectangle(rc);
         break;
      case GPU_PRIMITIVE_LINE:
         if (rc & GPU_RC_POLYLINE)
            draw_polyline(rc);
         else
            draw_line(rc);
         break;
      default:
         break;
   }
}

/* The renderer */

static bool initialize(void)
{
   static const host_pixel_format_t formats_16bit[4] =
   {
      HOST_PIXEL_FORMAT_RGB565, HOST_PIXEL_FORMAT_RGBA5551, HOST_PIXEL_FORMAT_RGBA8, HOST_PIXEL_FORMAT_BGRA8
   };
   static const host_pixel_format_t formats_24bit[4] =
   {
      HOST_PIXEL_FORMAT_RGBA8, HOST_PIXEL_FORMAT_BGRA8, HOST_PIXEL_FORMAT_RGB565, HOST_PIXEL_FORMAT_RGBA5551
   };
   unsigned i;

   s_format_16bit = HOST_PIXEL_FORMAT_RGB565;
   s_format_24bit = HOST_PIXEL_FORMAT_RGBA8;
   for (i = 4; i-- > 0;)
   {
      if (host_display_supports_format(g_gpu.display, formats_16bit[i]))
         s_format_16bit = formats_16bit[i];
      if (host_display_supports_format(g_gpu.display, formats_24bit[i]))
         s_format_24bit = formats_24bit[i];
   }
   return gpu_backend_start(false);
}

static void destroy(void)
{
   gpu_backend_stop();
   free(s_fields);
   s_fields = NULL;
   host_display_clear_texture(g_gpu.display);
}

/* VRAM is what is drawn to. */
static void read_vram(uint32_t position, uint32_t size)
{
   (void)position;
   (void)size;
   gpu_backend_sync(false);
}

static void do_nothing(void)
{
}

const gpu_renderer_t g_gpu_sw_renderer =
{
   initialize,
   destroy,
   gpu_backend_reset,
   gpu_backend_update_settings,
   NULL, /* do_vram_texture */
   NULL, /* state_loaded */
   do_nothing, /* reset_api_state */
   do_nothing, /* restore_api_state */
   read_vram,
   gpu_backend_fill_vram,
   gpu_backend_update_vram,
   gpu_backend_copy_vram,
   draw,
   do_nothing, /* flush */
   clear_display,
   update_display
};

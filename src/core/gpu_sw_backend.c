#include "gpu_sw_backend.h"

#include <string.h>

#include "common/force_inline.h"
#include "gpu.h"

/* The loops over pixels exist once for every kind of primitive. They are
 * written once, as functions that take what kind it is as constants. */

#define MIN_OF(a, b) (((a) < (b)) ? (a) : (b))
#define MAX_OF(a, b) (((a) > (b)) ? (a) : (b))
#define ABS_OF(a)    (((a) < 0) ? -(a) : (a))

#define VRAM_LINE(y) (&g_vram[((uint32_t)(y) & VRAM_HEIGHT_MASK) * VRAM_WIDTH])

/* All four edges belong to it. */
static gpu_rect_t s_area;

void gpu_sw_set_drawing_area(const gpu_rect_t *area)
{
   s_area = *area;
}

/* A channel from 8 bits, or from 9 where it was multiplied by a texel, to 5.
 * Dithering adds between -4 and 3 first, so the table starts at -4. */
#define TIMES_8(value)  value, value, value, value, value, value, value, value
#define TIMES_64(value) TIMES_8(value), TIMES_8(value), TIMES_8(value), TIMES_8(value), \
                        TIMES_8(value), TIMES_8(value), TIMES_8(value), TIMES_8(value)
static const uint8_t s_to_5_bits[4 + 512 + 4] =
{
   0, 0, 0, 0,
   TIMES_8(0),  TIMES_8(1),  TIMES_8(2),  TIMES_8(3),  TIMES_8(4),  TIMES_8(5),  TIMES_8(6),  TIMES_8(7),
   TIMES_8(8),  TIMES_8(9),  TIMES_8(10), TIMES_8(11), TIMES_8(12), TIMES_8(13), TIMES_8(14), TIMES_8(15),
   TIMES_8(16), TIMES_8(17), TIMES_8(18), TIMES_8(19), TIMES_8(20), TIMES_8(21), TIMES_8(22), TIMES_8(23),
   TIMES_8(24), TIMES_8(25), TIMES_8(26), TIMES_8(27), TIMES_8(28), TIMES_8(29), TIMES_8(30), TIMES_8(31),
   TIMES_64(31), TIMES_64(31), TIMES_64(31), TIMES_64(31),
   31, 31, 31, 31
};

/* The dither matrix, as where to start in the table: { -4, 0, -3, 1 }, { 2, -2, 3, -1 }, { -3, 1, -4, 0 },
 * { 3, -1, 2, -2 }. */
static const uint8_t s_dither_start[DITHER_MATRIX_SIZE][DITHER_MATRIX_SIZE] =
{
   { 0, 4, 1, 5 },
   { 6, 2, 7, 3 },
   { 1, 5, 0, 4 },
   { 7, 3, 6, 2 }
};
#define NOT_DITHERED (s_to_5_bits + 4)

uint16_t g_sw_palette[256];

/* What every pixel of a primitive shares. It is read from the command once
 * into a local, which no store to VRAM can alias. */
typedef struct shade_params
{
   uint32_t page_x;
   uint32_t page_y;
   uint32_t texture_mode;
   uint32_t transparency_mode;
   uint32_t mask_and;
   uint32_t mask_or;
   uint32_t window_and_x;
   uint32_t window_and_y;
   uint32_t window_or_x;
   uint32_t window_or_y;
} shade_params_t;

FORCE_INLINE void load_shade_params(shade_params_t *sp, const gpu_draw_command_t *command)
{
   sp->page_x            = GPU_DRAW_MODE_PAGE_X(command->draw_mode);
   sp->page_y            = GPU_DRAW_MODE_PAGE_Y(command->draw_mode);
   sp->texture_mode      = GPU_DRAW_MODE_TEXTURE_MODE(command->draw_mode);
   sp->transparency_mode = GPU_DRAW_MODE_TRANSPARENCY(command->draw_mode);
   sp->mask_and          = GPU_PARAM_MASK_AND(command->header.params);
   sp->mask_or           = GPU_PARAM_MASK_OR(command->header.params);
   sp->window_and_x      = command->window.and_x;
   sp->window_and_y      = command->window.and_y;
   sp->window_or_x       = command->window.or_x;
   sp->window_or_y       = command->window.or_y;
}

/* The console's texture cache, 256 lines of 4 halfwords, for the primitives that may read what they draw: a line that
 * was read is not read again before another takes its place. It starts out empty for each of them. */
static uint32_t s_cache_lines[256]; /* where in VRAM each is from */
static uint16_t s_cache_texels[256][4];

static void clear_texture_cache(void)
{
   memset(s_cache_lines, 0xFF, sizeof(s_cache_lines));
}

static uint32_t cached_texels(uint32_t mode, uint32_t x, uint32_t y)
{
   const uint32_t line = y * (VRAM_WIDTH / 4u) + (x >> 2);
   const uint32_t at   = (mode == GPU_TEXTURE_MODE_PALETTE_4BIT) ? (((x >> 2) & 3u) | ((y & 63u) << 2))
      : (((x >> 2) & 7u) | ((y & 31u) << 3));
   if (s_cache_lines[at] != line)
   {
      s_cache_lines[at] = line;
      memcpy(s_cache_texels[at], &g_vram[line * 4u], sizeof(s_cache_texels[at]));
   }
   return s_cache_texels[at][x & 3u];
}

/* One pixel, to dst. to_5_bits is s_to_5_bits from where this pixel's dithering starts. Colours and texture
 * coordinates are 8 bits. masked: some pixels may be protected. cached: through the texture cache. */
FORCE_INLINE void shade_pixel(const shade_params_t *sp, uint16_t *dst, const uint8_t *to_5_bits, uint32_t r,
      uint32_t g, uint32_t b, uint32_t u, uint32_t v, const bool textured, const bool raw, const bool transparent,
      const bool masked, const bool cached)
{
   const uint32_t bg = (transparent || masked) ? *dst : 0;
   uint32_t       color;

   if (textured)
   {
      uint32_t texel, y;

      u      = (u & sp->window_and_x) | sp->window_or_x;
      v      = (v & sp->window_and_y) | sp->window_or_y;
      y      = sp->page_y + v;
#define TEXELS_AT(x) \
   (cached ? cached_texels(sp->texture_mode, (x) & VRAM_WIDTH_MASK, y) \
      : g_vram[y * VRAM_WIDTH + ((x) & VRAM_WIDTH_MASK)])
      switch (sp->texture_mode)
      {
         case GPU_TEXTURE_MODE_PALETTE_4BIT:
            texel = TEXELS_AT(sp->page_x + (u >> 2));
            texel = g_sw_palette[(texel >> ((u & 3u) * 4u)) & 0xFu];
            break;

         case GPU_TEXTURE_MODE_PALETTE_8BIT:
            texel = TEXELS_AT(sp->page_x + (u >> 1));
            texel = g_sw_palette[(texel >> ((u & 1u) * 8u)) & 0xFFu];
            break;

         default:
            texel = TEXELS_AT(sp->page_x + u);
            break;
      }
#undef TEXELS_AT

      if (texel == 0)
         return;

      if (raw)
         color = texel;
      else
         color = (uint32_t)to_5_bits[((texel & 0x1Fu) * r) >> 4] |
            ((uint32_t)to_5_bits[(((texel >> 5) & 0x1Fu) * g) >> 4] << 5) |
            ((uint32_t)to_5_bits[(((texel >> 10) & 0x1Fu) * b) >> 4] << 10) | (texel & 0x8000u);
   }
   else
      /* Without a texture all of a transparent primitive is, though bit 15 does not end up in VRAM. */
      color = (uint32_t)to_5_bits[r] | ((uint32_t)to_5_bits[g] << 5) | ((uint32_t)to_5_bits[b] << 10) |
         (transparent ? 0x8000u : 0u);

   if (transparent && (!textured || (color & 0x8000u)))
   {
      /* Based on blargg's efficient 15bpp pixel math. */
      switch (sp->transparency_mode)
      {
         case GPU_TRANSPARENCY_MODE_HALF_B_PLUS_HALF_F:
         {
            const uint32_t bg_bits = bg | 0x8000u;
            color = ((color + bg_bits) - ((color ^ bg_bits) & 0x0421u)) >> 1;
            break;
         }

         case GPU_TRANSPARENCY_MODE_B_MINUS_F:
         {
            const uint32_t bg_bits = bg | 0x8000u;
            const uint32_t fg_bits = color & ~0x8000u;
            const uint32_t diff    = bg_bits - fg_bits + 0x108420u;
            const uint32_t borrow  = (diff - ((bg_bits ^ fg_bits) & 0x108420u)) & 0x108420u;
            color = (diff - borrow) & (borrow - (borrow >> 5));
            break;
         }

         default:
         {
            const uint32_t bg_bits = bg & ~0x8000u;
            const uint32_t fg_bits = (sp->transparency_mode == GPU_TRANSPARENCY_MODE_B_PLUS_F) ? color
               : (((color >> 2) & 0x1CE7u) | 0x8000u);
            const uint32_t sum     = fg_bits + bg_bits;
            const uint32_t carry   = (sum - ((fg_bits ^ bg_bits) & 0x8421u)) & 0x8420u;
            color = (sum - carry) | (carry - (carry >> 5));
            break;
         }
      }

      if (!textured)
         color &= ~0x8000u;
   }

   if (masked && (bg & sp->mask_and))
      return;
   *dst = (uint16_t)(color | sp->mask_or);
}

/* Drawing over the texture that is read
 *
 * Later consoles hold what they draw back, until there are 32 pixels to write, or 16 where VRAM is read for each of
 * them, and have the next line of the texture cache read ahead (nugget, tests/gpu/texture-feedback). So a primitive
 * does not see all that it has drawn itself, which is worked out for those that take texels from where they go. How
 * it goes on from one line to the next was not measured: here all of a line is written by its end. */

typedef struct held_pixels
{
   uint16_t *vram;
   int32_t   count;
   int32_t   written;
   int32_t   next;  /* the pixel that is the first to see more of them */
   int32_t   step;
   int32_t   ahead;
   uint16_t  line[VRAM_WIDTH];
} held_pixels_t;

static void hold_pixels(held_pixels_t *held, const shade_params_t *sp, bool transparent, uint16_t *vram, int32_t count)
{
   held->vram    = vram;
   held->count   = count;
   held->written = 0;
   held->step    = (transparent || sp->mask_and) ? 16 : 32;
   held->ahead   = (int32_t)GPU_TEXTURE_CACHE_LINE_MASK(sp->texture_mode) + 1;
   held->next    = held->step + held->ahead;
   memcpy(held->line, vram, (size_t)count * sizeof(*vram));
}

static void write_held_pixels(held_pixels_t *held, int32_t end)
{
   memcpy(held->vram + held->written, held->line + held->written, (size_t)(end - held->written) * sizeof(*held->vram));
   held->written = end;
}

/* Where to draw pixel i, once all that it is to see is in VRAM. */
static uint16_t *held_pixel(held_pixels_t *held, int32_t i)
{
   if (i == held->next)
   {
      write_held_pixels(held, i - held->ahead);
      held->next += held->step;
   }
   return &held->line[i];
}

/* If a primitive that covers no more than from left, top to right, bottom, with these texture coordinates, may read
 * what it draws. */
static bool reads_itself(const gpu_draw_command_t *command, int32_t left, int32_t top, int32_t right, int32_t bottom,
      uint32_t first_u, uint32_t first_v, uint32_t last_u, uint32_t last_v)
{
   const uint32_t mode  = GPU_DRAW_MODE_TEXTURE_MODE(command->draw_mode);
   const uint32_t shift = (mode == GPU_TEXTURE_MODE_PALETTE_4BIT) ? 2u : (mode == GPU_TEXTURE_MODE_PALETTE_8BIT) ? 1u : 0u;
   const int32_t  page_y = (int32_t)GPU_DRAW_MODE_PAGE_Y(command->draw_mode);
   int32_t        x;

   left   = MAX_OF(left, (int32_t)s_area.left);
   top    = MAX_OF(top, (int32_t)s_area.top);
   right  = MIN_OF(right, (int32_t)s_area.right);
   bottom = MIN_OF(bottom, (int32_t)s_area.bottom);
   if (left > right || top > bottom)
      return false;

   if (last_u > 0xFFu || command->window.and_x != 0xFFu || command->window.or_x)
   {
      first_u = 0;
      last_u  = 0xFFu;
   }
   if (last_v > 0xFFu || command->window.and_y != 0xFFu || command->window.or_y)
   {
      first_v = 0;
      last_v  = 0xFFu;
   }
   if (page_y + (int32_t)first_v > bottom || page_y + (int32_t)last_v < top)
      return false;

   /* It goes on at the left of VRAM. */
   x = (int32_t)(GPU_DRAW_MODE_PAGE_X(command->draw_mode) + (first_u >> shift));
   last_u = (last_u >> shift) - (first_u >> shift);
   return (x <= right && x + (int32_t)last_u >= left) || x + (int32_t)last_u - (int32_t)VRAM_WIDTH >= left;
}

/* Rectangles */

void gpu_odd_start_columns(uint8_t *columns, uint32_t mode, const GPUTextureWindow *window, uint32_t first_u,
      int32_t from, int32_t to)
{
   const uint32_t line_mask = GPU_TEXTURE_CACHE_LINE_MASK(mode);
   int32_t        x;
   for (x = from; x < to; x++)
   {
      const uint32_t second = (uint32_t)x & 1u;
      uint32_t       u      = ((first_u + (uint32_t)x - second) & window->and_x) | window->or_x;
      if (second && ((u + 1u) & line_mask) != 0)
         u++;
      columns[x - from] = (uint8_t)u;
   }
}

/* held: its texels may be where it goes */
FORCE_INLINE void draw_rectangle(const gpu_rectangle_command_t *command, const bool textured, const bool raw,
      const bool transparent, const bool held)
{
   const int32_t  origin_x     = GPU_XY_X(command->position);
   const int32_t  origin_y     = GPU_XY_Y(command->position);
   const int32_t  width        = (int32_t)GPU_XY_W(command->size);
   const int32_t  height       = (int32_t)GPU_XY_H(command->size);
   const uint32_t r            = command->color & 0xFFu;
   const uint32_t g            = (command->color >> 8) & 0xFFu;
   const uint32_t b            = (command->color >> 16) & 0xFFu;
   /* From right to left, it starts at an odd texel. */
   const bool     flip_x       = textured && (command->draw.draw_mode & GPU_DRAW_MODE_FLIP_X);
   const bool     flip_y       = textured && (command->draw.draw_mode & GPU_DRAW_MODE_FLIP_Y);
   const uint32_t step_x       = flip_x ? 0xFFu : 1u;
   const uint32_t first_u      = command->texcoord | (flip_x ? 1u : 0u);
   const uint32_t first_v      = command->texcoord >> 8;
   const bool     interlaced   = (command->draw.header.params & GPU_PARAM_INTERLACED_RENDERING) != 0;
   const uint32_t skipped_line = GPU_PARAM_ACTIVE_LINE(command->draw.header.params);
   /* The part that is in the drawing area. */
   const int32_t  left         = (int32_t)s_area.left - origin_x;
   const int32_t  top          = (int32_t)s_area.top - origin_y;
   const int32_t  right        = (int32_t)s_area.right - origin_x + 1;
   const int32_t  bottom       = (int32_t)s_area.bottom - origin_y + 1;
   const int32_t  first_x      = MAX_OF(left, 0);
   const int32_t  first_y      = MAX_OF(top, 0);
   const int32_t  end_x        = MIN_OF(width, right);
   const int32_t  end_y        = MIN_OF(height, bottom);
   shade_params_t sp;
   int32_t        x, y;

   load_shade_params(&sp, &command->draw);

   if (textured && !flip_x && (first_u & 1u) && first_x < end_x)
   {
      uint8_t       columns[VRAM_WIDTH];
      held_pixels_t pixels;
      gpu_odd_start_columns(columns, sp.texture_mode, &command->draw.window, first_u, first_x, end_x);
      sp.window_and_x = 0xFFu;
      sp.window_or_x  = 0;
      for (y = first_y; y < end_y; y++)
      {
         const uint32_t  line = (uint32_t)(origin_y + y);
         const uint32_t  v    = (flip_y ? first_v - (uint32_t)y : first_v + (uint32_t)y) & 0xFFu;
         uint16_t       *dst;

         if (interlaced && skipped_line == (line & 1u))
            continue;

         dst = &g_vram[line * VRAM_WIDTH + (uint32_t)(origin_x + first_x)];
         if (held)
         {
            hold_pixels(&pixels, &sp, transparent, dst, end_x - first_x);
            for (x = 0; x < pixels.count; x++)
               shade_pixel(&sp, held_pixel(&pixels, x), NOT_DITHERED, r, g, b, columns[x], v, textured, raw,
                     transparent, true, true);
            write_held_pixels(&pixels, pixels.count);
            continue;
         }
         for (x = first_x; x < end_x; x++)
            shade_pixel(&sp, dst++, NOT_DITHERED, r, g, b, columns[x - first_x], v, textured, raw,
                  transparent, true, false);
      }
      return;
   }

   for (y = first_y; y < end_y; y++)
   {
      const uint32_t  line = (uint32_t)(origin_y + y);
      const uint32_t  v    = (flip_y ? first_v - (uint32_t)y : first_v + (uint32_t)y) & 0xFFu;
      uint16_t       *dst;

      if (interlaced && skipped_line == (line & 1u))
         continue;

      dst = &g_vram[line * VRAM_WIDTH + (uint32_t)(origin_x + first_x)];
      if (held)
      {
         held_pixels_t pixels;
         hold_pixels(&pixels, &sp, transparent, dst, end_x - first_x);
         for (x = first_x; x < end_x; x++)
            shade_pixel(&sp, held_pixel(&pixels, x - first_x), NOT_DITHERED, r, g, b,
                  (first_u + (uint32_t)x * step_x) & 0xFFu, v, textured, raw, transparent, true, true);
         write_held_pixels(&pixels, pixels.count);
      }
      else if (sp.mask_and)
      {
         for (x = first_x; x < end_x; x++)
            shade_pixel(&sp, dst++, NOT_DITHERED, r, g, b, (first_u + (uint32_t)x * step_x) & 0xFFu, v, textured, raw,
                  transparent, true, false);
      }
      else
      {
         for (x = first_x; x < end_x; x++)
            shade_pixel(&sp, dst++, NOT_DITHERED, r, g, b, (first_u + (uint32_t)x * step_x) & 0xFFu, v, textured, raw,
                  transparent, false, false);
      }
   }
}

#define RECTANGLE_FUNCTION(name, textured, raw, transparent) \
   static void name(const gpu_rectangle_command_t *command) \
   { \
      draw_rectangle(command, textured, raw, transparent, false); \
   }
RECTANGLE_FUNCTION(draw_rectangle_flat,                false, false, false)
RECTANGLE_FUNCTION(draw_rectangle_flat_transparent,    false, false, true)
RECTANGLE_FUNCTION(draw_rectangle_texture,             true,  false, false)
RECTANGLE_FUNCTION(draw_rectangle_texture_transparent, true,  false, true)
RECTANGLE_FUNCTION(draw_rectangle_raw,                 true,  true,  false)
RECTANGLE_FUNCTION(draw_rectangle_raw_transparent,     true,  true,  true)

static bool rectangle_reads_itself(const gpu_rectangle_command_t *command)
{
   const int32_t  x      = GPU_XY_X(command->position);
   const int32_t  y      = GPU_XY_Y(command->position);
   const uint32_t width  = GPU_XY_W(command->size);
   const uint32_t height = GPU_XY_H(command->size);
   const uint32_t u      = command->texcoord & 0xFFu;
   const uint32_t v      = (command->texcoord >> 8) & 0xFFu;
   const bool     flip_x = (command->draw.draw_mode & GPU_DRAW_MODE_FLIP_X) != 0;
   const bool     flip_y = (command->draw.draw_mode & GPU_DRAW_MODE_FLIP_Y) != 0;
   /* The other way round, or starting at an odd texel, it is easier to take all of them. */
   const bool     whole_u = flip_x || (u & 1u);
   return reads_itself(&command->draw, x, y, x + (int32_t)width - 1, y + (int32_t)height - 1, whole_u ? 0 : u,
         flip_y ? 0 : v, whole_u ? 0xFFu : (u + width - 1u), flip_y ? 0xFFu : (v + height - 1u));
}

void gpu_sw_draw_rectangle(const gpu_rectangle_command_t *command)
{
   typedef void (*draw_t)(const gpu_rectangle_command_t *command);
   /* by textured, transparent, raw */
   static const draw_t draw[8] =
   {
      draw_rectangle_flat,    draw_rectangle_flat,    draw_rectangle_flat_transparent, draw_rectangle_flat_transparent,
      draw_rectangle_texture, draw_rectangle_raw,     draw_rectangle_texture_transparent,
      draw_rectangle_raw_transparent
   };
   const uint32_t rc = command->draw.rc;
   if ((rc & GPU_RC_TEXTURED) && rectangle_reads_itself(command))
   {
      clear_texture_cache();
      draw_rectangle(command, true, (rc & GPU_RC_RAW_TEXTURE) != 0, (rc & GPU_RC_TRANSPARENT) != 0, true);
   }
   else
      draw[(rc >> 24) & 7u](command);
}

/* Polygons and lines, ported from Mednafen */

#define COORD_FBS          12
#define COORD_POST_PADDING 12
#define COORD_SHIFT        (COORD_FBS + COORD_POST_PADDING)

typedef struct vertex
{
   int32_t x, y;
   int32_t u, v;
   int32_t r, g, b;
} vertex_t;

typedef struct deltas
{
   uint32_t du_dx, dv_dx;
   uint32_t dr_dx, dg_dx, db_dx;

   uint32_t du_dy, dv_dy;
   uint32_t dr_dy, dg_dy, db_dy;
} deltas_t;

typedef struct gradients
{
   uint32_t u, v;
   uint32_t r, g, b;
} gradients_t;

/* Coordinates of an edge, with 32 bits of fraction. */
#define POLYGON_XFP(x)     (((uint64_t)(int64_t)(x) << 32) + (((uint64_t)1 << 32) - (1 << 11)))
#define POLYGON_XFP_INT(x) ((int32_t)((int64_t)(x) >> 32))

static int64_t polygon_xfp_step(int32_t dx, int32_t dy)
{
   int64_t step = (int64_t)((uint64_t)(int64_t)dx << 32);

   if (step < 0)
      step -= dy - 1;
   if (step > 0)
      step += dy - 1;
   return step / dy;
}

/* False for a polygon without an area. */
FORCE_INLINE bool calculate_deltas(deltas_t *deltas, const vertex_t *a, const vertex_t *b, const vertex_t *c,
      const bool shaded, const bool textured)
{
#define CROSS(p, q) (((b->p - a->p) * (c->q - b->q)) - ((c->p - b->p) * (b->q - a->q)))
#define DELTA(p, q) ((uint32_t)(CROSS(p, q) * (1 << COORD_FBS) / area) << COORD_POST_PADDING)
   const int32_t area = CROSS(x, y);

   if (!area)
      return false;

   if (shaded)
   {
      deltas->dr_dx = DELTA(r, y);
      deltas->dr_dy = DELTA(x, r);
      deltas->dg_dx = DELTA(g, y);
      deltas->dg_dy = DELTA(x, g);
      deltas->db_dx = DELTA(b, y);
      deltas->db_dy = DELTA(x, b);
   }
   if (textured)
   {
      deltas->du_dx = DELTA(u, y);
      deltas->du_dy = DELTA(x, u);
      deltas->dv_dx = DELTA(v, y);
      deltas->dv_dy = DELTA(x, v);
   }
   return true;
#undef DELTA
#undef CROSS
}

#define ADD_DELTAS(ig, deltas, d, count) \
   do \
   { \
      if (shaded) \
      { \
         (ig).r += (deltas)->dr_##d * (uint32_t)(count); \
         (ig).g += (deltas)->dg_##d * (uint32_t)(count); \
         (ig).b += (deltas)->db_##d * (uint32_t)(count); \
      } \
      if (textured) \
      { \
         (ig).u += (deltas)->du_##d * (uint32_t)(count); \
         (ig).v += (deltas)->dv_##d * (uint32_t)(count); \
      } \
   } while (0)

FORCE_INLINE void shade_span(const shade_params_t *sp, uint16_t *dst, uint32_t x, int32_t width,
      const uint8_t *dither, gradients_t ig, const deltas_t *deltas, const bool shaded, const bool textured,
      const bool raw, const bool transparent, const bool dithered, const bool masked, const bool held)
{
   if (held)
   {
      held_pixels_t pixels;
      int32_t       i;
      hold_pixels(&pixels, sp, transparent, dst, width);
      for (i = 0; i < width; i++, x++)
      {
         shade_pixel(sp, held_pixel(&pixels, i), dithered ? (s_to_5_bits + dither[x & 3u]) : NOT_DITHERED,
               ig.r >> COORD_SHIFT, ig.g >> COORD_SHIFT, ig.b >> COORD_SHIFT, ig.u >> COORD_SHIFT,
               ig.v >> COORD_SHIFT, textured, raw, transparent, masked, true);
         ADD_DELTAS(ig, deltas, dx, 1);
      }
      write_held_pixels(&pixels, width);
      return;
   }

   do
   {
      shade_pixel(sp, dst, dithered ? (s_to_5_bits + dither[x & 3u]) : NOT_DITHERED, ig.r >> COORD_SHIFT,
            ig.g >> COORD_SHIFT, ig.b >> COORD_SHIFT, ig.u >> COORD_SHIFT, ig.v >> COORD_SHIFT, textured, raw,
            transparent, masked, false);
      dst++;
      x++;
      ADD_DELTAS(ig, deltas, dx, 1);
   } while (--width > 0);
}

/* The pixels of line y from x_start up to x_bound. */
FORCE_INLINE void draw_span(const shade_params_t *sp, uint32_t params, int32_t y, int32_t x_start, int32_t x_bound,
      const gradients_t *start, const deltas_t *deltas, const bool shaded, const bool textured, const bool raw,
      const bool transparent, const bool dithered, const bool held)
{
   const int32_t  left  = (int32_t)s_area.left;
   const int32_t  right = (int32_t)s_area.right + 1;
   int32_t        x     = GPU_TRUNCATE_POSITION(x_start);
   int32_t        width = x_bound - x_start;
   gradients_t    ig    = *start;
   uint16_t      *dst;
   const uint8_t *dither;

   if ((params & GPU_PARAM_INTERLACED_RENDERING) && GPU_PARAM_ACTIVE_LINE(params) == ((uint32_t)y & 1u))
      return;

   if (x < left)
   {
      const int32_t skipped = left - x;
      x_start += skipped;
      x       += skipped;
      width   -= skipped;
   }
   if (x + width > right)
      width = right - x;
   if (width <= 0)
      return;

   ADD_DELTAS(ig, deltas, dx, x_start);
   ADD_DELTAS(ig, deltas, dy, y);

   /* y has more bits than there are lines. */
   dst    = VRAM_LINE(y) + x;
   dither = s_dither_start[(uint32_t)y & 3u];
   if (held || sp->mask_and)
      shade_span(sp, dst, (uint32_t)x, width, dither, ig, deltas, shaded, textured, raw, transparent, dithered, true,
            held);
   else
      shade_span(sp, dst, (uint32_t)x, width, dither, ig, deltas, shaded, textured, raw, transparent, dithered, false,
            false);
}

static void load_vertex(vertex_t *vertex, const gpu_vertex_t *from)
{
   vertex->x = GPU_XY_X(from->position);
   vertex->y = GPU_XY_Y(from->position);
   vertex->u = (int32_t)(from->texcoord & 0xFFu);
   vertex->v = (int32_t)((from->texcoord >> 8) & 0xFFu);
   vertex->r = (int32_t)(from->color & 0xFFu);
   vertex->g = (int32_t)((from->color >> 8) & 0xFFu);
   vertex->b = (int32_t)((from->color >> 16) & 0xFFu);
}

FORCE_INLINE void draw_triangle(const gpu_draw_command_t *command, const gpu_vertex_t *p0, const gpu_vertex_t *p1,
      const gpu_vertex_t *p2, const bool shaded, const bool textured, const bool raw, const bool transparent,
      const bool dithered, const bool held)
{
   /* The upper and the lower part. One of them, or none, goes from the bottom to the top: it starts at the core
    * vertex, the one that is exact. */
   struct
   {
      uint64_t x[2];
      uint64_t step[2];
      int32_t  y;
      int32_t  y_bound;
      bool     upwards;
   } parts[2];
   const gpu_vertex_t *swapped;
   vertex_t       v[3];
   gradients_t    ig;
   deltas_t       deltas;
   shade_params_t sp;
   const int32_t  top    = (int32_t)s_area.top;
   const int32_t  bottom = (int32_t)s_area.bottom;
   const uint32_t params = command->header.params;
   uint64_t       base_x;
   int64_t        base_step, upper_step, lower_step;
   uint32_t       core, vo, vp, i;
   unsigned       bound; /* which side the two shorter edges are on: 1 = right */

   {
      const int32_t x0 = GPU_XY_X(p0->position);
      const int32_t x1 = GPU_XY_X(p1->position);
      const int32_t x2 = GPU_XY_X(p2->position);

      /* The leftmost vertex, as a bit that moves along while they are put in order from top to bottom. */
      if (x1 <= x0)
         core = (x2 <= x1) ? (1u << 2) : (1u << 1);
      else
         core = (x2 < x0) ? (1u << 2) : (1u << 0);
   }
#define SWAP_VERTICES(a, b) (swapped = (a), (a) = (b), (b) = swapped)
   if (GPU_XY_Y(p2->position) < GPU_XY_Y(p1->position))
   {
      SWAP_VERTICES(p2, p1);
      core = ((core >> 1) & 2u) | ((core << 1) & 4u) | (core & 1u);
   }
   if (GPU_XY_Y(p1->position) < GPU_XY_Y(p0->position))
   {
      SWAP_VERTICES(p1, p0);
      core = ((core >> 1) & 1u) | ((core << 1) & 2u) | (core & 4u);
   }
   if (GPU_XY_Y(p2->position) < GPU_XY_Y(p1->position))
   {
      SWAP_VERTICES(p2, p1);
      core = ((core >> 1) & 2u) | ((core << 1) & 4u) | (core & 1u);
   }
#undef SWAP_VERTICES
   core >>= 1;

   load_vertex(&v[0], p0);
   load_vertex(&v[1], p1);
   load_vertex(&v[2], p2);

   if (v[0].y == v[2].y)
      return;

   if (ABS_OF(v[2].x - v[0].x) >= MAX_PRIMITIVE_WIDTH || ABS_OF(v[2].x - v[1].x) >= MAX_PRIMITIVE_WIDTH ||
         ABS_OF(v[1].x - v[0].x) >= MAX_PRIMITIVE_WIDTH || v[2].y - v[0].y >= MAX_PRIMITIVE_HEIGHT)
      return;

   if (!calculate_deltas(&deltas, &v[0], &v[1], &v[2], shaded, textured))
      return;

   base_x    = POLYGON_XFP(v[0].x);
   base_step = polygon_xfp_step(v[2].x - v[0].x, v[2].y - v[0].y);
   if (v[1].y == v[0].y)
   {
      upper_step = 0;
      bound      = v[1].x > v[0].x;
   }
   else
   {
      upper_step = polygon_xfp_step(v[1].x - v[0].x, v[1].y - v[0].y);
      bound      = upper_step > base_step;
   }
   lower_step = (v[2].y == v[1].y) ? 0 : polygon_xfp_step(v[2].x - v[1].x, v[2].y - v[1].y);

#define START_OF(channel) ((((uint32_t)v[core].channel << COORD_FBS) + (1u << (COORD_FBS - 1))) << COORD_POST_PADDING)
   ig.r = START_OF(r);
   ig.g = START_OF(g);
   ig.b = START_OF(b);
   ig.u = START_OF(u);
   ig.v = START_OF(v);
#undef START_OF
   ADD_DELTAS(ig, &deltas, dx, -v[core].x);
   ADD_DELTAS(ig, &deltas, dy, -v[core].y);

   vo = (core != 0) ? 1 : 0;
   vp = (core == 2) ? 3 : 0;

   parts[vo].y                   = v[vo].y;
   parts[vo].y_bound             = v[1u ^ vo].y;
   parts[vo].x[bound]            = POLYGON_XFP(v[vo].x);
   parts[vo].step[bound]         = (uint64_t)upper_step;
   parts[vo].x[bound ^ 1u]       = base_x + (uint64_t)((v[vo].y - v[0].y) * base_step);
   parts[vo].step[bound ^ 1u]    = (uint64_t)base_step;
   parts[vo].upwards             = vo != 0;

   parts[vo ^ 1u].y              = v[1u ^ vp].y;
   parts[vo ^ 1u].y_bound        = v[2u ^ vp].y;
   parts[vo ^ 1u].x[bound]       = POLYGON_XFP(v[1u ^ vp].x);
   parts[vo ^ 1u].step[bound]    = (uint64_t)lower_step;
   parts[vo ^ 1u].x[bound ^ 1u]  = base_x + (uint64_t)((v[1u ^ vp].y - v[0].y) * base_step);
   parts[vo ^ 1u].step[bound ^ 1u] = (uint64_t)base_step;
   parts[vo ^ 1u].upwards        = vp != 0;

   load_shade_params(&sp, command);

   for (i = 0; i < 2; i++)
   {
      const int32_t  end        = parts[i].y_bound;
      const bool     upwards    = parts[i].upwards;
      const uint64_t left_step  = upwards ? (0 - parts[i].step[0]) : parts[i].step[0];
      const uint64_t right_step = upwards ? (0 - parts[i].step[1]) : parts[i].step[1];
      uint64_t       left       = parts[i].x[0];
      uint64_t       right      = parts[i].x[1];
      int32_t        line       = parts[i].y;
      int32_t        lines      = upwards ? (line - end) : (end - line);

      for (; lines > 0; lines--)
      {
         int32_t y;

         /* Upwards, the line at y is above the edge there. */
         if (upwards)
         {
            line--;
            left  += left_step;
            right += right_step;
         }

         y = GPU_TRUNCATE_POSITION(line);
         if (upwards ? (y < top) : (y > bottom))
            break;
         if (upwards ? (y <= bottom) : (y >= top))
            draw_span(&sp, params, line, POLYGON_XFP_INT(left), POLYGON_XFP_INT(right), &ig, &deltas, shaded, textured,
                  raw, transparent, dithered, held);

         if (!upwards)
         {
            line++;
            left  += left_step;
            right += right_step;
         }
      }
   }
}

#define TRIANGLE_FUNCTION(name, shaded, textured, raw, transparent, dithered) \
   static void name(const gpu_draw_command_t *command, const gpu_vertex_t *p0, const gpu_vertex_t *p1, \
         const gpu_vertex_t *p2) \
   { \
      draw_triangle(command, p0, p1, p2, shaded, textured, raw, transparent, dithered, false); \
   }
/* Raw texels are the same with a colour, flat colours are not dithered. */
TRIANGLE_FUNCTION(draw_triangle_f,    false, false, false, false, false)
TRIANGLE_FUNCTION(draw_triangle_ft,   false, false, false, true,  false)
TRIANGLE_FUNCTION(draw_triangle_g,    true,  false, false, false, false)
TRIANGLE_FUNCTION(draw_triangle_gt,   true,  false, false, true,  false)
TRIANGLE_FUNCTION(draw_triangle_gd,   true,  false, false, false, true)
TRIANGLE_FUNCTION(draw_triangle_gtd,  true,  false, false, true,  true)
TRIANGLE_FUNCTION(draw_triangle_x,    false, true,  false, false, false)
TRIANGLE_FUNCTION(draw_triangle_xt,   false, true,  false, true,  false)
TRIANGLE_FUNCTION(draw_triangle_xd,   false, true,  false, false, true)
TRIANGLE_FUNCTION(draw_triangle_xtd,  false, true,  false, true,  true)
TRIANGLE_FUNCTION(draw_triangle_gx,   true,  true,  false, false, false)
TRIANGLE_FUNCTION(draw_triangle_gxt,  true,  true,  false, true,  false)
TRIANGLE_FUNCTION(draw_triangle_gxd,  true,  true,  false, false, true)
TRIANGLE_FUNCTION(draw_triangle_gxtd, true,  true,  false, true,  true)
TRIANGLE_FUNCTION(draw_triangle_r,    false, true,  true,  false, false)
TRIANGLE_FUNCTION(draw_triangle_rt,   false, true,  true,  true,  false)

/* Of textured ones that may read what they draw */
static void draw_held_triangle(const gpu_draw_command_t *command, const gpu_vertex_t *p0, const gpu_vertex_t *p1,
      const gpu_vertex_t *p2)
{
   const uint32_t rc       = command->rc;
   const bool     raw      = (rc & GPU_RC_RAW_TEXTURE) != 0;
   const bool     dithered = !raw && GPU_RC_CAN_DITHER(rc) && (command->draw_mode & GPU_DRAW_MODE_DITHER) != 0;
   draw_triangle(command, p0, p1, p2, !raw && (rc & GPU_RC_SHADED), true, raw, (rc & GPU_RC_TRANSPARENT) != 0,
         dithered, true);
}

static bool polygon_reads_itself(const gpu_polygon_command_t *command)
{
   const unsigned count = (command->draw.rc & GPU_RC_QUAD) ? 4 : 3;
   int32_t        left  = GPU_XY_X(command->vertices[0].position), right  = left;
   int32_t        top   = GPU_XY_Y(command->vertices[0].position), bottom = top;
   uint32_t       min_u = command->vertices[0].texcoord & 0xFFu, max_u = min_u;
   uint32_t       min_v = (command->vertices[0].texcoord >> 8) & 0xFFu, max_v = min_v;
   unsigned       i;
   for (i = 1; i < count; i++)
   {
      const gpu_vertex_t *vertex = &command->vertices[i];
      const int32_t       x      = GPU_XY_X(vertex->position);
      const int32_t       y      = GPU_XY_Y(vertex->position);
      const uint32_t      u      = vertex->texcoord & 0xFFu;
      const uint32_t      v      = (vertex->texcoord >> 8) & 0xFFu;
      left   = MIN_OF(left, x);
      right  = MAX_OF(right, x);
      top    = MIN_OF(top, y);
      bottom = MAX_OF(bottom, y);
      min_u  = MIN_OF(min_u, u);
      max_u  = MAX_OF(max_u, u);
      min_v  = MIN_OF(min_v, v);
      max_v  = MAX_OF(max_v, v);
   }
   return reads_itself(&command->draw, left, top, right, bottom, min_u, min_v, max_u, max_v);
}

void gpu_sw_draw_polygon(const gpu_polygon_command_t *command)
{
   typedef void (*draw_t)(const gpu_draw_command_t *command, const gpu_vertex_t *p0, const gpu_vertex_t *p1,
         const gpu_vertex_t *p2);
   /* by shaded, dithered; textured, transparent, raw */
   static const draw_t draw[4][8] =
   {
      { draw_triangle_f,  draw_triangle_f,  draw_triangle_ft,   draw_triangle_ft,
        draw_triangle_x,  draw_triangle_r,  draw_triangle_xt,   draw_triangle_rt },
      { draw_triangle_f,  draw_triangle_f,  draw_triangle_ft,   draw_triangle_ft,
        draw_triangle_xd, draw_triangle_r,  draw_triangle_xtd,  draw_triangle_rt },
      { draw_triangle_g,  draw_triangle_g,  draw_triangle_gt,   draw_triangle_gt,
        draw_triangle_gx, draw_triangle_r,  draw_triangle_gxt,  draw_triangle_rt },
      { draw_triangle_gd, draw_triangle_gd, draw_triangle_gtd,  draw_triangle_gtd,
        draw_triangle_gxd, draw_triangle_r, draw_triangle_gxtd, draw_triangle_rt }
   };
   const uint32_t rc       = command->draw.rc;
   const unsigned shaded   = (rc & GPU_RC_SHADED) != 0;
   const unsigned dithered = GPU_RC_CAN_DITHER(rc) && (command->draw.draw_mode & GPU_DRAW_MODE_DITHER) != 0;
   const draw_t   function = ((rc & GPU_RC_TEXTURED) && polygon_reads_itself(command)) ? draw_held_triangle
      : draw[shaded * 2u + dithered][(rc >> 24) & 7u];

   if (function == draw_held_triangle)
      clear_texture_cache();
   function(&command->draw, &command->vertices[0], &command->vertices[1], &command->vertices[2]);
   if (rc & GPU_RC_QUAD)
      function(&command->draw, &command->vertices[1], &command->vertices[2], &command->vertices[3]);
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

FORCE_INLINE void draw_line(const gpu_draw_command_t *command, const gpu_line_vertex_t *p0,
      const gpu_line_vertex_t *p1, const bool shaded, const bool transparent, const bool dithered)
{
   const bool     interlaced   = (command->header.params & GPU_PARAM_INTERLACED_RENDERING) != 0;
   const uint32_t skipped_line = GPU_PARAM_ACTIVE_LINE(command->header.params);
   const uint32_t left         = s_area.left;
   const uint32_t top          = s_area.top;
   const uint32_t width        = s_area.right - left;
   const uint32_t height       = s_area.bottom - top;
   shade_params_t sp;
   int32_t        x0  = GPU_XY_X(p0->position), y0 = GPU_XY_Y(p0->position);
   int32_t        x1  = GPU_XY_X(p1->position), y1 = GPU_XY_Y(p1->position);
   const int32_t  i_dx  = ABS_OF(x1 - x0);
   const int32_t  i_dy  = ABS_OF(y1 - y0);
   const int32_t  steps = MAX_OF(i_dx, i_dy);
   uint32_t       color = p0->color;
   uint64_t       x, y;
   int64_t        dx = 0, dy = 0;
   uint32_t       r, g, b;
   uint32_t       dr = 0, dg = 0, db = 0;
   int32_t        i;

   if (i_dx >= MAX_PRIMITIVE_WIDTH || i_dy >= MAX_PRIMITIVE_HEIGHT || s_area.left > s_area.right ||
         s_area.top > s_area.bottom)
      return;

   if (steps > 0)
   {
      uint32_t end_color = p1->color;

      /* From left to right. */
      if (x0 >= x1)
      {
         const int32_t swapped_x = x0;
         const int32_t swapped_y = y0;
         x0        = x1;
         y0        = y1;
         x1        = swapped_x;
         y1        = swapped_y;
         end_color = color;
         color     = p1->color;
      }

      dx = line_step(x1 - x0, steps);
      dy = line_step(y1 - y0, steps);
#define CHANNEL_STEP(shift) \
   ((uint32_t)((int32_t)((((end_color >> (shift)) & 0xFFu) - ((color >> (shift)) & 0xFFu)) << LINE_RGB_FRACT_BITS) / \
      steps))
      if (shaded)
      {
         dr = CHANNEL_STEP(0);
         dg = CHANNEL_STEP(8);
         db = CHANNEL_STEP(16);
      }
#undef CHANNEL_STEP
   }

   x = ((uint64_t)(int64_t)x0 << LINE_XY_FRACT_BITS) | ((uint64_t)1 << (LINE_XY_FRACT_BITS - 1));
   y = ((uint64_t)(int64_t)y0 << LINE_XY_FRACT_BITS) | ((uint64_t)1 << (LINE_XY_FRACT_BITS - 1));
   x -= 1024;
   if (dy < 0)
      y -= 1024;

   r = ((color & 0xFFu) << LINE_RGB_FRACT_BITS) | (1u << (LINE_RGB_FRACT_BITS - 1));
   g = (((color >> 8) & 0xFFu) << LINE_RGB_FRACT_BITS) | (1u << (LINE_RGB_FRACT_BITS - 1));
   b = (((color >> 16) & 0xFFu) << LINE_RGB_FRACT_BITS) | (1u << (LINE_RGB_FRACT_BITS - 1));

   load_shade_params(&sp, command);

   for (i = 0; i <= steps; i++)
   {
      /* The drawing area is so small that these need no sign. */
      const uint32_t px = (uint32_t)(x >> LINE_XY_FRACT_BITS) & 2047u;
      const uint32_t py = (uint32_t)(y >> LINE_XY_FRACT_BITS) & 2047u;

      if (px - left <= width && py - top <= height && (!interlaced || skipped_line != (py & 1u)))
         shade_pixel(&sp, &g_vram[py * VRAM_WIDTH + px],
               dithered ? (s_to_5_bits + s_dither_start[py & 3u][px & 3u]) : NOT_DITHERED,
               (r >> LINE_RGB_FRACT_BITS) & 0xFFu, (g >> LINE_RGB_FRACT_BITS) & 0xFFu,
               (b >> LINE_RGB_FRACT_BITS) & 0xFFu, 0, 0, false, false, transparent, true, false);

      x += (uint64_t)dx;
      y += (uint64_t)dy;
      if (shaded)
      {
         r += dr;
         g += dg;
         b += db;
      }
   }
}

#define LINE_FUNCTION(name, shaded, transparent, dithered) \
   static void name(const gpu_draw_command_t *command, const gpu_line_vertex_t *p0, const gpu_line_vertex_t *p1) \
   { \
      draw_line(command, p0, p1, shaded, transparent, dithered); \
   }
LINE_FUNCTION(draw_line_f,   false, false, false)
LINE_FUNCTION(draw_line_fd,  false, false, true)
LINE_FUNCTION(draw_line_ft,  false, true,  false)
LINE_FUNCTION(draw_line_ftd, false, true,  true)
LINE_FUNCTION(draw_line_g,   true,  false, false)
LINE_FUNCTION(draw_line_gd,  true,  false, true)
LINE_FUNCTION(draw_line_gt,  true,  true,  false)
LINE_FUNCTION(draw_line_gtd, true,  true,  true)

void gpu_sw_draw_lines(const gpu_line_command_t *command)
{
   typedef void (*draw_t)(const gpu_draw_command_t *command, const gpu_line_vertex_t *p0,
         const gpu_line_vertex_t *p1);
   /* by shaded, transparent, dithered */
   static const draw_t draw[8] =
   {
      draw_line_f, draw_line_fd, draw_line_ft, draw_line_ftd, draw_line_g, draw_line_gd, draw_line_gt, draw_line_gtd
   };
   const uint32_t rc       = command->draw.rc;
   const draw_t   function = draw[((rc & GPU_RC_SHADED) ? 4u : 0u) | ((rc & GPU_RC_TRANSPARENT) ? 2u : 0u) |
      ((command->draw.draw_mode & GPU_DRAW_MODE_DITHER) ? 1u : 0u)];
   uint32_t       i;

   for (i = 1; i < command->draw.num_vertices; i++)
      function(&command->draw, &command->vertices[i - 1u], &command->vertices[i]);
}

/* Areas */

void gpu_sw_load_palette(uint32_t palette)
{
   const uint16_t *line    = VRAM_LINE(GPU_PALETTE_Y(palette));
   const uint32_t  x       = GPU_PALETTE_X(palette);
   const uint32_t  size    = GPU_LOAD_PALETTE_SIZE(palette);
   const uint32_t  to_edge = VRAM_WIDTH - x;
   const uint32_t  first   = MIN_OF(size, to_edge);

   memcpy(g_sw_palette, line + x, first * sizeof(uint16_t));
   memcpy(g_sw_palette + first, line, (size - first) * sizeof(uint16_t));
}

void gpu_sw_fill_vram(uint32_t position, uint32_t size, uint32_t color, uint32_t params)
{
   const uint32_t x          = GPU_XY_W(position);
   const uint32_t y          = GPU_XY_H(position);
   const uint32_t width      = GPU_XY_W(size);
   const uint32_t height     = GPU_XY_H(size);
   const uint32_t to_edge    = VRAM_WIDTH - x;
   const uint32_t first      = MIN_OF(width, to_edge);
   const uint16_t color16    = VRAM_RGBA8888_TO_RGBA5551(color);
   const bool     interlaced = (params & GPU_PARAM_INTERLACED_RENDERING) != 0;
   uint32_t       row, col;

   for (row = 0; row < height; row++)
   {
      uint16_t *line = VRAM_LINE(y + row);

      /* On hardware, fills seem to break on the first two lines when the offset matches the field on screen. */
      if (interlaced && ((y + row) & 1u) == GPU_PARAM_ACTIVE_LINE(params))
         continue;
      for (col = 0; col < first; col++)
         line[x + col] = color16;
      for (; col < width; col++)
         line[col - first] = color16;
   }
}

void gpu_sw_update_vram(uint32_t position, uint32_t size, const void *data, uint32_t params)
{
   const uint32_t  x        = GPU_XY_W(position) & VRAM_WIDTH_MASK;
   const uint32_t  y        = GPU_XY_H(position);
   const uint32_t  width    = GPU_XY_W(size);
   const uint32_t  height   = GPU_XY_H(size);
   const uint32_t  to_edge  = VRAM_WIDTH - x;
   const uint32_t  first    = MIN_OF(width, to_edge);
   const uint32_t  mask_and = GPU_PARAM_MASK_AND(params);
   const uint32_t  mask_or  = GPU_PARAM_MASK_OR(params);
   const uint16_t *src      = (const uint16_t*)data;
   uint32_t        row, col;

   for (row = 0; row < height; row++, src += width)
   {
      uint16_t *line = VRAM_LINE(y + row);

      if (!(mask_and | mask_or))
      {
         memcpy(line + x, src, first * sizeof(uint16_t));
         if (width > first)
            memcpy(line, src + first, (width - first) * sizeof(uint16_t));
         continue;
      }

      /* A pixel that is protected uses up its place in the image all the same. */
      for (col = 0; col < width; col++)
      {
         uint16_t *dst = &line[(x + col) & VRAM_WIDTH_MASK];
         if (!(*dst & mask_and))
            *dst = (uint16_t)(src[col] | mask_or);
      }
   }
}

/* Neither area goes over the left or right edge. */
static void copy_area(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height,
      uint32_t params)
{
   const uint32_t mask_and = GPU_PARAM_MASK_AND(params);
   const uint32_t mask_or  = GPU_PARAM_MASK_OR(params);
   uint32_t       row, col;

   for (row = 0; row < height; row++)
   {
      const uint16_t *src = VRAM_LINE(src_y + row) + src_x;
      uint16_t       *dst = VRAM_LINE(dst_y + row) + dst_x;

      /* A move that overlaps does the same as the loops: those run backwards when the source is on the left. This
       * is verified on console. */
      if (!(mask_and | mask_or))
         memmove(dst, src, width * sizeof(uint16_t));
      else if (src_x < dst_x)
      {
         for (col = width; col-- > 0;)
         {
            if (!(dst[col] & mask_and))
               dst[col] = (uint16_t)(src[col] | mask_or);
         }
      }
      else
      {
         for (col = 0; col < width; col++)
         {
            if (!(dst[col] & mask_and))
               dst[col] = (uint16_t)(src[col] | mask_or);
         }
      }
   }
}

void gpu_sw_copy_vram(uint32_t source, uint32_t destination, uint32_t size, uint32_t params)
{
   const uint32_t src_x  = GPU_XY_W(source);
   const uint32_t dst_x  = GPU_XY_W(destination);
   uint32_t       src_y  = GPU_XY_H(source);
   uint32_t       dst_y  = GPU_XY_H(destination);
   const uint32_t width  = GPU_XY_W(size);
   uint32_t       height = GPU_XY_H(size);

   if (src_x + width <= VRAM_WIDTH && dst_x + width <= VRAM_WIDTH)
   {
      copy_area(src_x, src_y, dst_x, dst_y, width, height, params);
      return;
   }

   /* In pieces that do not go over an edge. What a console does here is not verified. */
   while (height > 0)
   {
      const uint32_t src_rows = VRAM_HEIGHT - src_y;
      const uint32_t dst_rows = VRAM_HEIGHT - dst_y;
      uint32_t       rows     = MIN_OF(src_rows, dst_rows);
      uint32_t       from_x   = src_x;
      uint32_t       to_x     = dst_x;
      uint32_t       left     = width;

      rows = MIN_OF(rows, height);
      while (left > 0)
      {
         const uint32_t src_columns = VRAM_WIDTH - from_x;
         const uint32_t dst_columns = VRAM_WIDTH - to_x;
         uint32_t       columns     = MIN_OF(src_columns, dst_columns);

         columns = MIN_OF(columns, left);
         copy_area(from_x, src_y, to_x, dst_y, columns, rows, params);
         from_x = (from_x + columns) & VRAM_WIDTH_MASK;
         to_x   = (to_x + columns) & VRAM_WIDTH_MASK;
         left  -= columns;
      }

      src_y   = (src_y + rows) & VRAM_HEIGHT_MASK;
      dst_y   = (dst_y + rows) & VRAM_HEIGHT_MASK;
      height -= rows;
   }
}

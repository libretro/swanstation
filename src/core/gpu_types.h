#ifndef SWANSTATION_CORE_GPU_TYPES_H
#define SWANSTATION_CORE_GPU_TYPES_H

#include <stdint.h>

#include "c_types.h"

/* Video memory, in pixels of 16 bits. */
#define VRAM_WIDTH       1024u
#define VRAM_HEIGHT      512u
#define VRAM_WIDTH_MASK  (VRAM_WIDTH - 1u)
#define VRAM_HEIGHT_MASK (VRAM_HEIGHT - 1u)
#define VRAM_SIZE        (VRAM_WIDTH * VRAM_HEIGHT * 2u) /* in bytes */

#define TEXTURE_PAGE_WIDTH  256u
#define TEXTURE_PAGE_HEIGHT 256u

/* The largest picture. An interlaced one can be higher than VRAM: 576 lines on a PAL console. */
#define GPU_MAX_DISPLAY_WIDTH  720u
#define GPU_MAX_DISPLAY_HEIGHT 576u

/* Primitives that are this large or larger are not drawn. */
#define MAX_PRIMITIVE_WIDTH  1024
#define MAX_PRIMITIVE_HEIGHT 512

#define DITHER_MATRIX_SIZE 4u

/* A position or a size in one value, as GP0 takes them. X and Y of a
 * position can be negative. */
#define GPU_XY(x, y)   (((uint32_t)(uint16_t)(y) << 16) | (uint32_t)(uint16_t)(x))
#define GPU_XY_X(xy)   ((int32_t)(int16_t)(uint16_t)(xy))
#define GPU_XY_Y(xy)   ((int32_t)(xy) >> 16)
#define GPU_XY_W(size) ((uint32_t)(size) & 0xFFFFu)
#define GPU_XY_H(size) ((uint32_t)(size) >> 16)

/* The coordinates in a vertex word are 11 bits, signed, and so are the ones the edges of a primitive end up at. */
#define GPU_TRUNCATE_POSITION(x) ((int32_t)((uint32_t)(x) << 21) >> 21)
#define GPU_VERTEX_X(word)       GPU_TRUNCATE_POSITION(word)
#define GPU_VERTEX_Y(word)       GPU_TRUNCATE_POSITION((word) >> 16)

/* GP0(20h-7Fh), the first word of a primitive */
#define GPU_RC_COLOR_MASK        0x00FFFFFFu /* of the first vertex */
#define GPU_RC_RAW_TEXTURE       (1u << 24)  /* not for lines */
#define GPU_RC_TRANSPARENT       (1u << 25)
#define GPU_RC_TEXTURED          (1u << 26)  /* not for lines */
#define GPU_RC_QUAD              (1u << 27)  /* polygons */
#define GPU_RC_POLYLINE          (1u << 27)  /* lines */
#define GPU_RC_SHADED            (1u << 28)
#define GPU_RC_PRIMITIVE(rc)     ((rc) >> 29)
#define GPU_RC_RECTANGLE_SIZE(rc) (((rc) >> 27) & 3u)

#define GPU_PRIMITIVE_POLYGON   1u
#define GPU_PRIMITIVE_LINE      2u
#define GPU_PRIMITIVE_RECTANGLE 3u

#define GPU_RECTANGLE_SIZE_VARIABLE 0u
#define GPU_RECTANGLE_SIZE_1X1      1u
#define GPU_RECTANGLE_SIZE_8X8      2u
#define GPU_RECTANGLE_SIZE_16X16    3u

/* Lines have the bit, but no texture. */
#define GPU_RC_IS_TEXTURED(rc) \
   (((rc) & GPU_RC_TEXTURED) != 0 && GPU_RC_PRIMITIVE(rc) != GPU_PRIMITIVE_LINE)
/* Whether the draw mode's dither bit counts for a primitive. */
#define GPU_RC_CAN_DITHER(rc) \
   (GPU_RC_PRIMITIVE(rc) == GPU_PRIMITIVE_LINE || \
    (GPU_RC_PRIMITIVE(rc) == GPU_PRIMITIVE_POLYGON && \
     (((rc) & GPU_RC_SHADED) != 0 || ((rc) & (GPU_RC_TEXTURED | GPU_RC_RAW_TEXTURE)) == GPU_RC_TEXTURED)))

/* The texels in a line of the texture cache, less one, by GPU_DRAW_MODE_TEXTURE_MODE */
#define GPU_TEXTURE_CACHE_LINE_MASK(mode) (((mode) >= 2) ? 3u : (15u >> (mode)))

typedef enum
{
   GPU_TEXTURE_MODE_PALETTE_4BIT = 0,
   GPU_TEXTURE_MODE_PALETTE_8BIT = 1,
   GPU_TEXTURE_MODE_DIRECT_16BIT = 2,
   GPU_TEXTURE_MODE_RESERVED_DIRECT_16BIT = 3,

   /* From here on they are not register values. */
   GPU_TEXTURE_MODE_RAW_BIT = 4,
   GPU_TEXTURE_MODE_RAW_PALETTE_4BIT = 4,
   GPU_TEXTURE_MODE_RAW_PALETTE_8BIT = 5,
   GPU_TEXTURE_MODE_RAW_DIRECT_16BIT = 6,
   GPU_TEXTURE_MODE_RESERVED_RAW_DIRECT_16BIT = 7,
   GPU_TEXTURE_MODE_DISABLED = 8
} GPUTextureMode;

/* B is what is in VRAM, F what is drawn. */
typedef enum
{
   GPU_TRANSPARENCY_MODE_HALF_B_PLUS_HALF_F = 0,
   GPU_TRANSPARENCY_MODE_B_PLUS_F = 1,
   GPU_TRANSPARENCY_MODE_B_MINUS_F = 2,
   GPU_TRANSPARENCY_MODE_B_PLUS_QUARTER_F = 3,
   GPU_TRANSPARENCY_MODE_DISABLED = 4 /* not a register value */
} GPUTransparencyMode;

/* GP0(E1h), and most of it in the second texture coordinate word of a polygon */
#define GPU_DRAW_MODE_MASK              0x3FFFu
#define GPU_DRAW_MODE_TEXTURE_PAGE_MASK 0x001Fu
#define GPU_DRAW_MODE_POLYGON_MASK      0x09FFu
#define GPU_DRAW_MODE_GPUSTAT_MASK      0x07FFu /* also in GPUSTAT, in the same place */
#define GPU_DRAW_MODE_DITHER            (1u << 9)
#define GPU_DRAW_MODE_DRAW_TO_DISPLAYED_FIELD (1u << 10)
#define GPU_DRAW_MODE_TEXTURE_DISABLE   (1u << 11)
#define GPU_DRAW_MODE_FLIP_X            (1u << 12) /* a rectangle's texture runs right to left */
#define GPU_DRAW_MODE_FLIP_Y            (1u << 13) /* and bottom to top */
#define GPU_DRAW_MODE_PAGE_X(mode)       (((uint32_t)(mode) & 15u) * 64u)
#define GPU_DRAW_MODE_PAGE_Y(mode)       ((((uint32_t)(mode) >> 4) & 1u) * 256u)
#define GPU_DRAW_MODE_TRANSPARENCY(mode) (((uint32_t)(mode) >> 5) & 3u)
#define GPU_DRAW_MODE_TEXTURE_MODE(mode) (((uint32_t)(mode) >> 7) & 3u)
#define GPU_DRAW_MODE_USES_PALETTE(mode) (((mode) & (2u << 7)) == 0)

/* Where a texture's palette is */
#define GPU_PALETTE_MASK       0x7FFFu
#define GPU_PALETTE_X(palette) (((uint32_t)(palette) & 0x3Fu) * 16u)
#define GPU_PALETTE_Y(palette) (((uint32_t)(palette) >> 6) & 0x1FFu)
/* One to load: where it is, and whether it is 256 colors and not 16 */
#define GPU_LOAD_PALETTE_256          0x10000u
#define GPU_LOAD_PALETTE_SIZE(palette) (((palette) & GPU_LOAD_PALETTE_256) ? 256u : 16u)
/* What the console has loaded: which palette the first 16 colors are of and, in the upper half, which the others are
 * of, 0xFFFF for none. A primitive with 16 colors loads no more than those, and one with 256 what is not of its own
 * (nugget, tests/gpu/cache-flush). */
#define GPU_LOADED_PALETTE_NONE       0xFFFFFFFFu
#define GPU_LOADED_PALETTE_FIRST(loaded) ((loaded) & 0xFFFFu)
#define GPU_LOADED_PALETTE_REST(loaded)  ((loaded) >> 16)

/* What GP0(E2h) comes to: a texture coordinate is ANDed with the first two and ORed with the others. */
typedef struct
{
   uint8_t and_x;
   uint8_t and_y;
   uint8_t or_x;
   uint8_t or_y;
} GPUTextureWindow;

/* right and bottom belong to it where that is what the console has, as with the drawing area. */
typedef struct gpu_rect
{
   uint32_t left;
   uint32_t top;
   uint32_t right;
   uint32_t bottom;
} gpu_rect_t;

/* Pixels of VRAM to and from 8 bits a channel, red lowest. */
#define VRAM_5TO8(value) ((((value) * 527u) + 23u) >> 6)
#define VRAM_RGBA5551_TO_RGBA8888(color) \
   (VRAM_5TO8((uint32_t)(color) & 31u) | (VRAM_5TO8(((uint32_t)(color) >> 5) & 31u) << 8) | \
    (VRAM_5TO8(((uint32_t)(color) >> 10) & 31u) << 16) | ((((uint32_t)(color) >> 15) != 0) ? 0xFF000000u : 0u))
#define VRAM_RGBA8888_TO_RGBA5551(color) \
   ((uint16_t)((((uint32_t)(color) >> 3) & 0x001Fu) | (((uint32_t)(color) >> 6) & 0x03E0u) | \
               (((uint32_t)(color) >> 9) & 0x7C00u) | (((uint32_t)(color) >> 9) & 0x8000u)))

#endif

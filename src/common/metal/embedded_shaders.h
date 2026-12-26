#ifndef METAL_EMBEDDED_SHADERS_H
#define METAL_EMBEDDED_SHADERS_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The Metal renderer's shaders: AIR, the Apple Intermediate Representation,
 * each a library of its own in Metal's container, made by
 * tools/regen_metal_air.py from data/shaders/deko3d/ and data/shaders/metal/.
 * They are kept compressed, in one group with what every session uses and
 * one for each texture filter, and again so for one colour.
 *
 * The ids follow the order the script emits them in; change both together. */

/* Batch vertex function: + textured */
#define MTL_SH_BATCH_VS               0
/* Untextured batch fragment function: + interpolation * 2 + no_perspective */
#define MTL_SH_BATCH_UNTEXTURED_FS    2
#define MTL_SH_SCREEN_QUAD_VS         8
#define MTL_SH_VRAM_FILL_FS           9
#define MTL_SH_VRAM_COPY_FS           10
#define MTL_SH_VRAM_WRITE_FS          11
#define MTL_SH_VRAM_READBACK_FS       12
#define MTL_SH_VRAM_UPDATE_DEPTH_FS   13
#define MTL_SH_BOX_DOWNSAMPLE_FS      14
#define MTL_SH_CURSOR_FS              15
/* Display fragment function: 16-bit, 24-bit, 24-bit with smoothed chroma */
#define MTL_SH_DISPLAY_FS             16
#define MTL_SH_VRAM_RESOLVE_FS        19
#define MTL_SH_VRAM_UPDATE_DEPTH_MSAA_FS 20
#define MTL_SH_ADAPTIVE_MIP_FIRST_FS  21
#define MTL_SH_ADAPTIVE_MIP_FS        22
#define MTL_SH_ADAPTIVE_BLUR_FS       23
#define MTL_SH_ADAPTIVE_COMPOSITE_FS  24
#define MTL_SH_COMMON_COUNT           25
/* Textured batch fragment function:
 * + filter * 36 + interpolation * 12 + no_perspective * 6 + palette * 2 + raw,
 * with filter a GPUTextureFilter value */
#define MTL_SH_BATCH_TEXTURED_FS      25
#define MTL_SH_PER_FILTER             36
/* The batch fragment functions with the first colour alone, in AIR 1.8 where
 * those with two are AIR 2.0: the untextured ones, and the textured ones of
 * the filters that have no edges to blend. MTL_ONE_COLOUR_FILTER(filter)
 * takes the place of filter there. */
#define MTL_SH_ONE_COLOUR_UNTEXTURED_FS 277
#define MTL_SH_ONE_COLOUR_TEXTURED_FS 283
#define MTL_ONE_COLOUR_FILTER(f)      ((f) / 2)
#define MTL_SH_COUNT                  427

/* Where in a pixel a varying is taken */
#define MTL_INTERP_CENTER   0 /* one sample a pixel */
#define MTL_INTERP_CENTROID 1 /* several */
#define MTL_INTERP_SAMPLE   2 /* several, each with a run of its own */

#define MTL_PALETTE_4BIT    0
#define MTL_PALETTE_8BIT    1
#define MTL_PALETTE_DIRECT  2

/* The groups */
#define MTL_AIR_COMMON      0
#define MTL_AIR_FILTER(f)   (1 + (f))
#define MTL_AIR_ONE_COLOUR  8
#define MTL_AIR_ONE_COLOUR_FILTER(f) (9 + MTL_ONE_COLOUR_FILTER(f))
#define MTL_AIR_GROUP_COUNT 13

/* An unpacked group's libraries */
typedef struct mtl_air
{
  uint8_t* memory;
  const uint8_t* libraries;
  uint32_t first; /* the id of the first */
  uint32_t count;
} mtl_air_t;

bool mtl_air_unpack(mtl_air_t* air, unsigned group);
void mtl_air_free(mtl_air_t* air);

/* The library of a shader that is in the group, its size, and the name of
 * the function in it */
const uint8_t* mtl_air_library(const mtl_air_t* air, unsigned id, size_t* size, const char** name);

#ifdef __cplusplus
}
#endif

#endif

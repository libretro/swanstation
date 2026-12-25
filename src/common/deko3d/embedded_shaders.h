#ifndef DEKO3D_EMBEDDED_SHADERS_H
#define DEKO3D_EMBEDDED_SHADERS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The deko3d shaders, baked into DKSH by tools/regen_deko3d_dksh.py from
 * data/shaders/deko3d/, one set for the Switch and one for the Switch 2.
 * The ids follow the order the script emits them
 * in; change both together. */

/* Batch vertex shader: + textured * 2 + no_perspective */
#define DK3D_SH_BATCH_VS            0
#define DK3D_SH_SCREEN_QUAD_VS      4
#define DK3D_SH_VRAM_FILL_FS        5
#define DK3D_SH_VRAM_COPY_FS        6
#define DK3D_SH_VRAM_WRITE_FS       7
#define DK3D_SH_VRAM_READBACK_FS    8
#define DK3D_SH_VRAM_UPDATE_DEPTH_FS 9
#define DK3D_SH_BOX_DOWNSAMPLE_FS   10
#define DK3D_SH_CURSOR_FS           11
/* Display fragment shader: 16-bit, 24-bit, 24-bit with smoothed chroma */
#define DK3D_SH_DISPLAY_FS          12
/* Untextured batch fragment shader: + no_perspective */
#define DK3D_SH_BATCH_UNTEXTURED_FS 15
/* Textured batch fragment shader:
 * + filter * 12 + palette * 4 + raw * 2 + no_perspective, with filter a
 * GPUTextureFilter value and palette one of DK3D_PALETTE_* */
#define DK3D_SH_BATCH_TEXTURED_FS   17
#define DK3D_SH_COUNT               101

#define DK3D_PALETTE_4BIT   0
#define DK3D_PALETTE_8BIT   1
#define DK3D_PALETTE_DIRECT 2

/* A DKSH file: its header and control section, then the code. */
struct dk3d_dksh_blob
{
  const uint32_t* words;
  size_t size;
};

extern const struct dk3d_dksh_blob dk3d_dksh_table[DK3D_SH_COUNT];

#ifdef __cplusplus
}
#endif

#endif

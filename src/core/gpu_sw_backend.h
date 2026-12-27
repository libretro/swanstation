#ifndef SWANSTATION_CORE_GPU_SW_BACKEND_H
#define SWANSTATION_CORE_GPU_SW_BACKEND_H

#include "gpu_backend.h"

RETRO_BEGIN_DECLS

/* Drawing to g_vram. */

/* The colors that are loaded, of one palette or the first 16 of another */
extern uint16_t g_sw_palette[256];

/* GPU_LOAD_PALETTE_* */
void gpu_sw_load_palette(uint32_t palette);

void gpu_sw_set_drawing_area(const gpu_rect_t *area);
void gpu_sw_draw_polygon(const gpu_polygon_command_t *command);
void gpu_sw_draw_rectangle(const gpu_rectangle_command_t *command);
void gpu_sw_draw_lines(const gpu_line_command_t *command);

/* A rectangle is drawn two pixels at a time, counted from its first column, also if that is not in the drawing area.
 * The second has the texel after the first one's, without the texture window, or the same one if the next is in
 * another line of the texture cache. That shows if it starts at an odd texel, unless it goes from right to left.
 * Measured on consoles (nugget's tests/gpu/rect-flip). columns gets the texel of each from from to to, what the
 * window comes to included; mode is GPU_DRAW_MODE_TEXTURE_MODE. */
void gpu_odd_start_columns(uint8_t *columns, uint32_t mode, const GPUTextureWindow *window, uint32_t first_u,
      int32_t from, int32_t to);

/* Positions are inside VRAM; what goes over its edges wraps around. params are GPU_PARAM_*. */
void gpu_sw_fill_vram(uint32_t position, uint32_t size, uint32_t color, uint32_t params);
void gpu_sw_update_vram(uint32_t position, uint32_t size, const void *data, uint32_t params);
void gpu_sw_copy_vram(uint32_t source, uint32_t destination, uint32_t size, uint32_t params);

RETRO_END_DECLS

#endif

#ifndef SWANSTATION_CORE_GPU_SW_BACKEND_H
#define SWANSTATION_CORE_GPU_SW_BACKEND_H

#include "gpu_backend.h"

RETRO_BEGIN_DECLS

/* Drawing to g_vram. */

/* The palette that is loaded: the first 16 or all of them */
extern uint16_t g_sw_palette[256];

/* GPU_LOADED_PALETTE_* */
void gpu_sw_load_palette(uint32_t palette);

void gpu_sw_set_drawing_area(const gpu_rect_t *area);
void gpu_sw_draw_polygon(const gpu_polygon_command_t *command);
void gpu_sw_draw_rectangle(const gpu_rectangle_command_t *command);
void gpu_sw_draw_lines(const gpu_line_command_t *command);

/* Positions are inside VRAM; what goes over its edges wraps around. params are GPU_PARAM_*. */
void gpu_sw_fill_vram(uint32_t position, uint32_t size, uint32_t color, uint32_t params);
void gpu_sw_update_vram(uint32_t position, uint32_t size, const void *data, uint32_t params);
void gpu_sw_copy_vram(uint32_t source, uint32_t destination, uint32_t size, uint32_t params);

RETRO_END_DECLS

#endif

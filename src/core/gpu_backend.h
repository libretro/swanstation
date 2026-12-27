#ifndef SWANSTATION_CORE_GPU_BACKEND_H
#define SWANSTATION_CORE_GPU_BACKEND_H

#include <boolean.h>
#include <retro_common_api.h>

#include "gpu_types.h"

RETRO_BEGIN_DECLS

/* The software renderer's work, done right away or by a thread of its own
 * that takes commands from a queue. A hardware renderer runs it alongside
 * when VRAM is to be read back from there. It draws to g_vram, which is not
 * to be touched without a sync while the thread is there. */

/* What a command depends on besides its own values */
#define GPU_PARAM_INTERLACED_RENDERING (1u << 0) /* lines on screen are skipped */
#define GPU_PARAM_ACTIVE_LINE_LSB      (1u << 1) /* these are the odd ones */
#define GPU_PARAM_SET_MASK             (1u << 2)
#define GPU_PARAM_CHECK_MASK           (1u << 3)
#define GPU_PARAM_ACTIVE_LINE(params)  (((uint32_t)(params) >> 1) & 1u)
/* A pixel is written if what is there ANDed with the first is zero, and ORed with the second. */
#define GPU_PARAM_MASK_AND(params) (((uint32_t)(params) << 12) & 0x8000u)
#define GPU_PARAM_MASK_OR(params)  (((uint32_t)(params) << 13) & 0x8000u)

typedef struct gpu_command
{
   uint32_t size; /* in the queue */
   uint8_t  type;
   uint8_t  params; /* GPU_PARAM_* */
} gpu_command_t;

typedef struct gpu_draw_command
{
   gpu_command_t    header;
   uint16_t         draw_mode;    /* GPU_DRAW_MODE_* */
   uint32_t         rc;           /* GPU_RC_* */
   uint16_t         num_vertices;
   GPUTextureWindow window;
} gpu_draw_command_t;

typedef struct gpu_vertex
{
   uint32_t position; /* GPU_XY */
   uint32_t color;
   uint32_t texcoord; /* V, U in the low 16 bits; not for lines */
} gpu_vertex_t;

typedef struct gpu_polygon_command
{
   gpu_draw_command_t draw;
   gpu_vertex_t       vertices[4];
} gpu_polygon_command_t;

typedef struct gpu_rectangle_command
{
   gpu_draw_command_t draw;
   uint32_t           position; /* GPU_XY */
   uint32_t           size;
   uint32_t           color;
   uint32_t           texcoord;
} gpu_rectangle_command_t;

typedef struct gpu_line_vertex
{
   uint32_t position; /* GPU_XY */
   uint32_t color;
} gpu_line_vertex_t;

typedef struct gpu_line_command
{
   gpu_draw_command_t draw;
   gpu_line_vertex_t  vertices[1]; /* draw.num_vertices of them */
} gpu_line_command_t;

/* With threaded, or if the settings say so, on a thread; without it if there cannot be one. False if there is
 * no memory. */
bool gpu_backend_start(bool threaded);
void gpu_backend_stop(void);
/* The thread, as the settings say now. */
void gpu_backend_update_settings(void);
void gpu_backend_reset(bool clear_vram);
/* Everything up to here is in g_vram. The thread stays awake for a while after it unless it may sleep. */
void gpu_backend_sync(bool allow_sleep);

/* Commands use the GPU's state as it is now. */
void gpu_backend_set_drawing_area(void);
void gpu_backend_fill_vram(uint32_t position, uint32_t size, uint32_t color);
/* Nothing to do for data that is g_vram already. */
void gpu_backend_update_vram(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask);
void gpu_backend_copy_vram(uint32_t source, uint32_t destination, uint32_t size);
/* What primitives with a palette use from now on: GPU_LOADED_PALETTE_* */
void gpu_backend_load_palette(uint32_t palette);

/* All 256 colors it holds, for save states. */
void gpu_backend_get_palette(uint16_t *colors);
void gpu_backend_set_palette(const uint16_t *colors);

/* Room for a primitive with its drawing state filled in. It is drawn once
 * it is pushed; if it is not, the next command takes its place. */
gpu_polygon_command_t   *gpu_backend_new_polygon(uint32_t rc);
gpu_rectangle_command_t *gpu_backend_new_rectangle(uint32_t rc);
gpu_line_command_t      *gpu_backend_new_line(uint32_t rc, uint32_t num_vertices);
void gpu_backend_push(gpu_draw_command_t *command);

RETRO_END_DECLS

#endif

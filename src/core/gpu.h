#ifndef SWANSTATION_CORE_GPU_H
#define SWANSTATION_CORE_GPU_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/fifo.h"
#include "common/state_wrapper.h"
#include "gpu_types.h"
#include "host_display.h"
#include "timing_event.h"

RETRO_BEGIN_DECLS

/* GPUSTAT */
#define GPUSTAT_TRANSPARENCY_SHIFT      5
#define GPUSTAT_DRAW_TO_DISPLAYED_FIELD (1u << 10)
#define GPUSTAT_SET_MASK                (1u << 11) /* pixels are drawn with the mask bit set */
#define GPUSTAT_CHECK_MASK              (1u << 12) /* pixels with the mask bit are not drawn over */
#define GPUSTAT_INTERLACED_FIELD        (1u << 13)
#define GPUSTAT_REVERSE                 (1u << 14)
#define GPUSTAT_TEXTURE_DISABLE         (1u << 15)
#define GPUSTAT_HORIZONTAL_RESOLUTION_2 (1u << 16)
#define GPUSTAT_HORIZONTAL_RESOLUTION_1 (3u << 17)
#define GPUSTAT_VERTICAL_RESOLUTION     (1u << 19)
#define GPUSTAT_PAL                     (1u << 20)
#define GPUSTAT_DISPLAY_24BIT           (1u << 21)
#define GPUSTAT_VERTICAL_INTERLACE      (1u << 22)
#define GPUSTAT_DISPLAY_DISABLE         (1u << 23)
#define GPUSTAT_INTERRUPT               (1u << 24)
#define GPUSTAT_DMA_REQUEST             (1u << 25)
#define GPUSTAT_IDLE                    (1u << 26)
#define GPUSTAT_READY_TO_SEND_VRAM      (1u << 27)
#define GPUSTAT_READY_TO_RECEIVE_DMA    (1u << 28)
#define GPUSTAT_DMA_DIRECTION_SHIFT     29
#define GPUSTAT_DMA_DIRECTION           (3u << GPUSTAT_DMA_DIRECTION_SHIFT)
#define GPUSTAT_DISPLAY_LINE_LSB        (1u << 31)

/* Words that wait to be executed, and the most vertices a poly-line is drawn with in one piece. */
#define GPU_FIFO_SIZE              4096u
#define GPU_MAX_POLYLINE_VERTICES  1024u
/* The words of the largest image. */
#define GPU_BLIT_BUFFER_SIZE       (VRAM_WIDTH * VRAM_HEIGHT / 2u)

typedef struct gpu_draw_mode
{
   uint16_t mode;    /* GPU_DRAW_MODE_* */
   uint16_t palette; /* GPU_PALETTE_* */
   uint32_t texture_window_value;

   /* What these come to. */
   uint32_t texture_page_x;
   uint32_t texture_page_y;
   uint32_t texture_palette_x;
   uint32_t texture_palette_y;
   GPUTextureWindow texture_window;
   bool     texture_x_flip;
   bool     texture_y_flip;
   /* For the renderer, which clears them. */
   bool     texture_page_changed;
   bool     texture_window_changed;
   bool     palette_loaded;
} gpu_draw_mode_t;

typedef struct gpu_crtc
{
   /* GP1(05h), GP1(06h) and GP1(07h) */
   uint32_t display_address_start;
   uint32_t horizontal_display_range;
   uint32_t vertical_display_range;

   uint16_t dot_clock_divider;

   /* The picture in pixels. How much of the overscan area is in it is a setting. */
   uint16_t display_width;
   uint16_t display_height;

   /* Where in it the part that comes from VRAM starts. */
   uint16_t display_origin_left;
   uint16_t display_origin_top;

   /* That part in VRAM. */
   uint16_t display_vram_left;
   uint16_t display_vram_top;
   uint16_t display_vram_width;
   uint16_t display_vram_height;

   /* What is in the picture, in GPU ticks and lines, all of it in the active region. */
   uint16_t horizontal_visible_start;
   uint16_t horizontal_visible_end;
   uint16_t vertical_visible_start;
   uint16_t vertical_visible_end;

   uint16_t horizontal_display_start;
   uint16_t horizontal_display_end;
   uint16_t vertical_display_start;
   uint16_t vertical_display_end;

   uint16_t horizontal_total;
   uint16_t horizontal_sync_start; /* not in the state */
   uint16_t vertical_total;

   TickCount fractional_ticks;
   TickCount current_tick_in_scanline;
   uint32_t  current_scanline;

   bool in_hblank;
   bool in_vblank;

   uint8_t interlaced_field; /* 0 = odd, 1 = even */
   uint8_t interlaced_display_field;
   uint8_t active_line_lsb; /* of the lines in VRAM that are on screen */
} gpu_crtc_t;

/* What draws. All of them get positions and sizes as GPU_XY, inside VRAM,
 * though position plus size can go over its edges, where it wraps around.
 * The GPU's own state is up to date when they are called. */
typedef struct gpu_renderer
{
   /* False if it cannot be used, in which case destroy is called too. */
   bool (*initialize)(void);
   void (*destroy)(void);

   void (*reset)(bool clear_vram);
   void (*update_settings)(void);
   /* Everything in VRAM to a texture, made or replaced as needed, or back
    * from one; NULL for a renderer that only has VRAM itself. */
   bool (*do_vram_texture)(bool reading, host_display_texture_t **texture);
   /* After a state was loaded; NULL if there is nothing to do. */
   void (*state_loaded)(void);

   /* Before and after anything else uses the graphics API. */
   void (*reset_api_state)(void);
   void (*restore_api_state)(void);

   /* Brings this area of g_vram up to date. */
   void (*read_vram)(uint32_t position, uint32_t size);
   void (*fill_vram)(uint32_t position, uint32_t size, uint32_t color);
   /* data holds the pixels line by line. It may be g_vram, for all of it. */
   void (*update_vram)(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask);
   void (*copy_vram)(uint32_t source, uint32_t destination, uint32_t size);
   /* g_gpu.render_command, with the rest of it in the FIFO, or for a poly-line in the blit buffer. */
   void (*draw)(void);
   /* Everything drawn so far uses the state as it is now, which is about to change. */
   void (*flush)(void);

   void (*clear_display)(void);
   void (*update_display)(void);
} gpu_renderer_t;

typedef struct gpu_state
{
   uint32_t        stat; /* GPUSTAT_* */
   uint32_t        render_command; /* GPU_RC_* */
   gpu_draw_mode_t draw_mode;
   /* The console holds on to the palette it loaded, whatever is written where it is from, until a primitive has
    * another or the game clears the cache: GPU_LOADED_PALETTE_*. */
   uint32_t        loaded_palette;
   /* All four edges belong to it. */
   gpu_rect_t      drawing_area;
   int32_t         drawing_offset_x;
   int32_t         drawing_offset_y;
   bool            drawing_area_changed; /* for the renderer, which clears it */
   /* The software renderer runs alongside a hardware one, so g_vram is up to date after a sync. */
   bool            software_readbacks;

   bool            console_is_pal;
   bool            texture_disable_allowed;
   bool            force_progressive_scan;
   bool            force_ntsc_timings;

   /* Commands run right now, and words came in meanwhile. */
   bool            syncing;
   bool            fifo_pushed;

   uint8_t         blitter_state;
   uint32_t        command_total_words;
   TickCount       pending_command_ticks;
   TickCount       max_run_ahead;
   uint32_t        fifo_size; /* what the GPU says it has; see gpu.c */
   uint32_t        gpuread_latch;

   gpu_crtc_t      crtc;
   timing_event_t  crtc_tick_event;
   timing_event_t  command_tick_event;

   /* The image on its way to or from VRAM. */
   struct
   {
      uint16_t x;
      uint16_t y;
      uint16_t width;
      uint16_t height;
      uint16_t col;
      uint16_t row;
   } vram_transfer;

   /* Words of an image or a poly-line that is not complete. */
   uint32_t       *blit_buffer;
   uint32_t        blit_size;
   uint32_t        blit_remaining_words;

   const gpu_renderer_t *renderer;
   host_display_t       *display;

   /* The address a word comes from, for PGXP, and the word in the lower half. */
   FIFO_DECLARE(uint64_t, GPU_FIFO_SIZE) fifo;
} gpu_state_t;

/* Only the GPU and its renderer change these. With a hardware renderer
 * g_vram is a copy, of which read_vram brings areas up to date. */
extern gpu_state_t g_gpu;
extern uint16_t    g_vram[VRAM_WIDTH * VRAM_HEIGHT];

/* On the current display; false, with none, if that renderer cannot be used. */
bool gpu_create(GPURenderer renderer);
void gpu_destroy(void);
void gpu_reset(void);
/* Video memory goes to or comes from vram_texture instead of the state if it is not NULL; a texture is made
 * where it points when there is none that fits. */
bool gpu_do_state(state_wrapper_t *sw, host_display_texture_t **vram_texture, bool update_display);
void gpu_update_settings(void);
void gpu_cpu_clock_changed(void);
/* Around anything that makes the GPU draw. */
#define gpu_restore_graphics_api_state() g_gpu.renderer->restore_api_state()
#define gpu_reset_graphics_api_state()   g_gpu.renderer->reset_api_state()

uint32_t gpu_read_register(uint32_t offset);
void gpu_write_register(uint32_t offset, uint32_t value);
void gpu_dma_read(uint32_t *words, uint32_t word_count);
/* Feeds word_count words of RAM, from address on in steps of increment, to GP0. */
void gpu_dma_write_ram(uint32_t address, uint32_t increment, uint32_t mask, uint32_t word_count);

/* The raster is on another line than the state says. */
/* When the CRTC's next event is, from what the timers that count for it wait for. It has to be up to date. */
void gpu_update_crtc_tick_event(void);
bool gpu_is_crtc_scanline_pending(void);
#define gpu_synchronize_crtc() timing_event_invoke_early(&g_gpu.crtc_tick_event, false)
#define gpu_crtc_frequency()   ((TickCount)(g_gpu.console_is_pal ? 53203425 : 53693175))
/* A light gun looking at window_x, window_y sees the beam at tick on line;
 * false if the picture is not there. */
bool gpu_convert_screen_coordinates_to_beam(int32_t window_x, int32_t window_y, float x_scale, float y_scale,
      uint32_t *tick, uint32_t *line);

/* For the renderers */

/* 480 lines, of which only the ones that are not on screen are drawn. */
#define GPUSTAT_SKIPS_ACTIVE_FIELD(stat) \
   (((stat) & (GPUSTAT_VERTICAL_RESOLUTION | GPUSTAT_VERTICAL_INTERLACE | GPUSTAT_DRAW_TO_DISPLAYED_FIELD)) == \
    (GPUSTAT_VERTICAL_RESOLUTION | GPUSTAT_VERTICAL_INTERLACE))
#define GPU_IS_INTERLACED_RENDERING_ENABLED() \
   (!g_gpu.force_progressive_scan && GPUSTAT_SKIPS_ACTIVE_FIELD(g_gpu.stat))
#define GPU_IS_INTERLACED_DISPLAY_ENABLED() \
   (!g_gpu.force_progressive_scan && (g_gpu.stat & GPUSTAT_VERTICAL_INTERLACE) != 0)
/* Nothing of VRAM is on screen. */
#define GPU_IS_DISPLAY_DISABLED() \
   ((g_gpu.stat & GPUSTAT_DISPLAY_DISABLE) != 0 || g_gpu.crtc.display_vram_width == 0 || \
    g_gpu.crtc.display_vram_height == 0)
#define GPU_IS_DRAWING_AREA_VALID() \
   (g_gpu.drawing_area.left <= g_gpu.drawing_area.right && g_gpu.drawing_area.top <= g_gpu.drawing_area.bottom)

/* Where the display starts in VRAM, and how many pixels of a line are left out before the first one shown. */
#define GPU_DISPLAY_START_X() (g_gpu.crtc.display_address_start & 0x3FFu)
#define GPU_DISPLAY_START_Y() ((g_gpu.crtc.display_address_start >> 10) & 0x1FFu)
#define GPU_DISPLAY_CROP_LEFT() ((g_gpu.crtc.display_vram_left - GPU_DISPLAY_START_X()) & VRAM_WIDTH_MASK)

#define GPU_FIFO_POP()        ((uint32_t)FIFO_POP(g_gpu.fifo))
#define GPU_FIFO_PEEK(offset) ((uint32_t)FIFO_PEEK(g_gpu.fifo, offset))

/* A shaded one has a colour before every vertex but the first. */
#define GPU_POLYLINE_VERTEX_COUNT() \
   ((g_gpu.render_command & GPU_RC_SHADED) ? ((g_gpu.blit_size + 1u) >> 1) : g_gpu.blit_size)

float gpu_display_aspect_ratio(void);
/* The size and shape of the next picture. */
void gpu_set_display_parameters(void);
void gpu_load_loaded_palette(void);

/* The part of a primitive that is in the drawing area, right and bottom exclusive. */
void gpu_clip_to_drawing_area(gpu_rect_t *clip, int32_t min_x, int32_t min_y, int32_t max_x, int32_t max_y);
/* The time it takes to draw. Vertices are GPU_XY, width and height those of the clipped primitive. */
void gpu_add_triangle_ticks(uint32_t v0, uint32_t v1, uint32_t v2, uint32_t rc);
void gpu_add_rectangle_ticks(uint32_t width, uint32_t height, uint32_t rc);
void gpu_add_line_ticks(uint32_t width, uint32_t height);

/* Never NULL; the software renderer if there is no such hardware one. It
 * exists from here until destroy. */
extern const gpu_renderer_t g_gpu_sw_renderer;
const gpu_renderer_t *gpu_hw_renderer(GPURenderer renderer);

RETRO_END_DECLS

#endif

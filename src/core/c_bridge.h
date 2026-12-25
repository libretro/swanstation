#ifndef SWANSTATION_CORE_C_BRIDGE_H
#define SWANSTATION_CORE_C_BRIDGE_H

/* What the units written in C call in the ones that are still C++. Each
 * entry goes to its own unit's header when that unit is converted. */

#include <stddef.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

/* CPU */
void cpu_initialize(void);
void cpu_shutdown(void);
void cpu_reset(void);
bool cpu_do_state(state_wrapper_t *sw);
/* Until the frame is done, in the mode the settings say. */
void cpu_execute(void);
void cpu_raise_exception(uint32_t excode);
/* With the bits of cause that say which exception it is, at epc. */
void cpu_raise_exception_at(uint32_t cause, uint32_t epc);
/* After RAM was moved. */
void cpu_update_fastmem_base(void);

void cpu_code_cache_initialize(void);
void cpu_code_cache_shutdown(void);
/* After the execution mode or the settings for memory accesses were changed. */
void cpu_code_cache_reinitialize(void);
void cpu_code_cache_flush(void);
/* Blocks are checked against RAM before they run again. */
void cpu_code_cache_invalidate_all(void);
/* Marks the code compiled from a page of RAM as stale. */
void cpu_code_cache_invalidate_page(uint32_t page_index);
/* Marks the code compiled from word_count words at address as stale. */
void cpu_code_cache_invalidate_code_pages(PhysicalMemoryAddress address, uint32_t word_count);

void gte_update_aspect_ratio(void);

void pgxp_initialize(void);
void pgxp_reset(void);
void pgxp_shutdown(void);

/* GPU */
typedef struct host_display_texture host_display_texture_t;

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
void gpu_restore_graphics_api_state(void);
void gpu_reset_graphics_api_state(void);
uint32_t gpu_read_register(uint32_t offset);
void gpu_write_register(uint32_t offset, uint32_t value);
bool gpu_is_crtc_scanline_pending(void);
void gpu_synchronize_crtc(void);
void gpu_dma_read(uint32_t *words, uint32_t word_count);
/* Feeds word_count words of RAM, from address on in steps of increment, to GP0. */
void gpu_dma_write_ram(uint32_t address, uint32_t increment, uint32_t mask, uint32_t word_count);

/* A light gun looking at window_x, window_y sees the beam at tick on line;
 * false if the picture is not there. */
bool gpu_convert_screen_coordinates_to_beam(int32_t window_x, int32_t window_y, float x_scale, float y_scale,
      uint32_t *tick, uint32_t *line);
TickCount gpu_crtc_frequency(void);

void texture_replacements_set_game(const char *code);
void texture_replacements_reload(void);
void texture_replacements_shutdown(void);

/* Display */
typedef struct host_display host_display_t;

/* A size in one value. */
#define HOST_SIZE(width, height) (((uint32_t)(height) << 16) | (uint32_t)(width))
#define HOST_SIZE_WIDTH(size)    ((size) & 0xFFFFu)
#define HOST_SIZE_HEIGHT(size)   ((size) >> 16)

/* What the GPU draws on, NULL while nothing runs. The host sets it. */
extern host_display_t *g_host_display;

host_display_t *host_display_create_software(uint32_t size);
/* Asks the frontend for a context the renderer can use. */
bool host_display_request_context(GPURenderer renderer, struct retro_hw_render_callback *callback, bool prefer_gles);
/* In the context the frontend made. shader_cache is a directory, or empty. */
host_display_t *host_display_create_hardware(GPURenderer renderer, struct retro_hw_render_callback *callback,
      uint32_t size, const char *shader_cache);
void host_display_destroy(host_display_t *display);
/* A hardware display that is not in use only keeps its context. */
void host_display_suspend(host_display_t *display);
bool host_display_resume(host_display_t *display, struct retro_hw_render_callback *callback, uint32_t size);
/* GPU_RENDERER_SOFTWARE if it has no context. */
GPURenderer host_display_renderer(const host_display_t *display);
void host_display_resize(host_display_t *display, uint32_t size);
/* Hands the picture over. */
void host_display_render(host_display_t *display);
/* The picture's own size and shape. */
uint32_t host_display_size(const host_display_t *display);
float host_display_aspect_ratio(const host_display_t *display);
/* Shown where a light gun points. */
void host_display_show_crosshair(host_display_t *display, bool show);
void host_display_texture_destroy(host_display_texture_t *texture);

/* These are for the current display, and 0 without one. */
uint32_t host_display_window_size(void);
void host_display_get_mouse_position(int32_t *x, int32_t *y);
/* What controllers see of the mouse, so runahead is told if it moved. */
void host_display_set_mouse_position(int32_t x, int32_t y);
void host_display_set_lightgun_state(int16_t raw_x, int16_t raw_y, bool offscreen);

RETRO_END_DECLS

#endif

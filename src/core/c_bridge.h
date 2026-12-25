#ifndef SWANSTATION_CORE_C_BRIDGE_H
#define SWANSTATION_CORE_C_BRIDGE_H

/* What the units written in C call in the ones that are still C++. Each
 * entry goes to its own unit's header when that unit is converted. */

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/cd_image.h"

RETRO_BEGIN_DECLS

/* CPU */
void cpu_raise_exception(uint32_t excode);
/* With the bits of cause that say which exception it is, at epc. */
void cpu_raise_exception_at(uint32_t cause, uint32_t epc);
/* After RAM was moved. */
void cpu_update_fastmem_base(void);
/* Marks the code compiled from a page of RAM as stale. */
void cpu_code_cache_invalidate_page(uint32_t page_index);

/* Marks the code compiled from word_count words at address as stale. */
void cpu_code_cache_invalidate_code_pages(PhysicalMemoryAddress address, uint32_t word_count);

/* System */
/* The longest the CPU runs before the events do, with overclocking applied. */
TickCount system_max_slice_ticks(void);
TickCount system_ticks_per_second(void);
TickCount system_scale_ticks_to_overclock(TickCount ticks);
/* Without overclocking this is ticks, and remainder is left alone. */
TickCount system_unscale_ticks_to_overclock(TickCount ticks, TickCount *remainder);
/* The console's own region, CONSOLE_REGION_*, and the one discs of a region
 * (DISC_REGION_*) are for. */
int system_region(void);
int system_console_region_for_disc_region(int disc_region);
/* DISC_REGION_*, read from the disc's system area. */
int system_disc_region_for_image(cd_image_t *image);

/* GPU */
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

/* Host */
void host_report_error(const char *message);
/* format has one %u. */
void host_controller_message(const char *format, unsigned number);
bool host_get_bool_setting(const char *section, const char *key, bool default_value);
int32_t host_get_int_setting(const char *section, const char *key, int32_t default_value);
float host_get_float_setting(const char *section, const char *key, float default_value);
/* Empty if it is not set; cut off if it does not fit. */
void host_get_string_setting(const char *section, const char *key, char *value, size_t size);
void host_display_get_window_size(uint32_t *width, uint32_t *height);
void host_display_get_mouse_position(int32_t *x, int32_t *y);
/* What controllers see of the mouse, so runahead is told if it moved. */
void host_display_set_mouse_position(int32_t x, int32_t y);
void host_display_set_lightgun_state(int16_t raw_x, int16_t raw_y, bool offscreen);
/* Frames since the start. */
uint32_t system_frame_number(void);
/* The input changed: frames run ahead are not valid any more. */
void system_set_runahead_replay_flag(void);

RETRO_END_DECLS

#endif

#ifndef SWANSTATION_CORE_HOST_DISPLAY_H
#define SWANSTATION_CORE_HOST_DISPLAY_H

#include <stdint.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>

#include "c_types.h"

RETRO_BEGIN_DECLS

/* What the GPU's picture goes to: the software framebuffer, or the
 * hardware context the frontend made. */

typedef struct host_display         host_display_t;
typedef struct host_display_texture host_display_texture_t;

typedef enum
{
   HOST_PIXEL_FORMAT_UNKNOWN = 0,
   HOST_PIXEL_FORMAT_RGBA8,
   HOST_PIXEL_FORMAT_BGRA8,
   HOST_PIXEL_FORMAT_RGB565,
   HOST_PIXEL_FORMAT_RGBA5551,
   HOST_PIXEL_FORMAT_COUNT
} host_pixel_format_t;

#define HOST_PIXEL_FORMAT_SIZE(format) \
   (((format) == HOST_PIXEL_FORMAT_RGB565 || (format) == HOST_PIXEL_FORMAT_RGBA5551) ? 2u : 4u)

/* A size in one value. */
#define HOST_SIZE(width, height) (((uint32_t)(height) << 16) | (uint32_t)(width))
#define HOST_SIZE_WIDTH(size)    ((size) & 0xFFFFu)
#define HOST_SIZE_HEIGHT(size)   ((size) >> 16)

/* How one kind of display does it. */
typedef struct host_display_driver
{
   GPURenderer renderer;

   /* Everything but the common part, in a block of its own; NULL if it does not work. */
   host_display_t *(*create)(struct retro_hw_render_callback *callback, const char *shader_cache);
   void (*destroy)(host_display_t *display);
   void (*suspend)(host_display_t *display);
   bool (*resume)(host_display_t *display, struct retro_hw_render_callback *callback);
   /* Hands over the picture there is. */
   void (*render)(host_display_t *display);

   /* An RGBA8 texture, with pixels if they are not NULL; NULL if there cannot be one. */
   host_display_texture_t *(*create_texture)(host_display_t *display, uint32_t size, uint32_t samples,
         const uint32_t *pixels);
   void (*destroy_texture)(host_display_texture_t *texture);

   /* For pictures that come from the CPU. */
   bool (*supports_format)(const host_display_t *display, host_pixel_format_t format);
   bool (*begin_pixels)(host_display_t *display, host_pixel_format_t format, uint32_t size, void **pixels,
         uint32_t *pitch);
   void (*end_pixels)(host_display_t *display);
} host_display_driver_t;

/* The head of what a driver has. */
struct host_display_texture
{
   const host_display_driver_t *driver;
   void                        *handle;
   uint32_t                     size;
   uint32_t                     samples;
};

/* The same. */
struct host_display
{
   const host_display_driver_t     *driver;
   struct retro_hw_render_callback *callback; /* NULL without a context */
   uint32_t window_size;

   int32_t  mouse_x;
   int32_t  mouse_y;
   /* As the frontend gives it, from the last time input was read. */
   int16_t  lightgun_x;
   int16_t  lightgun_y;
   bool     lightgun_offscreen;

   /* The next picture, and the part of it that has something in it. */
   uint32_t size;
   uint32_t active_start;
   uint32_t active_size;
   float    aspect_ratio;

   /* Where that part is; no picture if the handle is NULL. A height can be
    * negative, for one that is upside down. */
   void    *texture;
   host_pixel_format_t texture_format;
   uint32_t texture_size;
   int32_t  view_x;
   int32_t  view_y;
   int32_t  view_width;
   int32_t  view_height;

   host_display_texture_t *crosshair;
};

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
#define host_display_suspend(display) (display)->driver->suspend(display)
bool host_display_resume(host_display_t *display, struct retro_hw_render_callback *callback, uint32_t size);
/* GPU_RENDERER_SOFTWARE if it has no context. */
#define host_display_renderer(display) ((display)->driver->renderer)
/* The frontend's window, or what it is said to be. */
#define host_display_resize(display, new_size) ((void)((display)->window_size = (new_size)))
/* Hands the picture over. */
#define host_display_render(display) (display)->driver->render(display)

/* There is no picture. */
#define host_display_clear_texture(display) ((void)((display)->texture = NULL))
#define host_display_supports_format(display, format) (display)->driver->supports_format(display, format)
/* Memory for the active part of the picture, lent until end; false if there is none. */
#define host_display_begin_pixels(display, format, active, pixels, pitch) \
   (display)->driver->begin_pixels(display, format, active, pixels, pitch)
#define host_display_end_pixels(display) (display)->driver->end_pixels(display)
/* For begin_pixels: blacks out what is around the active part in a picture of size. */
void host_display_clear_borders(uint8_t *pixels, uint32_t pitch, uint32_t pixel_size, uint32_t size,
      uint32_t active_start, uint32_t active_size);
/* The same as those two with a copy. */
void host_display_set_pixels(host_display_t *display, host_pixel_format_t format, uint32_t size, const void *pixels,
      uint32_t pitch);
/* Where in the picture a position in the window is. */
void host_display_window_to_picture(const host_display_t *display, int32_t window_x, int32_t window_y, float *x,
      float *y);

#define host_display_texture_create(display, texture_size, samples, pixels) \
   (display)->driver->create_texture(display, texture_size, samples, pixels)
/* NULL is fine. */
void host_display_texture_destroy(host_display_texture_t *texture);

/* Shown where a light gun points. */
void host_display_show_crosshair(host_display_t *display, bool show);
/* For the drivers: where it goes in a picture that is handed over with frame_size, as left, top, width and height;
 * false if it is not to be seen. */
bool host_display_crosshair_rect(const host_display_t *display, uint32_t frame_size, int32_t rect[4]);

/* These are for the current display, and 0 without one. */
uint32_t host_display_window_size(void);
void host_display_get_mouse_position(int32_t *x, int32_t *y);
/* What controllers see of the mouse, so runahead is told if it moved. */
void host_display_set_mouse_position(int32_t x, int32_t y);
void host_display_set_lightgun_state(int16_t raw_x, int16_t raw_y, bool offscreen);

/* The kinds there are */
extern const host_display_driver_t g_host_display_software;
extern const host_display_driver_t g_host_display_opengl;
extern const host_display_driver_t g_host_display_vulkan;
bool host_display_opengl_request_context(struct retro_hw_render_callback *callback, bool prefer_gles);
bool host_display_vulkan_request_context(struct retro_hw_render_callback *callback);
#ifdef _WIN32
extern const host_display_driver_t g_host_display_d3d11;
extern const host_display_driver_t g_host_display_d3d12;
bool host_display_d3d11_request_context(struct retro_hw_render_callback *callback);
bool host_display_d3d12_request_context(struct retro_hw_render_callback *callback);
#endif
#ifdef __SWITCH__
extern const host_display_driver_t g_host_display_deko3d;
bool host_display_deko3d_request_context(struct retro_hw_render_callback *callback);
#endif
#ifdef HAVE_METAL
extern const host_display_driver_t g_host_display_metal;
bool host_display_metal_request_context(struct retro_hw_render_callback *callback);
#endif

RETRO_END_DECLS

#endif

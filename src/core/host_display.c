#include "host_display.h"

#include <string.h>

#include "common/log.h"
#include "resources.h"
#include "settings.h"
#include "system.h"

static const char s_channel[] = "HostDisplay";

host_display_t *g_host_display;

static const host_display_driver_t *driver_for(GPURenderer renderer)
{
   switch (renderer)
   {
      case GPU_RENDERER_HARDWARE_OPENGL:
         return &g_host_display_opengl;
      case GPU_RENDERER_HARDWARE_VULKAN:
         return &g_host_display_vulkan;
#ifdef _WIN32
      case GPU_RENDERER_HARDWARE_D3D11:
         return &g_host_display_d3d11;
#ifdef USE_D3D12
      case GPU_RENDERER_HARDWARE_D3D12:
         return &g_host_display_d3d12;
#endif
#endif
#ifdef __SWITCH__
      case GPU_RENDERER_HARDWARE_DEKO3D:
         return &g_host_display_deko3d;
#endif
#ifdef HAVE_METAL
      case GPU_RENDERER_HARDWARE_METAL:
         return &g_host_display_metal;
#endif
      default:
         break;
   }
   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unhandled renderer %s", settings_renderer_name(renderer));
   return NULL;
}

bool host_display_request_context(GPURenderer renderer, struct retro_hw_render_callback *callback, bool prefer_gles)
{
   callback->cache_context      = false;
   callback->bottom_left_origin = false;
   switch (renderer)
   {
      case GPU_RENDERER_HARDWARE_OPENGL:
         return host_display_opengl_request_context(callback, prefer_gles);
      case GPU_RENDERER_HARDWARE_VULKAN:
         return host_display_vulkan_request_context(callback);
#ifdef _WIN32
      case GPU_RENDERER_HARDWARE_D3D11:
         return host_display_d3d11_request_context(callback);
#ifdef USE_D3D12
      case GPU_RENDERER_HARDWARE_D3D12:
         return host_display_d3d12_request_context(callback);
#endif
#endif
#ifdef __SWITCH__
      case GPU_RENDERER_HARDWARE_DEKO3D:
         return host_display_deko3d_request_context(callback);
#endif
#ifdef HAVE_METAL
      case GPU_RENDERER_HARDWARE_METAL:
         return host_display_metal_request_context(callback);
#endif
      default:
         break;
   }
   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unhandled renderer %s", settings_renderer_name(renderer));
   return false;
}

static host_display_t *create(const host_display_driver_t *driver, struct retro_hw_render_callback *callback,
      uint32_t size, const char *shader_cache)
{
   host_display_t *display = driver->create(callback, shader_cache);
   if (!display)
      return NULL;
   display->driver             = driver;
   display->callback           = callback;
   display->window_size        = size;
   display->lightgun_offscreen = true;
   display->aspect_ratio       = 1.0f;
   return display;
}

host_display_t *host_display_create_software(uint32_t size)
{
   return create(&g_host_display_software, NULL, size, "");
}

host_display_t *host_display_create_hardware(GPURenderer renderer, struct retro_hw_render_callback *callback,
      uint32_t size, const char *shader_cache)
{
   const host_display_driver_t *driver = driver_for(renderer);
   return driver ? create(driver, callback, size, shader_cache) : NULL;
}

void host_display_destroy(host_display_t *display)
{
   if (!display)
      return;
   host_display_show_crosshair(display, false);
   display->driver->destroy(display);
}

bool host_display_resume(host_display_t *display, struct retro_hw_render_callback *callback, uint32_t size)
{
   display->callback    = callback;
   display->window_size = size;
   return display->driver->resume(display, callback);
}

void host_display_clear_borders(uint8_t *pixels, uint32_t pitch, uint32_t pixel_size, uint32_t size,
      uint32_t active_start, uint32_t active_size)
{
   const uint32_t row_size     = HOST_SIZE_WIDTH(size) * pixel_size;
   const uint32_t left_size    = HOST_SIZE_WIDTH(active_start) * pixel_size;
   const uint32_t right_offset = left_size + HOST_SIZE_WIDTH(active_size) * pixel_size;
   const uint32_t height       = HOST_SIZE_HEIGHT(size);
   const uint32_t top          = HOST_SIZE_HEIGHT(active_start);
   const uint32_t bottom       = top + HOST_SIZE_HEIGHT(active_size);
   uint32_t       y;

   for (y = 0; y < height; y++, pixels += pitch)
   {
      if (y < top || y >= bottom)
      {
         memset(pixels, 0, row_size);
         continue;
      }
      if (left_size)
         memset(pixels, 0, left_size);
      if (right_offset < row_size)
         memset(pixels + right_offset, 0, row_size - right_offset);
   }
}

void host_display_set_pixels(host_display_t *display, host_pixel_format_t format, uint32_t size, const void *pixels,
      uint32_t pitch)
{
   const uint32_t row_size = HOST_SIZE_WIDTH(size) * HOST_PIXEL_FORMAT_SIZE(format);
   const uint8_t *src      = (const uint8_t*)pixels;
   uint32_t       rows     = HOST_SIZE_HEIGHT(size);
   uint8_t       *dst;
   void          *mapped;
   uint32_t       mapped_pitch;

   if (!host_display_begin_pixels(display, format, size, &mapped, &mapped_pitch))
      return;
   for (dst = (uint8_t*)mapped; rows > 0; rows--, src += pitch, dst += mapped_pitch)
      memcpy(dst, src, row_size);
   host_display_end_pixels(display);
}

void host_display_window_to_picture(const host_display_t *display, int32_t window_x, int32_t window_y, float *x,
      float *y)
{
   const float window_width  = (float)HOST_SIZE_WIDTH(display->window_size);
   const float window_height = (float)HOST_SIZE_HEIGHT(display->window_size);
   const float height        = (float)HOST_SIZE_HEIGHT(display->size);
   const float x_scale       = display->aspect_ratio / ((float)HOST_SIZE_WIDTH(display->size) / height);
   const float width         = (float)HOST_SIZE_WIDTH(display->size) * x_scale;
   float       left          = 0.0f;
   float       top           = 0.0f;
   float       scale;

   /* It fills the window one way and is centred the other. */
   if (width / height >= window_width / window_height)
   {
      scale = window_width / width;
      top   = (window_height - height * scale) / 2.0f;
      if (!(top > 0.0f))
         top = 0.0f;
   }
   else
   {
      scale = window_height / height;
      left  = (window_width - width * scale) / 2.0f;
      if (!(left > 0.0f))
         left = 0.0f;
   }
   *x = ((float)window_x - left) / scale / x_scale;
   *y = ((float)window_y - top) / scale;
}

void host_display_texture_destroy(host_display_texture_t *texture)
{
   if (texture)
      texture->driver->destroy_texture(texture);
}

void host_display_show_crosshair(host_display_t *display, bool show)
{
   host_display_texture_destroy(display->crosshair);
   display->crosshair = show ? host_display_texture_create(display,
         HOST_SIZE(CROSSHAIR_IMAGE_WIDTH, CROSSHAIR_IMAGE_HEIGHT), 1, g_crosshair_image) : NULL;
}

bool host_display_crosshair_rect(const host_display_t *display, uint32_t frame_size, int32_t rect[4])
{
   const int32_t width  = (int32_t)HOST_SIZE_WIDTH(frame_size);
   const int32_t height = (int32_t)HOST_SIZE_HEIGHT(frame_size);
   int32_t       x, y, extent_x, extent_y;

   if (!g_settings.controller_show_crosshair || !display->crosshair || display->lightgun_offscreen)
      return false;

   /* Not more than 65535 a side, so this stays below 2^32. */
   x = (int32_t)(((uint32_t)(display->lightgun_x + 0x7FFF) * (uint32_t)width) / 0xFFFFu);
   y = (int32_t)(((uint32_t)(display->lightgun_y + 0x7FFF) * (uint32_t)height) / 0xFFFFu);
   if (x <= 0 && y <= 0)
      return false;

   extent_x = (int32_t)((float)HOST_SIZE_WIDTH(display->crosshair->size) * ((float)width / 2400.0f));
   extent_y = (int32_t)((float)HOST_SIZE_HEIGHT(display->crosshair->size) * ((float)height / 1920.0f));
   if (extent_x == 0 || extent_y == 0)
      return false;

   rect[0] = x - extent_x;
   rect[1] = y - extent_y;
   rect[2] = extent_x * 2;
   rect[3] = extent_y * 2;
   return true;
}

uint32_t host_display_window_size(void)
{
   return g_host_display ? g_host_display->window_size : 0;
}

void host_display_get_mouse_position(int32_t *x, int32_t *y)
{
   *x = g_host_display ? g_host_display->mouse_x : 0;
   *y = g_host_display ? g_host_display->mouse_y : 0;
}

void host_display_set_mouse_position(int32_t x, int32_t y)
{
   if (!g_host_display)
      return;
   if (x != g_host_display->mouse_x || y != g_host_display->mouse_y)
      system_set_runahead_replay_flag();
   g_host_display->mouse_x = x;
   g_host_display->mouse_y = y;
}

void host_display_set_lightgun_state(int16_t raw_x, int16_t raw_y, bool offscreen)
{
   if (!g_host_display)
      return;
   g_host_display->lightgun_x         = raw_x;
   g_host_display->lightgun_y         = raw_y;
   g_host_display->lightgun_offscreen = offscreen;
}

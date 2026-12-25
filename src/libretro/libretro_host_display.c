#include "core/host_display.h"

#include <stdlib.h>
#include <string.h>

#include "core/host_interface.h"

/* The display of the software renderer: pixels go straight into the
 * frontend's framebuffer if it lends one, and into one of ours if not. */
typedef struct software_display
{
   host_display_t           base;
   uint8_t                 *memory;
   size_t                   memory_size;
   uint32_t                 pitch;
   struct retro_framebuffer lent;
   enum retro_pixel_format  format;
} software_display_t;

static enum retro_pixel_format retro_format(host_pixel_format_t format)
{
   switch (format)
   {
      case HOST_PIXEL_FORMAT_BGRA8:
         return RETRO_PIXEL_FORMAT_XRGB8888;
      case HOST_PIXEL_FORMAT_RGB565:
         return RETRO_PIXEL_FORMAT_RGB565;
      case HOST_PIXEL_FORMAT_RGBA5551:
         return RETRO_PIXEL_FORMAT_0RGB1555;
      default:
         break;
   }
   return RETRO_PIXEL_FORMAT_UNKNOWN;
}

static host_display_t *software_create(struct retro_hw_render_callback *callback, const char *shader_cache)
{
   software_display_t     *display = (software_display_t*)calloc(1, sizeof(*display));
   enum retro_pixel_format format  = RETRO_PIXEL_FORMAT_RGB565;

   (void)callback;
   (void)shader_cache;
   if (!display)
      return NULL;
   display->format = g_retro_environment_callback(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format) ? format
      : RETRO_PIXEL_FORMAT_UNKNOWN;
   return &display->base;
}

static void software_destroy(host_display_t *base)
{
   software_display_t *display = (software_display_t*)base;
   free(display->memory);
   free(display);
}

static void software_suspend(host_display_t *base)
{
   (void)base;
}

static bool software_resume(host_display_t *base, struct retro_hw_render_callback *callback)
{
   (void)base;
   (void)callback;
   return true;
}

static host_display_texture_t *software_create_texture(host_display_t *base, uint32_t size, uint32_t samples,
      const uint32_t *pixels)
{
   (void)base;
   (void)size;
   (void)samples;
   (void)pixels;
   return NULL;
}

static bool software_supports_format(const host_display_t *base, host_pixel_format_t format)
{
   return retro_format(format) == ((const software_display_t*)base)->format;
}

/* The size of the picture may be another one with it, so the frontend is told that too. */
static bool set_format(software_display_t *display, enum retro_pixel_format format)
{
   if (format == RETRO_PIXEL_FORMAT_UNKNOWN || display->format == format)
      return true;
   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format) ||
         !host_update_system_av_info(false))
      return false;
   display->format = format;
   return true;
}

static bool software_begin_pixels(host_display_t *base, host_pixel_format_t format, uint32_t size, void **pixels,
      uint32_t *pitch)
{
   software_display_t           *display    = (software_display_t*)base;
   const enum retro_pixel_format wanted     = retro_format(format);
   const uint32_t                pixel_size = HOST_PIXEL_FORMAT_SIZE(format);
   const uint32_t                full_width = HOST_SIZE_WIDTH(base->size) - HOST_SIZE_WIDTH(base->active_size) +
      HOST_SIZE_WIDTH(size);
   const uint32_t                full_height = HOST_SIZE_HEIGHT(base->size) - HOST_SIZE_HEIGHT(base->active_size) +
      HOST_SIZE_HEIGHT(size);
   uint8_t                      *memory;

   if (!set_format(display, wanted))
      return false;

   memset(&display->lent, 0, sizeof(display->lent));
   display->lent.width        = full_width;
   display->lent.height       = full_height;
   display->lent.format       = RETRO_PIXEL_FORMAT_UNKNOWN;
   display->lent.access_flags = RETRO_MEMORY_ACCESS_WRITE;
   if (g_retro_environment_callback(RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER, &display->lent) &&
         display->lent.data && display->lent.format == wanted)
   {
      memory         = (uint8_t*)display->lent.data;
      display->pitch = (uint32_t)display->lent.pitch;
   }
   else
   {
      size_t needed;
      display->lent.data = NULL;
      display->pitch     = (full_width * pixel_size + 3u) & ~3u;
      needed             = (size_t)display->pitch * full_height;
      if (needed > display->memory_size)
      {
         free(display->memory);
         display->memory      = (uint8_t*)malloc(needed);
         display->memory_size = display->memory ? needed : 0;
         if (!display->memory)
         {
            base->texture = NULL;
            return false;
         }
      }
      memory = display->memory;
   }

   host_display_clear_borders(memory, display->pitch, pixel_size, HOST_SIZE(full_width, full_height), base->active_start, size);
   base->texture        = memory;
   base->texture_format = format;
   base->texture_size   = HOST_SIZE(full_width, full_height);
   *pixels              = memory + HOST_SIZE_HEIGHT(base->active_start) * display->pitch +
      HOST_SIZE_WIDTH(base->active_start) * pixel_size;
   *pitch               = display->pitch;
   return true;
}

static void software_end_pixels(host_display_t *base)
{
   (void)base;
}

static void software_render(host_display_t *base)
{
   software_display_t *display = (software_display_t*)base;

   if (!g_retro_skip_video_this_frame)
   {
      if (base->texture)
         g_retro_video_refresh_callback(base->texture, HOST_SIZE_WIDTH(base->texture_size),
               HOST_SIZE_HEIGHT(base->texture_size), display->pitch);
      else
         g_retro_video_refresh_callback(NULL, 0, 0, 0);
   }
   /* What the frontend lent is its own again. */
   if (base->texture == display->lent.data)
      base->texture = NULL;
}

const host_display_driver_t g_host_display_software =
{
   GPU_RENDERER_SOFTWARE,
   software_create,
   software_destroy,
   software_suspend,
   software_resume,
   software_render,
   software_create_texture,
   NULL, /* destroy_texture */
   software_supports_format,
   software_begin_pixels,
   software_end_pixels
};

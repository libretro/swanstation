#include "host_display.h"

#include <stdlib.h>
#include <string.h>

#include "common/d3d12/context.h"
#include "common/d3d12/pipeline.h"
#include "common/d3d12/texture.h"
#include "common/log.h"
#include "host_interface.h"

#include <libretro_d3d12.h>

static const char s_channel[] = "GPU_HW_D3D12";

#define FRAME_FORMAT DXGI_FORMAT_R8G8B8A8_UNORM

/* What is drawn: the picture, and the crosshair over it */
#define NUM_LAYERS 2u

typedef struct d3d12_display
{
   host_display_t                                base;
   const struct retro_hw_render_interface_d3d12 *frontend;
   ID3D12RootSignature                          *signatures[NUM_LAYERS];
   ID3D12PipelineState                          *pipelines[NUM_LAYERS];
   d3d12_texture_t                               frame; /* what the frontend shows */

   /* For pixels from the CPU, with a part of the buffer for each command list */
   d3d12_texture_t                               pixels_texture;
   d3d12_buffer_t                                pixels_buffer;
   uint32_t                                      pixels_offset;
   uint32_t                                      pixels_pitch;
} d3d12_display_t;

typedef struct d3d12_display_texture
{
   host_display_texture_t base;
   d3d12_texture_t        texture;
} d3d12_display_texture_t;

/* Context */

bool host_display_d3d12_request_context(struct retro_hw_render_callback *callback)
{
   callback->context_type  = RETRO_HW_CONTEXT_D3D12;
   callback->version_major = 12;
   callback->version_minor = 0;
   return g_retro_environment_callback(RETRO_ENVIRONMENT_SET_HW_RENDER, callback);
}

static const struct retro_hw_render_interface_d3d12 *find_interface(void)
{
   const struct retro_hw_render_interface       *iface = NULL;
   const struct retro_hw_render_interface_d3d12 *d3d12;

   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to get HW render interface");
      return NULL;
   }
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_D3D12 ||
         iface->interface_version != RETRO_HW_RENDER_INTERFACE_D3D12_VERSION)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unexpected HW interface - type %u version %u",
            (unsigned)iface->interface_type, iface->interface_version);
      return NULL;
   }
   d3d12 = (const struct retro_hw_render_interface_d3d12*)iface;
   if (!d3d12->device || !d3d12->queue || !d3d12->set_texture)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The frontend has no device, queue or way to take a texture");
      return NULL;
   }
   return d3d12;
}

/* What it needs to draw */

static bool create_resources(d3d12_display_t *display)
{
   static const d3d12_sampler_t samplers[NUM_LAYERS] =
   {
      { D3D12_FILTER_MIN_MAG_MIP_POINT,        D3D12_TEXTURE_ADDRESS_MODE_CLAMP },
      { D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP }
   };
   unsigned i;

   for (i = 0; i < NUM_LAYERS; i++)
   {
      D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;

      if (!(display->signatures[i] = d3d12_root_signature_create(4, &samplers[i], 1)))
         return false;
      d3d12_pipeline_init(&desc, display->signatures[i], &g_d3d_screen_vertex_shader, &g_d3d_copy_shader,
            FRAME_FORMAT);
      if (i > 0)
         d3d12_pipeline_blend(&desc, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA, false);
      /* The frame's alpha stays what it is cleared to. */
      desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED |
         D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
      if (!(display->pipelines[i] = d3d12_pipeline_create(&desc)))
         return false;
   }
   return true;
}

/* What is recorded may be about these, and the frontend may show the last frame again. */
static void d3d12_suspend(host_display_t *base)
{
   d3d12_display_t *display = (d3d12_display_t*)base;
   unsigned         i;

   if (!g_d3d12.device)
      return;
   for (i = 0; i < NUM_LAYERS; i++)
   {
      D3D12_RELEASE_LATER(display->pipelines[i]);
      D3D12_RELEASE_LATER(display->signatures[i]);
   }
   d3d12_texture_destroy(&display->frame, true);
   d3d12_texture_destroy(&display->pixels_texture, true);
   d3d12_buffer_destroy(&display->pixels_buffer, true);
}

static void d3d12_destroy(host_display_t *base)
{
   d3d12_suspend(base);
   d3d12_pipeline_cache_close();
   d3d12_context_destroy();
   free(base);
}

static host_display_t *d3d12_create(struct retro_hw_render_callback *callback, const char *shader_cache)
{
   const struct retro_hw_render_interface_d3d12 *iface = find_interface();
   d3d12_display_t                              *display;

   (void)callback;
   if (!iface || !(display = (d3d12_display_t*)calloc(1, sizeof(*display))))
      return NULL;
   if (!d3d12_context_create(iface->device, iface->queue))
   {
      free(display);
      return NULL;
   }
   display->frontend = iface;
   d3d12_pipeline_cache_open(shader_cache);
   if (create_resources(display))
      return &display->base;
   d3d12_destroy(&display->base);
   return NULL;
}

static bool d3d12_resume(host_display_t *base, struct retro_hw_render_callback *callback)
{
   const struct retro_hw_render_interface_d3d12 *iface = find_interface();

   (void)callback;
   if (!iface)
      return false;
   if (iface->device != g_d3d12.device || iface->queue != g_d3d12.queue)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The frontend has another device or queue than before");
      return false;
   }
   ((d3d12_display_t*)base)->frontend = iface;
   return create_resources((d3d12_display_t*)base);
}

/* Textures */

static host_display_texture_t *d3d12_create_texture(host_display_t *base, uint32_t size, uint32_t samples,
      const uint32_t *pixels)
{
   const uint32_t           width   = HOST_SIZE_WIDTH(size);
   const uint32_t           height  = HOST_SIZE_HEIGHT(size);
   d3d12_display_texture_t *texture = (d3d12_display_texture_t*)calloc(1, sizeof(*texture));

   if (!texture)
      return NULL;
   if (!d3d12_texture_create(&texture->texture, width, height, 1, samples, FRAME_FORMAT, D3D12_TEXTURE_SAMPLED))
   {
      free(texture);
      return NULL;
   }
   if (pixels)
   {
      const uint32_t pitch = D3D12_BUFFER_PITCH(width, (uint32_t)sizeof(uint32_t));
      d3d12_buffer_t buffer;
      uint32_t       row;

      memset(&buffer, 0, sizeof(buffer));
      if (!d3d12_buffer_create(&buffer, pitch * height, false))
      {
         d3d12_texture_destroy(&texture->texture, false);
         free(texture);
         return NULL;
      }
      for (row = 0; row < height; row++)
         memcpy(buffer.data + (size_t)row * pitch, pixels + (size_t)row * width, width * sizeof(uint32_t));
      d3d12_texture_upload(&texture->texture, buffer.resource, 0, width, height, pitch);
      d3d12_buffer_destroy(&buffer, true);
   }
   texture->base.driver  = base->driver;
   texture->base.handle  = &texture->texture;
   texture->base.size    = size;
   texture->base.samples = samples;
   return &texture->base;
}

static void d3d12_destroy_texture(host_display_texture_t *base)
{
   d3d12_texture_destroy(&((d3d12_display_texture_t*)base)->texture, true);
   free(base);
}

/* Pixels from the CPU: the software renderer ends up on this display when the hardware one does not work. */

static const DXGI_FORMAT s_pixel_formats[HOST_PIXEL_FORMAT_COUNT] =
{
   DXGI_FORMAT_UNKNOWN,
   DXGI_FORMAT_R8G8B8A8_UNORM,
   DXGI_FORMAT_B8G8R8A8_UNORM,
   DXGI_FORMAT_B5G6R5_UNORM,
   DXGI_FORMAT_B5G5R5A1_UNORM
};

static bool d3d12_supports_format(const host_display_t *base, host_pixel_format_t format)
{
   const unsigned                    needed = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
   D3D12_FEATURE_DATA_FORMAT_SUPPORT support;

   (void)base;
   memset(&support, 0, sizeof(support));
   support.Format = s_pixel_formats[format];
   return format != HOST_PIXEL_FORMAT_UNKNOWN && SUCCEEDED(ID3D12Device_CheckFeatureSupport(g_d3d12.device,
            D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) &&
      ((unsigned)support.Support1 & needed) == needed;
}

static bool d3d12_begin_pixels(host_display_t *base, host_pixel_format_t format, uint32_t size, void **pixels,
      uint32_t *pitch)
{
   d3d12_display_t *display = (d3d12_display_t*)base;
   d3d12_texture_t *texture = &display->pixels_texture;
   const uint32_t   width   = HOST_SIZE_WIDTH(size);
   const uint32_t   height  = HOST_SIZE_HEIGHT(size);
   uint32_t         num_bytes;

   display->pixels_pitch = D3D12_BUFFER_PITCH(width, HOST_PIXEL_FORMAT_SIZE(format));
   num_bytes             = (display->pixels_pitch * height + D3D12_BUFFER_ALIGNMENT - 1u) &
      ~(D3D12_BUFFER_ALIGNMENT - 1u);
   if (display->pixels_buffer.size < num_bytes * D3D12_NUM_FRAMES &&
         !d3d12_buffer_create(&display->pixels_buffer, num_bytes * D3D12_NUM_FRAMES, false))
      return false;
   if ((texture->width < width || texture->height < height || texture->format != s_pixel_formats[format]) &&
         !d3d12_texture_create(texture, width, height, 1, 1, s_pixel_formats[format], D3D12_TEXTURE_SAMPLED))
      return false;

   /* The GPU may be at the other part. */
   display->pixels_offset = (display->pixels_buffer.size / D3D12_NUM_FRAMES) * g_d3d12.current;
   *pixels                = display->pixels_buffer.data + display->pixels_offset;
   *pitch                 = display->pixels_pitch;
   base->texture          = texture;
   base->texture_format   = format;
   base->texture_size     = HOST_SIZE(texture->width, texture->height);
   base->view_x           = 0;
   base->view_y           = 0;
   base->view_width       = (int32_t)width;
   base->view_height      = (int32_t)height;
   return true;
}

static void d3d12_end_pixels(host_display_t *base)
{
   d3d12_display_t *display = (d3d12_display_t*)base;

   d3d12_texture_upload(&display->pixels_texture, display->pixels_buffer.resource, display->pixels_offset,
         (uint32_t)base->view_width, (uint32_t)base->view_height, display->pixels_pitch);
}

/* The picture */

/* source: where in the texture it is, as left, top, width and height from 0 to 1 */
static void draw_layer(d3d12_display_t *display, unsigned layer, d3d12_texture_t *texture, const float source[4])
{
   ID3D12GraphicsCommandList *commands = g_d3d12.commands;

   d3d12_texture_transition(texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   ID3D12GraphicsCommandList_SetPipelineState(commands, display->pipelines[layer]);
   ID3D12GraphicsCommandList_SetGraphicsRootSignature(commands, display->signatures[layer]);
   ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(commands, D3D12_ROOT_UNIFORMS, 4, source, 0);
   ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(commands, D3D12_ROOT_TEXTURE(0), texture->srv.gpu);
   ID3D12GraphicsCommandList_DrawInstanced(commands, 3, 1, 0, 0);
}

static void d3d12_render(host_display_t *base)
{
   static const float         whole[4]       = { 0.0f, 0.0f, 1.0f, 1.0f };
   static const float         black[4]       = { 0.0f, 0.0f, 0.0f, 1.0f };
   d3d12_display_t           *display        = (d3d12_display_t*)base;
   d3d12_texture_t           *frame          = &display->frame;
   ID3D12GraphicsCommandList *commands       = g_d3d12.commands;
   const uint32_t             scale          = HOST_RESOLUTION_SCALE();
   const uint32_t             width          = HOST_SIZE_WIDTH(base->size) * scale;
   const uint32_t             height         = HOST_SIZE_HEIGHT(base->size) * scale;
   const float                texture_width  = (float)HOST_SIZE_WIDTH(base->texture_size);
   const float                texture_height = (float)HOST_SIZE_HEIGHT(base->texture_size);
   float                      source[4];
   int32_t                    rect[4];

   if (g_retro_skip_video_this_frame)
      return;
   /* Without a picture, the frontend shows the last one again. */
   if (     !base->texture || width == 0 || height == 0
         || ((frame->width != width || frame->height != height)
            && !d3d12_texture_create(frame, width, height, 1, 1, FRAME_FORMAT,
               D3D12_TEXTURE_SAMPLED | D3D12_TEXTURE_COLOR_TARGET | D3D12_TEXTURE_OPAQUE)))
   {
      g_retro_video_refresh_callback(NULL, 0, 0, 0);
      return;
   }

   d3d12_texture_transition(frame, D3D12_RESOURCE_STATE_RENDER_TARGET);
   ID3D12GraphicsCommandList_OMSetRenderTargets(commands, 1, &frame->target.cpu, FALSE, NULL);
   ID3D12GraphicsCommandList_ClearRenderTargetView(commands, frame->target.cpu, black, 0, NULL);
   ID3D12GraphicsCommandList_IASetPrimitiveTopology(commands, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

   source[0] = (float)base->view_x / texture_width;
   source[1] = (float)base->view_y / texture_height;
   source[2] = (float)base->view_width / texture_width;
   source[3] = (float)base->view_height / texture_height;
   d3d12_set_viewport_and_scissor(HOST_SIZE_WIDTH(base->active_start) * scale,
         HOST_SIZE_HEIGHT(base->active_start) * scale, HOST_SIZE_WIDTH(base->active_size) * scale,
         HOST_SIZE_HEIGHT(base->active_size) * scale);
   draw_layer(display, 0, (d3d12_texture_t*)base->texture, source);

   if (host_display_crosshair_rect(base, HOST_SIZE(width, height), rect))
   {
      /* It can go over the edges. */
      d3d12_set_viewport(rect[0], rect[1], (uint32_t)rect[2], (uint32_t)rect[3], 1.0f);
      d3d12_set_scissor(0, 0, width, height);
      draw_layer(display, 1, (d3d12_texture_t*)base->crosshair->handle, whole);
   }

   d3d12_texture_transition(frame, display->frontend->required_state);
   d3d12_submit(false);
   display->frontend->set_texture(display->frontend->handle, frame->resource, FRAME_FORMAT);
   g_retro_video_refresh_callback(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}

const host_display_driver_t g_host_display_d3d12 =
{
   GPU_RENDERER_HARDWARE_D3D12,
   d3d12_create,
   d3d12_destroy,
   d3d12_suspend,
   d3d12_resume,
   d3d12_render,
   d3d12_create_texture,
   d3d12_destroy_texture,
   d3d12_supports_format,
   d3d12_begin_pixels,
   d3d12_end_pixels
};

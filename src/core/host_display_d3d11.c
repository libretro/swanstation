#include "host_display.h"

#include <stdlib.h>
#include <string.h>

#include "common/d3d11/context.h"
#include "common/d3d_common/embedded_shaders.h"
#include "common/log.h"
#include "host_interface.h"

#include <libretro_d3d11.h>

static const char s_channel[] = "GPU_HW_D3D11";

#define FRAME_FORMAT DXGI_FORMAT_R8G8B8A8_UNORM

/* What is drawn: the picture, and the crosshair over it */
#define NUM_LAYERS 2u

typedef struct d3d11_display
{
   host_display_t           base;
   ID3D11VertexShader      *vertex_shader;
   ID3D11PixelShader       *pixel_shader;
   ID3D11RasterizerState   *raster_state;
   ID3D11DepthStencilState *depth_state;
   ID3D11BlendState        *blend_states[NUM_LAYERS];
   ID3D11SamplerState      *samplers[NUM_LAYERS];
   ID3D11Buffer            *uniforms; /* the part of the texture that is shown */

   d3d11_texture_t          frame;    /* what the frontend shows */
   d3d11_texture_t          pixels_texture;
} d3d11_display_t;

typedef struct d3d11_display_texture
{
   host_display_texture_t base;
   d3d11_texture_t        texture;
} d3d11_display_texture_t;

/* Context */

bool host_display_d3d11_request_context(struct retro_hw_render_callback *callback)
{
   callback->context_type  = RETRO_HW_CONTEXT_D3D11;
   callback->version_major = 11;
   callback->version_minor = 0;
   return g_retro_environment_callback(RETRO_ENVIRONMENT_SET_HW_RENDER, callback);
}

static const struct retro_hw_render_interface_d3d11 *find_interface(void)
{
   const struct retro_hw_render_interface       *iface = NULL;
   const struct retro_hw_render_interface_d3d11 *d3d11;

   if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to get HW render interface");
      return NULL;
   }
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_D3D11 ||
         iface->interface_version != RETRO_HW_RENDER_INTERFACE_D3D11_VERSION)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unexpected HW interface - type %u version %u",
            (unsigned)iface->interface_type, iface->interface_version);
      return NULL;
   }
   d3d11 = (const struct retro_hw_render_interface_d3d11*)iface;
   if (!d3d11->device || !d3d11->context)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The frontend has no device or context");
      return NULL;
   }
   return d3d11;
}

/* What it needs to draw */

static bool create_resources(d3d11_display_t *display)
{
   ID3D11Device            *device = g_d3d11.device;
   D3D11_RASTERIZER_DESC    raster;
   D3D11_DEPTH_STENCIL_DESC depth;
   D3D11_BLEND_DESC         blend;
   D3D11_SAMPLER_DESC       sampler;
   unsigned                 i;

   memset(&raster, 0, sizeof(raster));
   memset(&depth, 0, sizeof(depth));
   memset(&blend, 0, sizeof(blend));
   memset(&sampler, 0, sizeof(sampler));
   raster.FillMode        = D3D11_FILL_SOLID;
   raster.CullMode        = D3D11_CULL_NONE;
   raster.DepthClipEnable = TRUE;
   depth.DepthWriteMask   = D3D11_DEPTH_WRITE_MASK_ZERO;
   depth.DepthFunc        = D3D11_COMPARISON_ALWAYS;
   if (     !d3d11_check(ID3D11Device_CreateVertexShader(device, g_d3d_screen_vertex_shader.code,
                  g_d3d_screen_vertex_shader.size, NULL, &display->vertex_shader), "CreateVertexShader")
         || !d3d11_check(ID3D11Device_CreatePixelShader(device, g_d3d_copy_shader.code, g_d3d_copy_shader.size, NULL,
                  &display->pixel_shader), "CreatePixelShader")
         || !d3d11_check(ID3D11Device_CreateRasterizerState(device, &raster, &display->raster_state),
                  "CreateRasterizerState")
         || !d3d11_check(ID3D11Device_CreateDepthStencilState(device, &depth, &display->depth_state),
                  "CreateDepthStencilState")
         || !(display->uniforms = d3d11_uniforms_create(4u * (uint32_t)sizeof(float))))
      return false;

   /* The frame's alpha stays what it is cleared to. */
   blend.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
   blend.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
   blend.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
   blend.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
   blend.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ZERO;
   blend.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
   blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
      D3D11_COLOR_WRITE_ENABLE_BLUE;
   sampler.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
   sampler.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
   sampler.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
   sampler.MaxAnisotropy  = 1;
   sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
   sampler.MaxLOD         = D3D11_FLOAT32_MAX;
   for (i = 0; i < NUM_LAYERS; i++)
   {
      blend.RenderTarget[0].BlendEnable = (i > 0);
      sampler.Filter                    = (i > 0) ? D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT
         : D3D11_FILTER_MIN_MAG_MIP_POINT;
      if (     !d3d11_check(ID3D11Device_CreateBlendState(device, &blend, &display->blend_states[i]),
                     "CreateBlendState")
            || !d3d11_check(ID3D11Device_CreateSamplerState(device, &sampler, &display->samplers[i]),
                     "CreateSamplerState"))
         return false;
   }
   return true;
}

static void d3d11_suspend(host_display_t *base)
{
   d3d11_display_t *display = (d3d11_display_t*)base;
   unsigned         i;

   d3d11_texture_destroy(&display->frame);
   d3d11_texture_destroy(&display->pixels_texture);
   for (i = 0; i < NUM_LAYERS; i++)
   {
      D3D11_RELEASE(display->blend_states[i]);
      D3D11_RELEASE(display->samplers[i]);
   }
   D3D11_RELEASE(display->uniforms);
   D3D11_RELEASE(display->depth_state);
   D3D11_RELEASE(display->raster_state);
   D3D11_RELEASE(display->pixel_shader);
   D3D11_RELEASE(display->vertex_shader);
}

static void d3d11_destroy(host_display_t *base)
{
   d3d11_suspend(base);
   D3D11_RELEASE(g_d3d11.context);
   D3D11_RELEASE(g_d3d11.device);
   free(base);
}

static host_display_t *d3d11_create(struct retro_hw_render_callback *callback, const char *shader_cache)
{
   const struct retro_hw_render_interface_d3d11 *iface = find_interface();
   d3d11_display_t                              *display;

   (void)callback;
   (void)shader_cache;
   if (!iface || !(display = (d3d11_display_t*)calloc(1, sizeof(*display))))
      return NULL;
   g_d3d11.device  = iface->device;
   g_d3d11.context = iface->context;
   ID3D11Device_AddRef(g_d3d11.device);
   ID3D11DeviceContext_AddRef(g_d3d11.context);
   if (create_resources(display))
      return &display->base;
   d3d11_destroy(&display->base);
   return NULL;
}

static bool d3d11_resume(host_display_t *base, struct retro_hw_render_callback *callback)
{
   const struct retro_hw_render_interface_d3d11 *iface = find_interface();

   (void)callback;
   if (!iface)
      return false;
   if (iface->device != g_d3d11.device || iface->context != g_d3d11.context)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The frontend has another device or context than before");
      return false;
   }
   return create_resources((d3d11_display_t*)base);
}

/* Textures */

static host_display_texture_t *d3d11_create_texture(host_display_t *base, uint32_t size, uint32_t samples,
      const uint32_t *pixels)
{
   const uint32_t           width   = HOST_SIZE_WIDTH(size);
   d3d11_display_texture_t *texture = (d3d11_display_texture_t*)calloc(1, sizeof(*texture));

   if (!texture)
      return NULL;
   if (!d3d11_texture_create(&texture->texture, width, HOST_SIZE_HEIGHT(size), 1, samples, FRAME_FORMAT,
            D3D11_BIND_SHADER_RESOURCE, pixels, width * (uint32_t)sizeof(uint32_t), false))
   {
      free(texture);
      return NULL;
   }
   texture->base.driver  = base->driver;
   texture->base.handle  = &texture->texture;
   texture->base.size    = size;
   texture->base.samples = samples;
   return &texture->base;
}

static void d3d11_destroy_texture(host_display_texture_t *base)
{
   d3d11_texture_destroy(&((d3d11_display_texture_t*)base)->texture);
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

static bool d3d11_supports_format(const host_display_t *base, host_pixel_format_t format)
{
   const UINT needed  = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
   UINT       support = 0;

   (void)base;
   return format != HOST_PIXEL_FORMAT_UNKNOWN &&
      SUCCEEDED(ID3D11Device_CheckFormatSupport(g_d3d11.device, s_pixel_formats[format], &support)) &&
      (support & needed) == needed;
}

static bool d3d11_begin_pixels(host_display_t *base, host_pixel_format_t format, uint32_t size, void **pixels,
      uint32_t *pitch)
{
   d3d11_texture_t         *texture = &((d3d11_display_t*)base)->pixels_texture;
   const uint32_t           width   = HOST_SIZE_WIDTH(size);
   const uint32_t           height  = HOST_SIZE_HEIGHT(size);
   D3D11_MAPPED_SUBRESOURCE map;

   host_display_clear_texture(base);
   if ((texture->width < width || texture->height < height || texture->format != s_pixel_formats[format]) &&
         !d3d11_texture_create(texture, width, height, 1, 1, s_pixel_formats[format], D3D11_BIND_SHADER_RESOURCE,
            NULL, 0, true))
      return false;
   if (!d3d11_check(ID3D11DeviceContext_Map(g_d3d11.context, D3D11_TEXTURE_RESOURCE(texture), 0,
               D3D11_MAP_WRITE_DISCARD, 0, &map), "Map"))
      return false;

   *pixels              = map.pData;
   *pitch               = map.RowPitch;
   base->texture        = texture;
   base->texture_format = format;
   base->texture_size   = HOST_SIZE(texture->width, texture->height);
   base->view_x         = 0;
   base->view_y         = 0;
   base->view_width     = (int32_t)width;
   base->view_height    = (int32_t)height;
   return true;
}

static void d3d11_end_pixels(host_display_t *base)
{
   ID3D11DeviceContext_Unmap(g_d3d11.context,
         D3D11_TEXTURE_RESOURCE(&((d3d11_display_t*)base)->pixels_texture), 0);
}

/* The picture */

/* source: where in the texture it is, as left, top, width and height from 0 to 1 */
static void draw_layer(d3d11_display_t *display, unsigned layer, const d3d11_texture_t *texture,
      const float source[4])
{
   ID3D11DeviceContext *context = g_d3d11.context;

   d3d11_uniforms_update(display->uniforms, source, 4u * (uint32_t)sizeof(float));
   ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &texture->srv);
   ID3D11DeviceContext_PSSetSamplers(context, 0, 1, &display->samplers[layer]);
   ID3D11DeviceContext_OMSetBlendState(context, display->blend_states[layer], NULL, 0xFFFFFFFFu);
   ID3D11DeviceContext_Draw(context, 3, 0);
}

static void d3d11_render(host_display_t *base)
{
   static const float        whole[4]       = { 0.0f, 0.0f, 1.0f, 1.0f };
   static const float        black[4]       = { 0.0f, 0.0f, 0.0f, 1.0f };
   ID3D11ShaderResourceView *no_view        = NULL;
   d3d11_display_t          *display        = (d3d11_display_t*)base;
   ID3D11DeviceContext      *context        = g_d3d11.context;
   d3d11_texture_t          *frame          = &display->frame;
   const uint32_t            scale          = HOST_RESOLUTION_SCALE();
   const uint32_t            width          = HOST_SIZE_WIDTH(base->size) * scale;
   const uint32_t            height         = HOST_SIZE_HEIGHT(base->size) * scale;
   const float               texture_width  = (float)HOST_SIZE_WIDTH(base->texture_size);
   const float               texture_height = (float)HOST_SIZE_HEIGHT(base->texture_size);
   float                     source[4];
   int32_t                   rect[4];

   if (g_retro_skip_video_this_frame)
      return;
   /* Without a picture, the frontend shows the last one again. */
   if (     !base->texture || width == 0 || height == 0
         || ((frame->width != width || frame->height != height)
            && !d3d11_texture_create(frame, width, height, 1, 1, FRAME_FORMAT,
               D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, NULL, 0, false)))
   {
      g_retro_video_refresh_callback(NULL, 0, 0, 0);
      return;
   }

   /* The frontend may have left the last frame bound. */
   ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &no_view);
   ID3D11DeviceContext_OMSetRenderTargets(context, 1, &frame->rtv, NULL);
   ID3D11DeviceContext_ClearRenderTargetView(context, frame->rtv, black);
   ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   ID3D11DeviceContext_VSSetShader(context, display->vertex_shader, NULL, 0);
   ID3D11DeviceContext_PSSetShader(context, display->pixel_shader, NULL, 0);
   ID3D11DeviceContext_PSSetConstantBuffers(context, 0, 1, &display->uniforms);
   ID3D11DeviceContext_RSSetState(context, display->raster_state);
   ID3D11DeviceContext_OMSetDepthStencilState(context, display->depth_state, 0);

   source[0] = (float)base->view_x / texture_width;
   source[1] = (float)base->view_y / texture_height;
   source[2] = (float)base->view_width / texture_width;
   source[3] = (float)base->view_height / texture_height;
   d3d11_set_viewport((int32_t)(HOST_SIZE_WIDTH(base->active_start) * scale),
         (int32_t)(HOST_SIZE_HEIGHT(base->active_start) * scale), HOST_SIZE_WIDTH(base->active_size) * scale,
         HOST_SIZE_HEIGHT(base->active_size) * scale, 1.0f);
   draw_layer(display, 0, (const d3d11_texture_t*)base->texture, source);

   if (host_display_crosshair_rect(base, HOST_SIZE(width, height), rect))
   {
      d3d11_set_viewport(rect[0], rect[1], (uint32_t)rect[2], (uint32_t)rect[3], 1.0f);
      draw_layer(display, 1, (const d3d11_texture_t*)base->crosshair->handle, whole);
   }

   /* The frame is what the first slot has. */
   ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
   ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &frame->srv);
   g_retro_video_refresh_callback(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}

const host_display_driver_t g_host_display_d3d11 =
{
   GPU_RENDERER_HARDWARE_D3D11,
   d3d11_create,
   d3d11_destroy,
   d3d11_suspend,
   d3d11_resume,
   d3d11_render,
   d3d11_create_texture,
   d3d11_destroy_texture,
   d3d11_supports_format,
   d3d11_begin_pixels,
   d3d11_end_pixels
};

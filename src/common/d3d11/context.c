#include "context.h"

#include <stdlib.h>
#include <string.h>

#include "common/log.h"

static const char s_channel[] = "D3D11";

d3d11_context_t g_d3d11;

void d3d11_log_failure(HRESULT result, const char *what)
{
   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "%s failed: 0x%08X", what, (unsigned)result);
}

/* Textures */

bool d3d11_texture_create(d3d11_texture_t *texture, uint32_t width, uint32_t height, uint32_t levels,
      uint32_t samples, DXGI_FORMAT format, UINT bind_flags, const void *pixels, uint32_t pitch, bool dynamic)
{
   D3D11_TEXTURE2D_DESC   desc;
   D3D11_SUBRESOURCE_DATA data;
   d3d11_texture_t        made;
   ID3D11Resource        *resource;

   memset(&made, 0, sizeof(made));
   made.width              = width;
   made.height             = height;
   made.levels             = levels;
   made.samples            = samples;
   made.format             = format;
   desc.Width              = width;
   desc.Height             = height;
   desc.MipLevels          = levels;
   desc.ArraySize          = 1;
   desc.Format             = format;
   desc.SampleDesc.Count   = samples;
   desc.SampleDesc.Quality = 0;
   desc.Usage              = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
   desc.BindFlags          = bind_flags;
   desc.CPUAccessFlags     = dynamic ? D3D11_CPU_ACCESS_WRITE : 0;
   desc.MiscFlags          = 0;
   data.pSysMem            = pixels;
   data.SysMemPitch        = pitch;
   data.SysMemSlicePitch   = 0;
   if (!d3d11_check(ID3D11Device_CreateTexture2D(g_d3d11.device, &desc, pixels ? &data : NULL, &made.texture),
            "CreateTexture2D"))
      return false;

   resource = D3D11_TEXTURE_RESOURCE(&made);
   if (     ((bind_flags & D3D11_BIND_SHADER_RESOURCE) && !d3d11_check(
               ID3D11Device_CreateShaderResourceView(g_d3d11.device, resource, NULL, &made.srv),
               "CreateShaderResourceView"))
         || ((bind_flags & D3D11_BIND_RENDER_TARGET) && !d3d11_check(
               ID3D11Device_CreateRenderTargetView(g_d3d11.device, resource, NULL, &made.rtv),
               "CreateRenderTargetView"))
         || ((bind_flags & D3D11_BIND_DEPTH_STENCIL) && !d3d11_check(
               ID3D11Device_CreateDepthStencilView(g_d3d11.device, resource, NULL, &made.dsv),
               "CreateDepthStencilView")))
   {
      d3d11_texture_destroy(&made);
      return false;
   }
   d3d11_texture_destroy(texture);
   *texture = made;
   return true;
}

void d3d11_texture_destroy(d3d11_texture_t *texture)
{
   D3D11_RELEASE(texture->dsv);
   D3D11_RELEASE(texture->rtv);
   D3D11_RELEASE(texture->srv);
   D3D11_RELEASE(texture->texture);
   memset(texture, 0, sizeof(*texture));
}

bool d3d11_texture_update(d3d11_texture_t *texture, const void *pixels, uint32_t pitch)
{
   ID3D11Resource          *resource = D3D11_TEXTURE_RESOURCE(texture);
   const uint8_t           *from     = (const uint8_t*)pixels;
   D3D11_MAPPED_SUBRESOURCE map;
   uint8_t                 *to;
   uint32_t                 i;

   if (!d3d11_check(ID3D11DeviceContext_Map(g_d3d11.context, resource, 0, D3D11_MAP_WRITE_DISCARD, 0, &map), "Map"))
      return false;
   to = (uint8_t*)map.pData;
   for (i = 0; i < texture->height; i++, from += pitch, to += map.RowPitch)
      memcpy(to, from, pitch);
   ID3D11DeviceContext_Unmap(g_d3d11.context, resource, 0);
   return true;
}

/* Buffers */

static ID3D11Buffer *create_buffer(uint32_t size, UINT bind_flags)
{
   ID3D11Buffer     *buffer = NULL;
   D3D11_BUFFER_DESC desc;

   desc.ByteWidth           = size;
   desc.Usage               = D3D11_USAGE_DYNAMIC;
   desc.BindFlags           = bind_flags;
   desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
   desc.MiscFlags           = 0;
   desc.StructureByteStride = 0;
   return d3d11_check(ID3D11Device_CreateBuffer(g_d3d11.device, &desc, NULL, &buffer), "CreateBuffer") ? buffer : NULL;
}

bool d3d11_stream_create(d3d11_stream_t *stream, uint32_t size, UINT bind_flags)
{
   memset(stream, 0, sizeof(*stream));
   if (!(stream->buffer = create_buffer(size, bind_flags)))
      return false;
   stream->size         = size;
   stream->no_overwrite = true;
   if (bind_flags & D3D11_BIND_SHADER_RESOURCE)
   {
      /* This came with Windows 8. */
      D3D11_FEATURE_DATA_D3D11_OPTIONS options;
      memset(&options, 0, sizeof(options));
      stream->no_overwrite = SUCCEEDED(ID3D11Device_CheckFeatureSupport(g_d3d11.device, D3D11_FEATURE_D3D11_OPTIONS,
               &options, sizeof(options))) && options.MapNoOverwriteOnDynamicBufferSRV;
      if (!stream->no_overwrite)
         Log_Write(s_channel, s_channel, LOGLEVEL_WARNING, "A buffer cannot be written to while it is in use, which "
               "may make it slower; a newer driver or Windows may help");
   }
   return true;
}

void d3d11_stream_destroy(d3d11_stream_t *stream)
{
   D3D11_RELEASE(stream->buffer);
   free(stream->spare);
   memset(stream, 0, sizeof(*stream));
}

uint8_t *d3d11_stream_map(d3d11_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space)
{
   ID3D11Resource          *buffer   = (ID3D11Resource*)stream->buffer;
   uint32_t                 position = ((stream->position + alignment - 1u) / alignment) * alignment;
   D3D11_MAPPED_SUBRESOURCE map;
   HRESULT                  result   = E_FAIL;

   if (size > stream->size)
      return NULL;
   /* A deferred context cannot do this one when it did not have the other before. */
   if (stream->no_overwrite && position > 0 && position < stream->size && stream->size - position >= size)
      result = ID3D11DeviceContext_Map(g_d3d11.context, buffer, 0, D3D11_MAP_WRITE_NO_OVERWRITE, 0, &map);
   if (FAILED(result))
   {
      position = 0;
      result   = ID3D11DeviceContext_Map(g_d3d11.context, buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &map);
   }
   stream->position = position;
   *space           = stream->size - position;
   if (SUCCEEDED(result))
      return (uint8_t*)map.pData + position;

   /* Nothing comes of what is drawn with it, but it can be written to. */
   if (!stream->spare)
   {
      d3d11_log_failure(result, "Map");
      stream->spare = (uint8_t*)malloc(stream->size);
   }
   return stream->spare;
}

void d3d11_stream_unmap(d3d11_stream_t *stream, uint32_t used)
{
   ID3D11DeviceContext_Unmap(g_d3d11.context, (ID3D11Resource*)stream->buffer, 0);
   stream->position += used;
}

ID3D11Buffer *d3d11_uniforms_create(uint32_t size)
{
   return create_buffer(size, D3D11_BIND_CONSTANT_BUFFER);
}

void d3d11_uniforms_update(ID3D11Buffer *buffer, const void *data, uint32_t size)
{
   ID3D11Resource          *resource = (ID3D11Resource*)buffer;
   D3D11_MAPPED_SUBRESOURCE map;

   if (FAILED(ID3D11DeviceContext_Map(g_d3d11.context, resource, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
      return;
   memcpy(map.pData, data, size);
   ID3D11DeviceContext_Unmap(g_d3d11.context, resource, 0);
}

/* State */

void d3d11_set_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
   D3D11_RECT rect;
   rect.left   = (LONG)x;
   rect.top    = (LONG)y;
   rect.right  = (LONG)(x + width);
   rect.bottom = (LONG)(y + height);
   ID3D11DeviceContext_RSSetScissorRects(g_d3d11.context, 1, &rect);
}

void d3d11_set_viewport(int32_t x, int32_t y, uint32_t width, uint32_t height, float max_depth)
{
   D3D11_VIEWPORT viewport;
   viewport.TopLeftX = (float)x;
   viewport.TopLeftY = (float)y;
   viewport.Width    = (float)width;
   viewport.Height   = (float)height;
   viewport.MinDepth = 0.0f;
   viewport.MaxDepth = max_depth;
   ID3D11DeviceContext_RSSetViewports(g_d3d11.context, 1, &viewport);
}

void d3d11_set_viewport_and_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
   d3d11_set_viewport((int32_t)x, (int32_t)y, width, height, 1.0f);
   d3d11_set_scissor(x, y, width, height);
}

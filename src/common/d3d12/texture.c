#include "texture.h"

#include <string.h>

void d3d12_texture_view(const d3d12_texture_t *texture, uint32_t first_level, uint32_t levels,
      const d3d12_descriptor_t *descriptor)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC desc;

   memset(&desc, 0, sizeof(desc));
   desc.Format                  = texture->format;
   desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   if (texture->samples > 1)
      desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
   else
   {
      desc.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE2D;
      desc.Texture2D.MostDetailedMip = first_level;
      desc.Texture2D.MipLevels       = levels;
   }
   ID3D12Device_CreateShaderResourceView(g_d3d12.device, texture->resource, &desc, descriptor->cpu);
}

void d3d12_texture_target_view(const d3d12_texture_t *texture, uint32_t level, const d3d12_descriptor_t *descriptor)
{
   if (texture->usage & D3D12_TEXTURE_DEPTH_TARGET)
   {
      D3D12_DEPTH_STENCIL_VIEW_DESC desc;
      memset(&desc, 0, sizeof(desc));
      desc.Format        = texture->format;
      desc.ViewDimension = (texture->samples > 1) ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
      ID3D12Device_CreateDepthStencilView(g_d3d12.device, texture->resource, &desc, descriptor->cpu);
   }
   else
   {
      D3D12_RENDER_TARGET_VIEW_DESC desc;
      memset(&desc, 0, sizeof(desc));
      desc.Format        = texture->format;
      desc.ViewDimension = (texture->samples > 1) ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
      if (texture->samples == 1)
         desc.Texture2D.MipSlice = level;
      ID3D12Device_CreateRenderTargetView(g_d3d12.device, texture->resource, &desc, descriptor->cpu);
   }
}

bool d3d12_texture_create(d3d12_texture_t *texture, uint32_t width, uint32_t height, uint32_t levels,
      uint32_t samples, DXGI_FORMAT format, uint32_t usage)
{
   const bool          is_depth  = (usage & D3D12_TEXTURE_DEPTH_TARGET) != 0;
   const bool          is_target = (usage & (D3D12_TEXTURE_COLOR_TARGET | D3D12_TEXTURE_DEPTH_TARGET)) != 0;
   d3d12_texture_t     made;
   D3D12_RESOURCE_DESC desc;
   D3D12_CLEAR_VALUE   clear;

   memset(&made, 0, sizeof(made));
   memset(&desc, 0, sizeof(desc));
   memset(&clear, 0, sizeof(clear));
   made.width            = width;
   made.height           = height;
   made.levels           = levels;
   made.samples          = samples;
   made.usage            = usage;
   made.format           = format;
   made.state            = is_depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE
      : (is_target ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COPY_DEST);
   desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
   desc.Width            = width;
   desc.Height           = height;
   desc.DepthOrArraySize = 1;
   desc.MipLevels        = (UINT16)levels;
   desc.Format           = format;
   desc.SampleDesc.Count = samples;
   desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
   /* One with several samples has to be a target, whatever it is for. */
   if (is_depth)
      desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
   else if (is_target || samples > 1)
      desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   if (is_depth && !(usage & D3D12_TEXTURE_SAMPLED))
      desc.Flags = (D3D12_RESOURCE_FLAGS)(desc.Flags | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
   clear.Format = format;
   if (!is_depth && (usage & D3D12_TEXTURE_OPAQUE))
      clear.Color[3] = 1.0f;

   if (!(made.resource = d3d12_resource_create(D3D12_HEAP_TYPE_DEFAULT, &desc, made.state,
               is_target ? &clear : NULL)))
      return false;
   if (     ((usage & D3D12_TEXTURE_SAMPLED) && !d3d12_descriptor_allocate(D3D12_HEAP_SRV, &made.srv))
         || (is_target && !d3d12_descriptor_allocate(is_depth ? D3D12_HEAP_DSV : D3D12_HEAP_RTV, &made.target)))
   {
      d3d12_texture_destroy(&made, false);
      return false;
   }
   if (usage & D3D12_TEXTURE_SAMPLED)
      d3d12_texture_view(&made, 0, levels, &made.srv);
   if (is_target)
      d3d12_texture_target_view(&made, 0, &made.target);
   d3d12_texture_destroy(texture, true);
   *texture = made;
   return true;
}

void d3d12_texture_destroy(d3d12_texture_t *texture, bool in_use)
{
   d3d12_garbage_t garbage;

   if (texture->resource)
   {
      memset(&garbage, 0, sizeof(garbage));
      garbage.object                      = (IUnknown*)texture->resource;
      garbage.descriptors[D3D12_HEAP_SRV] = texture->srv;
      garbage.descriptors[(texture->usage & D3D12_TEXTURE_DEPTH_TARGET) ? D3D12_HEAP_DSV : D3D12_HEAP_RTV] =
         texture->target;
      if (in_use)
         d3d12_destroy_later(&garbage);
      else
         d3d12_destroy_now(&garbage);
   }
   memset(texture, 0, sizeof(*texture));
}

void d3d12_texture_transition(d3d12_texture_t *texture, D3D12_RESOURCE_STATES state)
{
   if (texture->state == state)
      return;
   d3d12_barrier(texture->resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, texture->state, state);
   texture->state = state;
}

/* Copies */

static void texture_location(D3D12_TEXTURE_COPY_LOCATION *location, const d3d12_texture_t *texture)
{
   memset(location, 0, sizeof(*location));
   location->pResource        = texture->resource;
   location->Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   location->SubresourceIndex = 0;
}

static void buffer_location(D3D12_TEXTURE_COPY_LOCATION *location, ID3D12Resource *buffer, uint32_t offset,
      DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t pitch)
{
   memset(location, 0, sizeof(*location));
   location->pResource                          = buffer;
   location->Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   location->PlacedFootprint.Offset             = offset;
   location->PlacedFootprint.Footprint.Format   = format;
   location->PlacedFootprint.Footprint.Width    = width;
   location->PlacedFootprint.Footprint.Height   = height;
   location->PlacedFootprint.Footprint.Depth    = 1;
   location->PlacedFootprint.Footprint.RowPitch = pitch;
}

static void copy(const D3D12_TEXTURE_COPY_LOCATION *from, uint32_t from_x, uint32_t from_y,
      const D3D12_TEXTURE_COPY_LOCATION *to, uint32_t to_x, uint32_t to_y, uint32_t width, uint32_t height)
{
   D3D12_BOX box;

   box.left   = from_x;
   box.top    = from_y;
   box.front  = 0;
   box.right  = from_x + width;
   box.bottom = from_y + height;
   box.back   = 1;
   ID3D12GraphicsCommandList_CopyTextureRegion(g_d3d12.commands, to, to_x, to_y, 0, from, &box);
}

void d3d12_texture_copy(const d3d12_texture_t *from, uint32_t from_x, uint32_t from_y, const d3d12_texture_t *to,
      uint32_t to_x, uint32_t to_y, uint32_t width, uint32_t height)
{
   D3D12_TEXTURE_COPY_LOCATION from_location, to_location;

   texture_location(&from_location, from);
   texture_location(&to_location, to);
   copy(&from_location, from_x, from_y, &to_location, to_x, to_y, width, height);
}

void d3d12_texture_upload(d3d12_texture_t *texture, ID3D12Resource *buffer, uint32_t offset, uint32_t width,
      uint32_t height, uint32_t pitch)
{
   D3D12_TEXTURE_COPY_LOCATION from, to;

   d3d12_texture_transition(texture, D3D12_RESOURCE_STATE_COPY_DEST);
   buffer_location(&from, buffer, offset, texture->format, width, height, pitch);
   texture_location(&to, texture);
   copy(&from, 0, 0, &to, 0, 0, width, height);
}

void d3d12_texture_download(d3d12_texture_t *texture, ID3D12Resource *buffer, uint32_t width, uint32_t height,
      uint32_t pitch)
{
   D3D12_TEXTURE_COPY_LOCATION from, to;

   d3d12_texture_transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE);
   texture_location(&from, texture);
   buffer_location(&to, buffer, 0, texture->format, width, height, pitch);
   copy(&from, 0, 0, &to, 0, 0, width, height);
}

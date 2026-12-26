#ifndef D3D_HOST_H
#define D3D_HOST_H

/* The Direct3D side of gl_run.c, in a build of it for Windows, which Wine
 * runs as well: a device of the version the core asks for, and what it needs
 * to look at its frames. D3D_LOCAL has the device be WARP. */
#define COBJMACROS
#define HAVE_D3D11
#define HAVE_D3D12
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include "libretro_d3d11.h"
#include "libretro_d3d12.h"

/* Not in every set of headers as something to link with */
static const GUID d3h_iid_device    = { 0x189819f1, 0x1db6, 0x4b57, { 0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7 } };
static const GUID d3h_iid_queue     = { 0x0ec870a6, 0x5d7e, 0x4c22, { 0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed } };
static const GUID d3h_iid_allocator = { 0x6102dee4, 0xaf59, 0x4b09, { 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24 } };
static const GUID d3h_iid_list      = { 0x5b160d0f, 0xac1b, 0x4185, { 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55 } };
static const GUID d3h_iid_fence     = { 0x0a753dcf, 0xc4d8, 0x4b91, { 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76 } };
static const GUID d3h_iid_resource  = { 0x696442be, 0xa72e, 0x4059, { 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad } };
static const GUID d3h_iid_texture11 = { 0x6f15aaf2, 0xd208, 0x4e89, { 0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c } };

static struct retro_hw_render_interface_d3d11 d3h_interface11;
static struct retro_hw_render_interface_d3d12 d3h_interface12;
static ID3D11Device                          *d3h_device11;
static ID3D11DeviceContext                   *d3h_context11;
static ID3D11Texture2D                       *d3h_frame11;
static ID3D12Device                          *d3h_device12;
static ID3D12CommandQueue                    *d3h_queue12;
static ID3D12Resource                        *d3h_frame12;

static void d3h_set_texture(void *handle, ID3D12Resource *texture, DXGI_FORMAT format)
{
   (void)handle;
   (void)format;
   if (texture)
      ID3D12Resource_AddRef(texture);
   if (d3h_frame12)
      ID3D12Resource_Release(d3h_frame12);
   d3h_frame12 = texture;
}

static int d3h_make_context(int version)
{
   D3D12_COMMAND_QUEUE_DESC queue;

   if (version == 11)
   {
      const D3D_DRIVER_TYPE type = getenv("D3D_LOCAL") ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
      D3D_FEATURE_LEVEL     level;
      if (!d3h_device11 && FAILED(D3D11CreateDevice(NULL, type, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d3h_device11,
                  &level, &d3h_context11)))
         return 0;
      d3h_interface11.interface_type    = RETRO_HW_RENDER_INTERFACE_D3D11;
      d3h_interface11.interface_version = RETRO_HW_RENDER_INTERFACE_D3D11_VERSION;
      d3h_interface11.device            = d3h_device11;
      d3h_interface11.context           = d3h_context11;
      d3h_interface11.featureLevel      = level;
      return 1;
   }

   memset(&queue, 0, sizeof(queue));
   if (!d3h_device12 && (FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &d3h_iid_device,
                     (void**)&d3h_device12)) ||
            FAILED(ID3D12Device_CreateCommandQueue(d3h_device12, &queue, &d3h_iid_queue, (void**)&d3h_queue12))))
      return 0;
   d3h_interface12.interface_type    = RETRO_HW_RENDER_INTERFACE_D3D12;
   d3h_interface12.interface_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION;
   d3h_interface12.device            = d3h_device12;
   d3h_interface12.queue             = d3h_queue12;
   d3h_interface12.required_state    = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   d3h_interface12.set_texture       = d3h_set_texture;
   return 1;
}

/* When the core hands over a frame: with Direct3D 11 it is what the first pixel shader slot has. */
static void d3h_take_frame(void)
{
   ID3D11ShaderResourceView *view     = NULL;
   ID3D11Resource           *resource = NULL;

   if (!d3h_context11)
      return;
   ID3D11DeviceContext_PSGetShaderResources(d3h_context11, 0, 1, &view);
   if (!view)
      return;
   ID3D11ShaderResourceView_GetResource(view, &resource);
   if (d3h_frame11)
      ID3D11Texture2D_Release(d3h_frame11);
   d3h_frame11 = NULL;
   ID3D11Resource_QueryInterface(resource, &d3h_iid_texture11, (void**)&d3h_frame11);
   ID3D11Resource_Release(resource);
   ID3D11ShaderResourceView_Release(view);
}

/* With the lowest line first, as OpenGL has it */
static void d3h_flip(const unsigned char *from, unsigned pitch, unsigned width, unsigned height, unsigned char *to)
{
   unsigned y;
   for (y = 0; y < height; y++)
      memcpy(to + (size_t)y * width * 4, from + (size_t)(height - 1 - y) * pitch, (size_t)width * 4);
}

static void d3h_read_picture11(unsigned width, unsigned height, unsigned char *pixels)
{
   D3D11_TEXTURE2D_DESC     desc;
   D3D11_MAPPED_SUBRESOURCE map;
   ID3D11Texture2D         *staging = NULL;

   if (!d3h_frame11)
      return;
   ID3D11Texture2D_GetDesc(d3h_frame11, &desc);
   desc.Usage          = D3D11_USAGE_STAGING;
   desc.BindFlags      = 0;
   desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   if (FAILED(ID3D11Device_CreateTexture2D(d3h_device11, &desc, NULL, &staging)))
      return;
   ID3D11DeviceContext_CopyResource(d3h_context11, (ID3D11Resource*)staging, (ID3D11Resource*)d3h_frame11);
   if (SUCCEEDED(ID3D11DeviceContext_Map(d3h_context11, (ID3D11Resource*)staging, 0, D3D11_MAP_READ, 0, &map)))
   {
      d3h_flip((const unsigned char*)map.pData, map.RowPitch, width, height, pixels);
      ID3D11DeviceContext_Unmap(d3h_context11, (ID3D11Resource*)staging, 0);
   }
   ID3D11Texture2D_Release(staging);
}

static void d3h_barrier(ID3D12GraphicsCommandList *list, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
   D3D12_RESOURCE_BARRIER barrier;
   memset(&barrier, 0, sizeof(barrier));
   barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Transition.pResource   = d3h_frame12;
   barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   barrier.Transition.StateBefore = from;
   barrier.Transition.StateAfter  = to;
   ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
}

static void d3h_read_picture12(unsigned width, unsigned height, unsigned char *pixels)
{
   const unsigned              pitch = (width * 4u + 255u) & ~255u;
   D3D12_HEAP_PROPERTIES       heap;
   D3D12_RESOURCE_DESC         desc;
   D3D12_TEXTURE_COPY_LOCATION from, to;
   ID3D12CommandAllocator     *allocator = NULL;
   ID3D12GraphicsCommandList  *list      = NULL;
   ID3D12CommandList          *lists[1];
   ID3D12Resource             *buffer    = NULL;
   ID3D12Fence                *fence     = NULL;
   HANDLE                      event;
   void                       *map       = NULL;

   if (!d3h_frame12)
      return;
   memset(&heap, 0, sizeof(heap));
   memset(&desc, 0, sizeof(desc));
   memset(&from, 0, sizeof(from));
   memset(&to, 0, sizeof(to));
   heap.Type             = D3D12_HEAP_TYPE_READBACK;
   desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
   desc.Width            = (UINT64)pitch * height;
   desc.Height           = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels        = 1;
   desc.SampleDesc.Count = 1;
   desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   if (     FAILED(ID3D12Device_CreateCommittedResource(d3h_device12, &heap, D3D12_HEAP_FLAG_NONE, &desc,
               D3D12_RESOURCE_STATE_COPY_DEST, NULL, &d3h_iid_resource, (void**)&buffer))
         || FAILED(ID3D12Device_CreateCommandAllocator(d3h_device12, D3D12_COMMAND_LIST_TYPE_DIRECT,
               &d3h_iid_allocator, (void**)&allocator))
         || FAILED(ID3D12Device_CreateCommandList(d3h_device12, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL,
               &d3h_iid_list, (void**)&list))
         || FAILED(ID3D12Device_CreateFence(d3h_device12, 0, D3D12_FENCE_FLAG_NONE, &d3h_iid_fence, (void**)&fence)))
      return;
   from.pResource                          = d3h_frame12;
   from.Type                               = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   to.pResource                            = buffer;
   to.Type                                 = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   to.PlacedFootprint.Footprint.Format     = DXGI_FORMAT_R8G8B8A8_UNORM;
   to.PlacedFootprint.Footprint.Width      = width;
   to.PlacedFootprint.Footprint.Height     = height;
   to.PlacedFootprint.Footprint.Depth      = 1;
   to.PlacedFootprint.Footprint.RowPitch   = pitch;
   d3h_barrier(list, d3h_interface12.required_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
   ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &from, NULL);
   d3h_barrier(list, D3D12_RESOURCE_STATE_COPY_SOURCE, d3h_interface12.required_state);
   ID3D12GraphicsCommandList_Close(list);
   lists[0] = (ID3D12CommandList*)list;
   ID3D12CommandQueue_ExecuteCommandLists(d3h_queue12, 1, lists);
   event = CreateEventA(NULL, FALSE, FALSE, NULL);
   ID3D12CommandQueue_Signal(d3h_queue12, fence, 1);
   ID3D12Fence_SetEventOnCompletion(fence, 1, event);
   WaitForSingleObject(event, INFINITE);
   CloseHandle(event);
   if (SUCCEEDED(ID3D12Resource_Map(buffer, 0, NULL, &map)))
   {
      d3h_flip((const unsigned char*)map, pitch, width, height, pixels);
      ID3D12Resource_Unmap(buffer, 0, NULL);
   }
   ID3D12Fence_Release(fence);
   ID3D12GraphicsCommandList_Release(list);
   ID3D12CommandAllocator_Release(allocator);
   ID3D12Resource_Release(buffer);
}

/* The device stays, as a frontend's does when it only makes its window anew. */
static void d3h_destroy_context(void)
{
   d3h_set_texture(NULL, NULL, DXGI_FORMAT_UNKNOWN);
   if (d3h_frame11)
      ID3D11Texture2D_Release(d3h_frame11);
   d3h_frame11 = NULL;
   if (d3h_context11)
      ID3D11DeviceContext_ClearState(d3h_context11);
}

/* Whether the device is gone, which is what it comes to when it was given something it cannot do. */
static unsigned d3h_take_error(void)
{
   if (d3h_device11 && FAILED(ID3D11Device_GetDeviceRemovedReason(d3h_device11)))
      return (unsigned)ID3D11Device_GetDeviceRemovedReason(d3h_device11);
   if (d3h_device12 && FAILED(ID3D12Device_GetDeviceRemovedReason(d3h_device12)))
      return (unsigned)ID3D12Device_GetDeviceRemovedReason(d3h_device12);
   return 0;
}

#endif

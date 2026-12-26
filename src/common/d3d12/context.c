#include "context.h"

#include <stdlib.h>
#include <string.h>

#include "common/log.h"

static const char s_channel[] = "D3D12";

d3d12_context_t g_d3d12;

/* Not every import library has these. */
static const GUID s_iid_command_allocator =
{
   0x6102dee4, 0xaf59, 0x4b09, { 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24 }
};
static const GUID s_iid_command_list =
{
   0x5b160d0f, 0xac1b, 0x4185, { 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55 }
};
static const GUID s_iid_descriptor_heap =
{
   0x8efb471d, 0x616c, 0x4f49, { 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51 }
};
static const GUID s_iid_fence =
{
   0x0a753dcf, 0xc4d8, 0x4b91, { 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76 }
};
static const GUID s_iid_resource =
{
   0x696442be, 0xa72e, 0x4059, { 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad }
};

void d3d12_log_failure(HRESULT result, const char *what)
{
   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "%s failed: 0x%08X", what, (unsigned)result);
}

/* Descriptors */

/* In C++ these return a structure, which a method does through a pointer after the object. Some headers say so for C
 * and others have it returned, which is not what is there. */
typedef void (STDMETHODCALLTYPE *get_cpu_start_t)(ID3D12DescriptorHeap *heap, D3D12_CPU_DESCRIPTOR_HANDLE *handle);
typedef void (STDMETHODCALLTYPE *get_gpu_start_t)(ID3D12DescriptorHeap *heap, D3D12_GPU_DESCRIPTOR_HANDLE *handle);

static bool create_heap(d3d12_heap_kind_t kind)
{
   static const D3D12_DESCRIPTOR_HEAP_TYPE types[D3D12_HEAP_COUNT] =
   {
      D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, D3D12_DESCRIPTOR_HEAP_TYPE_DSV
   };
   d3d12_heap_t              *heap = &g_d3d12.heaps[kind];
   D3D12_DESCRIPTOR_HEAP_DESC desc;

   desc.Type           = types[kind];
   desc.NumDescriptors = D3D12_HEAP_CAPACITY;
   desc.Flags          = (kind == D3D12_HEAP_SRV) ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE
      : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
   desc.NodeMask       = 0;
   if (!d3d12_check(ID3D12Device_CreateDescriptorHeap(g_d3d12.device, &desc, &s_iid_descriptor_heap,
               (void**)&heap->heap), "CreateDescriptorHeap"))
      return false;
   ((get_cpu_start_t)(void (*)(void))heap->heap->lpVtbl->GetCPUDescriptorHandleForHeapStart)(heap->heap,
         &heap->cpu);
   if (kind == D3D12_HEAP_SRV)
      ((get_gpu_start_t)(void (*)(void))heap->heap->lpVtbl->GetGPUDescriptorHandleForHeapStart)(heap->heap,
            &heap->gpu);
   heap->step = ID3D12Device_GetDescriptorHandleIncrementSize(g_d3d12.device, desc.Type);
   heap->used = 1;
   return true;
}

bool d3d12_descriptor_allocate(d3d12_heap_kind_t kind, d3d12_descriptor_t *descriptor)
{
   d3d12_heap_t *heap = &g_d3d12.heaps[kind];

   if (heap->num_free > 0)
      descriptor->index = heap->free[--heap->num_free];
   else if (heap->used < D3D12_HEAP_CAPACITY)
      descriptor->index = heap->used++;
   else
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "There are no descriptors left");
      descriptor->index = 0;
      return false;
   }
   descriptor->cpu.ptr = heap->cpu.ptr + (SIZE_T)descriptor->index * heap->step;
   descriptor->gpu.ptr = heap->gpu.ptr + (UINT64)descriptor->index * heap->step;
   return true;
}

/* Garbage */

void d3d12_destroy_now(const d3d12_garbage_t *garbage)
{
   unsigned i;

   if (garbage->object)
      IUnknown_Release(garbage->object);
   for (i = 0; i < D3D12_HEAP_COUNT; i++)
      if (garbage->descriptors[i].index)
         g_d3d12.heaps[i].free[g_d3d12.heaps[i].num_free++] = (uint16_t)garbage->descriptors[i].index;
}

void d3d12_destroy_later(const d3d12_garbage_t *garbage)
{
   d3d12_frame_t *frame = &g_d3d12.frames[g_d3d12.current];

   if (frame->garbage_count == frame->garbage_capacity)
   {
      const uint32_t   capacity = frame->garbage_capacity ? (frame->garbage_capacity * 2u) : 16u;
      d3d12_garbage_t *grown    = (d3d12_garbage_t*)realloc(frame->garbage, capacity * sizeof(*grown));
      /* It may be in use, so it is better lost. */
      if (!grown)
         return;
      frame->garbage          = grown;
      frame->garbage_capacity = capacity;
   }
   frame->garbage[frame->garbage_count++] = *garbage;
}

void d3d12_release_later(IUnknown *object)
{
   d3d12_garbage_t garbage;

   if (!object)
      return;
   memset(&garbage, 0, sizeof(garbage));
   garbage.object = object;
   d3d12_destroy_later(&garbage);
}

/* Command lists */

static void empty_garbage(d3d12_frame_t *frame)
{
   uint32_t i;
   for (i = 0; i < frame->garbage_count; i++)
      d3d12_destroy_now(&frame->garbage[i]);
   frame->garbage_count = 0;
}

void d3d12_wait_for(uint64_t counter)
{
   if (g_d3d12.completed >= counter)
      return;
   g_d3d12.completed = ID3D12Fence_GetCompletedValue(g_d3d12.fence);
   if (g_d3d12.completed >= counter)
      return;
   if (d3d12_check(ID3D12Fence_SetEventOnCompletion(g_d3d12.fence, counter, g_d3d12.event), "SetEventOnCompletion"))
      WaitForSingleObject(g_d3d12.event, INFINITE);
   g_d3d12.completed = counter;
}

static void begin_frame(uint32_t index, uint64_t counter)
{
   d3d12_frame_t *frame = &g_d3d12.frames[index];

   d3d12_wait_for(frame->counter);
   empty_garbage(frame);
   frame->counter   = counter;
   g_d3d12.current  = index;
   g_d3d12.commands = frame->commands;
   d3d12_check(ID3D12CommandAllocator_Reset(frame->allocator), "ID3D12CommandAllocator::Reset");
   d3d12_check(ID3D12GraphicsCommandList_Reset(frame->commands, frame->allocator, NULL),
         "ID3D12GraphicsCommandList::Reset");
   ID3D12GraphicsCommandList_SetDescriptorHeaps(frame->commands, 1, &g_d3d12.heaps[D3D12_HEAP_SRV].heap);
}

void d3d12_submit(bool wait)
{
   d3d12_frame_t *frame   = &g_d3d12.frames[g_d3d12.current];
   const uint64_t counter = frame->counter;

   if (d3d12_check(ID3D12GraphicsCommandList_Close(frame->commands), "ID3D12GraphicsCommandList::Close"))
   {
      ID3D12CommandList *lists[1];
      lists[0] = (ID3D12CommandList*)frame->commands;
      ID3D12CommandQueue_ExecuteCommandLists(g_d3d12.queue, 1, lists);
   }
   d3d12_check(ID3D12CommandQueue_Signal(g_d3d12.queue, g_d3d12.fence, counter), "ID3D12CommandQueue::Signal");
   begin_frame(g_d3d12.current ^ 1u, counter + 1u);
   if (wait)
      d3d12_wait_for(counter);
}

static bool create_frames(void)
{
   uint32_t i;

   if (!d3d12_check(ID3D12Device_CreateFence(g_d3d12.device, 0, D3D12_FENCE_FLAG_NONE, &s_iid_fence,
               (void**)&g_d3d12.fence), "CreateFence") ||
         !(g_d3d12.event = CreateEvent(NULL, FALSE, FALSE, NULL)))
      return false;
   for (i = 0; i < D3D12_NUM_FRAMES; i++)
   {
      d3d12_frame_t *frame = &g_d3d12.frames[i];
      if (     !d3d12_check(ID3D12Device_CreateCommandAllocator(g_d3d12.device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                     &s_iid_command_allocator, (void**)&frame->allocator), "CreateCommandAllocator")
            || !d3d12_check(ID3D12Device_CreateCommandList(g_d3d12.device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                     frame->allocator, NULL, &s_iid_command_list, (void**)&frame->commands), "CreateCommandList")
            || !d3d12_check(ID3D12GraphicsCommandList_Close(frame->commands), "ID3D12GraphicsCommandList::Close"))
         return false;
   }
   begin_frame(0, 1);
   return true;
}

/* Context */

bool d3d12_context_create(ID3D12Device *device, ID3D12CommandQueue *queue)
{
   memset(&g_d3d12, 0, sizeof(g_d3d12));
   g_d3d12.device = device;
   g_d3d12.queue  = queue;
   ID3D12Device_AddRef(device);
   ID3D12CommandQueue_AddRef(queue);
   if (create_heap(D3D12_HEAP_SRV) && create_heap(D3D12_HEAP_RTV) && create_heap(D3D12_HEAP_DSV) && create_frames())
      return true;
   d3d12_context_destroy();
   return false;
}

void d3d12_context_destroy(void)
{
   uint32_t i;

   if (!g_d3d12.device)
      return;
   if (g_d3d12.commands)
      d3d12_submit(true);
   for (i = 0; i < D3D12_NUM_FRAMES; i++)
   {
      d3d12_frame_t *frame = &g_d3d12.frames[i];
      empty_garbage(frame);
      free(frame->garbage);
      D3D12_RELEASE(frame->commands);
      D3D12_RELEASE(frame->allocator);
   }
   for (i = 0; i < D3D12_HEAP_COUNT; i++)
      D3D12_RELEASE(g_d3d12.heaps[i].heap);
   D3D12_RELEASE(g_d3d12.fence);
   if (g_d3d12.event)
      CloseHandle(g_d3d12.event);
   D3D12_RELEASE(g_d3d12.queue);
   D3D12_RELEASE(g_d3d12.device);
   memset(&g_d3d12, 0, sizeof(g_d3d12));
}

/* Resources */

ID3D12Resource *d3d12_resource_create(D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC *desc,
      D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE *clear)
{
   ID3D12Resource       *resource = NULL;
   D3D12_HEAP_PROPERTIES properties;

   memset(&properties, 0, sizeof(properties));
   properties.Type = heap;
   return d3d12_check(ID3D12Device_CreateCommittedResource(g_d3d12.device, &properties, D3D12_HEAP_FLAG_NONE, desc,
            state, clear, &s_iid_resource, (void**)&resource), "CreateCommittedResource") ? resource : NULL;
}

void d3d12_barrier(ID3D12Resource *resource, uint32_t level, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
   D3D12_RESOURCE_BARRIER barrier;

   barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
   barrier.Transition.pResource   = resource;
   barrier.Transition.Subresource = level;
   barrier.Transition.StateBefore = from;
   barrier.Transition.StateAfter  = to;
   ID3D12GraphicsCommandList_ResourceBarrier(g_d3d12.commands, 1, &barrier);
}

bool d3d12_buffer_create(d3d12_buffer_t *buffer, uint32_t size, bool readback)
{
   d3d12_buffer_t      made;
   D3D12_RESOURCE_DESC desc;

   memset(&made, 0, sizeof(made));
   memset(&desc, 0, sizeof(desc));
   desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
   desc.Width            = size;
   desc.Height           = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels        = 1;
   desc.Format           = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   made.size             = size;
   if (!(made.resource = d3d12_resource_create(readback ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_UPLOAD, &desc,
               readback ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_GENERIC_READ, NULL)))
      return false;
   if (!readback)
   {
      /* The CPU does not read it. */
      static const D3D12_RANGE none = { 0, 0 };
      if (!d3d12_check(ID3D12Resource_Map(made.resource, 0, &none, (void**)&made.data), "ID3D12Resource::Map"))
      {
         D3D12_RELEASE(made.resource);
         return false;
      }
   }
   made.address = ID3D12Resource_GetGPUVirtualAddress(made.resource);
   d3d12_buffer_destroy(buffer, true);
   *buffer = made;
   return true;
}

void d3d12_buffer_destroy(d3d12_buffer_t *buffer, bool in_use)
{
   if (in_use)
      D3D12_RELEASE_LATER(buffer->resource);
   else
      D3D12_RELEASE(buffer->resource);
   memset(buffer, 0, sizeof(*buffer));
}

/* Streams */

bool d3d12_stream_create(d3d12_stream_t *stream, uint32_t size)
{
   if (!d3d12_buffer_create(&stream->base, size, false))
      return false;
   stream->position = 0;
   stream->oldest   = 0;
   stream->newest   = 0;
   stream->counter  = d3d12_counter();
   return true;
}

/* Places size bytes before what is in use still. */
static bool place(d3d12_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space)
{
   uint32_t start, end;

   /* Nothing is. */
   if (stream->position == stream->oldest)
   {
      stream->position = 0;
      stream->oldest   = 0;
      stream->newest   = 0;
   }
   start = ((stream->position + alignment - 1u) / alignment) * alignment;
   end   = stream->base.size;
   if (stream->position < stream->oldest)
      end = stream->oldest - 1u;
   else if (start > end || end - start < size)
   {
      start = 0;
      end   = stream->oldest ? (stream->oldest - 1u) : 0;
   }
   if (start > end || end - start < size)
      return false;
   stream->position = start;
   *space           = end - start;
   return true;
}

uint8_t *d3d12_stream_reserve(d3d12_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space)
{
   const uint64_t counter = d3d12_counter();

   if (stream->counter != counter)
   {
      /* What is from newest on is the older one's now, if it is not from before that. */
      stream->oldest  = (stream->counter == counter - 1u) ? stream->newest : stream->position;
      stream->newest  = stream->position;
      stream->counter = counter;
   }
   if (g_d3d12.completed >= counter - 1u)
      stream->oldest = stream->newest;

   if (!place(stream, size, alignment, space))
   {
      if (stream->oldest == stream->newest)
         return NULL;
      d3d12_wait_for(counter - 1u);
      stream->oldest = stream->newest;
      if (!place(stream, size, alignment, space))
         return NULL;
   }
   return stream->base.data + stream->position;
}

/* State */

void d3d12_set_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
   D3D12_RECT rect;
   rect.left   = (LONG)x;
   rect.top    = (LONG)y;
   rect.right  = (LONG)(x + width);
   rect.bottom = (LONG)(y + height);
   ID3D12GraphicsCommandList_RSSetScissorRects(g_d3d12.commands, 1, &rect);
}

void d3d12_set_viewport(int32_t x, int32_t y, uint32_t width, uint32_t height, float max_depth)
{
   D3D12_VIEWPORT viewport;
   viewport.TopLeftX = (float)x;
   viewport.TopLeftY = (float)y;
   viewport.Width    = (float)width;
   viewport.Height   = (float)height;
   viewport.MinDepth = 0.0f;
   viewport.MaxDepth = max_depth;
   ID3D12GraphicsCommandList_RSSetViewports(g_d3d12.commands, 1, &viewport);
}

void d3d12_set_viewport_and_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
   d3d12_set_viewport((int32_t)x, (int32_t)y, width, height, 1.0f);
   d3d12_set_scissor(x, y, width, height);
}

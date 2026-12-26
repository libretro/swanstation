#ifndef SWANSTATION_D3D12_CONTEXT_H
#define SWANSTATION_D3D12_CONTEXT_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#ifndef COBJMACROS
#define COBJMACROS
#endif
#include "common/windows_headers.h"
#include <d3d12.h>

RETRO_BEGIN_DECLS

/* The device, which is the frontend's, and what is recorded for it: one
 * command list is, while the GPU is at the one before. */

#define D3D12_NUM_FRAMES 2u

/* Where a view of something is; an index of 0 is for none. */
typedef struct d3d12_descriptor
{
   uint32_t                    index;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu; /* only for textures the shaders take */
} d3d12_descriptor_t;

typedef enum
{
   D3D12_HEAP_SRV = 0,
   D3D12_HEAP_RTV,
   D3D12_HEAP_DSV,
   D3D12_HEAP_COUNT
} d3d12_heap_kind_t;

#define D3D12_HEAP_CAPACITY 1024u

typedef struct d3d12_heap
{
   ID3D12DescriptorHeap       *heap;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu;
   uint32_t                    step;
   uint32_t                    used;     /* up to here they have been given out */
   uint32_t                    num_free; /* and these came back */
   uint16_t                    free[D3D12_HEAP_CAPACITY];
} d3d12_heap_t;

/* Something to release when the GPU is done with it; NULL and no descriptor are fine. */
typedef struct d3d12_garbage
{
   IUnknown          *object;
   d3d12_descriptor_t descriptors[D3D12_HEAP_COUNT];
} d3d12_garbage_t;

typedef struct d3d12_frame
{
   ID3D12CommandAllocator    *allocator;
   ID3D12GraphicsCommandList *commands;
   uint64_t                   counter; /* its place among all there were, from 1 on; the fence gets there */
   d3d12_garbage_t           *garbage;
   uint32_t                   garbage_count;
   uint32_t                   garbage_capacity;
} d3d12_frame_t;

typedef struct d3d12_context
{
   ID3D12Device              *device; /* NULL without a context */
   ID3D12CommandQueue        *queue;
   ID3D12GraphicsCommandList *commands; /* what is recorded */
   d3d12_frame_t              frames[D3D12_NUM_FRAMES];
   uint32_t                   current;  /* frame */
   ID3D12Fence               *fence;
   HANDLE                     event;
   uint64_t                   completed; /* the last counter the GPU is known to be done with */
   d3d12_heap_t               heaps[D3D12_HEAP_COUNT];
} d3d12_context_t;

extern d3d12_context_t g_d3d12;

/* Both get a reference. g_d3d12 is empty if it does not work. */
bool d3d12_context_create(ID3D12Device *device, ID3D12CommandQueue *queue);
/* Waits for the GPU. */
void d3d12_context_destroy(void);

/* Hands over what is recorded and starts anew, with wait only when the GPU is done with all of it. */
void d3d12_submit(bool wait);
/* Until the GPU is done with the command list that had this counter, which is not the current one. */
void d3d12_wait_for(uint64_t counter);
#define d3d12_counter() (g_d3d12.frames[g_d3d12.current].counter)

/* Once the GPU is done with what is recorded now. */
void d3d12_destroy_later(const d3d12_garbage_t *garbage);
void d3d12_destroy_now(const d3d12_garbage_t *garbage);
void d3d12_release_later(IUnknown *object);
/* These two leave NULL behind, and it is fine to begin with. */
#define D3D12_RELEASE(object) \
   do \
   { \
      if (object) \
         IUnknown_Release((IUnknown*)(object)); \
      (object) = NULL; \
   } while (0)
#define D3D12_RELEASE_LATER(object) \
   do \
   { \
      d3d12_release_later((IUnknown*)(object)); \
      (object) = NULL; \
   } while (0)

bool d3d12_descriptor_allocate(d3d12_heap_kind_t kind, d3d12_descriptor_t *descriptor);

/* A buffer or a texture in memory of its own; NULL if there cannot be one. */
ID3D12Resource *d3d12_resource_create(D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC *desc,
      D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE *clear);
/* One level of it, or D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES */
void d3d12_barrier(ID3D12Resource *resource, uint32_t level, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to);

/* Memory that both the CPU and the GPU see */
typedef struct d3d12_buffer
{
   ID3D12Resource           *resource; /* NULL for none */
   uint8_t                  *data;     /* NULL for one to read back from, which is mapped to do that */
   uint32_t                  size;
   D3D12_GPU_VIRTUAL_ADDRESS address;
} d3d12_buffer_t;

/* In place of what there was, only if it works. */
bool d3d12_buffer_create(d3d12_buffer_t *buffer, uint32_t size, bool readback);
/* None is fine. in_use: what was recorded has something to do with it still. */
void d3d12_buffer_destroy(d3d12_buffer_t *buffer, bool in_use);

/* Data that is written once and used by the commands recorded next, going around in a buffer. What the two command
 * lists use lies one after the other: the older's from oldest on, the current one's from newest on, up to where it
 * is written next. */
typedef struct d3d12_stream
{
   d3d12_buffer_t base;
   uint32_t       position;
   uint32_t       oldest;
   uint32_t       newest;
   uint64_t       counter; /* of the command list from newest on */
} d3d12_stream_t;

bool d3d12_stream_create(d3d12_stream_t *stream, uint32_t size);
#define d3d12_stream_destroy(stream) d3d12_buffer_destroy(&(stream)->base, false)
/* Room for at least size bytes, at position, which is then a multiple of alignment. NULL if what is recorded now
 * uses too much of it, and has to be submitted first. */
uint8_t *d3d12_stream_reserve(d3d12_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space);
#define d3d12_stream_commit(stream, used) ((void)((stream)->position += (used)))

void d3d12_set_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
void d3d12_set_viewport(int32_t x, int32_t y, uint32_t width, uint32_t height, float max_depth);
void d3d12_set_viewport_and_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height);

/* Whether it worked; says so in the log if not. */
#define d3d12_check(result, what) (SUCCEEDED(result) || (d3d12_log_failure(result, what), false))
void d3d12_log_failure(HRESULT result, const char *what);

RETRO_END_DECLS

#endif

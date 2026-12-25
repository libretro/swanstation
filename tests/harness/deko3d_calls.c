/* The deko3d renderer (src/core/gpu_deko3d.c) on a library that only looks at
 * how it is called. C89.
 *
 * - Memory: every block has storage of the core's own, since the library ends
 *   the process where it cannot allocate. With the storage refused at any
 *   point, the calls that make something fail and leave nothing behind.
 * - Frames: a scale whose frame images do not fit is refused with the scale's
 *   own images, and frames are no larger than what is shown.
 * - Order: an image is not rendered into while an earlier draw may still be
 *   sampling it, nor sampled before what is rendered into it is there. */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gpu_deko3d.h>

#define MAX_BLOCKS 64
#define NUM_FRAMES 3

struct block
{
  void* storage;
  void* object;
  size_t size;
};

static struct block blocks[MAX_BLOCKS];
static size_t largest_block;
static unsigned errors, num_blocks;
/* storage: how many more calls are given any, and the largest */
static int storage_left = -1;
static size_t storage_limit = ~(size_t)0;
static int storage_out;

static const DkImage* described[8];
static const DkImage* target;
static uint32_t texture;
static const DkImage* sampled;
static const DkImage* rendered[4];  /* since the last barrier */
static unsigned draws, sampling_draws;
static uint32_t sync_index;

static void fail(const char* what)
{
  printf("deko3d_calls: %s\n", what);
  errors++;
}

/* The core's memalign() (-Wl,--wrap): the storage of its blocks */
void* __real_memalign(size_t align, size_t size);
void* __wrap_memalign(size_t align, size_t size);
void* __wrap_memalign(size_t align, size_t size)
{
  void* p;
  if (storage_left == 0 || size > storage_limit)
    return NULL;
  if (storage_left > 0)
    storage_left--;
  p = __real_memalign(align, size);
  storage_out += p != NULL;
  return p;
}

void __real_free(void* p);
void __wrap_free(void* p);
void __wrap_free(void* p)
{
  /* (the renderer's own structures are not on a page) */
  if (p && !((size_t)p & 0xFFFu))
    storage_out--;
  __real_free(p);
}

/* ---- the library ---- */

static int dummy;

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const* maker)
{
  unsigned i;
  if (!maker->storage)
    fail("a memory block without storage");
  if (maker->size & (DK_MEMBLOCK_ALIGNMENT - 1))
    fail("the size of a memory block");
  for (i = 0; i < MAX_BLOCKS && blocks[i].storage; i++)
    ;
  if (i == MAX_BLOCKS || !maker->storage)
    exit(1);
  blocks[i].storage = maker->storage;
  blocks[i].size = maker->size;
  if (maker->size > largest_block)
    largest_block = maker->size;
  num_blocks++;
  return (DkMemBlock)(void*)&blocks[i];
}

void dkMemBlockDestroy(DkMemBlock block)
{
  ((struct block*)(void*)block)->storage = NULL;
  num_blocks--;
}

void* dkMemBlockGetCpuAddr(DkMemBlock block)
{
  return ((struct block*)(void*)block)->storage;
}

DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock block)
{
  return (DkGpuAddr)(size_t)((struct block*)(void*)block)->storage;
}

DkResult dkMemBlockFlushCpuCache(DkMemBlock block, uint32_t offset, uint32_t size)
{
  if (offset + size > ((struct block*)(void*)block)->size)
    fail("cache maintenance past a memory block");
  return DkResult_Success;
}

void dkImageLayoutInitialize(DkImageLayout* layout, DkImageLayoutMaker const* maker)
{
  uint64_t size = (uint64_t)maker->dimensions[0] * maker->dimensions[1] * 4u;
  memcpy(layout, &size, sizeof(size));
}

uint64_t dkImageLayoutGetSize(DkImageLayout const* layout)
{
  uint64_t size;
  memcpy(&size, layout, sizeof(size));
  return size;
}

void dkImageInitialize(DkImage* image, DkImageLayout const* layout, DkMemBlock block, uint32_t offset)
{
  (void)image;
  if (offset + dkImageLayoutGetSize(layout) > ((struct block*)(void*)block)->size)
    fail("an image past its memory");
}

void dkImageDescriptorInitialize(DkImageDescriptor* desc, DkImageView const* view, bool load_store, bool decay)
{
  (void)load_store;
  (void)decay;
  /* (where they are in their page: DK3D_IMAGE_DESC_OFFSET) */
  described[(((size_t)desc & 0xFFFu) - 0x200u) / sizeof(*desc)] = view->pImage;
}

void dkCmdBufBindTextures(DkCmdBuf cmdbuf, DkStage stage, uint32_t first, DkResHandle const handles[], uint32_t count)
{
  (void)cmdbuf;
  (void)stage;
  (void)first;
  (void)count;
  texture = handles[0] & 0xFFFFFu;
}

void dkCmdBufBindRenderTargets(DkCmdBuf cmdbuf, DkImageView const* const color[], uint32_t count,
                               DkImageView const* depth)
{
  (void)cmdbuf;
  (void)depth;
  target = count ? color[0]->pImage : NULL;
}

static void render(void)
{
  unsigned i;
  if (target && target == sampled)
    fail("an image rendered into while it is sampled");
  for (i = 0; i < 3 && rendered[i] && rendered[i] != target; i++)
    ;
  rendered[i] = target;
}

void dkCmdBufDraw(DkCmdBuf cmdbuf, DkPrimitive prim, uint32_t vertices, uint32_t instances, uint32_t first,
                  uint32_t first_instance)
{
  (void)cmdbuf;
  (void)prim;
  (void)vertices;
  (void)instances;
  (void)first;
  (void)first_instance;
  render();
  draws++;
  if (described[texture])
  {
    unsigned i;
    for (i = 0; i < 4; i++)
      if (described[texture] == rendered[i])
        fail("an image sampled before it is rendered");
    sampled = described[texture];
    sampling_draws++;
  }
}

void dkCmdBufClearColor(DkCmdBuf cmdbuf, uint32_t id, uint32_t mask, const void* data)
{
  (void)cmdbuf;
  (void)id;
  (void)mask;
  (void)data;
  render();
}

void dkCmdBufBarrier(DkCmdBuf cmdbuf, DkBarrier mode, uint32_t invalidate)
{
  (void)cmdbuf;
  (void)invalidate;
  if (mode >= DkBarrier_Fragments)
  {
    sampled = NULL;
    memset(rendered, 0, sizeof(rendered));
  }
}

DkQueue dkQueueCreate(DkQueueMaker const* maker) { (void)maker; return (DkQueue)(void*)&dummy; }
void dkQueueDestroy(DkQueue queue) { (void)queue; }
void dkQueueFlush(DkQueue queue) { (void)queue; }
void dkQueueWaitIdle(DkQueue queue) { (void)queue; }
void dkQueueSignalFence(DkQueue queue, DkFence* fence, bool flush) { (void)queue; (void)fence; (void)flush; }
void dkQueueSubmitCommands(DkQueue queue, DkCmdList list) { (void)queue; (void)list; }
DkResult dkFenceWait(DkFence* fence, int64_t ns) { (void)fence; (void)ns; return DkResult_Success; }
DkCmdBuf dkCmdBufCreate(DkCmdBufMaker const* maker) { (void)maker; return (DkCmdBuf)(void*)&dummy; }
void dkCmdBufDestroy(DkCmdBuf c) { (void)c; }
void dkCmdBufAddMemory(DkCmdBuf c, DkMemBlock m, uint32_t o, uint32_t s) { (void)c; (void)m; (void)o; (void)s; }
void dkCmdBufClear(DkCmdBuf c) { (void)c; }
DkCmdList dkCmdBufFinishList(DkCmdBuf c) { (void)c; return 1; }
void dkCmdBufReplayCmds(DkCmdBuf c, const uint32_t* w, uint32_t n) { (void)c; (void)w; (void)n; }
void dkCmdBufBindShaders(DkCmdBuf c, uint32_t m, DkShader const* const s[], uint32_t n)
{ (void)c; (void)m; (void)s; (void)n; }
void dkCmdBufBindUniformBuffers(DkCmdBuf c, DkStage s, uint32_t f, DkBufExtents const b[], uint32_t n)
{ (void)c; (void)s; (void)f; (void)b; (void)n; }
void dkCmdBufBindStorageBuffers(DkCmdBuf c, DkStage s, uint32_t f, DkBufExtents const b[], uint32_t n)
{ (void)c; (void)s; (void)f; (void)b; (void)n; }
void dkCmdBufBindImageDescriptorSet(DkCmdBuf c, DkGpuAddr a, uint32_t n) { (void)c; (void)a; (void)n; }
void dkCmdBufBindSamplerDescriptorSet(DkCmdBuf c, DkGpuAddr a, uint32_t n) { (void)c; (void)a; (void)n; }
void dkCmdBufBindRasterizerState(DkCmdBuf c, DkRasterizerState const* s) { (void)c; (void)s; }
void dkCmdBufBindColorState(DkCmdBuf c, DkColorState const* s) { (void)c; (void)s; }
void dkCmdBufBindColorWriteState(DkCmdBuf c, DkColorWriteState const* s) { (void)c; (void)s; }
void dkCmdBufBindBlendStates(DkCmdBuf c, uint32_t f, DkBlendState const s[], uint32_t n)
{ (void)c; (void)f; (void)s; (void)n; }
void dkCmdBufBindDepthStencilState(DkCmdBuf c, DkDepthStencilState const* s) { (void)c; (void)s; }
void dkCmdBufBindVtxAttribState(DkCmdBuf c, DkVtxAttribState const a[], uint32_t n) { (void)c; (void)a; (void)n; }
void dkCmdBufBindVtxBufferState(DkCmdBuf c, DkVtxBufferState const b[], uint32_t n) { (void)c; (void)b; (void)n; }
void dkCmdBufBindVtxBuffers(DkCmdBuf c, uint32_t f, DkBufExtents const b[], uint32_t n)
{ (void)c; (void)f; (void)b; (void)n; }
void dkCmdBufSetViewports(DkCmdBuf c, uint32_t f, DkViewport const v[], uint32_t n)
{ (void)c; (void)f; (void)v; (void)n; }
void dkCmdBufSetScissors(DkCmdBuf c, uint32_t f, DkScissor const s[], uint32_t n)
{ (void)c; (void)f; (void)s; (void)n; }
void dkCmdBufClearDepthStencil(DkCmdBuf c, bool cd, float d, uint8_t sm, uint8_t sv)
{ (void)c; (void)cd; (void)d; (void)sm; (void)sv; }
void dkCmdBufPushConstants(DkCmdBuf c, DkGpuAddr a, uint32_t s, uint32_t o, uint32_t n, const void* d)
{ (void)c; (void)a; (void)s; (void)o; (void)n; (void)d; }
void dkCmdBufCopyImage(DkCmdBuf c, DkImageView const* sv, DkImageRect const* sr, DkImageView const* dv,
                       DkImageRect const* dr, uint32_t f)
{ (void)c; (void)sv; (void)sr; (void)dv; (void)dr; (void)f; }
void dkSamplerDescriptorInitialize(DkSamplerDescriptor* d, DkSampler const* s) { (void)d; (void)s; }
void dkShaderInitialize(DkShader* s, DkShaderMaker const* m) { (void)s; (void)m; }

/* ---- the frontend ---- */

static void set_image(void* handle, const struct retro_deko3d_image* image, const DkFence* fence)
{
  (void)handle;
  (void)fence;
  if (image)
    sync_index = (sync_index + 1) % NUM_FRAMES;
}
static uint32_t get_index(void* handle) { (void)handle; return sync_index; }
static uint32_t get_mask(void* handle) { (void)handle; return (1u << NUM_FRAMES) - 1u; }
static void wait_index(void* handle) { (void)handle; }

/* ---- */

static struct retro_hw_render_interface_deko3d iface;

static void display(dk3d_gpu_t* gpu, uint32_t scale, uint32_t frame_scale, uint32_t flags)
{
  struct dk3d_display_params params;
  memset(&params, 0, sizeof(params));
  params.frame_dims = DK3D_PAIR(320u * frame_scale, 240u * frame_scale);
  params.draw_dims = params.frame_dims;
  params.source_dims = DK3D_PAIR(320u * scale, 240u * scale);
  params.output_scale = frame_scale;
  params.flags = flags;
  dk3d_gpu_update_display(gpu, &params);
}

/* Everything that samples or renders the VRAM, one after the other */
static void frames(dk3d_context_t* ctx, dk3d_gpu_t* gpu, uint32_t scale, uint32_t frame_scale)
{
  static uint16_t pixels[64 * 16];
  uint32_t ubo[16];
  uint32_t flags, space, base, i;
  memset(ubo, 0, sizeof(ubo));
  for (i = 0; i < 2u * NUM_FRAMES; i++)
  {
    for (flags = 0; flags < 32u; flags++)
    {
      dk3d_gpu_map_vertices(gpu, 6, &space, &base);
      dk3d_gpu_unmap_vertices(gpu, 6);
      dk3d_gpu_draw_batch(gpu, DK3D_BATCH_KEY(0, 0, 0, 4, DK3D_DEPTH_ALWAYS, 0), base, 6);
      display(gpu, scale, frame_scale, flags);
      dk3d_gpu_draw_batch(gpu, DK3D_BATCH_KEY(0, 0, 0, 4, DK3D_DEPTH_ALWAYS, 0), base, 6);
      dk3d_gpu_update_depth_from_mask(gpu);
      dk3d_gpu_fill_vram(gpu, ubo, 0, 0, DK3D_PAIR(16, 16));
      dk3d_gpu_read_vram(gpu, 0, DK3D_PAIR(64, 16), pixels, 64);
      dk3d_gpu_write_vram(gpu, pixels, 64u * 16u, ubo, 0, 0, DK3D_PAIR(64, 16));
      display(gpu, scale, frame_scale, flags);
      dk3d_gpu_clear_display(gpu);
      display(gpu, scale, frame_scale, flags);
    }
    if (!dk3d_context_present(ctx, true, NULL, 0, 0, 0))
      fail("no frame to show");
  }
}

int main(void)
{
  dk3d_context_t* ctx;
  dk3d_gpu_t* gpu;
  const size_t vram = 1024u * 512u * 4u, frame = 720u * 576u * 4u;
  int given;

  iface.interface_type = RETRO_HW_RENDER_INTERFACE_DEKO3D;
  iface.interface_version = RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION;
  iface.set_image = set_image;
  iface.get_sync_index = get_index;
  iface.get_sync_index_mask = get_mask;
  iface.wait_sync_index = wait_index;

  /* Storage refused at each point in turn, until there is enough. */
  for (given = 0; given < 64; given++)
  {
    bool made;
    storage_left = given;
    ctx = dk3d_context_create(&iface);
    gpu = ctx ? dk3d_gpu_create(ctx) : NULL;
    made = gpu && dk3d_gpu_create_framebuffer(gpu, 1, 1);
    storage_left = -1;
    dk3d_gpu_destroy(gpu);
    dk3d_context_destroy(ctx);
    if (num_blocks || storage_out)
    {
      fail("memory left behind");
      break;
    }
    if (made)
      break;
  }
  if (given < 9 || given == 64)
    fail("a refused allocation went unnoticed");

  ctx = dk3d_context_create(&iface);
  gpu = ctx ? dk3d_gpu_create(ctx) : NULL;
  if (!gpu || !dk3d_gpu_create_framebuffer(gpu, 1, 1))
  {
    fail("no renderer");
    return 1;
  }
  frames(ctx, gpu, 1, 1);

  /* The images of the scale fit, the frames for it do not. */
  if (!dk3d_gpu_create_framebuffer(gpu, 2, 2))
    fail("2x refused");
  storage_limit = vram * 4u - 1u;
  if (dk3d_gpu_create_framebuffer(gpu, 2, 2))
    fail("a VRAM there is no memory for");
  storage_limit = frame * 4u - 1u;
  if (dk3d_gpu_create_framebuffer(gpu, 1, 2))
    fail("frames there is no memory for");
  storage_limit = ~(size_t)0;

  /* Brought down to native size, frames are of that. */
  if (!dk3d_gpu_create_framebuffer(gpu, 4, 1))
    fail("4x refused");
  frames(ctx, gpu, 4, 1);
  largest_block = 0;
  frames(ctx, gpu, 4, 1);
  if (largest_block)
    fail("frames made again and again");

  dk3d_gpu_destroy(gpu);
  dk3d_context_destroy(ctx);
  if (num_blocks || storage_out)
    fail("memory left behind at the end");
  printf("deko3d_calls: %u draws, %u of them sampling, %u errors\n", draws, sampling_draws, errors);
  return errors != 0 || !sampling_draws;
}

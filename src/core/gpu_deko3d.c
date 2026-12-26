#include "gpu_deko3d.h"

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "common/deko3d/embedded_shaders.h"
#include "gpu_deko3d_library.h"

/* Command memory: slices of one block, one or more per submitted list. */
#define DK3D_CMD_SLICE_SIZE     0x40000u
#define DK3D_CMD_SLICES         16u
/* A list is submitted once it has spread over this many slices, which
 * keeps every slice it may still grow into clear of its own commands. */
#define DK3D_CMD_SLICES_PER_LIST 4u

/* Full barriers a list has at most. Each is two pieces of the list deko3d
 * keeps, in runs of 62 that dkCmdBufClear loses all but the last of. */
#define DK3D_CMD_FULL_PER_LIST  24u

/* Batch vertices. */
#define DK3D_VERTEX_SEG_SIZE    (16384u * DK3D_VERTEX_SIZE) /* whole vertices, as they are counted across all of them */
#define DK3D_VERTEX_SEGS        8u

/* VRAM transfers: a segment holds the largest one, the whole VRAM. */
#define DK3D_UPLOAD_SEG_SIZE    (DK3D_VRAM_WIDTH * DK3D_VRAM_HEIGHT * 2u)
#define DK3D_UPLOAD_SEGS        4u
#define DK3D_UPLOAD_ALIGN       64u

#define DK3D_RING_MAX_SEGS      16u

/* The block of uniform buffers and descriptors. */
#define DK3D_STATE_BLOCK_SIZE   0x1000u
#define DK3D_UBO_SIZE           0x100u
#define DK3D_UBO_BATCH_OFFSET   0x000u
#define DK3D_UBO_OP_OFFSET      0x100u
#define DK3D_IMAGE_DESC_OFFSET  0x200u
#define DK3D_SAMPLER_DESC_OFFSET 0x400u

/* Image descriptors */
#define DK3D_IMAGE_VRAM         0u
#define DK3D_IMAGE_VRAM_READ    1u
#define DK3D_IMAGE_FIELD        2u
#define DK3D_IMAGE_CURSOR       3u
#define DK3D_IMAGE_COUNT        4u

/* Sampler descriptors */
#define DK3D_SAMPLER_POINT_REPEAT 0u
#define DK3D_SAMPLER_LINEAR_CLAMP 1u
#define DK3D_SAMPLER_COUNT        2u

/* Blend states */
#define DK3D_BLEND_OFF          0u
#define DK3D_BLEND_DUAL_ADD     1u
#define DK3D_BLEND_DUAL_REVSUB  2u
#define DK3D_BLEND_ALPHA        3u

/* Render target bindings, for the cache of what is bound. A frame image
 * is DK3D_TARGET_FRAME plus its sync index. */
#define DK3D_TARGET_NONE        0u
#define DK3D_TARGET_VRAM        1u
#define DK3D_TARGET_VRAM_DEPTH  2u
#define DK3D_TARGET_READBACK    3u
#define DK3D_TARGET_FIELD       4u
#define DK3D_TARGET_FRAME       5u

#define DK3D_MAX_SYNC_INDICES   32u

/* Which uniform buffer the fragment stage reads */
#define DK3D_FRAG_UBO_NONE      0u
#define DK3D_FRAG_UBO_BATCH     1u
#define DK3D_FRAG_UBO_OP        2u

#define DK3D_NO_KEY             0xFFFFFFFFu

/* The readback target: two VRAM pixels to an RGBA8 texel. */
#define DK3D_READBACK_WIDTH     (DK3D_VRAM_WIDTH / 2u)
#define DK3D_READBACK_STRIDE    (DK3D_READBACK_WIDTH * 4u)

#define DK3D_FRAME_FLAGS        (DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine)

#define DK3D_ALIGN_UP(v, a)     (((v) + ((a) - 1u)) & ~((a) - 1u))

/* A memory block of deko3d's on storage of our own: the library ends the
 * process where it cannot allocate one itself. */
struct dk3d_memory
{
  DkMemBlock block;
  void* storage;
};

/* Memory the CPU fills in segments while the GPU reads the ones before.
 * A segment is written again only once the fence of the last list that
 * read it has passed. */
struct dk3d_ring
{
  DkFence fences[DK3D_RING_MAX_SEGS];
  DkGpuAddr gpu_addr;
  struct dk3d_memory mem;
  uint8_t* cpu_addr;
  uint32_t seg_size;
  uint32_t seg_count;
  uint32_t seg;    /* the segment being filled */
  uint32_t offset; /* how much of it is taken; for command memory, how
                    * many slices the list being recorded has spread over */
  uint32_t dirty;  /* segments the list being recorded refers to */
};

struct dk3d_image
{
  DkImage image;
  struct dk3d_memory mem;
  uint32_t dims;
};

struct dk3d_texture
{
  struct dk3d_image img;
};

struct dk3d_context
{
  DkShader shaders[DK3D_SH_COUNT];
  /* One image per sync index of the frontend, made when the index
   * first comes up. */
  struct dk3d_image frames[DK3D_MAX_SYNC_INDICES];
  struct dk3d_ring cmd_ring;
  struct dk3d_ring vertex_ring;
  struct dk3d_ring upload_ring;
  /* Signalled by the last submitted list. */
  DkFence last_fence;
  const struct retro_hw_render_interface_deko3d* iface;
  DkDevice device;
  DkQueue queue;
  DkCmdBuf cmdbuf;
  struct dk3d_memory code_mem;
  struct dk3d_memory state_mem;
  uint8_t* state_cpu;
  DkGpuAddr state_gpu;
  /* The frame dk3d_context_present() hands over. */
  const struct dk3d_image* frame;
  const struct dk3d_texture* cursor;
  uint32_t frame_dims;
  uint32_t frame_target;
  /* What the queue has bound. */
  uint32_t cur_program;
  uint32_t cur_depth;
  uint32_t cur_blend;
  uint32_t cur_target;
  uint32_t cur_frag_ubo;
  uint32_t cur_texture;
  /* Full barriers in the list being recorded. */
  uint32_t full_barriers;
  /* Something was drawn or cleared since the last one. */
  bool drawn;
  bool frame_fresh;
};

struct dk3d_gpu
{
  struct dk3d_image vram;
  struct dk3d_image vram_depth;
  struct dk3d_image vram_read;
  /* Keeps the rows of the field that is not being shown. */
  struct dk3d_image field;
  /* Pitch-linear and mapped: the GPU renders into what the CPU reads. */
  struct dk3d_image readback;
  dk3d_context_t* ctx;
  const uint8_t* readback_cpu;
  uint32_t resolution_scale;
  uint32_t scissor_pos;
  uint32_t scissor_dims;
  uint32_t batch_key;
};

/* The uniform blocks of the VRAM operations, as their shaders lay them
 * out. */
struct dk3d_fill_ubo
{
  uint32_t fill[9];
  uint32_t interlaced;
  uint32_t wrapped;
  uint32_t pgxp_depth;
};

struct dk3d_display_ubo
{
  uint32_t vram_offset[2];
  uint32_t crop_left;
  uint32_t field_offset;
  uint32_t resolution_scale;
  uint32_t interlaced;
  uint32_t interleaved;
  uint32_t output_scale;
  uint32_t dst_offset[2];
};

struct dk3d_downsample_ubo
{
  uint32_t src_offset[2];
  uint32_t dst_offset[2];
  uint32_t resolution_scale;
};

static const DkCompareOp dk3d_depth_ops[4] = {DkCompareOp_Always, DkCompareOp_Always, DkCompareOp_Gequal,
                                              DkCompareOp_Lequal};

/* ------------------------------------------------------------------
 * Memory
 * ------------------------------------------------------------------ */

static bool dk3d_memory_create(dk3d_context_t* ctx, struct dk3d_memory* mem, uint32_t size, uint32_t flags)
{
  DkMemBlockMaker mm;
  void* storage;
  size = DK3D_ALIGN_UP(size, (uint32_t)DK_MEMBLOCK_ALIGNMENT);
  storage = memalign(DK_MEMBLOCK_ALIGNMENT, size);
  if (!storage)
    return false;
  dkMemBlockMakerDefaults(&mm, ctx->device, size);
  mm.flags = flags;
  mm.storage = storage;
  mem->block = dkMemBlockCreate(&mm);
  if (!mem->block)
  {
    free(storage);
    return false;
  }
  mem->storage = storage;
  return true;
}

static void dk3d_memory_destroy(struct dk3d_memory* mem)
{
  if (!mem->block)
    return;
  dkMemBlockDestroy(mem->block);
  free(mem->storage);
  mem->block = NULL;
  mem->storage = NULL;
}

/* ------------------------------------------------------------------
 * Submission and the rings
 * ------------------------------------------------------------------ */

static void dk3d_fence_wait(dk3d_context_t* ctx, DkFence* fence)
{
  if (dkFenceWait(fence, 0) == DkResult_Success)
    return;
  /* What signals it may still sit in the queue. */
  dkQueueFlush(ctx->queue);
  dkFenceWait(fence, -1);
}

static void dk3d_ring_mark(dk3d_context_t* ctx, struct dk3d_ring* ring)
{
  uint32_t i;
  for (i = 0; i < ring->seg_count; i++)
  {
    if (ring->dirty & (1u << i))
      ring->fences[i] = ctx->last_fence;
  }
  ring->dirty = 0;
}

/* Gives the command buffer the next slice of command memory. */
static void dk3d_cmd_next_slice(dk3d_context_t* ctx)
{
  struct dk3d_ring* ring = &ctx->cmd_ring;
  ring->seg = (ring->seg + 1u) % ring->seg_count;
  dk3d_fence_wait(ctx, &ring->fences[ring->seg]);
  ring->dirty |= 1u << ring->seg;
  ring->offset++;
  dkCmdBufAddMemory(ctx->cmdbuf, ring->mem.block, ring->seg * ring->seg_size, ring->seg_size);
}

static void dk3d_cmd_add_mem(void* user_data, DkCmdBuf cmdbuf, size_t min_req_size)
{
  (void)cmdbuf;
  (void)min_req_size;
  dk3d_cmd_next_slice((dk3d_context_t*)user_data);
}

/* Submits the list recorded so far. flush_cache has the GPU write its
 * caches out before the fence passes, for results the CPU or another
 * queue reads. */
static void dk3d_submit(dk3d_context_t* ctx, bool flush_cache)
{
  DkCmdList list = dkCmdBufFinishList(ctx->cmdbuf);
  if (list)
    dkQueueSubmitCommands(ctx->queue, list);
  dkQueueSignalFence(ctx->queue, &ctx->last_fence, flush_cache);

  dk3d_ring_mark(ctx, &ctx->cmd_ring);
  dk3d_ring_mark(ctx, &ctx->vertex_ring);
  dk3d_ring_mark(ctx, &ctx->upload_ring);

  /* The submitted list keeps its slice; recording goes on in the next. */
  dkCmdBufClear(ctx->cmdbuf);
  ctx->full_barriers = 0;
  ctx->cmd_ring.offset = 0;
  dk3d_cmd_next_slice(ctx);
}

/* Has the GPU finish everything recorded, before memory it may still
 * use is released. */
static void dk3d_drain(dk3d_context_t* ctx)
{
  dk3d_submit(ctx, false);
  dkQueueWaitIdle(ctx->queue);
}

/* Called where a list may end: between operations. */
static void dk3d_cmd_checkpoint(dk3d_context_t* ctx)
{
  if (ctx->cmd_ring.offset >= DK3D_CMD_SLICES_PER_LIST)
    dk3d_submit(ctx, false);
}

/* Room for size bytes in a ring, in one piece. Returns its offset in
 * the ring's block. */
static uint32_t dk3d_ring_reserve(dk3d_context_t* ctx, struct dk3d_ring* ring, uint32_t size, uint32_t align)
{
  /* (a vertex is not a power of two) */
  uint32_t offset = ((ring->offset + align - 1u) / align) * align;
  if (offset + size > ring->seg_size)
  {
    uint32_t next = (ring->seg + 1u) % ring->seg_count;
    /* The list being recorded reads the next segment: it has gone
     * all the way round, and has to be on its way first. */
    if (ring->dirty & (1u << next))
      dk3d_submit(ctx, false);
    dk3d_fence_wait(ctx, &ring->fences[next]);
    ring->seg = next;
    offset = 0;
  }
  ring->offset = offset;
  ring->dirty |= 1u << ring->seg;
  return ring->seg * ring->seg_size + offset;
}

static bool dk3d_ring_create(dk3d_context_t* ctx, struct dk3d_ring* ring, uint32_t seg_size, uint32_t seg_count)
{
  if (!dk3d_memory_create(ctx, &ring->mem, seg_size * seg_count,
                          DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached))
  {
    return false;
  }
  ring->cpu_addr = (uint8_t*)dkMemBlockGetCpuAddr(ring->mem.block);
  ring->gpu_addr = dkMemBlockGetGpuAddr(ring->mem.block);
  ring->seg_size = seg_size;
  ring->seg_count = seg_count;
  return true;
}

/* ------------------------------------------------------------------
 * Images
 * ------------------------------------------------------------------ */

static void dk3d_image_destroy(struct dk3d_image* img)
{
  dk3d_memory_destroy(&img->mem);
  img->dims = 0;
}

static void dk3d_image_layout(dk3d_context_t* ctx, DkImageLayout* layout, uint32_t dims, DkImageFormat format,
                              uint32_t flags)
{
  DkImageLayoutMaker lm;
  dkImageLayoutMakerDefaults(&lm, ctx->device);
  lm.flags = flags;
  lm.format = format;
  lm.dimensions[0] = DK3D_PAIR_A(dims);
  lm.dimensions[1] = DK3D_PAIR_B(dims);
  dkImageLayoutInitialize(layout, &lm);
}

/* A block-linear image in memory of its own. */
static bool dk3d_image_create(dk3d_context_t* ctx, struct dk3d_image* img, uint32_t dims, DkImageFormat format,
                              uint32_t flags)
{
  DkImageLayout layout;
  dk3d_image_layout(ctx, &layout, dims, format, flags);
  if (!dk3d_memory_create(ctx, &img->mem, (uint32_t)dkImageLayoutGetSize(&layout),
                          DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image))
  {
    return false;
  }
  dkImageInitialize(&img->image, &layout, img->mem.block, 0);
  img->dims = dims;
  return true;
}

/* A pitch-linear RGBA8 image in memory the CPU has mapped, as cpu_access
 * says. */
static bool dk3d_image_create_linear(dk3d_context_t* ctx, struct dk3d_image* img, uint32_t dims, uint32_t stride,
                                     uint32_t flags, uint32_t cpu_access)
{
  DkImageLayoutMaker lm;
  DkImageLayout layout;

  dkImageLayoutMakerDefaults(&lm, ctx->device);
  lm.flags = DkImageFlags_PitchLinear | flags;
  lm.format = DkImageFormat_RGBA8_Unorm;
  lm.dimensions[0] = DK3D_PAIR_A(dims);
  lm.dimensions[1] = DK3D_PAIR_B(dims);
  lm.pitchStride = stride;
  dkImageLayoutInitialize(&layout, &lm);

  if (!dk3d_memory_create(ctx, &img->mem, stride * DK3D_PAIR_B(dims), cpu_access | DkMemBlockFlags_GpuCached))
    return false;
  dkImageInitialize(&img->image, &layout, img->mem.block, 0);
  img->dims = dims;
  return true;
}

static void dk3d_image_describe(dk3d_context_t* ctx, uint32_t id, const struct dk3d_image* img)
{
  DkImageView view;
  dkImageViewDefaults(&view, &img->image);
  dkImageDescriptorInitialize((DkImageDescriptor*)(ctx->state_cpu + DK3D_IMAGE_DESC_OFFSET) + id, &view, false,
                              false);
}

/* ------------------------------------------------------------------
 * State binding. The queue keeps its state from list to list, so what
 * is bound is tracked and only changes are recorded.
 * ------------------------------------------------------------------ */

static void dk3d_bind_program(dk3d_context_t* ctx, uint32_t vs, uint32_t fs)
{
  const DkShader* shaders[2];
  uint32_t key = (vs << 16) | fs;
  if (ctx->cur_program == key)
    return;
  ctx->cur_program = key;
  shaders[0] = &ctx->shaders[vs];
  shaders[1] = &ctx->shaders[fs];
  dkCmdBufBindShaders(ctx->cmdbuf, DkStageFlag_GraphicsMask, shaders, 2);
}

static void dk3d_bind_depth(dk3d_context_t* ctx, uint32_t mode)
{
  DkDepthStencilState ds;
  if (ctx->cur_depth == mode)
    return;
  ctx->cur_depth = mode;
  dkDepthStencilStateDefaults(&ds);
  ds.depthTestEnable = (mode != DK3D_DEPTH_OFF);
  ds.depthWriteEnable = (mode != DK3D_DEPTH_OFF);
  ds.depthCompareOp = dk3d_depth_ops[mode];
  dkCmdBufBindDepthStencilState(ctx->cmdbuf, &ds);
}

static void dk3d_bind_blend(dk3d_context_t* ctx, uint32_t mode)
{
  DkColorState cs;
  DkBlendState bs;
  if (ctx->cur_blend == mode)
    return;
  ctx->cur_blend = mode;

  dkColorStateDefaults(&cs);
  cs.blendEnableMask = (mode != DK3D_BLEND_OFF) ? 1u : 0u;
  dkCmdBufBindColorState(ctx->cmdbuf, &cs);
  if (mode == DK3D_BLEND_OFF)
    return;

  dkBlendStateDefaults(&bs);
  if (mode == DK3D_BLEND_ALPHA)
  {
    dkBlendStateSetFactors(&bs, DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha, DkBlendFactor_One,
                           DkBlendFactor_Zero);
  }
  else
  {
    /* The second colour output carries the factor of what is already
     * in the VRAM. */
    dkBlendStateSetFactors(&bs, DkBlendFactor_One, DkBlendFactor_Src1Alpha, DkBlendFactor_One, DkBlendFactor_Zero);
    if (mode == DK3D_BLEND_DUAL_REVSUB)
      dkBlendStateSetOps(&bs, DkBlendOp_RevSub, DkBlendOp_Add);
  }
  dkCmdBufBindBlendStates(ctx->cmdbuf, 0, &bs, 1);
#ifndef __SWITCH2__
  /* deko3d (0.5.0 and before) has the alpha take the colour's destination
   * factor, and the alpha is the mask bit. The register is written again:
   * the 3D engine's IndependentBlend[0].FuncAlphaDst. */
  if (bs.dstAlphaBlendFactor != bs.dstColorBlendFactor)
  {
    uint32_t factor = (uint32_t)bs.dstAlphaBlendFactor;
    uint32_t words[2];
    words[0] = (1u << 29) | (1u << 16) | 0x786u;
    words[1] = (factor & 0x1Fu) | ((factor & 0x20u) ? 0xC000u : 0u);
    dkCmdBufReplayCmds(ctx->cmdbuf, words, 2);
  }
#endif
}

static void dk3d_bind_target(dk3d_context_t* ctx, uint32_t id, const struct dk3d_image* color,
                             const struct dk3d_image* depth)
{
  DkImageView color_view;
  DkImageView depth_view;
  const DkImageView* color_views[1];
  if (ctx->cur_target == id)
    return;
  ctx->cur_target = id;
  if (color)
  {
    dkImageViewDefaults(&color_view, &color->image);
    color_views[0] = &color_view;
  }
  if (depth)
    dkImageViewDefaults(&depth_view, &depth->image);
  dkCmdBufBindRenderTargets(ctx->cmdbuf, color_views, color ? 1u : 0u, depth ? &depth_view : NULL);
}

static void dk3d_bind_frag_ubo(dk3d_context_t* ctx, uint32_t which)
{
  DkBufExtents ext;
  if (ctx->cur_frag_ubo == which)
    return;
  ctx->cur_frag_ubo = which;
  ext.addr = ctx->state_gpu + ((which == DK3D_FRAG_UBO_BATCH) ? DK3D_UBO_BATCH_OFFSET : DK3D_UBO_OP_OFFSET);
  ext.size = DK3D_UBO_SIZE;
  dkCmdBufBindUniformBuffers(ctx->cmdbuf, DkStage_Fragment, 0, &ext, 1);
}

static void dk3d_bind_texture(dk3d_context_t* ctx, uint32_t image, uint32_t sampler)
{
  DkResHandle handle = dkMakeTextureHandle(image, sampler);
  if (ctx->cur_texture == handle)
    return;
  ctx->cur_texture = handle;
  dkCmdBufBindTextures(ctx->cmdbuf, DkStage_Fragment, 0, &handle, 1);
}

static void dk3d_set_scissor(dk3d_context_t* ctx, uint32_t pos, uint32_t dims)
{
  DkScissor sc;
  sc.x = DK3D_PAIR_A(pos);
  sc.y = DK3D_PAIR_B(pos);
  sc.width = DK3D_PAIR_A(dims);
  sc.height = DK3D_PAIR_B(dims);
  dkCmdBufSetScissors(ctx->cmdbuf, 0, &sc, 1);
}

static void dk3d_set_viewport(dk3d_context_t* ctx, int32_t x, int32_t y, uint32_t dims)
{
  DkViewport vp;
  vp.x = (float)x;
  vp.y = (float)y;
  vp.width = (float)DK3D_PAIR_A(dims);
  vp.height = (float)DK3D_PAIR_B(dims);
  vp.near = 0.0f;
  vp.far = 1.0f;
  dkCmdBufSetViewports(ctx->cmdbuf, 0, &vp, 1);
}

/* Viewport and scissor over one area of the target. */
static void dk3d_set_area(dk3d_context_t* ctx, uint32_t pos, uint32_t dims)
{
  dk3d_set_viewport(ctx, (int32_t)DK3D_PAIR_A(pos), (int32_t)DK3D_PAIR_B(pos), dims);
  dk3d_set_scissor(ctx, pos, dims);
}

/* A draw over the bound area with the uniform block of an operation. */
static void dk3d_draw_op(dk3d_context_t* ctx, uint32_t fs, const void* ubo, uint32_t ubo_size)
{
  dk3d_bind_program(ctx, DK3D_SH_SCREEN_QUAD_VS, fs);
  if (ubo)
  {
    dk3d_bind_frag_ubo(ctx, DK3D_FRAG_UBO_OP);
    dkCmdBufPushConstants(ctx->cmdbuf, ctx->state_gpu + DK3D_UBO_OP_OFFSET, DK3D_UBO_SIZE, 0, ubo_size, ubo);
  }
  dkCmdBufDraw(ctx->cmdbuf, DkPrimitive_Triangles, 3, 1, 0, 0);
  ctx->drawn = true;
}

/* Between rendering an image and sampling it, and between sampling it and
 * rendering it again: draws overlap, and either could see the other's. */
static void dk3d_barrier(dk3d_context_t* ctx)
{
  dkCmdBufBarrier(ctx->cmdbuf, DkBarrier_Fragments, DkInvalidateFlags_Image);
}

/* The copy engine runs beside the 3D engine, whose fences and lesser
 * barriers do not wait for it: only a full barrier orders the two. */
static void dk3d_barrier_full(dk3d_context_t* ctx)
{
  dkCmdBufBarrier(ctx->cmdbuf, DkBarrier_Full, DkInvalidateFlags_Image);
  ctx->full_barriers++;
  ctx->drawn = false;
}

/* ------------------------------------------------------------------
 * Context
 * ------------------------------------------------------------------ */

bool dk3d_library_present(void)
{
#define DK3D_HAVE(name) && name
  return true DK3D_LIBRARY(DK3D_HAVE);
#undef DK3D_HAVE
}

static bool dk3d_load_shaders(dk3d_context_t* ctx)
{
  uint8_t* code;
  uint32_t total = 0;
  uint32_t offset = 0;
  uint32_t i;

  for (i = 0; i < DK3D_SH_COUNT; i++)
  {
    const struct dk3d_dksh_blob* blob = &dk3d_dksh_table[i];
    /* Header: magic, header size, control size, code size. */
    if (blob->size < 24 || blob->words[0] != 0x48534B44u || blob->words[2] + blob->words[3] > blob->size)
      return false;
    total += DK3D_ALIGN_UP(blob->words[3], (uint32_t)DK_SHADER_CODE_ALIGNMENT);
  }

  if (!dk3d_memory_create(ctx, &ctx->code_mem, total + (uint32_t)DK_SHADER_CODE_UNUSABLE_SIZE,
                          DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code))
  {
    return false;
  }
  code = (uint8_t*)dkMemBlockGetCpuAddr(ctx->code_mem.block);

  for (i = 0; i < DK3D_SH_COUNT; i++)
  {
    const struct dk3d_dksh_blob* blob = &dk3d_dksh_table[i];
    DkShaderMaker sm;
    memcpy(code + offset, (const uint8_t*)blob->words + blob->words[2], blob->words[3]);
    dkShaderMakerDefaults(&sm, ctx->code_mem.block, offset);
    sm.control = blob->words;
    dkShaderInitialize(&ctx->shaders[i], &sm);
    offset += DK3D_ALIGN_UP(blob->words[3], (uint32_t)DK_SHADER_CODE_ALIGNMENT);
  }
  return true;
}

/* The state every draw of this renderer shares. */
static void dk3d_init_state(dk3d_context_t* ctx)
{
  DkRasterizerState rs;
  DkColorWriteState cw;
  DkVtxAttribState attribs[5];
  DkVtxBufferState vtx_buffer;
  DkBufExtents ext;
  DkSampler sampler;
  DkSamplerDescriptor* samplers = (DkSamplerDescriptor*)(ctx->state_cpu + DK3D_SAMPLER_DESC_OFFSET);
  uint32_t i;

  dkSamplerDefaults(&sampler);
  dkSamplerDescriptorInitialize(&samplers[DK3D_SAMPLER_POINT_REPEAT], &sampler);
  sampler.minFilter = DkFilter_Linear;
  sampler.magFilter = DkFilter_Linear;
  sampler.wrapMode[0] = DkWrapMode_ClampToEdge;
  sampler.wrapMode[1] = DkWrapMode_ClampToEdge;
  sampler.wrapMode[2] = DkWrapMode_ClampToEdge;
  dkSamplerDescriptorInitialize(&samplers[DK3D_SAMPLER_LINEAR_CLAMP], &sampler);

  dkCmdBufBindImageDescriptorSet(ctx->cmdbuf, ctx->state_gpu + DK3D_IMAGE_DESC_OFFSET, DK3D_IMAGE_COUNT);
  dkCmdBufBindSamplerDescriptorSet(ctx->cmdbuf, ctx->state_gpu + DK3D_SAMPLER_DESC_OFFSET, DK3D_SAMPLER_COUNT);

  dkRasterizerStateDefaults(&rs);
  rs.cullMode = DkFace_None;
  dkCmdBufBindRasterizerState(ctx->cmdbuf, &rs);
  dkColorWriteStateDefaults(&cw);
  dkCmdBufBindColorWriteState(ctx->cmdbuf, &cw);

  /* A batch vertex: position, colour, texture page, texture
   * coordinates, texture coordinate limits. */
  for (i = 0; i < 5; i++)
  {
    attribs[i].bufferId = 0;
    attribs[i].isFixed = 0;
    attribs[i].isBgra = 0;
  }
  attribs[0].offset = 0;
  attribs[0].size = DkVtxAttribSize_4x32;
  attribs[0].type = DkVtxAttribType_Float;
  attribs[1].offset = 16;
  attribs[1].size = DkVtxAttribSize_3x32;
  attribs[1].type = DkVtxAttribType_Float;
  attribs[2].offset = 32;
  attribs[2].size = DkVtxAttribSize_2x32;
  attribs[2].type = DkVtxAttribType_Float;
  attribs[3].offset = 28;
  attribs[3].size = DkVtxAttribSize_1x32;
  attribs[3].type = DkVtxAttribType_Uint;
  attribs[4].offset = 40;
  attribs[4].size = DkVtxAttribSize_4x8;
  attribs[4].type = DkVtxAttribType_Unorm;
  dkCmdBufBindVtxAttribState(ctx->cmdbuf, attribs, 5);
  vtx_buffer.stride = DK3D_VERTEX_SIZE;
  vtx_buffer.divisor = 0;
  dkCmdBufBindVtxBufferState(ctx->cmdbuf, &vtx_buffer, 1);
  ext.addr = ctx->vertex_ring.gpu_addr;
  ext.size = ctx->vertex_ring.seg_size * ctx->vertex_ring.seg_count;
  dkCmdBufBindVtxBuffers(ctx->cmdbuf, 0, &ext, 1);

  /* The batch vertex shader is the only one with a uniform block. */
  ext.addr = ctx->state_gpu + DK3D_UBO_BATCH_OFFSET;
  ext.size = DK3D_UBO_SIZE;
  dkCmdBufBindUniformBuffers(ctx->cmdbuf, DkStage_Vertex, 0, &ext, 1);

  ctx->cur_program = DK3D_NO_KEY;
  ctx->cur_depth = DK3D_NO_KEY;
  ctx->cur_blend = DK3D_NO_KEY;
  ctx->cur_target = DK3D_TARGET_NONE;
  ctx->cur_frag_ubo = DK3D_FRAG_UBO_NONE;
  ctx->cur_texture = DK3D_NO_KEY;
}

void dk3d_context_destroy(dk3d_context_t* ctx)
{
  uint32_t i;
  if (!ctx)
    return;

  if (ctx->queue)
  {
    /* The frontend reads no image of ours past this point. */
    ctx->iface->set_image(ctx->iface->handle, NULL, NULL);
    ctx->iface->wait_sync_index(ctx->iface->handle);
    dkQueueWaitIdle(ctx->queue);
  }
  if (ctx->cmdbuf)
    dkCmdBufDestroy(ctx->cmdbuf);
  if (ctx->queue)
    dkQueueDestroy(ctx->queue);
  for (i = 0; i < DK3D_MAX_SYNC_INDICES; i++)
    dk3d_image_destroy(&ctx->frames[i]);
  dk3d_memory_destroy(&ctx->cmd_ring.mem);
  dk3d_memory_destroy(&ctx->vertex_ring.mem);
  dk3d_memory_destroy(&ctx->upload_ring.mem);
  dk3d_memory_destroy(&ctx->state_mem);
  dk3d_memory_destroy(&ctx->code_mem);
  free(ctx);
}

dk3d_context_t* dk3d_context_create(const struct retro_hw_render_interface_deko3d* iface)
{
  DkQueueMaker qm;
  DkCmdBufMaker cm;
  dk3d_context_t* ctx = (dk3d_context_t*)calloc(1, sizeof(*ctx));
  if (!ctx)
    return NULL;
  ctx->iface = iface;
  ctx->device = iface->device;

  /* Depth comes out of the fragment shaders, which no coarse depth
   * test can anticipate. */
  dkQueueMakerDefaults(&qm, ctx->device);
  qm.flags = DkQueueFlags_Graphics | DkQueueFlags_DisableZcull;
  ctx->queue = dkQueueCreate(&qm);
  dkCmdBufMakerDefaults(&cm, ctx->device);
  cm.userData = ctx;
  cm.cbAddMem = dk3d_cmd_add_mem;
  ctx->cmdbuf = ctx->queue ? dkCmdBufCreate(&cm) : NULL;

  if (!ctx->cmdbuf ||
      !dk3d_memory_create(ctx, &ctx->state_mem, DK3D_STATE_BLOCK_SIZE,
                          DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit) ||
      !dk3d_ring_create(ctx, &ctx->cmd_ring, DK3D_CMD_SLICE_SIZE, DK3D_CMD_SLICES) ||
      !dk3d_ring_create(ctx, &ctx->vertex_ring, DK3D_VERTEX_SEG_SIZE, DK3D_VERTEX_SEGS) ||
      !dk3d_ring_create(ctx, &ctx->upload_ring, DK3D_UPLOAD_SEG_SIZE, DK3D_UPLOAD_SEGS) || !dk3d_load_shaders(ctx))
  {
    dk3d_context_destroy(ctx);
    return NULL;
  }
  ctx->state_cpu = (uint8_t*)dkMemBlockGetCpuAddr(ctx->state_mem.block);
  ctx->state_gpu = dkMemBlockGetGpuAddr(ctx->state_mem.block);

  ctx->cmd_ring.dirty = 1u;
  ctx->cmd_ring.offset = 1u;
  dkCmdBufAddMemory(ctx->cmdbuf, ctx->cmd_ring.mem.block, 0, ctx->cmd_ring.seg_size);
  dk3d_init_state(ctx);
  return ctx;
}

dk3d_texture_t* dk3d_texture_create(dk3d_context_t* ctx, uint32_t dims, const void* pixels, uint32_t stride)
{
  dk3d_texture_t* tex = (dk3d_texture_t*)calloc(1, sizeof(*tex));
  if (!tex)
    return NULL;

  if (pixels)
  {
    uint32_t width = DK3D_PAIR_A(dims);
    uint32_t height = DK3D_PAIR_B(dims);
    uint32_t image_stride = DK3D_ALIGN_UP(width * 4u, (uint32_t)DK_IMAGE_LINEAR_STRIDE_ALIGNMENT);
    uint32_t y;
    uint8_t* dst;
    if (!dk3d_image_create_linear(ctx, &tex->img, dims, image_stride, 0, DkMemBlockFlags_CpuUncached))
    {
      free(tex);
      return NULL;
    }
    dst = (uint8_t*)dkMemBlockGetCpuAddr(tex->img.mem.block);
    for (y = 0; y < height; y++)
      memcpy(dst + y * image_stride, (const uint8_t*)pixels + y * stride, width * 4u);
  }
  else if (!dk3d_image_create(ctx, &tex->img, dims, DkImageFormat_RGBA8_Unorm, 0))
  {
    free(tex);
    return NULL;
  }
  return tex;
}

void dk3d_texture_destroy(dk3d_context_t* ctx, dk3d_texture_t* tex)
{
  if (!tex)
    return;
  dk3d_drain(ctx);
  if (ctx->cursor == tex)
    ctx->cursor = NULL;
  dk3d_image_destroy(&tex->img);
  free(tex);
}

/* The image of the frontend's current sync index, which nothing of the
 * frontend's reads any more. All of them are as large as the largest
 * frame at the scale it is shown at. */
static bool dk3d_frame_acquire(dk3d_context_t* ctx, uint32_t dims)
{
  uint32_t index = ctx->iface->get_sync_index(ctx->iface->handle) % DK3D_MAX_SYNC_INDICES;
  struct dk3d_image* frame = &ctx->frames[index];
  if (frame->dims != dims)
  {
    /* Our own work on its previous image has to be over as well. */
    if (frame->mem.block)
    {
      dk3d_drain(ctx);
      if (ctx->cur_target == DK3D_TARGET_FRAME + index)
        ctx->cur_target = DK3D_TARGET_NONE;
    }
    dk3d_image_destroy(frame);
    if (!dk3d_image_create(ctx, frame, dims, DkImageFormat_RGBA8_Unorm,
                           DK3D_FRAME_FLAGS))
    {
      return false;
    }
  }
  ctx->frame = frame;
  ctx->frame_target = DK3D_TARGET_FRAME + index;
  return true;
}

uint32_t dk3d_context_present(dk3d_context_t* ctx, bool show, const dk3d_texture_t* cursor, int32_t cursor_x,
                              int32_t cursor_y, uint32_t cursor_dims)
{
  struct retro_deko3d_image image;

  if (!show || !ctx->frame_fresh)
  {
    /* Nothing new to show; what was recorded still goes out. */
    dk3d_submit(ctx, false);
    dkQueueFlush(ctx->queue);
    return 0;
  }

  if (cursor)
  {
    if (ctx->cursor != cursor)
    {
      ctx->cursor = cursor;
      dk3d_image_describe(ctx, DK3D_IMAGE_CURSOR, &cursor->img);
      dkCmdBufBarrier(ctx->cmdbuf, DkBarrier_None, DkInvalidateFlags_Descriptors);
    }
    dk3d_bind_target(ctx, ctx->frame_target, ctx->frame, NULL);
    dk3d_set_viewport(ctx, cursor_x, cursor_y, cursor_dims);
    dk3d_set_scissor(ctx, 0, ctx->frame_dims);
    dk3d_bind_depth(ctx, DK3D_DEPTH_OFF);
    dk3d_bind_blend(ctx, DK3D_BLEND_ALPHA);
    dk3d_bind_texture(ctx, DK3D_IMAGE_CURSOR, DK3D_SAMPLER_LINEAR_CLAMP);
    dk3d_draw_op(ctx, DK3D_SH_CURSOR_FS, NULL, 0);
  }

  /* The frontend waits on the fence of this list before it reads the
   * image, and the list has to be on its way by then. */
  dk3d_submit(ctx, true);
  dkQueueFlush(ctx->queue);

  image.image = &ctx->frame->image;
  image.x = 0;
  image.y = 0;
  image.width = DK3D_PAIR_A(ctx->frame_dims);
  image.height = DK3D_PAIR_B(ctx->frame_dims);
  image.image_width = DK3D_PAIR_A(ctx->frame->dims);
  image.image_height = DK3D_PAIR_B(ctx->frame->dims);
  ctx->iface->set_image(ctx->iface->handle, &image, &ctx->last_fence);
  ctx->frame_fresh = false;
  return ctx->frame_dims;
}

/* ------------------------------------------------------------------
 * The emulated GPU
 * ------------------------------------------------------------------ */

static void dk3d_gpu_destroy_framebuffer(dk3d_gpu_t* gpu)
{
  dk3d_image_destroy(&gpu->vram);
  dk3d_image_destroy(&gpu->vram_depth);
  dk3d_image_destroy(&gpu->vram_read);
  dk3d_image_destroy(&gpu->field);
  gpu->ctx->cur_target = DK3D_TARGET_NONE;
}

dk3d_gpu_t* dk3d_gpu_create(dk3d_context_t* ctx)
{
  dk3d_gpu_t* gpu = (dk3d_gpu_t*)calloc(1, sizeof(*gpu));
  if (!gpu)
    return NULL;
  gpu->ctx = ctx;
  gpu->batch_key = DK3D_NO_KEY;
  gpu->scissor_dims = DK3D_PAIR(DK3D_VRAM_WIDTH, DK3D_VRAM_HEIGHT);
  if (!dk3d_image_create_linear(ctx, &gpu->readback, DK3D_PAIR(DK3D_READBACK_WIDTH, DK3D_VRAM_HEIGHT),
                                DK3D_READBACK_STRIDE, DkImageFlags_UsageRender, DkMemBlockFlags_CpuCached))
  {
    free(gpu);
    return NULL;
  }
  gpu->readback_cpu = (const uint8_t*)dkMemBlockGetCpuAddr(gpu->readback.mem.block);
  return gpu;
}

void dk3d_gpu_destroy(dk3d_gpu_t* gpu)
{
  dk3d_context_t* ctx;
  if (!gpu)
    return;
  ctx = gpu->ctx;
  dk3d_drain(ctx);
  dk3d_gpu_destroy_framebuffer(gpu);
  dk3d_image_destroy(&gpu->readback);
  free(gpu);
}

/* Whether there is memory left for a frame image of each sync index, all
 * of which come up only later. */
static bool dk3d_frames_fit(dk3d_context_t* ctx, uint32_t dims)
{
  void* storage[DK3D_MAX_SYNC_INDICES];
  DkImageLayout layout;
  uint32_t mask = ctx->iface->get_sync_index_mask(ctx->iface->handle);
  uint32_t count = 0;
  uint32_t size;
  uint32_t i;
  bool fit = true;

  dk3d_image_layout(ctx, &layout, dims, DkImageFormat_RGBA8_Unorm, DK3D_FRAME_FLAGS);
  size = DK3D_ALIGN_UP((uint32_t)dkImageLayoutGetSize(&layout), (uint32_t)DK_MEMBLOCK_ALIGNMENT);
  for (i = 0; fit && i < DK3D_MAX_SYNC_INDICES; i++)
  {
    if (!(mask & (1u << i)) || ctx->frames[i].dims == dims)
      continue;
    storage[count] = memalign(DK_MEMBLOCK_ALIGNMENT, size);
    if (storage[count])
      count++;
    else
      fit = false;
  }
  while (count)
    free(storage[--count]);
  return fit;
}

bool dk3d_gpu_create_framebuffer(dk3d_gpu_t* gpu, uint32_t resolution_scale, uint32_t frame_scale)
{
  dk3d_context_t* ctx = gpu->ctx;
  uint32_t vram_dims = DK3D_PAIR(DK3D_VRAM_WIDTH * resolution_scale, DK3D_VRAM_HEIGHT * resolution_scale);
  uint32_t field_dims =
    DK3D_PAIR(DK3D_MAX_DISPLAY_WIDTH * resolution_scale, DK3D_MAX_DISPLAY_HEIGHT * resolution_scale);

  if (gpu->vram.mem.block)
    dk3d_drain(ctx);
  dk3d_gpu_destroy_framebuffer(gpu);
  gpu->resolution_scale = resolution_scale;

  /* 32-bit float depth: with PGXP it holds the perspective W of the
   * vertices at the precision they carry it. */
  if (!dk3d_image_create(ctx, &gpu->vram, vram_dims, DkImageFormat_RGBA8_Unorm, DkImageFlags_UsageRender) ||
      !dk3d_image_create(ctx, &gpu->vram_depth, vram_dims, DkImageFormat_ZF32,
                         DkImageFlags_UsageRender | DkImageFlags_HwCompression) ||
      !dk3d_image_create(ctx, &gpu->vram_read, vram_dims, DkImageFormat_RGBA8_Unorm, 0) ||
      !dk3d_image_create(ctx, &gpu->field, field_dims, DkImageFormat_RGBA8_Unorm, DkImageFlags_UsageRender) ||
      !dk3d_frames_fit(ctx,
                       DK3D_PAIR(DK3D_MAX_DISPLAY_WIDTH * frame_scale, DK3D_MAX_DISPLAY_HEIGHT * frame_scale)))
  {
    dk3d_gpu_destroy_framebuffer(gpu);
    return false;
  }

  dk3d_image_describe(ctx, DK3D_IMAGE_VRAM, &gpu->vram);
  dk3d_image_describe(ctx, DK3D_IMAGE_VRAM_READ, &gpu->vram_read);
  dk3d_image_describe(ctx, DK3D_IMAGE_FIELD, &gpu->field);
  dkCmdBufBarrier(ctx->cmdbuf, DkBarrier_None, DkInvalidateFlags_Descriptors | DkInvalidateFlags_Image);

  dk3d_gpu_clear_display(gpu);
  return true;
}

void dk3d_gpu_restore_state(dk3d_gpu_t* gpu)
{
  dk3d_context_t* ctx = gpu->ctx;
  dk3d_cmd_checkpoint(ctx);
  dk3d_bind_target(ctx, DK3D_TARGET_VRAM, &gpu->vram, &gpu->vram_depth);
  dk3d_set_viewport(ctx, 0, 0, gpu->vram.dims);
  dk3d_set_scissor(ctx, gpu->scissor_pos, gpu->scissor_dims);
  dk3d_bind_frag_ubo(ctx, DK3D_FRAG_UBO_BATCH);
  dk3d_bind_texture(ctx, DK3D_IMAGE_VRAM_READ, DK3D_SAMPLER_POINT_REPEAT);
  gpu->batch_key = DK3D_NO_KEY;
}

void dk3d_gpu_clear_framebuffer(dk3d_gpu_t* gpu, float depth)
{
  dk3d_context_t* ctx = gpu->ctx;
  dk3d_bind_target(ctx, DK3D_TARGET_VRAM, &gpu->vram, &gpu->vram_depth);
  dk3d_set_scissor(ctx, 0, gpu->vram.dims);
  dkCmdBufClearColorFloat(ctx->cmdbuf, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 0.0f);
  dkCmdBufClearDepthStencil(ctx->cmdbuf, true, depth, 0, 0);
  ctx->drawn = true;
  dk3d_gpu_restore_state(gpu);
}

void dk3d_gpu_clear_depth(dk3d_gpu_t* gpu)
{
  dk3d_context_t* ctx = gpu->ctx;
  dk3d_bind_target(ctx, DK3D_TARGET_VRAM, &gpu->vram, &gpu->vram_depth);
  dk3d_set_scissor(ctx, 0, gpu->vram.dims);
  dkCmdBufClearDepthStencil(ctx->cmdbuf, true, 1.0f, 0, 0);
  ctx->drawn = true;
  dk3d_gpu_restore_state(gpu);
}

void* dk3d_gpu_map_vertices(dk3d_gpu_t* gpu, uint32_t required_vertices, uint32_t* space_vertices,
                            uint32_t* base_vertex)
{
  dk3d_context_t* ctx = gpu->ctx;
  struct dk3d_ring* ring = &ctx->vertex_ring;
  uint32_t offset = dk3d_ring_reserve(ctx, ring, required_vertices * DK3D_VERTEX_SIZE, DK3D_VERTEX_SIZE);
  *space_vertices = (ring->seg_size - ring->offset) / DK3D_VERTEX_SIZE;
  *base_vertex = offset / DK3D_VERTEX_SIZE;
  return ring->cpu_addr + offset;
}

void dk3d_gpu_unmap_vertices(dk3d_gpu_t* gpu, uint32_t used_vertices)
{
  struct dk3d_ring* ring = &gpu->ctx->vertex_ring;
  ring->offset += used_vertices * DK3D_VERTEX_SIZE;
  /* The draw of these vertices goes into the list being recorded,
   * whichever list was being recorded when they were mapped. */
  ring->dirty |= 1u << ring->seg;
}

void dk3d_gpu_set_batch_uniforms(dk3d_gpu_t* gpu, const void* data, uint32_t size)
{
  dk3d_context_t* ctx = gpu->ctx;
  dkCmdBufPushConstants(ctx->cmdbuf, ctx->state_gpu + DK3D_UBO_BATCH_OFFSET, DK3D_UBO_SIZE, 0, size, data);
}

void dk3d_gpu_set_scissor(dk3d_gpu_t* gpu, uint32_t pos, uint32_t dims)
{
  gpu->scissor_pos = pos;
  gpu->scissor_dims = dims;
  dk3d_set_scissor(gpu->ctx, pos, dims);
}

void dk3d_gpu_draw_batch(dk3d_gpu_t* gpu, uint32_t batch_key, uint32_t base_vertex, uint32_t num_vertices)
{
  dk3d_context_t* ctx = gpu->ctx;

  if (gpu->batch_key != batch_key)
  {
    uint32_t texture_mode = batch_key & 15u;
    uint32_t filter = (batch_key >> 4) & 7u;
    uint32_t render_mode = (batch_key >> 7) & 3u;
    uint32_t transparency = (batch_key >> 9) & 7u;
    uint32_t depth_test = (batch_key >> 12) & 3u;
    uint32_t no_perspective = (batch_key >> 14) & 1u;
    /* Render mode 0 draws everything opaque and 2 only the opaque
     * pixels; the other two blend. Transparency mode 4 is none, and 2
     * subtracts. */
    bool transparent = (transparency != 4u && (render_mode & 1u));
    uint32_t blend = DK3D_BLEND_OFF;
    uint32_t vs = DK3D_SH_BATCH_VS + no_perspective;
    uint32_t fs = DK3D_SH_BATCH_UNTEXTURED_FS + no_perspective;

    /* Texture mode 8 is no texture; bit 2 of the others asks for the
     * texel as it is, and the two 16-bit modes read alike. */
    if (texture_mode < 8u)
    {
      uint32_t palette = texture_mode & 3u;
      if (palette > DK3D_PALETTE_DIRECT)
        palette = DK3D_PALETTE_DIRECT;
      vs += 2u;
      fs = DK3D_SH_BATCH_TEXTURED_FS + filter * 12u + palette * 4u + ((texture_mode >> 2) & 1u) * 2u + no_perspective;
    }
    /* The filtered texels of a polygon's edge blend with what lies
     * beneath, whatever the transparency. */
    if (transparent || filter != 0u)
      blend = (transparent && transparency == 2u) ? DK3D_BLEND_DUAL_REVSUB : DK3D_BLEND_DUAL_ADD;

    dk3d_bind_program(ctx, vs, fs);
    dk3d_bind_depth(ctx, depth_test);
    dk3d_bind_blend(ctx, blend);
    gpu->batch_key = batch_key;
  }

  dkCmdBufDraw(ctx->cmdbuf, DkPrimitive_Triangles, num_vertices, 1, base_vertex, 0);
  ctx->drawn = true;
  dk3d_cmd_checkpoint(ctx);
}

void dk3d_gpu_fill_vram(dk3d_gpu_t* gpu, const void* fill, uint32_t flags, uint32_t pos, uint32_t dims)
{
  dk3d_context_t* ctx = gpu->ctx;
  struct dk3d_fill_ubo ubo;

  memcpy(ubo.fill, fill, sizeof(ubo.fill));
  ubo.interlaced = (flags & DK3D_FILL_INTERLACED) ? 1u : 0u;
  ubo.wrapped = (flags & DK3D_FILL_WRAPPED) ? 1u : 0u;
  ubo.pgxp_depth = (flags & DK3D_FILL_PGXP_DEPTH) ? 1u : 0u;

  dk3d_bind_target(ctx, DK3D_TARGET_VRAM, &gpu->vram, &gpu->vram_depth);
  dk3d_set_area(ctx, pos, dims);
  dk3d_bind_depth(ctx, DK3D_DEPTH_ALWAYS);
  dk3d_bind_blend(ctx, DK3D_BLEND_OFF);
  dk3d_draw_op(ctx, DK3D_SH_VRAM_FILL_FS, &ubo, sizeof(ubo));
  dk3d_gpu_restore_state(gpu);
}

void dk3d_gpu_write_vram(dk3d_gpu_t* gpu, const void* pixels, uint32_t num_pixels, const void* write, uint32_t flags,
                         uint32_t pos, uint32_t dims)
{
  dk3d_context_t* ctx = gpu->ctx;
  struct dk3d_ring* ring = &ctx->upload_ring;
  uint32_t size = DK3D_ALIGN_UP(num_pixels * 2u, 4u);
  uint32_t offset = dk3d_ring_reserve(ctx, ring, size, DK3D_UPLOAD_ALIGN);
  uint32_t ubo[11];
  DkBufExtents ext;

  /* The one copy a transfer takes: from the emulator's buffer into
   * memory the GPU reads in place. */
  memcpy(ring->cpu_addr + offset, pixels, num_pixels * 2u);
  ring->offset += size;

  memcpy(ubo, write, sizeof(ubo));
  ubo[10] = (flags & DK3D_OP_PGXP_DEPTH) ? 1u : 0u;

  /* The shader reads memory the CPU has just written. */
  dkCmdBufBarrier(ctx->cmdbuf, DkBarrier_None, DkInvalidateFlags_Shader | DkInvalidateFlags_L2Cache);
  ext.addr = ring->gpu_addr + offset;
  ext.size = size;
  dkCmdBufBindStorageBuffers(ctx->cmdbuf, DkStage_Fragment, 0, &ext, 1);

  dk3d_bind_target(ctx, DK3D_TARGET_VRAM, &gpu->vram, &gpu->vram_depth);
  dk3d_set_viewport(ctx, 0, 0, gpu->vram.dims);
  dk3d_set_scissor(ctx, pos, dims);
  dk3d_bind_depth(ctx, (flags & DK3D_OP_DEPTH_TEST) ? DK3D_DEPTH_GEQUAL : DK3D_DEPTH_ALWAYS);
  dk3d_bind_blend(ctx, DK3D_BLEND_OFF);
  dk3d_draw_op(ctx, DK3D_SH_VRAM_WRITE_FS, ubo, sizeof(ubo));
  dk3d_gpu_restore_state(gpu);
}

void dk3d_gpu_copy_vram_masked(dk3d_gpu_t* gpu, const void* copy, uint32_t flags, uint32_t pos, uint32_t dims)
{
  dk3d_context_t* ctx = gpu->ctx;
  uint32_t ubo[12];

  memcpy(ubo, copy, sizeof(ubo));
  ubo[11] = (flags & DK3D_OP_PGXP_DEPTH) ? 1u : 0u;

  dk3d_bind_target(ctx, DK3D_TARGET_VRAM, &gpu->vram, &gpu->vram_depth);
  dk3d_set_area(ctx, pos, dims);
  dk3d_bind_depth(ctx, (flags & DK3D_OP_DEPTH_TEST) ? DK3D_DEPTH_GEQUAL : DK3D_DEPTH_OFF);
  dk3d_bind_blend(ctx, DK3D_BLEND_OFF);
  dk3d_bind_texture(ctx, DK3D_IMAGE_VRAM_READ, DK3D_SAMPLER_POINT_REPEAT);
  dk3d_draw_op(ctx, DK3D_SH_VRAM_COPY_FS, ubo, sizeof(ubo));
  dk3d_gpu_restore_state(gpu);
}

/* Copies, after what was drawn and before what is drawn next. */
static void dk3d_copy_image(dk3d_context_t* ctx, const struct dk3d_image* src, uint32_t src_pos,
                            const struct dk3d_image* dst, uint32_t dst_pos, uint32_t dims)
{
  DkImageView src_view;
  DkImageView dst_view;
  DkImageRect src_rect;
  DkImageRect dst_rect;

  if (ctx->full_barriers + 2u > DK3D_CMD_FULL_PER_LIST)
    dk3d_submit(ctx, false);
  if (ctx->drawn)
    dk3d_barrier_full(ctx);

  dkImageViewDefaults(&src_view, &src->image);
  dkImageViewDefaults(&dst_view, &dst->image);
  src_rect.x = DK3D_PAIR_A(src_pos);
  src_rect.y = DK3D_PAIR_B(src_pos);
  src_rect.z = 0;
  src_rect.width = DK3D_PAIR_A(dims);
  src_rect.height = DK3D_PAIR_B(dims);
  src_rect.depth = 1;
  dst_rect = src_rect;
  dst_rect.x = DK3D_PAIR_A(dst_pos);
  dst_rect.y = DK3D_PAIR_B(dst_pos);
  dkCmdBufCopyImage(ctx->cmdbuf, &src_view, &src_rect, &dst_view, &dst_rect, 0);
  dk3d_barrier_full(ctx);
}

void dk3d_gpu_copy_vram(dk3d_gpu_t* gpu, uint32_t src_pos, uint32_t dst_pos, uint32_t dims)
{
  dk3d_context_t* ctx = gpu->ctx;
  dk3d_copy_image(ctx, &gpu->vram, src_pos, &gpu->vram, dst_pos, dims);
  dk3d_cmd_checkpoint(ctx);
}

void dk3d_gpu_update_read_texture(dk3d_gpu_t* gpu, uint32_t pos, uint32_t dims)
{
  dk3d_context_t* ctx = gpu->ctx;
  dk3d_copy_image(ctx, &gpu->vram, pos, &gpu->vram_read, pos, dims);
  dk3d_cmd_checkpoint(ctx);
}

void dk3d_gpu_update_depth_from_mask(dk3d_gpu_t* gpu)
{
  dk3d_context_t* ctx = gpu->ctx;
  dk3d_barrier(ctx);
  dk3d_bind_target(ctx, DK3D_TARGET_VRAM_DEPTH, NULL, &gpu->vram_depth);
  dk3d_set_area(ctx, 0, gpu->vram.dims);
  dk3d_bind_depth(ctx, DK3D_DEPTH_ALWAYS);
  dk3d_bind_blend(ctx, DK3D_BLEND_OFF);
  dk3d_bind_texture(ctx, DK3D_IMAGE_VRAM, DK3D_SAMPLER_POINT_REPEAT);
  dk3d_draw_op(ctx, DK3D_SH_VRAM_UPDATE_DEPTH_FS, NULL, 0);
  dk3d_barrier(ctx);
  dk3d_gpu_restore_state(gpu);
}

void dk3d_gpu_read_vram(dk3d_gpu_t* gpu, uint32_t pos, uint32_t dims, uint16_t* dst, uint32_t dst_stride,
                        bool average)
{
  dk3d_context_t* ctx = gpu->ctx;
  uint32_t width = DK3D_PAIR_A(dims);
  uint32_t height = DK3D_PAIR_B(dims);
  uint32_t ubo[6];
  uint32_t y;

  ubo[0] = DK3D_PAIR_A(pos);
  ubo[1] = DK3D_PAIR_B(pos);
  ubo[2] = width;
  ubo[3] = height;
  ubo[4] = gpu->resolution_scale;
  ubo[5] = average;

  dk3d_barrier(ctx);
  dk3d_bind_target(ctx, DK3D_TARGET_READBACK, &gpu->readback, NULL);
  dk3d_set_area(ctx, 0, DK3D_PAIR((width + 1u) / 2u, height));
  dk3d_bind_depth(ctx, DK3D_DEPTH_OFF);
  dk3d_bind_blend(ctx, DK3D_BLEND_OFF);
  dk3d_bind_texture(ctx, DK3D_IMAGE_VRAM, DK3D_SAMPLER_POINT_REPEAT);
  dk3d_draw_op(ctx, DK3D_SH_VRAM_READBACK_FS, ubo, sizeof(ubo));
  dk3d_barrier(ctx);
  dk3d_gpu_restore_state(gpu);

  /* The rows are in the target's memory once the fence has passed. The
   * CPU only ever reads them, so there is nothing of its own to lose. */
  dk3d_submit(ctx, true);
  dk3d_fence_wait(ctx, &ctx->last_fence);
  dkMemBlockFlushCpuCache(gpu->readback.mem.block, 0, height * DK3D_READBACK_STRIDE);

  for (y = 0; y < height; y++)
    memcpy(dst + y * dst_stride, gpu->readback_cpu + y * DK3D_READBACK_STRIDE, width * 2u);
}

void dk3d_gpu_clear_display(dk3d_gpu_t* gpu)
{
  dk3d_context_t* ctx = gpu->ctx;
  dk3d_bind_target(ctx, DK3D_TARGET_FIELD, &gpu->field, NULL);
  dk3d_set_scissor(ctx, 0, gpu->field.dims);
  dkCmdBufClearColorFloat(ctx->cmdbuf, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
  ctx->drawn = true;
  ctx->frame_fresh = false;
  dk3d_gpu_restore_state(gpu);
}

void dk3d_gpu_update_display(dk3d_gpu_t* gpu, const struct dk3d_display_params* params)
{
  dk3d_context_t* ctx = gpu->ctx;
  struct dk3d_display_ubo display;
  struct dk3d_downsample_ubo downsample;
  uint32_t display_fs = DK3D_SH_DISPLAY_FS;
  uint32_t frame_dims;
  bool via_field;

  if (!dk3d_frame_acquire(ctx, DK3D_PAIR(DK3D_MAX_DISPLAY_WIDTH * params->output_scale,
                                         DK3D_MAX_DISPLAY_HEIGHT * params->output_scale)))
  {
    ctx->frame_fresh = false;
    return;
  }
  frame_dims = DK3D_PAIR(DK3D_PAIR_A(params->frame_dims) < DK3D_PAIR_A(ctx->frame->dims) ?
                           DK3D_PAIR_A(params->frame_dims) : DK3D_PAIR_A(ctx->frame->dims),
                         DK3D_PAIR_B(params->frame_dims) < DK3D_PAIR_B(ctx->frame->dims) ?
                           DK3D_PAIR_B(params->frame_dims) : DK3D_PAIR_B(ctx->frame->dims));

  if (params->flags & DK3D_DISPLAY_24BIT)
    display_fs += (params->flags & DK3D_DISPLAY_SMOOTH_CHROMA) ? 2u : 1u;

  display.vram_offset[0] = params->vram_offset[0];
  display.vram_offset[1] = params->vram_offset[1];
  display.crop_left = params->crop_left;
  display.field_offset = params->field_offset;
  display.resolution_scale = gpu->resolution_scale;
  display.interlaced = (params->flags & DK3D_DISPLAY_INTERLACED) ? 1u : 0u;
  display.interleaved = (params->flags & DK3D_DISPLAY_INTERLEAVED) ? 1u : 0u;
  display.output_scale = params->output_scale;
  display.dst_offset[0] = 0;
  display.dst_offset[1] = 0;

  downsample.src_offset[0] = params->vram_offset[0] + params->crop_left;
  downsample.src_offset[1] = params->vram_offset[1];
  downsample.dst_offset[0] = DK3D_PAIR_A(params->draw_pos);
  downsample.dst_offset[1] = DK3D_PAIR_B(params->draw_pos);
  downsample.resolution_scale = gpu->resolution_scale;

  /* A field leaves the other field's rows as they are, so it goes
   * through the buffer that keeps them. So does an area that wraps
   * round the VRAM before it is downsampled: the display shader wraps,
   * the box filter does not. */
  via_field = (params->flags & DK3D_DISPLAY_INTERLACED) != 0;
  if ((params->flags & DK3D_DISPLAY_DOWNSAMPLE) &&
      (downsample.src_offset[0] + DK3D_PAIR_A(params->source_dims) > DK3D_PAIR_A(gpu->vram.dims) ||
       downsample.src_offset[1] + DK3D_PAIR_B(params->source_dims) > DK3D_PAIR_B(gpu->vram.dims)))
  {
    via_field = true;
  }

  dk3d_barrier(ctx);
  dk3d_bind_depth(ctx, DK3D_DEPTH_OFF);
  dk3d_bind_blend(ctx, DK3D_BLEND_OFF);

  if (via_field)
  {
    dk3d_bind_target(ctx, DK3D_TARGET_FIELD, &gpu->field, NULL);
    dk3d_set_area(ctx, 0, params->source_dims);
    dk3d_bind_texture(ctx, DK3D_IMAGE_VRAM, DK3D_SAMPLER_POINT_REPEAT);
    dk3d_draw_op(ctx, display_fs, &display, sizeof(display));
    dk3d_barrier(ctx);
    downsample.src_offset[0] = 0;
    downsample.src_offset[1] = 0;
  }

  dk3d_bind_target(ctx, ctx->frame_target, ctx->frame, NULL);
  dk3d_set_scissor(ctx, 0, frame_dims);
  dkCmdBufClearColorFloat(ctx->cmdbuf, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
  ctx->drawn = true;

  if (params->flags & DK3D_DISPLAY_DOWNSAMPLE)
  {
    dk3d_set_area(ctx, params->draw_pos, params->draw_dims);
    dk3d_bind_texture(ctx, via_field ? DK3D_IMAGE_FIELD : DK3D_IMAGE_VRAM, DK3D_SAMPLER_POINT_REPEAT);
    dk3d_draw_op(ctx, DK3D_SH_BOX_DOWNSAMPLE_FS, &downsample, sizeof(downsample));
  }
  else if (via_field)
  {
    dk3d_copy_image(ctx, &gpu->field, 0, ctx->frame, params->draw_pos, params->draw_dims);
  }
  else
  {
    display.dst_offset[0] = DK3D_PAIR_A(params->draw_pos);
    display.dst_offset[1] = DK3D_PAIR_B(params->draw_pos);
    dk3d_set_area(ctx, params->draw_pos, params->draw_dims);
    dk3d_bind_texture(ctx, DK3D_IMAGE_VRAM, DK3D_SAMPLER_POINT_REPEAT);
    dk3d_draw_op(ctx, display_fs, &display, sizeof(display));
  }

  dk3d_barrier(ctx);
  ctx->frame_dims = frame_dims;
  ctx->frame_fresh = true;
  dk3d_gpu_restore_state(gpu);
}

bool dk3d_gpu_save_vram(dk3d_gpu_t* gpu, dk3d_texture_t* tex)
{
  dk3d_context_t* ctx = gpu->ctx;
  if (tex->img.dims != gpu->vram.dims)
    return false;
  dk3d_copy_image(ctx, &gpu->vram, 0, &tex->img, 0, gpu->vram.dims);
  return true;
}

bool dk3d_gpu_load_vram(dk3d_gpu_t* gpu, const dk3d_texture_t* tex)
{
  dk3d_context_t* ctx = gpu->ctx;
  if (tex->img.dims != gpu->vram.dims)
    return false;
  dk3d_copy_image(ctx, &tex->img, 0, &gpu->vram, 0, gpu->vram.dims);
  return true;
}

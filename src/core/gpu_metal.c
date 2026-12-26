/* The Metal renderer: macOS, iOS and tvOS.
 *
 * Written in C: Metal is reached through the Objective-C runtime, each
 * message sent as the function its method is. The device and the queue are
 * the frontend's (libretro_metal.h), on which command buffers run in the
 * order they were committed and Metal keeps track of who writes a texture:
 * there is no fence. A command buffer keeps what it uses until it is done,
 * so what is retired is released at once.
 *
 * Memory the CPU writes comes in segments, each written again only once the
 * command buffers that read it say they have completed. That is asked, never
 * waited for: with none free there is one segment more. The one thing that
 * waits for the GPU is a read of the VRAM, which the emulated machine asks
 * for.
 *
 * The shaders are AIR in Metal's library container (common/metal): no shader
 * source is compiled, and every pipeline state is made when the context
 * comes up or a setting changes. */

#include "gpu_metal.h"

#include <stdlib.h>
#include <string.h>

#include <TargetConditionals.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include "common/log.h"
#include "common/metal/embedded_shaders.h"

/* Of libdispatch. Its header has this only where the compiler has blocks.
 * Without a destructor the data is copied. */
extern id dispatch_data_create(const void* buffer, size_t size, void* queue, void* destructor);

typedef unsigned long mtl_uint; /* NSUInteger */

/* From Metal's headers */
#define MTL_FORMAT_R8              10
#define MTL_FORMAT_RGBA8           70
#define MTL_FORMAT_DEPTH32         252
#define MTL_TYPE_2D                2
#define MTL_TYPE_2D_MULTISAMPLE    4
#define MTL_STORAGE_PRIVATE        2
#define MTL_USAGE_SHADER_READ      1
#define MTL_USAGE_RENDER_TARGET    4
#define MTL_VERTEX_UCHAR4_NORM     9
#define MTL_VERTEX_FLOAT2          29
#define MTL_VERTEX_FLOAT3          30
#define MTL_VERTEX_FLOAT4          31
#define MTL_VERTEX_UINT            36
#define MTL_BLEND_ZERO             0
#define MTL_BLEND_ONE              1
#define MTL_BLEND_SRC_ALPHA        4
#define MTL_BLEND_INV_SRC_ALPHA    5
#define MTL_BLEND_CONSTANT         11
#define MTL_BLEND_SRC1_ALPHA       17
#define MTL_BLEND_OP_REVSUB        2
#define MTL_COMPARE_LESS_EQUAL     3
#define MTL_COMPARE_GREATER_EQUAL  6
#define MTL_COMPARE_ALWAYS         7
#define MTL_FILTER_LINEAR          1
#define MTL_MIPS_LINEAR            2
#define MTL_ADDRESS_REPEAT         2
#define MTL_PRIMITIVE_TRIANGLE     3
#define MTL_LOAD_DONT_CARE         0
#define MTL_LOAD_LOAD              1
#define MTL_LOAD_CLEAR             2
#define MTL_STORE                  1
#define MTL_STATUS_COMPLETED       4
#define MTL_GPU_FAMILY_APPLE3      1003
#define MTL_FEATURES_IOS_FAMILY3   4
#define MTL_FEATURES_TVOS_FAMILY2  30003

typedef struct { mtl_uint width, height, depth; } mtl_size_t;
typedef struct { mtl_uint x, y, z; } mtl_origin_t;
typedef struct { mtl_uint x, y, width, height; } mtl_rect_t;
typedef struct { mtl_uint location, length; } mtl_range_t;
typedef struct { double red, green, blue, alpha; } mtl_color_t;
typedef struct { double x, y, width, height, znear, zfar; } mtl_viewport_t;

/* Where the shaders have them (tools/metal_air.py) */
#define MTL_VB_VERTICES       0
#define MTL_VB_UNIFORMS       1
#define MTL_FB_UNIFORMS       0
#define MTL_FB_PIXELS         1

/* Vertices and uniform blocks, and the pixels of VRAM transfers: a segment
 * holds the largest transfer, the whole VRAM. */
#define MTL_STREAM_SEG_SIZE   0x100000u
#define MTL_STREAM_SEGS       3u
#define MTL_UPLOAD_SEG_SIZE   (MTL_VRAM_WIDTH * MTL_VRAM_HEIGHT * 2u)
#define MTL_UPLOAD_SEGS       3u
#define MTL_RING_MAX_SEGS     64u
#define MTL_RING_ALIGN        32u

#define MTL_BATCH_UBO_SIZE    64u
#define MTL_BATCH_UBO_HALF    20u /* where it has the factor of what is there, dst_alpha_factor */

#define MTL_MAX_FRAMES        8u
#define MTL_MAX_LEVELS        5u
#define MTL_MAX_BINDINGS      2u

/* The readback target: two VRAM pixels to an RGBA8 texel. */
#define MTL_READBACK_WIDTH    (MTL_VRAM_WIDTH / 2u)
#define MTL_READBACK_STRIDE   (MTL_READBACK_WIDTH * 4u)

/* Sampler states */
#define MTL_SAMPLER_POINT_REPEAT  0u
#define MTL_SAMPLER_LINEAR_CLAMP  1u
#define MTL_SAMPLER_LINEAR_REPEAT 2u /* and between levels */
#define MTL_SAMPLER_COUNT         3u

/* Blending of a pipeline state */
#define MTL_MIX_OFF           0u
#define MTL_MIX_ADD           1u
#define MTL_MIX_REVSUB        2u
#define MTL_MIX_ADD_HALF      3u /* one colour: half of what is there */
#define MTL_MIX_ALPHA         4u
#define MTL_BATCH_MIXES       4u

/* Texture modes with shaders of their own: palette * 2 + raw, and none */
#define MTL_TEXMODE_NONE      6u
#define MTL_TEXMODE_COUNT     7u

/* What an open pass draws into. Another of these, or a copy, ends it. */
#define MTL_PASS_NONE         0u
#define MTL_PASS_VRAM         1u
#define MTL_PASS_FRAME        2u
#define MTL_PASS_OTHER        3u

#define MTL_NOTHING           0xFFFFFFFFu

/* The pipeline states that depend on nothing, and then those that depend on
 * the samples of the VRAM */
enum
{
  MTL_PSO_DISPLAY = 0, /* 16-bit, 24-bit, 24-bit with smoothed chroma */
  MTL_PSO_READBACK = 3,
  MTL_PSO_BOX_DOWNSAMPLE,
  MTL_PSO_CURSOR,
  MTL_PSO_ADAPTIVE_MIP_FIRST,
  MTL_PSO_ADAPTIVE_MIP,
  MTL_PSO_ADAPTIVE_BLUR,
  MTL_PSO_ADAPTIVE_COMPOSITE,
  MTL_PSO_VRAM_RESOLVE,
  MTL_PSO_FIXED_COUNT,

  MTL_PSO_VRAM_FILL = MTL_PSO_FIXED_COUNT,
  MTL_PSO_VRAM_COPY,
  MTL_PSO_VRAM_WRITE,
  MTL_PSO_VRAM_IMAGE,
  MTL_PSO_CLEAR_DEPTH,
  MTL_PSO_UPDATE_DEPTH,
  MTL_PSO_COUNT
};

/* A buffer the CPU writes */
typedef struct mtl_segment
{
  id buffer;
  uint8_t* map;
  id reader;     /* the last command buffer committed that reads it, kept */
  uint32_t size;
  uint32_t used_by; /* serial of the last command buffer it was given to */
} mtl_segment_t;

typedef struct mtl_ring
{
  mtl_segment_t segs[MTL_RING_MAX_SEGS];
  uint32_t seg_size;
  uint32_t seg_count;
  uint32_t seg;    /* the segment being filled */
  uint32_t offset; /* how much of it is taken */
} mtl_ring_t;

/* A piece of a ring */
typedef struct mtl_piece
{
  mtl_segment_t* seg;
  uint32_t offset;
} mtl_piece_t;

typedef struct mtl_image
{
  id tex;
  uint32_t dims;
  uint32_t samples;
} mtl_image_t;

/* A frame's image, and what the frontend has to do with it */
typedef struct mtl_frame
{
  mtl_image_t img;
  /* The turn it was handed over in, and the one another took its place in. */
  uint32_t given;
  uint32_t taken;
  uint32_t order; /* of when that was */
  bool lent;
} mtl_frame_t;

struct mtl_texture
{
  mtl_image_t img;
};

struct mtl_context
{
  mtl_ring_t stream;
  mtl_ring_t upload;
  mtl_frame_t frames[MTL_MAX_FRAMES];
  const struct retro_hw_render_interface_metal* iface;
  id device;
  id queue;
  id samplers[MTL_SAMPLER_COUNT];
  id depth_states[MTL_DEPTH_COUNT];
  id pso[MTL_PSO_COUNT];
  /* What is being recorded; all kept. */
  id command;
  id blit;
  id render;
  /* Where vertices go when there is no memory for them, to be dropped. */
  uint8_t* spill;
  uint32_t spill_size;
  mtl_piece_t pixels;
  uint32_t pixels_dims;
  uint32_t serial; /* of the command buffer being recorded, or the next */
  uint32_t max_texture_size;
  uint32_t max_samples;
  uint32_t samples; /* the pipeline states from MTL_PSO_FIXED_COUNT on are for */
  uint32_t frame_count;
  uint32_t drawn; /* the frame mtl_context_present() hands over */
  uint32_t shown; /* the one it did last, or MTL_NOTHING */
  uint32_t frame_dims;
  uint32_t order;
  /* The frontend's sync indices, the one it was at when last looked at, and
   * how far they have gone round since the start: no less than this. */
  uint32_t index_count;
  uint32_t index;
  uint32_t turn;
  bool frame_fresh;
  bool stream_lent; /* the rest of its segment, for vertices */
  /* What the open pass has bound. */
  uint32_t pass;
  uint32_t cur_depth;
  uint32_t cur_viewport[2];
  uint32_t cur_scissor[2];
  id cur_pso;
  id cur_textures[MTL_MAX_BINDINGS];
  uint32_t cur_samplers[MTL_MAX_BINDINGS];
  id cur_vertices;
  id cur_uniforms;
  uint32_t cur_uniforms_offset;
  float cur_half; /* what is blended by, 0 for not set yet */
};

struct mtl_gpu
{
  mtl_image_t vram;
  mtl_image_t depth;
  mtl_image_t vram_read;
  /* Keeps the rows of the field that is not being shown. */
  mtl_image_t field;
  /* The picture at every size down to the native one, each level as a
   * texture of its own as well, and how much of the smaller ones to take. */
  mtl_image_t levels;
  id level_views[MTL_MAX_LEVELS];
  mtl_image_t weights;
  mtl_image_t readback;
  mtl_image_t image;
  id readback_buffer;
  const uint8_t* readback_map;
  mtl_context_t* ctx;
  id batch_pso[MTL_TEXMODE_COUNT][MTL_BATCH_MIXES];
  mtl_gpu_config_t config;
  uint32_t level_count;
  uint32_t scissor_pos;
  uint32_t scissor_dims;
  mtl_piece_t vertices; /* what was mapped last; no segment: the spill */
  mtl_piece_t uniforms;
  uint32_t uniforms_serial;
  uint8_t batch_ubo[MTL_BATCH_UBO_SIZE];
  bool has_pipelines;
};

/* The uniform blocks of the operations, as their shaders lay them out. */
typedef struct mtl_fill_ubo
{
  uint32_t fill[9];
  uint32_t interlaced;
  uint32_t wrapped;
  uint32_t pgxp_depth;
} mtl_fill_ubo_t;

typedef struct mtl_display_ubo
{
  uint32_t vram_offset[2];
  uint32_t crop_left;
  uint32_t field_offset;
  uint32_t resolution_scale;
  uint32_t interlaced;
  uint32_t interleaved;
  uint32_t output_scale;
  uint32_t dst_offset[2];
} mtl_display_ubo_t;

typedef struct mtl_downsample_ubo
{
  uint32_t src_offset[2];
  uint32_t dst_offset[2];
  uint32_t resolution_scale;
  uint32_t pad;
} mtl_downsample_ubo_t;

typedef struct mtl_composite_ubo
{
  float offset[2];
  float rcp_size[2];
  float max_level;
  uint32_t pad;
} mtl_composite_ubo_t;

static const char s_channel[] = "GPU_HW_Metal";

/* What draws send */
static SEL mtl_sel_pipeline, mtl_sel_depth, mtl_sel_viewport, mtl_sel_scissor;
static SEL mtl_sel_vertex_buffer, mtl_sel_fragment_buffer, mtl_sel_fragment_offset;
static SEL mtl_sel_fragment_texture, mtl_sel_fragment_sampler, mtl_sel_draw, mtl_sel_status;

/* ------------------------------------------------------------------
 * Messages, by what they take and return
 * ------------------------------------------------------------------ */

/* objc_msgSend() goes on to the method with the arguments as they are: it
 * has to be called as what the method is, never as what it is declared. */
static void (*mtl_message)(void) = (void (*)(void))objc_msgSend;

#define MTL_SEL(name) sel_registerName(name)

static id mtl_send(id object, const char* name)
{
  return ((id(*)(id, SEL))mtl_message)(object, MTL_SEL(name));
}

static id mtl_send_uint(id object, const char* name, mtl_uint value)
{
  return ((id(*)(id, SEL, mtl_uint))mtl_message)(object, MTL_SEL(name), value);
}

static id mtl_send_id(id object, const char* name, id value)
{
  return ((id(*)(id, SEL, id))mtl_message)(object, MTL_SEL(name), value);
}

static bool mtl_ask_uint(id object, const char* name, mtl_uint value)
{
  return ((BOOL(*)(id, SEL, mtl_uint))mtl_message)(object, MTL_SEL(name), value) != 0;
}

static void mtl_set(id object, const char* name, mtl_uint value)
{
  ((void (*)(id, SEL, mtl_uint))mtl_message)(object, MTL_SEL(name), value);
}

static void mtl_set_bool(id object, const char* name, int value)
{
  ((void (*)(id, SEL, BOOL))mtl_message)(object, MTL_SEL(name), value ? 1 : 0);
}

static void mtl_set_id(id object, const char* name, id value)
{
  ((void (*)(id, SEL, id))mtl_message)(object, MTL_SEL(name), value);
}

/* The caller's to release */
static id mtl_new(const char* name)
{
  return mtl_send((id)objc_getClass(name), "new");
}

static void mtl_release(id* object)
{
  if (*object)
    mtl_send(*object, "release");
  *object = NULL;
}

/* What the calls hand out without a reference goes with this. Whatever can
 * meet such an object has one. */
static id mtl_pool_new(void)
{
  return mtl_new("NSAutoreleasePool");
}

static void mtl_pool_drain(id pool)
{
  mtl_send(pool, "drain");
}

static void mtl_log_error(const char* what, id error)
{
  id text = error ? mtl_send(error, "localizedDescription") : NULL;
  Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "%s: %s", what,
             text ? (const char*)mtl_send(text, "UTF8String") : "no reason given");
}

/* ------------------------------------------------------------------
 * Command buffers and encoders
 * ------------------------------------------------------------------ */

static void mtl_end_encoders(mtl_context_t* ctx)
{
  if (ctx->render)
    mtl_send(ctx->render, "endEncoding");
  mtl_release(&ctx->render);
  if (ctx->blit)
    mtl_send(ctx->blit, "endEncoding");
  mtl_release(&ctx->blit);
  ctx->pass = MTL_PASS_NONE;
}

static id mtl_command(mtl_context_t* ctx)
{
  if (!ctx->command)
  {
    id pool = mtl_pool_new();
    ctx->command = mtl_send(mtl_send(ctx->queue, "commandBuffer"), "retain");
    mtl_pool_drain(pool);
  }
  return ctx->command;
}

static void mtl_ring_flown(mtl_context_t* ctx, mtl_ring_t* ring)
{
  uint32_t i;
  for (i = 0; i < ring->seg_count; i++)
  {
    mtl_segment_t* seg = &ring->segs[i];
    if (seg->used_by != ctx->serial)
      continue;
    mtl_release(&seg->reader);
    seg->reader = mtl_send(ctx->command, "retain");
  }
}

/* The work so far goes to the GPU. */
static void mtl_commit(mtl_context_t* ctx)
{
  if (!ctx->command)
    return;
  mtl_end_encoders(ctx);
  mtl_send(ctx->command, "commit");
  mtl_ring_flown(ctx, &ctx->stream);
  mtl_ring_flown(ctx, &ctx->upload);
  mtl_release(&ctx->command);
  ctx->serial++;
}

/* Copies go through one encoder, for as long as nothing is drawn. */
static id mtl_blit(mtl_context_t* ctx)
{
  if (!ctx->blit)
  {
    id pool;
    mtl_end_encoders(ctx);
    if (!mtl_command(ctx))
      return NULL;
    pool = mtl_pool_new();
    ctx->blit = mtl_send(mtl_send(ctx->command, "blitCommandEncoder"), "retain");
    mtl_pool_drain(pool);
  }
  return ctx->blit;
}

static void mtl_attachment(id at, id tex, mtl_uint load)
{
  mtl_set_id(at, "setTexture:", tex);
  mtl_set(at, "setLoadAction:", load);
  mtl_set(at, "setStoreAction:", MTL_STORE);
}

/* Begins a pass over an image, a depth image or both. What is loaded is
 * MTL_LOAD_*; clear is the colour of a cleared one. */
static bool mtl_pass_begin(mtl_context_t* ctx, uint32_t pass, id color, mtl_uint color_load,
                           const mtl_color_t* clear, id depth, mtl_uint depth_load, double clear_depth)
{
  id pool, desc;

  mtl_end_encoders(ctx);
  if (!mtl_command(ctx))
    return false;

  pool = mtl_pool_new();
  desc = mtl_send((id)objc_getClass("MTLRenderPassDescriptor"), "renderPassDescriptor");
  if (color)
  {
    id at = mtl_send_uint(mtl_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
    mtl_attachment(at, color, color_load);
    if (color_load == MTL_LOAD_CLEAR)
      ((void (*)(id, SEL, mtl_color_t))mtl_message)(at, MTL_SEL("setClearColor:"), *clear);
  }
  if (depth)
  {
    id at = mtl_send(desc, "depthAttachment");
    mtl_attachment(at, depth, depth_load);
    if (depth_load == MTL_LOAD_CLEAR)
      ((void (*)(id, SEL, double))mtl_message)(at, MTL_SEL("setClearDepth:"), clear_depth);
  }
  ctx->render = mtl_send(mtl_send_id(ctx->command, "renderCommandEncoderWithDescriptor:", desc), "retain");
  mtl_pool_drain(pool);
  if (!ctx->render)
    return false;

  ctx->pass = pass;
  ctx->cur_pso = NULL;
  ctx->cur_depth = MTL_NOTHING;
  /* These start as the whole of the target, which is not asked for: they are
   * set for the first draw. */
  ctx->cur_viewport[0] = ctx->cur_viewport[1] = MTL_NOTHING;
  ctx->cur_scissor[0] = ctx->cur_scissor[1] = MTL_NOTHING;
  memset(ctx->cur_textures, 0, sizeof(ctx->cur_textures));
  memset(ctx->cur_samplers, 0xFF, sizeof(ctx->cur_samplers));
  ctx->cur_vertices = NULL;
  ctx->cur_uniforms = NULL;
  ctx->cur_half = 0.0f;
  return true;
}

/* ------------------------------------------------------------------
 * Memory the CPU writes
 * ------------------------------------------------------------------ */

static bool mtl_segment_create(mtl_context_t* ctx, mtl_segment_t* seg, uint32_t size)
{
  id pool = mtl_pool_new();
  /* Shared: options are 0 */
  seg->buffer = ((id(*)(id, SEL, mtl_uint, mtl_uint))mtl_message)(ctx->device, MTL_SEL("newBufferWithLength:options:"),
                                                                 size, 0);
  seg->map = seg->buffer ? (uint8_t*)mtl_send(seg->buffer, "contents") : NULL;
  mtl_pool_drain(pool);
  if (!seg->map)
  {
    mtl_release(&seg->buffer);
    return false;
  }
  seg->size = size;
  return true;
}

/* The GPU has read all it was given of it; asked, never waited for. */
static bool mtl_segment_free(mtl_context_t* ctx, mtl_segment_t* seg)
{
  if (seg->used_by == ctx->serial)
    return false;
  if (!seg->reader)
    return true;
  if (((mtl_uint(*)(id, SEL))mtl_message)(seg->reader, mtl_sel_status) < MTL_STATUS_COMPLETED)
    return false;
  mtl_release(&seg->reader);
  return true;
}

/* Room for size bytes, in one piece. The segment there was before is still
 * the one another piece is in, so it is not taken again at once. */
static bool mtl_ring_reserve(mtl_context_t* ctx, mtl_ring_t* ring, uint32_t size, mtl_piece_t* piece)
{
  uint32_t offset = (ring->offset + (MTL_RING_ALIGN - 1u)) & ~(MTL_RING_ALIGN - 1u);
  if (offset + size > ring->segs[ring->seg].size)
  {
    uint32_t i;
    for (i = 1; i < ring->seg_count; i++)
    {
      uint32_t next = (ring->seg + i) % ring->seg_count;
      if (ring->segs[next].size >= size && mtl_segment_free(ctx, &ring->segs[next]))
      {
        ring->seg = next;
        break;
      }
    }
    if (i == ring->seg_count)
    {
      if (ring->seg_count == MTL_RING_MAX_SEGS ||
          !mtl_segment_create(ctx, &ring->segs[ring->seg_count], (size > ring->seg_size) ? size : ring->seg_size))
      {
        piece->seg = NULL;
        return false;
      }
      ring->seg = ring->seg_count++;
    }
    offset = 0;
  }
  ring->offset = offset;
  piece->seg = &ring->segs[ring->seg];
  piece->offset = offset;
  piece->seg->used_by = ctx->serial;
  return true;
}

static bool mtl_ring_create(mtl_context_t* ctx, mtl_ring_t* ring, uint32_t seg_size, uint32_t seg_count)
{
  ring->seg_size = seg_size;
  for (ring->seg_count = 0; ring->seg_count < seg_count; ring->seg_count++)
  {
    if (!mtl_segment_create(ctx, &ring->segs[ring->seg_count], seg_size))
      return false;
  }
  return true;
}

static void mtl_ring_destroy(mtl_ring_t* ring)
{
  uint32_t i;
  for (i = 0; i < ring->seg_count; i++)
  {
    mtl_release(&ring->segs[i].reader);
    mtl_release(&ring->segs[i].buffer);
  }
  ring->seg_count = 0;
}

/* A uniform block where the GPU reads it */
static bool mtl_uniforms(mtl_context_t* ctx, const void* data, uint32_t size, mtl_piece_t* piece)
{
  mtl_ring_t* ring = ctx->stream_lent ? &ctx->upload : &ctx->stream;
  if (!mtl_ring_reserve(ctx, ring, size, piece))
    return false;
  memcpy(piece->seg->map + piece->offset, data, size);
  ring->offset += size;
  return true;
}

/* ------------------------------------------------------------------
 * Images
 * ------------------------------------------------------------------ */

static void mtl_image_destroy(mtl_image_t* img)
{
  mtl_release(&img->tex);
  img->dims = 0;
  img->samples = 0;
}

static bool mtl_image_create(mtl_context_t* ctx, mtl_image_t* img, uint32_t dims, uint32_t samples, uint32_t levels,
                             mtl_uint format, mtl_uint usage)
{
  id desc;
  if (MTL_PAIR_A(dims) > ctx->max_texture_size || MTL_PAIR_B(dims) > ctx->max_texture_size)
    return false;
  desc = mtl_new("MTLTextureDescriptor");
  mtl_set(desc, "setPixelFormat:", format);
  mtl_set(desc, "setWidth:", MTL_PAIR_A(dims));
  mtl_set(desc, "setHeight:", MTL_PAIR_B(dims));
  mtl_set(desc, "setMipmapLevelCount:", levels);
  mtl_set(desc, "setStorageMode:", MTL_STORAGE_PRIVATE);
  mtl_set(desc, "setUsage:", usage);
  if (samples > 1)
  {
    mtl_set(desc, "setTextureType:", MTL_TYPE_2D_MULTISAMPLE);
    mtl_set(desc, "setSampleCount:", samples);
  }
  img->tex = mtl_send_id(ctx->device, "newTextureWithDescriptor:", desc);
  mtl_release(&desc);
  if (!img->tex)
    return false;
  img->dims = dims;
  img->samples = samples;
  return true;
}

static void mtl_origin(mtl_origin_t* origin, uint32_t pos)
{
  origin->x = MTL_PAIR_A(pos);
  origin->y = MTL_PAIR_B(pos);
  origin->z = 0;
}

static void mtl_size(mtl_size_t* size, uint32_t dims)
{
  size->width = MTL_PAIR_A(dims);
  size->height = MTL_PAIR_B(dims);
  size->depth = 1;
}

/* Copies between images of the same samples, or their first levels */
static void mtl_copy_image(mtl_context_t* ctx, const mtl_image_t* src, uint32_t src_pos, const mtl_image_t* dst,
                           uint32_t dst_pos, uint32_t dims)
{
  mtl_origin_t from, to;
  mtl_size_t size;
  id blit = mtl_blit(ctx);
  if (!blit)
    return;
  mtl_origin(&from, src_pos);
  mtl_origin(&to, dst_pos);
  mtl_size(&size, dims);
  ((void (*)(id, SEL, id, mtl_uint, mtl_uint, mtl_origin_t, mtl_size_t, id, mtl_uint, mtl_uint,
             mtl_origin_t))mtl_message)(
    blit,
    MTL_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
            "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
    src->tex, 0, 0, from, size, dst->tex, 0, 0, to);
}

/* Copies a piece of the upload ring, rows with nothing between them, to the
 * whole of an RGBA8 image's first dims */
static void mtl_copy_pixels(mtl_context_t* ctx, const mtl_piece_t* pixels, const mtl_image_t* dst, uint32_t dims)
{
  mtl_origin_t to;
  mtl_size_t size;
  mtl_uint stride = (mtl_uint)MTL_PAIR_A(dims) * 4u;
  id blit = mtl_blit(ctx);
  if (!blit)
    return;
  mtl_origin(&to, 0);
  mtl_size(&size, dims);
  ((void (*)(id, SEL, id, mtl_uint, mtl_uint, mtl_uint, mtl_size_t, id, mtl_uint, mtl_uint,
             mtl_origin_t))mtl_message)(
    blit,
    MTL_SEL("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
            "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
    pixels->seg->buffer, pixels->offset, stride, stride * MTL_PAIR_B(dims), size, dst->tex, 0, 0, to);
}

/* An RGBA8 image of pixels the CPU has */
static bool mtl_image_of_pixels(mtl_context_t* ctx, mtl_image_t* img, uint32_t dims, const void* pixels,
                                uint32_t stride)
{
  const uint32_t row = MTL_PAIR_A(dims) * 4u;
  mtl_piece_t piece;
  uint32_t y;

  if (img->dims != dims)
  {
    mtl_image_destroy(img);
    if (!mtl_image_create(ctx, img, dims, 1, 1, MTL_FORMAT_RGBA8, MTL_USAGE_SHADER_READ))
      return false;
  }
  if (!mtl_ring_reserve(ctx, &ctx->upload, row * MTL_PAIR_B(dims), &piece))
    return false;
  ctx->upload.offset += row * MTL_PAIR_B(dims);
  for (y = 0; y < MTL_PAIR_B(dims); y++)
    memcpy(piece.seg->map + piece.offset + y * row, (const uint8_t*)pixels + y * stride, row);
  mtl_copy_pixels(ctx, &piece, img, dims);
  return true;
}

/* ------------------------------------------------------------------
 * What a pass has bound. Only changes are recorded.
 * ------------------------------------------------------------------ */

static void mtl_bind_pipeline(mtl_context_t* ctx, id pso)
{
  if (ctx->cur_pso == pso)
    return;
  ctx->cur_pso = pso;
  ((void (*)(id, SEL, id))mtl_message)(ctx->render, mtl_sel_pipeline, pso);
}

/* For passes with a depth image */
static void mtl_bind_depth(mtl_context_t* ctx, uint32_t mode)
{
  if (ctx->cur_depth == mode)
    return;
  ctx->cur_depth = mode;
  ((void (*)(id, SEL, id))mtl_message)(ctx->render, mtl_sel_depth, ctx->depth_states[mode]);
}

static void mtl_bind_viewport(mtl_context_t* ctx, int32_t x, int32_t y, uint32_t dims)
{
  const uint32_t pos = ((uint32_t)x << 16) | ((uint32_t)y & 0xFFFFu);
  mtl_viewport_t vp;
  if (ctx->cur_viewport[0] == pos && ctx->cur_viewport[1] == dims)
    return;
  ctx->cur_viewport[0] = pos;
  ctx->cur_viewport[1] = dims;
  vp.x = (double)x;
  vp.y = (double)y;
  vp.width = (double)MTL_PAIR_A(dims);
  vp.height = (double)MTL_PAIR_B(dims);
  vp.znear = 0.0;
  vp.zfar = 1.0;
  ((void (*)(id, SEL, mtl_viewport_t))mtl_message)(ctx->render, mtl_sel_viewport, vp);
}

/* Inside the target, and not empty */
static void mtl_bind_scissor(mtl_context_t* ctx, uint32_t pos, uint32_t dims)
{
  mtl_rect_t rect;
  if (ctx->cur_scissor[0] == pos && ctx->cur_scissor[1] == dims)
    return;
  ctx->cur_scissor[0] = pos;
  ctx->cur_scissor[1] = dims;
  rect.x = MTL_PAIR_A(pos);
  rect.y = MTL_PAIR_B(pos);
  rect.width = MTL_PAIR_A(dims);
  rect.height = MTL_PAIR_B(dims);
  ((void (*)(id, SEL, mtl_rect_t))mtl_message)(ctx->render, mtl_sel_scissor, rect);
}

/* Viewport and scissor over one area of the target */
static void mtl_bind_area(mtl_context_t* ctx, uint32_t pos, uint32_t dims)
{
  mtl_bind_viewport(ctx, (int32_t)MTL_PAIR_A(pos), (int32_t)MTL_PAIR_B(pos), dims);
  mtl_bind_scissor(ctx, pos, dims);
}

static void mtl_bind_texture(mtl_context_t* ctx, uint32_t slot, id tex, uint32_t sampler)
{
  if (ctx->cur_textures[slot] != tex)
  {
    ctx->cur_textures[slot] = tex;
    ((void (*)(id, SEL, id, mtl_uint))mtl_message)(ctx->render, mtl_sel_fragment_texture, tex, slot);
  }
  if (sampler != MTL_NOTHING && ctx->cur_samplers[slot] != sampler)
  {
    ctx->cur_samplers[slot] = sampler;
    ((void (*)(id, SEL, id, mtl_uint))mtl_message)(ctx->render, mtl_sel_fragment_sampler, ctx->samplers[sampler],
                                                  slot);
  }
}

static void mtl_buffer_at(id encoder, SEL sel, const mtl_piece_t* piece, mtl_uint slot)
{
  ((void (*)(id, SEL, id, mtl_uint, mtl_uint))mtl_message)(encoder, sel, piece->seg->buffer, piece->offset, slot);
}

/* The fragment function's uniform block; true when it is another piece than
 * the one there was. */
static bool mtl_bind_uniforms(mtl_context_t* ctx, const mtl_piece_t* piece)
{
  if (ctx->cur_uniforms == piece->seg->buffer)
  {
    if (ctx->cur_uniforms_offset == piece->offset)
      return false;
    ((void (*)(id, SEL, mtl_uint, mtl_uint))mtl_message)(ctx->render, mtl_sel_fragment_offset, piece->offset,
                                                        MTL_FB_UNIFORMS);
  }
  else
    mtl_buffer_at(ctx->render, mtl_sel_fragment_buffer, piece, MTL_FB_UNIFORMS);
  ctx->cur_uniforms = piece->seg->buffer;
  ctx->cur_uniforms_offset = piece->offset;
  return true;
}

static void mtl_draw(mtl_context_t* ctx, uint32_t first, uint32_t count)
{
  ((void (*)(id, SEL, mtl_uint, mtl_uint, mtl_uint))mtl_message)(ctx->render, mtl_sel_draw, MTL_PRIMITIVE_TRIANGLE,
                                                                first, count);
}

/* A draw over the bound area with the uniform block of an operation */
static void mtl_draw_op(mtl_context_t* ctx, uint32_t pso, const void* ubo, uint32_t ubo_size)
{
  if (ubo)
  {
    mtl_piece_t piece;
    if (!mtl_uniforms(ctx, ubo, ubo_size, &piece))
      return;
    mtl_bind_uniforms(ctx, &piece);
  }
  mtl_bind_pipeline(ctx, ctx->pso[pso]);
  mtl_draw(ctx, 0, 3);
}

/* ------------------------------------------------------------------
 * Shaders and states
 * ------------------------------------------------------------------ */

static id mtl_function(mtl_context_t* ctx, const mtl_air_t* air, uint32_t shader)
{
  id error = NULL, function, data, library;
  size_t size = 0;
  const char* name = "a shader";
  const uint8_t* bytes = mtl_air_library(air, shader, &size, &name);
  if (!bytes)
    return NULL;
  data = dispatch_data_create(bytes, size, NULL, NULL);
  library = ((id(*)(id, SEL, id, id*))mtl_message)(ctx->device, MTL_SEL("newLibraryWithData:error:"), data, &error);
  mtl_release(&data);
  if (!library)
  {
    mtl_log_error(name, error);
    return NULL;
  }
  function = mtl_send_id(library, "newFunctionWithName:",
                         ((id(*)(id, SEL, const char*))mtl_message)((id)objc_getClass("NSString"),
                                                                   MTL_SEL("stringWithUTF8String:"), name));
  mtl_release(&library);
  if (!function)
    Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "No function %s in its library", name);
  return function;
}

typedef struct mtl_pipeline_desc
{
  id vs;
  id fs;
  id layout;            /* of the vertices, or NULL */
  mtl_uint color;       /* the format, or 0 for none */
  mtl_uint depth;
  uint32_t samples;
  uint32_t mix;         /* MTL_MIX_* */
  bool one_colour;      /* no second one to blend by */
  bool no_color_writes;
} mtl_pipeline_desc_t;

static id mtl_pipeline(mtl_context_t* ctx, const mtl_pipeline_desc_t* from)
{
  id error = NULL, pso, desc;
  if (!from->vs || !from->fs)
    return NULL;
  desc = mtl_new("MTLRenderPipelineDescriptor");
  mtl_set_id(desc, "setVertexFunction:", from->vs);
  mtl_set_id(desc, "setFragmentFunction:", from->fs);
  if (from->layout)
    mtl_set_id(desc, "setVertexDescriptor:", from->layout);
  if (from->samples > 1)
    mtl_set(desc, "setSampleCount:", from->samples);
  mtl_set(desc, "setDepthAttachmentPixelFormat:", from->depth);
  if (from->color)
  {
    id color = mtl_send_uint(mtl_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
    mtl_set(color, "setPixelFormat:", from->color);
    if (from->no_color_writes)
      mtl_set(color, "setWriteMask:", 0);
    if (from->mix != MTL_MIX_OFF)
    {
      const bool alpha = (from->mix == MTL_MIX_ALPHA);
      /* The second colour carries the factor of what is already in the
       * VRAM. */
      const mtl_uint there = alpha ? MTL_BLEND_INV_SRC_ALPHA :
                             !from->one_colour ? MTL_BLEND_SRC1_ALPHA :
                             (from->mix == MTL_MIX_ADD_HALF) ? MTL_BLEND_CONSTANT : MTL_BLEND_ONE;
      mtl_set_bool(color, "setBlendingEnabled:", 1);
      mtl_set(color, "setSourceRGBBlendFactor:", alpha ? MTL_BLEND_SRC_ALPHA : MTL_BLEND_ONE);
      mtl_set(color, "setDestinationRGBBlendFactor:", there);
      mtl_set(color, "setSourceAlphaBlendFactor:", MTL_BLEND_ONE);
      mtl_set(color, "setDestinationAlphaBlendFactor:", MTL_BLEND_ZERO);
      if (from->mix == MTL_MIX_REVSUB)
        mtl_set(color, "setRgbBlendOperation:", MTL_BLEND_OP_REVSUB);
    }
  }
  pso = ((id(*)(id, SEL, id, id*))mtl_message)(ctx->device, MTL_SEL("newRenderPipelineStateWithDescriptor:error:"),
                                              desc, &error);
  mtl_release(&desc);
  if (!pso)
    mtl_log_error("A pipeline state", error);
  return pso;
}

/* The pipeline state of a full-screen operation */
static bool mtl_op_pipeline(mtl_context_t* ctx, const mtl_air_t* air, id vs, uint32_t which, uint32_t shader,
                            mtl_uint color, mtl_uint depth, uint32_t samples)
{
  mtl_pipeline_desc_t desc;
  memset(&desc, 0, sizeof(desc));
  desc.vs = vs;
  desc.fs = mtl_function(ctx, air, shader);
  desc.color = color;
  desc.depth = depth;
  desc.samples = samples;
  desc.mix = (which == MTL_PSO_CURSOR) ? MTL_MIX_ALPHA : MTL_MIX_OFF;
  desc.no_color_writes = (which == MTL_PSO_CLEAR_DEPTH);
  mtl_release(&ctx->pso[which]);
  ctx->pso[which] = mtl_pipeline(ctx, &desc);
  mtl_release(&desc.fs);
  return ctx->pso[which] != NULL;
}

static bool mtl_fixed_pipelines(mtl_context_t* ctx)
{
  static const struct
  {
    uint8_t pso, shader, format;
  } ops[MTL_PSO_FIXED_COUNT] = {
    {MTL_PSO_DISPLAY, MTL_SH_DISPLAY_FS, MTL_FORMAT_RGBA8},
    {MTL_PSO_DISPLAY + 1, MTL_SH_DISPLAY_FS + 1, MTL_FORMAT_RGBA8},
    {MTL_PSO_DISPLAY + 2, MTL_SH_DISPLAY_FS + 2, MTL_FORMAT_RGBA8},
    {MTL_PSO_READBACK, MTL_SH_VRAM_READBACK_FS, MTL_FORMAT_RGBA8},
    {MTL_PSO_BOX_DOWNSAMPLE, MTL_SH_BOX_DOWNSAMPLE_FS, MTL_FORMAT_RGBA8},
    {MTL_PSO_CURSOR, MTL_SH_CURSOR_FS, MTL_FORMAT_RGBA8},
    {MTL_PSO_ADAPTIVE_MIP_FIRST, MTL_SH_ADAPTIVE_MIP_FIRST_FS, MTL_FORMAT_RGBA8},
    {MTL_PSO_ADAPTIVE_MIP, MTL_SH_ADAPTIVE_MIP_FS, MTL_FORMAT_RGBA8},
    {MTL_PSO_ADAPTIVE_BLUR, MTL_SH_ADAPTIVE_BLUR_FS, MTL_FORMAT_R8},
    {MTL_PSO_ADAPTIVE_COMPOSITE, MTL_SH_ADAPTIVE_COMPOSITE_FS, MTL_FORMAT_RGBA8},
    {MTL_PSO_VRAM_RESOLVE, MTL_SH_VRAM_RESOLVE_FS, MTL_FORMAT_RGBA8}};
  mtl_air_t air;
  id vs;
  uint32_t i;
  bool ok = true;

  if (!mtl_air_unpack(&air, MTL_AIR_COMMON))
    return false;
  vs = mtl_function(ctx, &air, MTL_SH_SCREEN_QUAD_VS);
  for (i = 0; ok && i < MTL_PSO_FIXED_COUNT; i++)
    ok = mtl_op_pipeline(ctx, &air, vs, ops[i].pso, ops[i].shader, ops[i].format, 0, 1);
  mtl_release(&vs);
  mtl_air_free(&air);
  return ok;
}

/* Those that draw into the VRAM */
static bool mtl_vram_pipelines(mtl_context_t* ctx, const mtl_air_t* air, uint32_t samples)
{
  id vs;
  bool ok;
  if (ctx->samples == samples)
    return true;
  ctx->samples = 0;
  vs = mtl_function(ctx, air, MTL_SH_SCREEN_QUAD_VS);
  ok = mtl_op_pipeline(ctx, air, vs, MTL_PSO_VRAM_FILL, MTL_SH_VRAM_FILL_FS, MTL_FORMAT_RGBA8, MTL_FORMAT_DEPTH32,
                       samples) &&
       mtl_op_pipeline(ctx, air, vs, MTL_PSO_VRAM_COPY, MTL_SH_VRAM_COPY_FS, MTL_FORMAT_RGBA8, MTL_FORMAT_DEPTH32,
                       samples) &&
       mtl_op_pipeline(ctx, air, vs, MTL_PSO_VRAM_WRITE, MTL_SH_VRAM_WRITE_FS, MTL_FORMAT_RGBA8, MTL_FORMAT_DEPTH32,
                       samples) &&
       mtl_op_pipeline(ctx, air, vs, MTL_PSO_VRAM_IMAGE, MTL_SH_CURSOR_FS, MTL_FORMAT_RGBA8, MTL_FORMAT_DEPTH32,
                       samples) &&
       mtl_op_pipeline(ctx, air, vs, MTL_PSO_CLEAR_DEPTH, MTL_SH_VRAM_FILL_FS, MTL_FORMAT_RGBA8, MTL_FORMAT_DEPTH32,
                       samples) &&
       mtl_op_pipeline(ctx, air, vs, MTL_PSO_UPDATE_DEPTH,
                       (samples > 1) ? MTL_SH_VRAM_UPDATE_DEPTH_MSAA_FS : MTL_SH_VRAM_UPDATE_DEPTH_FS, 0,
                       MTL_FORMAT_DEPTH32, samples);
  mtl_release(&vs);
  if (ok)
    ctx->samples = samples;
  return ok;
}

static void mtl_attribute(id desc, uint32_t location, mtl_uint format, mtl_uint offset)
{
  id at = mtl_send_uint(mtl_send(desc, "attributes"), "objectAtIndexedSubscript:", location);
  mtl_set(at, "setFormat:", format);
  mtl_set(at, "setOffset:", offset);
  mtl_set(at, "setBufferIndex:", MTL_VB_VERTICES);
}

/* A batch vertex: position, colour, and with a texture its coordinates, its
 * page and the limits of the coordinates */
static id mtl_batch_layout(bool textured)
{
  id desc = mtl_send((id)objc_getClass("MTLVertexDescriptor"), "vertexDescriptor");
  id layout = mtl_send_uint(mtl_send(desc, "layouts"), "objectAtIndexedSubscript:", MTL_VB_VERTICES);
  mtl_set(layout, "setStride:", MTL_VERTEX_SIZE);
  mtl_attribute(desc, 0, MTL_VERTEX_FLOAT4, 0);
  mtl_attribute(desc, 1, MTL_VERTEX_FLOAT3, 16);
  if (textured)
  {
    mtl_attribute(desc, 2, MTL_VERTEX_FLOAT2, 32);
    mtl_attribute(desc, 3, MTL_VERTEX_UINT, 28);
    mtl_attribute(desc, 4, MTL_VERTEX_UCHAR4_NORM, 40);
  }
  return desc;
}

static void mtl_batch_release(mtl_gpu_t* gpu)
{
  uint32_t mode, mix;
  for (mode = 0; mode < MTL_TEXMODE_COUNT; mode++)
  {
    for (mix = 0; mix < MTL_BATCH_MIXES; mix++)
      mtl_release(&gpu->batch_pso[mode][mix]);
  }
}

/* Every pipeline state batches can ask for with these settings */
static bool mtl_batch_pipelines(mtl_gpu_t* gpu, const mtl_air_t* common, const mtl_gpu_config_t* config)
{
  mtl_context_t* ctx = gpu->ctx;
  const uint32_t interp = (config->samples == 1) ? MTL_INTERP_CENTER :
                          config->sample_shading ? MTL_INTERP_SAMPLE : MTL_INTERP_CENTROID;
  const uint32_t no_persp = config->no_perspective ? 1u : 0u;
  mtl_pipeline_desc_t desc;
  mtl_air_t air, one;
  const mtl_air_t* untextured = common;
  uint32_t untextured_fs = MTL_SH_BATCH_UNTEXTURED_FS, textured_fs = MTL_SH_BATCH_TEXTURED_FS +
                                                                    config->filter * MTL_SH_PER_FILTER;
  id vs[2], layouts[2];
  uint32_t mode, mix;
  bool ok = true;

  mtl_batch_release(gpu);
  memset(&one, 0, sizeof(one));
  if (config->one_colour)
  {
    /* (a filter that blends its edges is not asked for: gpu_hw.c) */
    if (!mtl_air_unpack(&one, MTL_AIR_ONE_COLOUR))
      return false;
    untextured = &one;
    untextured_fs = MTL_SH_ONE_COLOUR_UNTEXTURED_FS;
    textured_fs = MTL_SH_ONE_COLOUR_TEXTURED_FS + MTL_ONE_COLOUR_FILTER(config->filter) * MTL_SH_PER_FILTER;
  }
  if (!mtl_air_unpack(&air, config->one_colour ? MTL_AIR_ONE_COLOUR_FILTER(config->filter) :
                                                 MTL_AIR_FILTER(config->filter)))
  {
    mtl_air_free(&one);
    return false;
  }
  for (mode = 0; mode < 2; mode++)
  {
    vs[mode] = mtl_function(ctx, common, MTL_SH_BATCH_VS + mode);
    layouts[mode] = mtl_batch_layout(mode != 0);
  }

  memset(&desc, 0, sizeof(desc));
  desc.color = MTL_FORMAT_RGBA8;
  desc.depth = MTL_FORMAT_DEPTH32;
  desc.samples = config->samples;
  desc.one_colour = config->one_colour != 0;
  for (mode = 0; ok && mode < MTL_TEXMODE_COUNT; mode++)
  {
    const bool textured = (mode != MTL_TEXMODE_NONE);
    desc.vs = vs[textured];
    desc.layout = layouts[textured];
    desc.fs = textured ? mtl_function(ctx, &air, textured_fs + interp * 12u + no_persp * 6u + mode) :
                         mtl_function(ctx, untextured, untextured_fs + interp * 2u + no_persp);
    /* (the last is for one colour alone) */
    for (mix = 0; ok && mix < MTL_BATCH_MIXES - !config->one_colour; mix++)
    {
      desc.mix = mix;
      gpu->batch_pso[mode][mix] = mtl_pipeline(ctx, &desc);
      ok = gpu->batch_pso[mode][mix] != NULL;
    }
    mtl_release(&desc.fs);
  }
  mtl_release(&vs[0]);
  mtl_release(&vs[1]);
  mtl_air_free(&air);
  mtl_air_free(&one);
  return ok;
}

static bool mtl_states(mtl_context_t* ctx)
{
  static const uint8_t compare[MTL_DEPTH_COUNT] = {MTL_COMPARE_ALWAYS, MTL_COMPARE_ALWAYS, MTL_COMPARE_GREATER_EQUAL,
                                                  MTL_COMPARE_LESS_EQUAL};
  uint32_t i;

  for (i = 0; i < MTL_DEPTH_COUNT; i++)
  {
    id desc = mtl_new("MTLDepthStencilDescriptor");
    mtl_set(desc, "setDepthCompareFunction:", compare[i]);
    mtl_set_bool(desc, "setDepthWriteEnabled:", i != MTL_DEPTH_OFF);
    ctx->depth_states[i] = mtl_send_id(ctx->device, "newDepthStencilStateWithDescriptor:", desc);
    mtl_release(&desc);
    if (!ctx->depth_states[i])
      return false;
  }
  for (i = 0; i < MTL_SAMPLER_COUNT; i++)
  {
    id desc = mtl_new("MTLSamplerDescriptor");
    if (i != MTL_SAMPLER_POINT_REPEAT)
    {
      mtl_set(desc, "setMinFilter:", MTL_FILTER_LINEAR);
      mtl_set(desc, "setMagFilter:", MTL_FILTER_LINEAR);
    }
    if (i != MTL_SAMPLER_LINEAR_CLAMP)
    {
      mtl_set(desc, "setSAddressMode:", MTL_ADDRESS_REPEAT);
      mtl_set(desc, "setTAddressMode:", MTL_ADDRESS_REPEAT);
    }
    if (i == MTL_SAMPLER_LINEAR_REPEAT)
      mtl_set(desc, "setMipFilter:", MTL_MIPS_LINEAR);
    ctx->samplers[i] = mtl_send_id(ctx->device, "newSamplerStateWithDescriptor:", desc);
    mtl_release(&desc);
    if (!ctx->samplers[i])
      return false;
  }
  return true;
}

/* ------------------------------------------------------------------
 * Context
 * ------------------------------------------------------------------ */

static void mtl_selectors(void)
{
  mtl_sel_pipeline = MTL_SEL("setRenderPipelineState:");
  mtl_sel_depth = MTL_SEL("setDepthStencilState:");
  mtl_sel_viewport = MTL_SEL("setViewport:");
  mtl_sel_scissor = MTL_SEL("setScissorRect:");
  mtl_sel_vertex_buffer = MTL_SEL("setVertexBuffer:offset:atIndex:");
  mtl_sel_fragment_buffer = MTL_SEL("setFragmentBuffer:offset:atIndex:");
  mtl_sel_fragment_offset = MTL_SEL("setFragmentBufferOffset:atIndex:");
  mtl_sel_fragment_texture = MTL_SEL("setFragmentTexture:atIndex:");
  mtl_sel_fragment_sampler = MTL_SEL("setFragmentSamplerState:atIndex:");
  mtl_sel_draw = MTL_SEL("drawPrimitives:vertexStart:vertexCount:");
  mtl_sel_status = MTL_SEL("status");
}

/* The frontend keeps the image it draws from, and the command buffers those
 * they draw into. */
static void mtl_frames_destroy(mtl_context_t* ctx)
{
  uint32_t i;
  for (i = 0; i < MTL_MAX_FRAMES; i++)
  {
    mtl_image_destroy(&ctx->frames[i].img);
    ctx->frames[i].lent = false;
  }
  ctx->shown = MTL_NOTHING;
  ctx->frame_fresh = false;
}

/* Every Mac's GPU has textures of 16384 a side, and an iPhone's or an Apple
 * TV's from its third family on. */
static uint32_t mtl_query_texture_size(id device)
{
#if TARGET_OS_IPHONE
  SEL family = MTL_SEL("supportsFamily:");
  if (((BOOL(*)(id, SEL, SEL))mtl_message)(device, MTL_SEL("respondsToSelector:"), family))
  {
    return ((BOOL(*)(id, SEL, long))mtl_message)(device, family, MTL_GPU_FAMILY_APPLE3) ? 16384u : 8192u;
  }
#if TARGET_OS_TV
  return mtl_ask_uint(device, "supportsFeatureSet:", MTL_FEATURES_TVOS_FAMILY2) ? 16384u : 8192u;
#else
  return mtl_ask_uint(device, "supportsFeatureSet:", MTL_FEATURES_IOS_FAMILY3) ? 16384u : 8192u;
#endif
#else
  (void)device;
  return 16384u;
#endif
}

uint32_t mtl_context_max_texture_size(const mtl_context_t* ctx)
{
  return ctx->max_texture_size;
}

uint32_t mtl_context_max_samples(const mtl_context_t* ctx)
{
  return ctx->max_samples;
}

uint32_t mtl_context_fit_samples(const mtl_context_t* ctx, uint32_t wanted)
{
  uint32_t samples;
  for (samples = 32; samples > 1; samples /= 2)
  {
    if (samples <= wanted && mtl_ask_uint(ctx->device, "supportsTextureSampleCount:", samples))
      return samples;
  }
  return 1;
}

void mtl_context_destroy(mtl_context_t* ctx)
{
  id pool;
  uint32_t i;
  if (!ctx)
    return;

  /* Nothing is waited for: the command buffers on their way keep what they
   * use, and the frontend is told that the frame is no longer there. */
  pool = mtl_pool_new();
  ctx->iface->set_texture(ctx->iface->handle, NULL);
  mtl_end_encoders(ctx);
  mtl_release(&ctx->command);
  mtl_ring_destroy(&ctx->stream);
  mtl_ring_destroy(&ctx->upload);
  mtl_frames_destroy(ctx);
  for (i = 0; i < MTL_PSO_COUNT; i++)
    mtl_release(&ctx->pso[i]);
  for (i = 0; i < MTL_SAMPLER_COUNT; i++)
    mtl_release(&ctx->samplers[i]);
  for (i = 0; i < MTL_DEPTH_COUNT; i++)
    mtl_release(&ctx->depth_states[i]);
  mtl_pool_drain(pool);
  free(ctx->spill);
  free(ctx);
}

mtl_context_t* mtl_context_create(const struct retro_hw_render_interface_metal* iface)
{
  mtl_context_t* ctx;
  unsigned mask;
  id pool;
  bool ok;

  if (!iface->device || !iface->command_queue)
    return NULL;
  ctx = (mtl_context_t*)calloc(1, sizeof(*ctx));
  if (!ctx)
    return NULL;
  ctx->iface = iface;
  ctx->device = (id)iface->device;
  ctx->queue = (id)iface->command_queue;
  ctx->serial = 1;

  for (mask = iface->get_sync_index_mask(iface->handle); mask; mask >>= 1)
    ctx->index_count++;
  if (!ctx->index_count)
    ctx->index_count = 1;
  /* Two more than there are indices: the one the frontend holds, and one for
   * the turn round. */
  if (ctx->index_count > MTL_MAX_FRAMES - 2u)
    ctx->index_count = MTL_MAX_FRAMES - 2u;
  ctx->frame_count = ctx->index_count + 2u;
  ctx->index = iface->get_sync_index(iface->handle);
  if (ctx->index >= ctx->index_count)
    ctx->index = 0;
  ctx->shown = MTL_NOTHING;

  mtl_selectors();
  ctx->max_texture_size = mtl_query_texture_size(ctx->device);
  ctx->max_samples = mtl_context_fit_samples(ctx, 32);

  pool = mtl_pool_new();
  ok = mtl_ring_create(ctx, &ctx->stream, MTL_STREAM_SEG_SIZE, MTL_STREAM_SEGS) &&
       mtl_ring_create(ctx, &ctx->upload, MTL_UPLOAD_SEG_SIZE, MTL_UPLOAD_SEGS);
  mtl_pool_drain(pool);
  if (!ok)
  {
    mtl_context_destroy(ctx);
    return NULL;
  }
  return ctx;
}

mtl_texture_t* mtl_texture_create(mtl_context_t* ctx, uint32_t dims, uint32_t samples, const void* pixels,
                                  uint32_t stride)
{
  mtl_texture_t* tex = (mtl_texture_t*)calloc(1, sizeof(*tex));
  id pool;
  bool ok;
  if (!tex)
    return NULL;
  pool = mtl_pool_new();
  if (pixels)
    ok = samples == 1 && mtl_image_of_pixels(ctx, &tex->img, dims, pixels, stride);
  else
    ok = mtl_image_create(ctx, &tex->img, dims, samples, 1, MTL_FORMAT_RGBA8, MTL_USAGE_SHADER_READ);
  mtl_pool_drain(pool);
  if (!ok)
  {
    mtl_texture_destroy(ctx, tex);
    return NULL;
  }
  return tex;
}

void mtl_texture_destroy(mtl_context_t* ctx, mtl_texture_t* tex)
{
  (void)ctx;
  if (!tex)
    return;
  mtl_image_destroy(&tex->img);
  free(tex);
}

/* It stands still while the frontend skips frames, and with its video on
 * another thread it is that thread's frame. */
static void mtl_look_at_index(mtl_context_t* ctx)
{
  const uint32_t index = ctx->iface->get_sync_index(ctx->iface->handle);
  if (index >= ctx->index_count)
    return;
  ctx->turn += (index + ctx->index_count - ctx->index) % ctx->index_count;
  ctx->index = index;
}

/* An image no frame of the frontend's still to be committed reads. When its
 * index comes to a value, the frontend has committed what it drew from the
 * image handed over under it, and it draws from an image until another takes
 * its place: so one is free once the index has gone all the way round since
 * that. One replaced in the very turn it was given in was never drawn from.
 * The one handed over last is the frontend's. */
static uint32_t mtl_frame_pick(mtl_context_t* ctx)
{
  uint32_t best = MTL_NOTHING;
  uint32_t skipped = MTL_NOTHING;
  uint32_t i;

  mtl_look_at_index(ctx);
  for (i = 0; i < ctx->frame_count; i++)
  {
    mtl_frame_t* frame = &ctx->frames[i];
    uint32_t* which;
    if (i == ctx->shown)
      continue;
    if (frame->lent && ctx->turn - frame->taken >= ctx->index_count)
      frame->lent = false;
    if (frame->lent && frame->given != frame->taken)
      continue;
    which = frame->lent ? &skipped : &best;
    if (*which == MTL_NOTHING || (int32_t)(frame->order - ctx->frames[*which].order) < 0)
      *which = i;
  }
  return (best != MTL_NOTHING) ? best : skipped;
}

/* The next frame's image, at least as large as it. It only ever grows, so
 * that a picture whose size goes back and forth makes no new ones. */
static const mtl_image_t* mtl_frame_next(mtl_context_t* ctx, uint32_t dims)
{
  mtl_image_t* img;
  /* One that was drawn and not handed over is drawn again. */
  if (!ctx->frame_fresh)
  {
    const uint32_t next = mtl_frame_pick(ctx);
    if (next == MTL_NOTHING)
      return NULL;
    ctx->drawn = next;
  }
  img = &ctx->frames[ctx->drawn].img;
  if (MTL_PAIR_A(dims) > MTL_PAIR_A(img->dims) || MTL_PAIR_B(dims) > MTL_PAIR_B(img->dims))
  {
    const uint32_t width = (MTL_PAIR_A(dims) > MTL_PAIR_A(img->dims)) ? MTL_PAIR_A(dims) : MTL_PAIR_A(img->dims);
    const uint32_t height = (MTL_PAIR_B(dims) > MTL_PAIR_B(img->dims)) ? MTL_PAIR_B(dims) : MTL_PAIR_B(img->dims);
    mtl_image_destroy(img);
    if (!mtl_image_create(ctx, img, MTL_PAIR(width, height), 1, 1, MTL_FORMAT_RGBA8,
                          MTL_USAGE_RENDER_TARGET | MTL_USAGE_SHADER_READ))
    {
      ctx->frame_fresh = false;
      return NULL;
    }
  }
  ctx->frame_dims = dims;
  return img;
}

void* mtl_context_begin_pixels(mtl_context_t* ctx, uint32_t dims, uint32_t* stride)
{
  *stride = MTL_PAIR_A(dims) * 4u;
  if (!mtl_ring_reserve(ctx, &ctx->upload, *stride * MTL_PAIR_B(dims), &ctx->pixels))
    return NULL;
  ctx->upload.offset += *stride * MTL_PAIR_B(dims);
  ctx->pixels_dims = dims;
  return ctx->pixels.seg->map + ctx->pixels.offset;
}

void mtl_context_end_pixels(mtl_context_t* ctx)
{
  id pool = mtl_pool_new();
  const mtl_image_t* frame = ctx->pixels.seg ? mtl_frame_next(ctx, ctx->pixels_dims) : NULL;
  if (frame)
  {
    ctx->pixels.seg->used_by = ctx->serial;
    mtl_copy_pixels(ctx, &ctx->pixels, frame, ctx->pixels_dims);
    ctx->frame_fresh = true;
  }
  ctx->pixels.seg = NULL;
  mtl_pool_drain(pool);
}

uint32_t mtl_context_present(mtl_context_t* ctx, bool show, const mtl_texture_t* cursor, int32_t cursor_x,
                             int32_t cursor_y, uint32_t cursor_dims)
{
  mtl_frame_t* frame = &ctx->frames[ctx->drawn];
  if (!show || !ctx->frame_fresh)
  {
    /* Nothing new to show; what was recorded still goes out. */
    mtl_commit(ctx);
    return 0;
  }

  if (cursor && ctx->pso[MTL_PSO_CURSOR] &&
      (ctx->pass == MTL_PASS_FRAME || mtl_pass_begin(ctx, MTL_PASS_FRAME, frame->img.tex, MTL_LOAD_LOAD, NULL, NULL, 0,
                                                            0.0)))
  {
    mtl_bind_viewport(ctx, cursor_x, cursor_y, cursor_dims);
    mtl_bind_scissor(ctx, 0, ctx->frame_dims);
    mtl_bind_texture(ctx, 0, cursor->img.tex, MTL_SAMPLER_LINEAR_CLAMP);
    mtl_draw_op(ctx, MTL_PSO_CURSOR, NULL, 0);
  }

  /* Before video_refresh: the frontend's work on the queue comes after. */
  mtl_commit(ctx);
  mtl_look_at_index(ctx);
  if (ctx->shown != MTL_NOTHING)
  {
    ctx->frames[ctx->shown].taken = ctx->turn;
    ctx->frames[ctx->shown].order = ++ctx->order;
  }
  frame->lent = true;
  frame->given = frame->taken = ctx->turn;
  ctx->shown = ctx->drawn;
  ctx->iface->set_texture(ctx->iface->handle, frame->img.tex);
  ctx->frame_fresh = false;
  return ctx->frame_dims;
}

/* ------------------------------------------------------------------
 * The emulated GPU
 * ------------------------------------------------------------------ */

static void mtl_gpu_destroy_framebuffer(mtl_gpu_t* gpu)
{
  uint32_t i;
  mtl_end_encoders(gpu->ctx);
  mtl_image_destroy(&gpu->vram);
  mtl_image_destroy(&gpu->depth);
  mtl_image_destroy(&gpu->vram_read);
  mtl_image_destroy(&gpu->field);
  mtl_image_destroy(&gpu->levels);
  mtl_image_destroy(&gpu->weights);
  for (i = 0; i < MTL_MAX_LEVELS; i++)
    mtl_release(&gpu->level_views[i]);
  gpu->level_count = 0;
}

mtl_gpu_t* mtl_gpu_create(mtl_context_t* ctx)
{
  mtl_gpu_t* gpu = (mtl_gpu_t*)calloc(1, sizeof(*gpu));
  mtl_segment_t buffer;
  id pool;
  bool ok;
  if (!gpu)
    return NULL;
  gpu->ctx = ctx;
  gpu->scissor_dims = MTL_PAIR(MTL_VRAM_WIDTH, MTL_VRAM_HEIGHT);

  pool = mtl_pool_new();
  memset(&buffer, 0, sizeof(buffer));
  ok = (ctx->samplers[MTL_SAMPLER_COUNT - 1u] || mtl_states(ctx)) &&
       (ctx->pso[MTL_PSO_FIXED_COUNT - 1] || mtl_fixed_pipelines(ctx)) &&
       mtl_segment_create(ctx, &buffer, MTL_READBACK_STRIDE * MTL_VRAM_HEIGHT) &&
       mtl_image_create(ctx, &gpu->readback, MTL_PAIR(MTL_READBACK_WIDTH, MTL_VRAM_HEIGHT), 1, 1, MTL_FORMAT_RGBA8,
                        MTL_USAGE_RENDER_TARGET);
  gpu->readback_buffer = buffer.buffer;
  gpu->readback_map = buffer.map;
  mtl_pool_drain(pool);
  if (!ok)
  {
    mtl_gpu_destroy(gpu);
    return NULL;
  }
  return gpu;
}

void mtl_gpu_destroy(mtl_gpu_t* gpu)
{
  id pool;
  if (!gpu)
    return;
  pool = mtl_pool_new();
  mtl_gpu_destroy_framebuffer(gpu);
  mtl_batch_release(gpu);
  mtl_image_destroy(&gpu->readback);
  mtl_image_destroy(&gpu->image);
  mtl_release(&gpu->readback_buffer);
  mtl_pool_drain(pool);
  free(gpu);
}

/* The picture's levels, down to the native resolution */
static bool mtl_adaptive_images(mtl_gpu_t* gpu, uint32_t vram_dims, uint32_t scale)
{
  mtl_context_t* ctx = gpu->ctx;
  uint32_t i;
  for (gpu->level_count = 1; (scale >> gpu->level_count) != 0; gpu->level_count++) {}
  if (gpu->level_count > MTL_MAX_LEVELS)
    return false;
  if (!mtl_image_create(ctx, &gpu->levels, vram_dims, 1, gpu->level_count, MTL_FORMAT_RGBA8,
                        MTL_USAGE_RENDER_TARGET | MTL_USAGE_SHADER_READ) ||
      !mtl_image_create(ctx, &gpu->weights, MTL_PAIR(MTL_VRAM_WIDTH, MTL_VRAM_HEIGHT), 1, 1, MTL_FORMAT_R8,
                        MTL_USAGE_RENDER_TARGET | MTL_USAGE_SHADER_READ))
  {
    return false;
  }
  for (i = 0; i < gpu->level_count; i++)
  {
    mtl_range_t level, slice;
    level.location = i;
    level.length = 1;
    slice.location = 0;
    slice.length = 1;
    gpu->level_views[i] = ((id(*)(id, SEL, mtl_uint, mtl_uint, mtl_range_t, mtl_range_t))mtl_message)(
      gpu->levels.tex, MTL_SEL("newTextureViewWithPixelFormat:textureType:levels:slices:"), MTL_FORMAT_RGBA8,
      MTL_TYPE_2D, level, slice);
    if (!gpu->level_views[i])
      return false;
  }
  return true;
}

static bool mtl_gpu_create_framebuffer(mtl_gpu_t* gpu, const mtl_gpu_config_t* config)
{
  mtl_context_t* ctx = gpu->ctx;
  const uint32_t scale = config->resolution_scale;
  const uint32_t vram_dims = MTL_PAIR(MTL_VRAM_WIDTH * scale, MTL_VRAM_HEIGHT * scale);

  mtl_gpu_destroy_framebuffer(gpu);
  mtl_frames_destroy(ctx); /* they were for another size */

  /* 32-bit float depth: with PGXP it holds the perspective W of the
   * vertices at the precision they carry it. It is kept from pass to pass,
   * as it says which pixels are masked. */
  if (!mtl_image_create(ctx, &gpu->vram, vram_dims, config->samples, 1, MTL_FORMAT_RGBA8,
                        MTL_USAGE_RENDER_TARGET | MTL_USAGE_SHADER_READ) ||
      !mtl_image_create(ctx, &gpu->depth, vram_dims, config->samples, 1, MTL_FORMAT_DEPTH32,
                        MTL_USAGE_RENDER_TARGET) ||
      !mtl_image_create(ctx, &gpu->vram_read, vram_dims, 1, 1, MTL_FORMAT_RGBA8,
                        (config->samples > 1) ? (MTL_USAGE_RENDER_TARGET | MTL_USAGE_SHADER_READ) :
                                                MTL_USAGE_SHADER_READ) ||
      !mtl_image_create(ctx, &gpu->field, MTL_PAIR(MTL_MAX_DISPLAY_WIDTH * scale, MTL_MAX_DISPLAY_HEIGHT * scale), 1,
                        1, MTL_FORMAT_RGBA8, MTL_USAGE_RENDER_TARGET | MTL_USAGE_SHADER_READ) ||
      (config->adaptive && !mtl_adaptive_images(gpu, vram_dims, scale)))
  {
    mtl_gpu_destroy_framebuffer(gpu);
    return false;
  }
  gpu->scissor_pos = 0;
  gpu->scissor_dims = vram_dims;
  return true;
}

bool mtl_gpu_set_pipelines(mtl_gpu_t* gpu, const mtl_gpu_config_t* config)
{
  const mtl_gpu_config_t* old = &gpu->config;
  mtl_air_t common;
  id pool;

  if (gpu->has_pipelines && old->samples == config->samples && old->filter == config->filter &&
      old->sample_shading == config->sample_shading && old->no_perspective == config->no_perspective &&
      old->one_colour == config->one_colour)
  {
    return true;
  }

  /* What is recorded was for the old ones. */
  mtl_end_encoders(gpu->ctx);
  gpu->has_pipelines = false;
  if (!mtl_air_unpack(&common, MTL_AIR_COMMON))
    return false;
  pool = mtl_pool_new();
  gpu->has_pipelines =
    mtl_vram_pipelines(gpu->ctx, &common, config->samples) && mtl_batch_pipelines(gpu, &common, config);
  mtl_pool_drain(pool);
  mtl_air_free(&common);

  gpu->config.samples = config->samples;
  gpu->config.filter = config->filter;
  gpu->config.sample_shading = config->sample_shading;
  gpu->config.no_perspective = config->no_perspective;
  gpu->config.one_colour = config->one_colour;
  return gpu->has_pipelines;
}

bool mtl_gpu_set_framebuffer(mtl_gpu_t* gpu, const mtl_gpu_config_t* config, bool* replaced)
{
  id pool;
  bool ok;

  *replaced = !gpu->vram.tex || gpu->config.resolution_scale != config->resolution_scale ||
              gpu->vram.samples != config->samples || gpu->config.adaptive != config->adaptive;
  if (!*replaced)
    return true;

  pool = mtl_pool_new();
  ok = mtl_gpu_create_framebuffer(gpu, config);
  mtl_pool_drain(pool);
  if (!ok)
    return false;
  gpu->config.resolution_scale = config->resolution_scale;
  gpu->config.adaptive = config->adaptive;
  mtl_gpu_clear_framebuffer(gpu, 0.0f);
  mtl_gpu_clear_display(gpu);
  return true;
}

/* Whether there is all that drawing takes: not once Metal has refused some
 * of it. */
static bool mtl_gpu_ready(const mtl_gpu_t* gpu)
{
  return gpu->vram.tex && gpu->has_pipelines && gpu->vram.samples == gpu->config.samples;
}

/* The pass batches and VRAM operations draw in; the VRAM and its depth keep
 * what they hold. */
static bool mtl_vram_pass(mtl_gpu_t* gpu)
{
  mtl_context_t* ctx = gpu->ctx;
  if (ctx->pass == MTL_PASS_VRAM)
    return true;
  return mtl_gpu_ready(gpu) && mtl_pass_begin(ctx, MTL_PASS_VRAM, gpu->vram.tex, MTL_LOAD_LOAD, NULL, gpu->depth.tex,
                                         MTL_LOAD_LOAD, 0.0);
}

void mtl_gpu_clear_framebuffer(mtl_gpu_t* gpu, float depth)
{
  mtl_color_t clear;
  memset(&clear, 0, sizeof(clear));
  if (gpu->vram.tex)
    mtl_pass_begin(gpu->ctx, MTL_PASS_VRAM, gpu->vram.tex, MTL_LOAD_CLEAR, &clear, gpu->depth.tex, MTL_LOAD_CLEAR,
                   depth);
}

/* Drawn: a clear would end the pass. */
void mtl_gpu_clear_depth(mtl_gpu_t* gpu)
{
  mtl_context_t* ctx = gpu->ctx;
  mtl_fill_ubo_t ubo;
  if (!mtl_vram_pass(gpu))
    return;
  memset(&ubo, 0, sizeof(ubo));
  ubo.pgxp_depth = 1; /* which makes the depth 1 */
  mtl_bind_area(ctx, 0, gpu->vram.dims);
  mtl_bind_depth(ctx, MTL_DEPTH_ALWAYS);
  mtl_draw_op(ctx, MTL_PSO_CLEAR_DEPTH, &ubo, sizeof(ubo));
}

void* mtl_gpu_map_vertices(mtl_gpu_t* gpu, uint32_t required_vertices, uint32_t* space_vertices, uint32_t* base_vertex)
{
  mtl_context_t* ctx = gpu->ctx;
  mtl_ring_t* ring = &ctx->stream;
  const uint32_t size = required_vertices * MTL_VERTEX_SIZE;
  /* Vertices are counted from the start of the buffer, so they are at a multiple of their size. */
  if (mtl_ring_reserve(ctx, ring, size + MTL_VERTEX_SIZE, &gpu->vertices))
  {
    gpu->vertices.offset = ((gpu->vertices.offset + MTL_VERTEX_SIZE - 1u) / MTL_VERTEX_SIZE) * MTL_VERTEX_SIZE;
    ctx->stream_lent = true;
    *space_vertices = (gpu->vertices.seg->size - gpu->vertices.offset) / MTL_VERTEX_SIZE;
    *base_vertex = gpu->vertices.offset / MTL_VERTEX_SIZE;
    return gpu->vertices.seg->map + gpu->vertices.offset;
  }

  /* No memory to be had: these are written, and not drawn. */
  if (ctx->spill_size < size)
  {
    uint8_t* spill = (uint8_t*)realloc(ctx->spill, size);
    if (!spill)
      abort();
    ctx->spill = spill;
    ctx->spill_size = size;
  }
  *space_vertices = required_vertices;
  *base_vertex = 0;
  return ctx->spill;
}

void mtl_gpu_unmap_vertices(mtl_gpu_t* gpu, uint32_t used_vertices)
{
  gpu->ctx->stream_lent = false;
  if (gpu->vertices.seg)
    gpu->ctx->stream.offset = gpu->vertices.offset + used_vertices * MTL_VERTEX_SIZE;
}

void mtl_gpu_set_batch_uniforms(mtl_gpu_t* gpu, const void* data)
{
  memcpy(gpu->batch_ubo, data, MTL_BATCH_UBO_SIZE);
  gpu->uniforms_serial = 0;
}

/* The part of it that is in the VRAM; none when it is empty. */
void mtl_gpu_set_scissor(mtl_gpu_t* gpu, uint32_t pos, uint32_t dims)
{
  uint32_t left = MTL_PAIR_A(pos);
  uint32_t top = MTL_PAIR_B(pos);
  uint32_t right = left + MTL_PAIR_A(dims);
  uint32_t bottom = top + MTL_PAIR_B(dims);
  if (right > MTL_PAIR_A(gpu->vram.dims))
    right = MTL_PAIR_A(gpu->vram.dims);
  if (bottom > MTL_PAIR_B(gpu->vram.dims))
    bottom = MTL_PAIR_B(gpu->vram.dims);
  gpu->scissor_pos = pos;
  gpu->scissor_dims = (left < right && top < bottom) ? MTL_PAIR(right - left, bottom - top) : 0;
}

void mtl_gpu_draw_batch(mtl_gpu_t* gpu, uint32_t batch_key, uint32_t base_vertex, uint32_t num_vertices)
{
  mtl_context_t* ctx = gpu->ctx;
  const uint32_t texture_mode = batch_key & 15u;
  const uint32_t render_mode = (batch_key >> 4) & 3u;
  const uint32_t transparency = (batch_key >> 6) & 7u;
  /* Render mode 0 draws everything opaque and 2 only the opaque pixels; the
   * other two blend. Transparency mode 4 is none, and 2 subtracts. */
  const bool transparent = (transparency != 4u && (render_mode & 1u));
  uint32_t mode = MTL_TEXMODE_NONE;
  uint32_t mix = MTL_MIX_OFF;

  if (!gpu->vertices.seg || !gpu->scissor_dims || !mtl_vram_pass(gpu))
    return;

  /* Texture mode 8 is no texture; bit 2 of the others asks for the texel as
   * it is, and the two 16-bit modes read alike. */
  if (texture_mode < 8u)
  {
    uint32_t palette = texture_mode & 3u;
    if (palette > MTL_PALETTE_DIRECT)
      palette = MTL_PALETTE_DIRECT;
    mode = palette * 2u + ((texture_mode >> 2) & 1u);
    /* The filters that blend the edges of what is not transparent with what
     * lies beneath, whatever the transparency: 1, 3 and 5 */
    if (gpu->config.filter & 1u)
      mix = MTL_MIX_ADD;
  }
  if (transparent)
    mix = (transparency == 2u) ? MTL_MIX_REVSUB :
          (transparency == 0u && gpu->config.one_colour) ? MTL_MIX_ADD_HALF : MTL_MIX_ADD;

  if (gpu->uniforms_serial != ctx->serial)
  {
    if (!mtl_uniforms(ctx, gpu->batch_ubo, MTL_BATCH_UBO_SIZE, &gpu->uniforms))
      return;
    gpu->uniforms_serial = ctx->serial;
  }

  if (mix == MTL_MIX_ADD_HALF)
  {
    float half;
    memcpy(&half, (const uint8_t*)gpu->batch_ubo + MTL_BATCH_UBO_HALF, sizeof(half));
    if (half != ctx->cur_half)
    {
      ((void (*)(id, SEL, float, float, float, float))mtl_message)(
        ctx->render, MTL_SEL("setBlendColorRed:green:blue:alpha:"), half, half, half, half);
      ctx->cur_half = half;
    }
  }
  mtl_bind_pipeline(ctx, gpu->batch_pso[mode][mix]);
  mtl_bind_depth(ctx, (batch_key >> 9) & 3u);
  mtl_bind_viewport(ctx, 0, 0, gpu->vram.dims);
  mtl_bind_scissor(ctx, gpu->scissor_pos, gpu->scissor_dims);
  if (mode != MTL_TEXMODE_NONE)
    mtl_bind_texture(ctx, 0, gpu->vram_read.tex, MTL_SAMPLER_POINT_REPEAT);
  if (ctx->cur_vertices != gpu->vertices.seg->buffer)
  {
    mtl_piece_t start;
    start.seg = gpu->vertices.seg;
    start.offset = 0;
    mtl_buffer_at(ctx->render, mtl_sel_vertex_buffer, &start, MTL_VB_VERTICES);
    ctx->cur_vertices = gpu->vertices.seg->buffer;
  }
  if (mtl_bind_uniforms(ctx, &gpu->uniforms))
    mtl_buffer_at(ctx->render, mtl_sel_vertex_buffer, &gpu->uniforms, MTL_VB_UNIFORMS);
  gpu->vertices.seg->used_by = ctx->serial;
  mtl_draw(ctx, base_vertex, num_vertices);
}

void mtl_gpu_fill_vram(mtl_gpu_t* gpu, const void* fill, uint32_t flags, uint32_t pos, uint32_t dims)
{
  mtl_context_t* ctx = gpu->ctx;
  mtl_fill_ubo_t ubo;
  if (!MTL_PAIR_A(dims) || !MTL_PAIR_B(dims) || !mtl_vram_pass(gpu))
    return;

  memcpy(ubo.fill, fill, sizeof(ubo.fill));
  ubo.interlaced = (flags & MTL_FILL_INTERLACED) ? 1u : 0u;
  ubo.wrapped = (flags & MTL_FILL_WRAPPED) ? 1u : 0u;
  ubo.pgxp_depth = (flags & MTL_FILL_PGXP_DEPTH) ? 1u : 0u;

  mtl_bind_area(ctx, pos, dims);
  mtl_bind_depth(ctx, MTL_DEPTH_ALWAYS);
  mtl_draw_op(ctx, MTL_PSO_VRAM_FILL, &ubo, sizeof(ubo));
}

void mtl_gpu_write_vram(mtl_gpu_t* gpu, const void* pixels, uint32_t num_pixels, const void* write, uint32_t flags,
                        uint32_t pos, uint32_t dims)
{
  mtl_context_t* ctx = gpu->ctx;
  const uint32_t size = (num_pixels * 2u + 3u) & ~3u;
  mtl_piece_t piece;
  uint32_t ubo[12];

  if (!size || !mtl_ring_reserve(ctx, &ctx->upload, size, &piece) || !mtl_vram_pass(gpu))
    return;

  /* The one copy a transfer takes: from the emulator's buffer into memory
   * the GPU reads in place. */
  memcpy(piece.seg->map + piece.offset, pixels, num_pixels * 2u);
  ctx->upload.offset += size;

  memcpy(ubo, write, 11u * sizeof(ubo[0]));
  ubo[10] = (flags & MTL_OP_PGXP_DEPTH) ? 1u : 0u;
  ubo[11] = 0;

  mtl_buffer_at(ctx->render, mtl_sel_fragment_buffer, &piece, MTL_FB_PIXELS);
  mtl_bind_viewport(ctx, 0, 0, gpu->vram.dims);
  mtl_bind_scissor(ctx, pos, dims);
  mtl_bind_depth(ctx, (flags & MTL_OP_DEPTH_TEST) ? MTL_DEPTH_GEQUAL : MTL_DEPTH_ALWAYS);
  mtl_draw_op(ctx, MTL_PSO_VRAM_WRITE, ubo, sizeof(ubo));
}

void mtl_gpu_copy_vram(mtl_gpu_t* gpu, const void* copy, uint32_t flags, uint32_t pos, uint32_t dims)
{
  mtl_context_t* ctx = gpu->ctx;
  uint32_t ubo[12];
  if (!MTL_PAIR_A(dims) || !MTL_PAIR_B(dims) || !mtl_vram_pass(gpu))
    return;

  memcpy(ubo, copy, sizeof(ubo));
  ubo[11] = (flags & MTL_OP_PGXP_DEPTH) ? 1u : 0u;

  mtl_bind_area(ctx, pos, dims);
  mtl_bind_depth(ctx, (flags & MTL_OP_DEPTH_TEST) ? MTL_DEPTH_GEQUAL : MTL_DEPTH_ALWAYS);
  mtl_bind_texture(ctx, 0, gpu->vram_read.tex, MTL_NOTHING);
  mtl_draw_op(ctx, MTL_PSO_VRAM_COPY, ubo, sizeof(ubo));
}

bool mtl_gpu_draw_image(mtl_gpu_t* gpu, const void* pixels, uint32_t image_dims, uint32_t stride, uint32_t pos,
                        uint32_t dims)
{
  mtl_context_t* ctx = gpu->ctx;
  id pool = mtl_pool_new();
  const bool ok = mtl_image_of_pixels(ctx, &gpu->image, image_dims, pixels, stride) && mtl_vram_pass(gpu);
  mtl_pool_drain(pool);
  if (!ok)
    return false;
  mtl_bind_area(ctx, pos, dims);
  mtl_bind_depth(ctx, MTL_DEPTH_OFF);
  mtl_bind_texture(ctx, 0, gpu->image.tex, MTL_SAMPLER_LINEAR_CLAMP);
  mtl_draw_op(ctx, MTL_PSO_VRAM_IMAGE, NULL, 0);
  return true;
}

void mtl_gpu_update_read_texture(mtl_gpu_t* gpu, uint32_t pos, uint32_t dims)
{
  mtl_context_t* ctx = gpu->ctx;
  uint32_t ubo[4];
  if (!MTL_PAIR_A(dims) || !MTL_PAIR_B(dims) || !mtl_gpu_ready(gpu))
    return;
  if (gpu->vram.samples == 1)
  {
    mtl_copy_image(ctx, &gpu->vram, pos, &gpu->vram_read, pos, dims);
    return;
  }

  /* Metal resolves a whole image as a pass ends; this is the part of it that
   * has changed. */
  if (!mtl_pass_begin(ctx, MTL_PASS_OTHER, gpu->vram_read.tex,
                      (dims == gpu->vram_read.dims) ? MTL_LOAD_DONT_CARE : MTL_LOAD_LOAD, NULL, NULL, 0, 0.0))
  {
    return;
  }
  memset(ubo, 0, sizeof(ubo));
  ubo[0] = gpu->vram.samples;
  mtl_bind_area(ctx, pos, dims);
  mtl_bind_texture(ctx, 0, gpu->vram.tex, MTL_NOTHING);
  mtl_draw_op(ctx, MTL_PSO_VRAM_RESOLVE, ubo, sizeof(ubo));
}

void mtl_gpu_update_depth_from_mask(mtl_gpu_t* gpu)
{
  mtl_context_t* ctx = gpu->ctx;
  if (!mtl_gpu_ready(gpu) ||
      !mtl_pass_begin(ctx, MTL_PASS_OTHER, NULL, 0, NULL, gpu->depth.tex, MTL_LOAD_DONT_CARE, 0.0))
    return;
  mtl_bind_area(ctx, 0, gpu->vram.dims);
  mtl_bind_depth(ctx, MTL_DEPTH_ALWAYS);
  mtl_bind_texture(ctx, 0, gpu->vram.tex, MTL_NOTHING);
  mtl_draw_op(ctx, MTL_PSO_UPDATE_DEPTH, NULL, 0);
}

/* What the display and the readback are made of */
static const mtl_image_t* mtl_picture(const mtl_gpu_t* gpu)
{
  return (gpu->vram.samples > 1) ? &gpu->vram_read : &gpu->vram;
}

void mtl_gpu_read_vram(mtl_gpu_t* gpu, uint32_t pos, uint32_t dims, uint16_t* dst, uint32_t dst_stride,
                       bool average)
{
  mtl_context_t* ctx = gpu->ctx;
  const uint32_t width = MTL_PAIR_A(dims);
  const uint32_t height = MTL_PAIR_B(dims);
  const uint32_t packed = MTL_PAIR((width + 1u) / 2u, height);
  mtl_origin_t from;
  mtl_size_t size;
  uint32_t ubo[6];
  uint32_t y;
  id command;

  if (!mtl_gpu_ready(gpu) ||
      !mtl_pass_begin(ctx, MTL_PASS_OTHER, gpu->readback.tex, MTL_LOAD_DONT_CARE, NULL, NULL, 0, 0.0))
    return;
  ubo[0] = MTL_PAIR_A(pos);
  ubo[1] = MTL_PAIR_B(pos);
  ubo[2] = width;
  ubo[3] = height;
  ubo[4] = gpu->config.resolution_scale;
  ubo[5] = average;
  mtl_bind_area(ctx, 0, packed);
  mtl_bind_texture(ctx, 0, mtl_picture(gpu)->tex, MTL_NOTHING);
  mtl_draw_op(ctx, MTL_PSO_READBACK, ubo, sizeof(ubo));

  if (!mtl_blit(ctx))
    return;
  mtl_origin(&from, 0);
  mtl_size(&size, packed);
  ((void (*)(id, SEL, id, mtl_uint, mtl_uint, mtl_origin_t, mtl_size_t, id, mtl_uint, mtl_uint,
             mtl_uint))mtl_message)(
    ctx->blit,
    MTL_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
            "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
    gpu->readback.tex, 0, 0, from, size, gpu->readback_buffer, 0, MTL_READBACK_STRIDE,
    (mtl_uint)MTL_READBACK_STRIDE * height);

  /* The console's CPU waits for these pixels, and so does this one. */
  command = mtl_send(ctx->command, "retain");
  mtl_commit(ctx);
  mtl_send(command, "waitUntilCompleted");
  mtl_release(&command);
  for (y = 0; y < height; y++)
    memcpy(dst + (size_t)y * dst_stride, gpu->readback_map + y * MTL_READBACK_STRIDE, width * 2u);
}

void mtl_gpu_clear_display(mtl_gpu_t* gpu)
{
  mtl_context_t* ctx = gpu->ctx;
  mtl_color_t black;
  black.red = black.green = black.blue = 0.0;
  black.alpha = 1.0;
  if (gpu->field.tex)
    mtl_pass_begin(ctx, MTL_PASS_OTHER, gpu->field.tex, MTL_LOAD_CLEAR, &black, NULL, 0, 0.0);
  ctx->frame_fresh = false;
}

/* The smaller levels of a picture that lies at pos in the first one, and
 * how much of them its parts are made of */
static bool mtl_adaptive_levels(mtl_gpu_t* gpu, uint32_t pos, uint32_t dims)
{
  mtl_context_t* ctx = gpu->ctx;
  const uint32_t last = gpu->level_count - 1u;
  mtl_color_t clear;
  int32_t ubo[4];
  uint32_t i;

  memset(&clear, 0, sizeof(clear));
  for (i = 1; i <= gpu->level_count; i++)
  {
    /* the level that is made; after the last one, the weights at its size */
    const uint32_t level = (i <= last) ? i : last;
    const uint32_t area = MTL_PAIR(MTL_PAIR_A(dims) >> level, MTL_PAIR_B(dims) >> level);
    const uint32_t at = MTL_PAIR(MTL_PAIR_A(pos) >> level, MTL_PAIR_B(pos) >> level);
    if (!area || !mtl_pass_begin(ctx, MTL_PASS_OTHER, (i <= last) ? gpu->level_views[i] : gpu->weights.tex,
                                 MTL_LOAD_CLEAR, &clear, NULL, 0, 0.0))
    {
      return false;
    }
    mtl_bind_area(ctx, at, area);
    mtl_bind_texture(ctx, 0, gpu->level_views[(i <= last) ? i - 1u : last], MTL_NOTHING);
    if (i <= last)
    {
      mtl_draw_op(ctx, (i == 1) ? MTL_PSO_ADAPTIVE_MIP_FIRST : MTL_PSO_ADAPTIVE_MIP, NULL, 0);
      continue;
    }
    ubo[0] = (int32_t)MTL_PAIR_A(at);
    ubo[1] = (int32_t)MTL_PAIR_B(at);
    ubo[2] = (int32_t)(MTL_PAIR_A(at) + MTL_PAIR_A(area));
    ubo[3] = (int32_t)(MTL_PAIR_B(at) + MTL_PAIR_B(area));
    if (ubo[2] > (int32_t)MTL_VRAM_WIDTH - 1)
      ubo[2] = (int32_t)MTL_VRAM_WIDTH - 1;
    if (ubo[3] > (int32_t)MTL_VRAM_HEIGHT - 1)
      ubo[3] = (int32_t)MTL_VRAM_HEIGHT - 1;
    mtl_draw_op(ctx, MTL_PSO_ADAPTIVE_BLUR, ubo, sizeof(ubo));
  }
  return true;
}

void mtl_gpu_update_display(mtl_gpu_t* gpu, const mtl_display_params_t* params)
{
  mtl_context_t* ctx = gpu->ctx;
  const mtl_image_t* picture = mtl_picture(gpu);
  const bool downsample = (params->flags & MTL_DISPLAY_DOWNSAMPLE) != 0;
  const bool adaptive = downsample && gpu->config.adaptive;
  mtl_display_ubo_t display;
  mtl_downsample_ubo_t box;
  mtl_composite_ubo_t composite;
  mtl_color_t black;
  const mtl_image_t* frame;
  uint32_t display_pso = MTL_PSO_DISPLAY;
  uint32_t source[2];
  id pool;
  bool via_field;

  if (!mtl_gpu_ready(gpu))
    return;
  pool = mtl_pool_new();
  frame = mtl_frame_next(ctx, params->frame_dims);
  mtl_pool_drain(pool);
  if (!frame)
    return;

  if (params->flags & MTL_DISPLAY_24BIT)
    display_pso += (params->flags & MTL_DISPLAY_SMOOTH_CHROMA) ? 2u : 1u;

  display.vram_offset[0] = params->vram_offset[0];
  display.vram_offset[1] = params->vram_offset[1];
  display.crop_left = params->crop_left;
  display.field_offset = params->field_offset;
  display.resolution_scale = gpu->config.resolution_scale;
  display.interlaced = (params->flags & MTL_DISPLAY_INTERLACED) ? 1u : 0u;
  display.interleaved = (params->flags & MTL_DISPLAY_INTERLEAVED) ? 1u : 0u;
  display.output_scale = params->output_scale;
  display.dst_offset[0] = 0;
  display.dst_offset[1] = 0;

  source[0] = params->vram_offset[0] + params->crop_left;
  source[1] = params->vram_offset[1];

  /* A field leaves the other field's rows as they are, so it goes through
   * the image that keeps them. So does an area that wraps round the VRAM
   * before it is downsampled: the display shader wraps, the filters do
   * not. */
  via_field = (params->flags & MTL_DISPLAY_INTERLACED) != 0;
  if (downsample && (source[0] + MTL_PAIR_A(params->source_dims) > MTL_PAIR_A(gpu->vram.dims) ||
                     source[1] + MTL_PAIR_B(params->source_dims) > MTL_PAIR_B(gpu->vram.dims)))
  {
    via_field = true;
  }
  if (via_field)
  {
    if (!mtl_pass_begin(ctx, MTL_PASS_OTHER, gpu->field.tex,
                        display.interlaced ? MTL_LOAD_LOAD : MTL_LOAD_DONT_CARE, NULL, NULL, 0, 0.0))
    {
      return;
    }
    mtl_bind_area(ctx, 0, params->source_dims);
    mtl_bind_texture(ctx, 0, picture->tex, MTL_NOTHING);
    mtl_draw_op(ctx, display_pso, &display, sizeof(display));
    picture = &gpu->field;
    source[0] = 0;
    source[1] = 0;
  }
  if (adaptive)
  {
    mtl_copy_image(ctx, picture, MTL_PAIR(source[0], source[1]), &gpu->levels, MTL_PAIR(source[0], source[1]),
                   params->source_dims);
    if (!mtl_adaptive_levels(gpu, MTL_PAIR(source[0], source[1]), params->source_dims))
      return;
  }

  /* What is around the picture is black; with nothing around it, nothing of
   * the image is kept. */
  black.red = black.green = black.blue = 0.0;
  black.alpha = 1.0;
  if (!mtl_pass_begin(ctx, MTL_PASS_FRAME, frame->tex,
                      (params->draw_dims == params->frame_dims) ? MTL_LOAD_DONT_CARE : MTL_LOAD_CLEAR, &black, NULL, 0,
                      0.0))
  {
    return;
  }
  mtl_bind_area(ctx, params->draw_pos, params->draw_dims);
  if (adaptive)
  {
    composite.offset[0] = (float)source[0] - (float)MTL_PAIR_A(params->draw_pos);
    composite.offset[1] = (float)source[1] - (float)MTL_PAIR_B(params->draw_pos);
    composite.rcp_size[0] = 1.0f / (float)MTL_PAIR_A(gpu->vram.dims);
    composite.rcp_size[1] = 1.0f / (float)MTL_PAIR_B(gpu->vram.dims);
    composite.max_level = (float)(gpu->config.resolution_scale - 1u);
    composite.pad = 0;
    mtl_bind_texture(ctx, 0, gpu->levels.tex, MTL_SAMPLER_LINEAR_REPEAT);
    mtl_bind_texture(ctx, 1, gpu->weights.tex, MTL_SAMPLER_LINEAR_REPEAT);
    mtl_draw_op(ctx, MTL_PSO_ADAPTIVE_COMPOSITE, &composite, sizeof(composite));
  }
  else if (downsample || via_field)
  {
    /* The field is drawn like a picture that is downsampled by nothing. */
    box.src_offset[0] = source[0];
    box.src_offset[1] = source[1];
    box.dst_offset[0] = MTL_PAIR_A(params->draw_pos);
    box.dst_offset[1] = MTL_PAIR_B(params->draw_pos);
    box.resolution_scale = downsample ? gpu->config.resolution_scale : 1u;
    box.pad = 0;
    mtl_bind_texture(ctx, 0, picture->tex, MTL_NOTHING);
    mtl_draw_op(ctx, MTL_PSO_BOX_DOWNSAMPLE, &box, sizeof(box));
  }
  else
  {
    display.dst_offset[0] = MTL_PAIR_A(params->draw_pos);
    display.dst_offset[1] = MTL_PAIR_B(params->draw_pos);
    mtl_bind_texture(ctx, 0, picture->tex, MTL_NOTHING);
    mtl_draw_op(ctx, display_pso, &display, sizeof(display));
  }
  ctx->frame_fresh = true;
}

bool mtl_gpu_save_vram(mtl_gpu_t* gpu, mtl_texture_t* tex)
{
  if (!gpu->vram.tex || tex->img.dims != gpu->vram.dims || tex->img.samples != gpu->vram.samples)
    return false;
  mtl_copy_image(gpu->ctx, &gpu->vram, 0, &tex->img, 0, gpu->vram.dims);
  return true;
}

bool mtl_gpu_load_vram(mtl_gpu_t* gpu, const mtl_texture_t* tex)
{
  if (!gpu->vram.tex || tex->img.dims != gpu->vram.dims || tex->img.samples != gpu->vram.samples)
    return false;
  mtl_copy_image(gpu->ctx, &tex->img, 0, &gpu->vram, 0, gpu->vram.dims);
  return true;
}

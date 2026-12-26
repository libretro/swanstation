#include "gpu_hw_d3d.h"

#include <stddef.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "common/d3d12/context.h"
#include "common/d3d12/pipeline.h"
#include "common/d3d12/texture.h"
#include "common/log.h"
#include "common/thread_priority.h"
#include "gpu_backend.h"
#include "host_interface.h"
#include "texture_replacements.h"

static const char s_channel[] = "GPU_HW_D3D12";

#define COLOR_FORMAT DXGI_FORMAT_R8G8B8A8_UNORM
/* With PGXP's depth mode it holds a W that was worked out to be more precise than 16 bits. */
#define DEPTH_FORMAT DXGI_FORMAT_D32_FLOAT

/* As large as the largest uniforms there are, in 32 bits each */
#define NUM_CONSTANTS           16u
#define REPLACEMENT_BUFFER_SIZE (64u * 1024u * 1024u)
/* What is read back has two pixels in one of these. */
#define READBACK_WIDTH          (VRAM_WIDTH / 2u)
#define READBACK_PITCH          (VRAM_WIDTH * (uint32_t)sizeof(uint16_t))
#define MAX_MIP_LEVELS          8u

#define STATE_SAMPLED D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
#define STATE_DRAWN   D3D12_RESOURCE_STATE_RENDER_TARGET

/* The pipelines: what is drawn besides batches, of which copies and writes that check the mask bit have others */
#define PIPELINE_CHECKED_COPY  GPU_HW_D3D_COUNT
#define PIPELINE_CHECKED_WRITE (GPU_HW_D3D_COUNT + 1u)
#define NUM_PIPELINES          (GPU_HW_D3D_COUNT + 2u)

/* A batch's pipeline is made when it is first used, or before that by the worker, so the two may be at the same one.
 * The first to have it puts it there. */
#if defined(RETRO_ATOMIC_BACKEND_CXX11) || !defined(RETRO_ATOMIC_LOCK_FREE) || !defined(RETRO_ATOMIC_HAS_CAS) || \
   !defined(RETRO_ATOMIC_HAS_PTR)
#error "swanstation needs a lock-free retro_atomic backend with pointers other than std::atomic (RETRO_ATOMIC_FORCE_*)"
#endif

typedef struct downsample_level
{
   d3d12_descriptor_t srv;
   d3d12_descriptor_t target;
} downsample_level_t;

static struct
{
   ID3D12RootSignature *signature; /* for all but these two */
   ID3D12RootSignature *replacement_signature;
   ID3D12RootSignature *composite_signature;

   d3d12_texture_t      vram;
   d3d12_texture_t      vram_depth;
   d3d12_texture_t      vram_read; /* what textures come from */
   d3d12_texture_t      readback;
   d3d12_buffer_t       readback_buffer;
   d3d12_texture_t      display;
   d3d12_texture_t      downsample; /* its levels are sampled, but for when they are drawn or copied to */
   d3d12_texture_t      downsample_weight;
   downsample_level_t   levels[MAX_MIP_LEVELS];
   d3d12_texture_t      replacement;

   d3d12_stream_t       vertex_stream;
   d3d12_stream_t       upload_stream;
   d3d12_stream_t       replacement_stream; /* once there is one */
   d3d12_descriptor_t   upload_view;

   ID3D12PipelineState *pipelines[NUM_PIPELINES];
   /* [filter][texturing][blend][depth] */
   retro_atomic_ptr_t   batch_pipelines[GPU_TEXTURE_FILTER_COUNT][GPU_HW_D3D_NUM_TEXTURINGS][GPU_HW_D3D_BLEND_COUNT]
      [GPU_HW_D3D_DEPTH_COUNT];
   ID3D12PipelineState *bound_pipeline; /* NULL if that is not known, as for the next */
   ID3D12RootSignature *bound_signature;

   sthread_t           *worker;
   retro_atomic_int_t   worker_quit;
} s_d3d12;

/* State */

static void set_scissor(void)
{
   gpu_rect_t scissor;
   gpu_hw_scissor(&scissor);
   d3d12_set_scissor(scissor.left, scissor.top, scissor.right - scissor.left, scissor.bottom - scissor.top);
}

/* What is set for one goes when another is. */
static void bind_signature(ID3D12RootSignature *signature)
{
   if (s_d3d12.bound_signature == signature)
      return;
   s_d3d12.bound_signature = signature;
   ID3D12GraphicsCommandList_SetGraphicsRootSignature(g_d3d12.commands, signature);
}

static void bind_target(const d3d12_texture_t *color, const d3d12_texture_t *depth)
{
   ID3D12GraphicsCommandList_OMSetRenderTargets(g_d3d12.commands, color ? 1 : 0, color ? &color->target.cpu : NULL,
         FALSE, depth ? &depth->target.cpu : NULL);
}

/* What batches need, after something else was drawn */
static void restore_batch_state(void)
{
   d3d12_texture_transition(&s_d3d12.vram, STATE_DRAWN);
   bind_target(&s_d3d12.vram, &s_d3d12.vram_depth);
   d3d12_set_viewport(0, 0, s_d3d12.vram.width, s_d3d12.vram.height, 1.0f);
   set_scissor();
   bind_signature(s_d3d12.signature);
   ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(g_d3d12.commands, D3D12_ROOT_TEXTURE(0),
         s_d3d12.vram_read.srv.gpu);
   /* They are where those of what was drawn went. */
   g_gpu_hw.uniforms_dirty = true;
}

/* The same in a command list that is new to this */
static void restore_api_state(void)
{
   D3D12_VERTEX_BUFFER_VIEW view;

   view.BufferLocation     = s_d3d12.vertex_stream.base.address;
   view.SizeInBytes        = s_d3d12.vertex_stream.base.size;
   view.StrideInBytes      = sizeof(gpu_hw_vertex_t);
   s_d3d12.bound_pipeline  = NULL;
   s_d3d12.bound_signature = NULL;
   ID3D12GraphicsCommandList_IASetVertexBuffers(g_d3d12.commands, 0, 1, &view);
   ID3D12GraphicsCommandList_IASetPrimitiveTopology(g_d3d12.commands, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   restore_batch_state();
}

static void reset_api_state(void)
{
}

static void submit(bool wait)
{
   d3d12_submit(wait);
   restore_api_state();
}

static void bind_pipeline(ID3D12PipelineState *pipeline)
{
   if (s_d3d12.bound_pipeline == pipeline)
      return;
   s_d3d12.bound_pipeline = pipeline;
   ID3D12GraphicsCommandList_SetPipelineState(g_d3d12.commands, pipeline);
}

/* Pipelines */

static ID3D12RootSignature *signature_of(unsigned draw)
{
   if (draw == GPU_HW_D3D_REPLACEMENT)
      return s_d3d12.replacement_signature;
   if (draw == GPU_HW_D3D_DOWNSAMPLE_COMPOSITE)
      return s_d3d12.composite_signature;
   return s_d3d12.signature;
}

static const D3D12_COMPARISON_FUNC s_depth_functions[GPU_HW_D3D_DEPTH_COUNT] =
{
   D3D12_COMPARISON_FUNC_ALWAYS, D3D12_COMPARISON_FUNC_GREATER_EQUAL, D3D12_COMPARISON_FUNC_LESS_EQUAL
};

static ID3D12PipelineState *make_pipeline(unsigned index)
{
   const unsigned                     draw   = (index == PIPELINE_CHECKED_COPY) ? GPU_HW_D3D_COPY
      : ((index == PIPELINE_CHECKED_WRITE) ? GPU_HW_D3D_WRITE : index);
   DXGI_FORMAT                        format = COLOR_FORMAT;
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;

   if (draw == GPU_HW_D3D_UPDATE_DEPTH)
      format = DXGI_FORMAT_UNKNOWN;
   else if (draw == GPU_HW_D3D_DOWNSAMPLE_BLUR)
      format = DXGI_FORMAT_R8_UNORM;
   d3d12_pipeline_init(&desc, signature_of(draw),
         GPU_HW_D3D_TAKES_UV(draw) ? &g_d3d_screen_uv_vertex_shader : &g_d3d_screen_vertex_shader,
         gpu_hw_d3d_shader(draw), format);
   if (draw <= GPU_HW_D3D_UPDATE_DEPTH)
   {
      /* These draw to VRAM, with depths for the mask bit. */
      desc.SampleDesc.Count                  = g_gpu_hw.multisamples;
      desc.RasterizerState.MultisampleEnable = g_gpu_hw.multisamples > 1;
      if (draw == GPU_HW_D3D_REPLACEMENT)
         desc.DSVFormat = DEPTH_FORMAT;
      else
         d3d12_pipeline_depth(&desc, DEPTH_FORMAT, (index == draw) ? D3D12_COMPARISON_FUNC_ALWAYS
               : D3D12_COMPARISON_FUNC_GREATER_EQUAL);
   }
   return d3d12_pipeline_create(&desc);
}

static ID3D12PipelineState *get_pipeline(unsigned index)
{
   if (!s_d3d12.pipelines[index])
      s_d3d12.pipelines[index] = make_pipeline(index);
   return s_d3d12.pipelines[index];
}

/* Over the viewport, with uniforms if there are any */
static void draw_screen(unsigned index, const void *uniforms, uint32_t uniforms_size,
      const d3d12_descriptor_t *texture)
{
   ID3D12GraphicsCommandList *commands = g_d3d12.commands;
   ID3D12PipelineState       *pipeline = get_pipeline(index);

   /* What there is to draw does not come out if there cannot be one. */
   if (!pipeline)
      return;
   bind_pipeline(pipeline);
   bind_signature(signature_of(index));
   if (uniforms)
      ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(commands, D3D12_ROOT_UNIFORMS,
            uniforms_size / (uint32_t)sizeof(uint32_t), uniforms, 0);
   ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(commands, D3D12_ROOT_TEXTURE(0), texture->gpu);
   ID3D12GraphicsCommandList_DrawInstanced(commands, 3, 1, 0, 0);
}

static ID3D12PipelineState *make_batch_pipeline(GPUTextureFilter filter, unsigned texturing, gpu_hw_d3d_blend_t blend,
      gpu_hw_d3d_depth_t depth)
{
#define ATTRIBUTE(index, format, member) \
   { \
      "ATTR", index, format, 0, offsetof(gpu_hw_vertex_t, member), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 \
   }
   static const D3D12_INPUT_ELEMENT_DESC attributes[5] =
   {
      ATTRIBUTE(0, DXGI_FORMAT_R32G32B32A32_FLOAT, x),
      ATTRIBUTE(1, DXGI_FORMAT_R32G32B32_FLOAT, r),
      ATTRIBUTE(2, DXGI_FORMAT_R32G32_FLOAT, u),
      ATTRIBUTE(3, DXGI_FORMAT_R32_UINT, texpage),
      ATTRIBUTE(4, DXGI_FORMAT_R8G8B8A8_UNORM, uv_limits)
   };
#undef ATTRIBUTE
   const bool                         textured = texturing != GPU_HW_D3D_UNTEXTURED;
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;

   d3d12_pipeline_init(&desc, s_d3d12.signature, &g_d3d_batch_vertex_shaders[textured],
         gpu_hw_d3d_batch_shader(filter, texturing, blend != GPU_HW_D3D_BLEND_NONE), COLOR_FORMAT);
   desc.InputLayout.pInputElementDescs    = attributes;
   desc.InputLayout.NumElements           = textured ? 5 : 2;
   desc.SampleDesc.Count                  = g_gpu_hw.multisamples;
   desc.RasterizerState.MultisampleEnable = g_gpu_hw.multisamples > 1;
   d3d12_pipeline_depth(&desc, DEPTH_FORMAT, s_depth_functions[depth]);
   if (blend != GPU_HW_D3D_BLEND_NONE)
      d3d12_pipeline_blend(&desc, D3D12_BLEND_ONE, D3D12_BLEND_SRC1_ALPHA, blend == GPU_HW_D3D_BLEND_SUBTRACT);
   return d3d12_pipeline_create(&desc);
}

static ID3D12PipelineState *get_batch_pipeline(GPUTextureFilter filter, unsigned texturing, gpu_hw_d3d_blend_t blend,
      gpu_hw_d3d_depth_t depth)
{
   retro_atomic_ptr_t  *slot     = &s_d3d12.batch_pipelines[filter][texturing][blend][depth];
   ID3D12PipelineState *pipeline = (ID3D12PipelineState*)retro_atomic_load_acquire_ptr(slot);

   if (pipeline || !(pipeline = make_batch_pipeline(filter, texturing, blend, depth)) ||
         retro_atomic_cas_ptr(slot, NULL, pipeline))
      return pipeline;
   ID3D12PipelineState_Release(pipeline);
   return (ID3D12PipelineState*)retro_atomic_load_acquire_ptr(slot);
}

/* All that batches can come to use with the filter in effect, up to when quit is set */
static bool compile_batch_pipelines(retro_atomic_int_t *quit)
{
   const GPUTextureFilter filter = g_gpu_hw.texture_filter;
   const unsigned         depths = g_gpu_hw.pgxp_depth_buffer ? GPU_HW_D3D_DEPTH_COUNT : GPU_HW_D3D_DEPTH_PGXP;
   unsigned               depth, blend, texturing;

   for (depth = 0; depth < depths; depth++)
      for (texturing = 0; texturing < GPU_HW_D3D_NUM_TEXTURINGS; texturing++)
         /* A filter has all of its batches blend. */
         for (blend = (filter == GPU_TEXTURE_FILTER_NEAREST) ? GPU_HW_D3D_BLEND_NONE : GPU_HW_D3D_BLEND_ADD;
               blend < GPU_HW_D3D_BLEND_COUNT; blend++)
         {
            if (quit && retro_atomic_load_acquire_int(quit))
               return false;
            if (!get_batch_pipeline(filter, texturing, (gpu_hw_d3d_blend_t)blend, (gpu_hw_d3d_depth_t)depth) && !quit)
               return false;
         }
   return true;
}

static void run_worker(void *data)
{
   (void)data;
   thread_lower_priority();
   compile_batch_pipelines(&s_d3d12.worker_quit);
}

static void stop_worker(void)
{
   if (!s_d3d12.worker)
      return;
   retro_atomic_store_release_int(&s_d3d12.worker_quit, 1);
   sthread_join(s_d3d12.worker);
   s_d3d12.worker = NULL;
}

/* Those that are not there and that the settings want to be before they are used. The worker does not run. */
static bool compile_pipelines(void)
{
   const GPUShaderPrecompileMode mode = g_settings.gpu_shader_precompile_mode;
   unsigned                      i;

   for (i = 0; mode != GPU_SHADER_PRECOMPILE_MODE_DISABLED && i < NUM_PIPELINES; i++)
      if ((i >= GPU_HW_D3D_COUNT || !gpu_hw_d3d_is_unused(i)) && !get_pipeline(i))
         return false;
   if (mode == GPU_SHADER_PRECOMPILE_MODE_ENABLED)
      return compile_batch_pipelines(NULL);
   if (mode == GPU_SHADER_PRECOMPILE_MODE_LAZY)
   {
      retro_atomic_store_release_int(&s_d3d12.worker_quit, 0);
      s_d3d12.worker = sthread_create(run_worker, NULL);
   }
   return true;
}

static void destroy_some_pipelines(unsigned first, unsigned count)
{
   for (; count > 0; first++, count--)
      D3D12_RELEASE(s_d3d12.pipelines[first]);
}

/* The GPU does nothing. */
static void destroy_pipelines(void)
{
   retro_atomic_ptr_t *slot = &s_d3d12.batch_pipelines[0][0][0][0];
   unsigned            i;

   stop_worker();
   destroy_some_pipelines(0, NUM_PIPELINES);
   for (i = 0; i < sizeof(s_d3d12.batch_pipelines) / sizeof(*slot); i++, slot++)
   {
      ID3D12PipelineState *pipeline = (ID3D12PipelineState*)retro_atomic_exchange_ptr(slot, NULL);
      D3D12_RELEASE(pipeline);
   }
}

/* What stays the same whatever the settings */

static bool create_signatures(void)
{
   static const d3d12_sampler_t point        = { D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_WRAP };
   static const d3d12_sampler_t clamped      =
   {
      D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP
   };
   static const d3d12_sampler_t composite[2] =
   {
      { D3D12_FILTER_MIN_MAG_MIP_LINEAR,       D3D12_TEXTURE_ADDRESS_MODE_WRAP },
      { D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_WRAP }
   };

   return (s_d3d12.signature = d3d12_root_signature_create(NUM_CONSTANTS, &point, 1)) != NULL
      && (s_d3d12.replacement_signature = d3d12_root_signature_create(NUM_CONSTANTS, &clamped, 1)) != NULL
      && (s_d3d12.composite_signature = d3d12_root_signature_create(NUM_CONSTANTS, composite, 2)) != NULL;
}

static bool create_buffers(void)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC desc;

   if (     !d3d12_stream_create(&s_d3d12.vertex_stream, GPU_HW_VERTEX_BUFFER_SIZE)
         || !d3d12_stream_create(&s_d3d12.upload_stream, GPU_HW_UPLOAD_BUFFER_SIZE)
         || !d3d12_buffer_create(&s_d3d12.readback_buffer, READBACK_PITCH * VRAM_HEIGHT, true)
         || !d3d12_descriptor_allocate(D3D12_HEAP_SRV, &s_d3d12.upload_view))
      return false;
   memset(&desc, 0, sizeof(desc));
   desc.Format                  = DXGI_FORMAT_R16_UINT;
   desc.ViewDimension           = D3D12_SRV_DIMENSION_BUFFER;
   desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   desc.Buffer.NumElements      = GPU_HW_UPLOAD_BUFFER_SIZE / (UINT)sizeof(uint16_t);
   ID3D12Device_CreateShaderResourceView(g_d3d12.device, s_d3d12.upload_stream.base.resource, &desc,
         s_d3d12.upload_view.cpu);
   return true;
}

/* Textures. All of these are made and destroyed while the GPU does nothing and nothing is recorded that has to do
 * with them. */

static void destroy_downsample_textures(void)
{
   d3d12_garbage_t garbage;
   unsigned        i;

   memset(&garbage, 0, sizeof(garbage));
   for (i = 0; i < MAX_MIP_LEVELS; i++)
   {
      garbage.descriptors[D3D12_HEAP_SRV] = s_d3d12.levels[i].srv;
      garbage.descriptors[D3D12_HEAP_RTV] = s_d3d12.levels[i].target;
      d3d12_destroy_now(&garbage);
   }
   memset(s_d3d12.levels, 0, sizeof(s_d3d12.levels));
   d3d12_texture_destroy(&s_d3d12.downsample, false);
   d3d12_texture_destroy(&s_d3d12.downsample_weight, false);
}

static bool create_downsample_textures(void)
{
   const uint32_t usage = D3D12_TEXTURE_SAMPLED | D3D12_TEXTURE_COLOR_TARGET;
   uint32_t       levels, i;

   if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_DISABLED)
      return true;
   if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_BOX)
      return d3d12_texture_create(&s_d3d12.downsample, VRAM_WIDTH, GPU_MAX_DISPLAY_HEIGHT, 1, 1, COLOR_FORMAT, usage);

   levels = gpu_hw_adaptive_mip_levels();
   if (levels > MAX_MIP_LEVELS)
      levels = MAX_MIP_LEVELS;
   if (     !d3d12_texture_create(&s_d3d12.downsample, s_d3d12.vram.width, s_d3d12.vram.height, levels, 1,
               COLOR_FORMAT, usage)
         || !d3d12_texture_create(&s_d3d12.downsample_weight, s_d3d12.vram.width >> (levels - 1u),
               s_d3d12.vram.height >> (levels - 1u), 1, 1, DXGI_FORMAT_R8_UNORM, usage))
      return false;
   for (i = 0; i < levels; i++)
   {
      downsample_level_t *level = &s_d3d12.levels[i];
      if (!d3d12_descriptor_allocate(D3D12_HEAP_SRV, &level->srv) ||
            !d3d12_descriptor_allocate(D3D12_HEAP_RTV, &level->target))
         return false;
      d3d12_texture_view(&s_d3d12.downsample, i, 1, &level->srv);
      d3d12_texture_target_view(&s_d3d12.downsample, i, &level->target);
   }
   d3d12_texture_transition(&s_d3d12.downsample, STATE_SAMPLED);
   return true;
}

static void destroy_framebuffer(void)
{
   destroy_downsample_textures();
   d3d12_texture_destroy(&s_d3d12.vram, false);
   d3d12_texture_destroy(&s_d3d12.vram_depth, false);
   d3d12_texture_destroy(&s_d3d12.vram_read, false);
   d3d12_texture_destroy(&s_d3d12.readback, false);
   d3d12_texture_destroy(&s_d3d12.display, false);
}

static void clear_display(void)
{
   static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   host_display_clear_texture(g_gpu.display);
   d3d12_texture_transition(&s_d3d12.display, STATE_DRAWN);
   ID3D12GraphicsCommandList_ClearRenderTargetView(g_d3d12.commands, s_d3d12.display.target.cpu, black, 0, NULL);
}

static void clear_depth(float depth)
{
   ID3D12GraphicsCommandList_ClearDepthStencilView(g_d3d12.commands, s_d3d12.vram_depth.target.cpu,
         D3D12_CLEAR_FLAG_DEPTH, depth, 0, 0, NULL);
   g_gpu_hw.last_depth_z = 1.0f;
}

static void clear_vram(void)
{
   static const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
   d3d12_texture_transition(&s_d3d12.vram, STATE_DRAWN);
   ID3D12GraphicsCommandList_ClearRenderTargetView(g_d3d12.commands, s_d3d12.vram.target.cpu, none, 0, NULL);
   clear_depth(g_gpu_hw.pgxp_depth_buffer ? 1.0f : 0.0f);
}

static bool create_framebuffer(void)
{
   const uint32_t usage         = D3D12_TEXTURE_SAMPLED | D3D12_TEXTURE_COLOR_TARGET;
   const uint32_t scale         = g_gpu_hw.resolution_scale;
   const uint32_t samples       = g_gpu_hw.multisamples;
   const uint32_t width         = VRAM_WIDTH * scale;
   const uint32_t height        = VRAM_HEIGHT * scale;
   const uint32_t display_width = (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
      ? (uint32_t)VRAM_WIDTH : (uint32_t)GPU_MAX_DISPLAY_WIDTH;

   destroy_framebuffer();
   if (     !d3d12_texture_create(&s_d3d12.vram, width, height, 1, samples, COLOR_FORMAT, usage)
         || !d3d12_texture_create(&s_d3d12.vram_depth, width, height, 1, samples, DEPTH_FORMAT,
               D3D12_TEXTURE_DEPTH_TARGET)
         || !d3d12_texture_create(&s_d3d12.vram_read, width, height, 1, 1, COLOR_FORMAT, D3D12_TEXTURE_SAMPLED)
         || !d3d12_texture_create(&s_d3d12.readback, READBACK_WIDTH, VRAM_HEIGHT, 1, 1, COLOR_FORMAT,
               D3D12_TEXTURE_COLOR_TARGET)
         || !d3d12_texture_create(&s_d3d12.display, display_width * scale, GPU_MAX_DISPLAY_HEIGHT * scale, 1, 1,
               COLOR_FORMAT, usage | D3D12_TEXTURE_OPAQUE)
         || !create_downsample_textures())
      return false;
   /* What a target has at first cannot be drawn over in part. */
   clear_vram();
   ID3D12GraphicsCommandList_DiscardResource(g_d3d12.commands, s_d3d12.readback.resource, NULL);
   d3d12_texture_transition(&s_d3d12.vram_read, STATE_SAMPLED);
   clear_display();
   gpu_hw_set_all_dirty();
   return true;
}

/* The same at the largest scale there is enough memory for */
static bool create_largest_framebuffer(void)
{
   const uint32_t wanted = g_gpu_hw.resolution_scale;

   while (!create_framebuffer())
   {
      /* Some of it may be there, and have been recorded. */
      d3d12_submit(true);
      if (g_gpu_hw.resolution_scale == 1)
         return false;
      if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
         g_gpu_hw.resolution_scale /= 2u;
      else
         g_gpu_hw.resolution_scale--;
      g_gpu_hw.downsample_mode = gpu_hw_downsample_mode(g_gpu_hw.resolution_scale);
   }
   if (g_gpu_hw.resolution_scale == wanted)
      return true;
   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "There is not enough memory for a scale of %u, using %u",
         (unsigned)wanted, (unsigned)g_gpu_hw.resolution_scale);
   g_gpu_hw.uniforms.resolution_scale = g_gpu_hw.resolution_scale;
   g_gpu_hw.uniforms_dirty            = true;
   return true;
}

static void clear_depth_buffer(void)
{
   clear_depth(1.0f);
}

static void reset(bool clear)
{
   gpu_hw_reset(clear);
   if (clear)
      clear_vram();
}

/* VRAM */

/* All of VRAM to or from a texture of the same kind */
static bool do_vram_texture(bool reading, host_display_texture_t **texture)
{
   const uint32_t   size    = HOST_SIZE(s_d3d12.vram.width, s_d3d12.vram.height);
   const uint32_t   samples = s_d3d12.vram.samples;
   d3d12_texture_t *copy, *from, *to;

   if (!*texture || (*texture)->size != size || (*texture)->samples != samples)
   {
      if (reading)
         return false;
      host_display_texture_destroy(*texture);
      if (!(*texture = host_display_texture_create(g_gpu.display, size, samples, NULL)))
         return false;
   }
   copy = (d3d12_texture_t*)(*texture)->handle;
   from = reading ? copy : &s_d3d12.vram;
   to   = reading ? &s_d3d12.vram : copy;
   d3d12_texture_transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE);
   d3d12_texture_transition(to, D3D12_RESOURCE_STATE_COPY_DEST);
   ID3D12GraphicsCommandList_CopyResource(g_d3d12.commands, to->resource, from->resource);
   d3d12_texture_transition(&s_d3d12.vram, STATE_DRAWN);
   return true;
}

static void update_vram_read_texture(void)
{
   const gpu_rect_t *dirty = &g_gpu_hw.dirty_rect;
   const uint32_t    scale = g_gpu_hw.resolution_scale;
   const uint32_t    x     = dirty->left * scale;
   const uint32_t    y     = dirty->top * scale;

   if (s_d3d12.vram.samples > 1)
   {
      d3d12_texture_transition(&s_d3d12.vram, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
      d3d12_texture_transition(&s_d3d12.vram_read, D3D12_RESOURCE_STATE_RESOLVE_DEST);
      ID3D12GraphicsCommandList_ResolveSubresource(g_d3d12.commands, s_d3d12.vram_read.resource, 0,
            s_d3d12.vram.resource, 0, COLOR_FORMAT);
   }
   else
   {
      d3d12_texture_transition(&s_d3d12.vram, D3D12_RESOURCE_STATE_COPY_SOURCE);
      d3d12_texture_transition(&s_d3d12.vram_read, D3D12_RESOURCE_STATE_COPY_DEST);
      d3d12_texture_copy(&s_d3d12.vram, x, y, &s_d3d12.vram_read, x, y, (dirty->right - dirty->left) * scale,
            (dirty->bottom - dirty->top) * scale);
   }
   d3d12_texture_transition(&s_d3d12.vram_read, STATE_SAMPLED);
   d3d12_texture_transition(&s_d3d12.vram, STATE_DRAWN);
}

static void update_depth_buffer_from_mask(void)
{
   if (g_gpu_hw.pgxp_depth_buffer)
      return;
   d3d12_texture_transition(&s_d3d12.vram, STATE_SAMPLED);
   bind_target(NULL, &s_d3d12.vram_depth);
   d3d12_set_viewport_and_scissor(0, 0, s_d3d12.vram.width, s_d3d12.vram.height);
   draw_screen(GPU_HW_D3D_UPDATE_DEPTH, NULL, 0, &s_d3d12.vram.srv);
   restore_batch_state();
}

static void read_vram(uint32_t position, uint32_t size)
{
   gpu_hw_read_uniforms_t uniforms;
   gpu_rect_t             bounds;
   D3D12_RANGE            range;
   void                  *data;

   if (g_gpu.software_readbacks)
   {
      gpu_backend_sync(false);
      return;
   }

   gpu_hw_read_bounds(&bounds, position, size);
   uniforms.base_x           = bounds.left;
   uniforms.base_y           = bounds.top;
   uniforms.width            = bounds.right - bounds.left;
   uniforms.height           = bounds.bottom - bounds.top;
   uniforms.resolution_scale = g_gpu_hw.resolution_scale;
   uniforms.average          = GPU_HW_AVERAGES_READS();
   d3d12_texture_transition(&s_d3d12.vram, STATE_SAMPLED);
   d3d12_texture_transition(&s_d3d12.readback, STATE_DRAWN);
   bind_target(&s_d3d12.readback, NULL);
   d3d12_set_viewport_and_scissor(0, 0, uniforms.width / 2u, uniforms.height);
   draw_screen(GPU_HW_D3D_READ, &uniforms, sizeof(uniforms), &s_d3d12.vram.srv);
   d3d12_texture_download(&s_d3d12.readback, s_d3d12.readback_buffer.resource, uniforms.width / 2u, uniforms.height,
         READBACK_PITCH);
   submit(true);

   range.Begin = 0;
   range.End   = READBACK_PITCH * uniforms.height;
   if (d3d12_check(ID3D12Resource_Map(s_d3d12.readback_buffer.resource, 0, &range, &data), "ID3D12Resource::Map"))
   {
      static const D3D12_RANGE none = { 0, 0 };
      const uint8_t           *from = (const uint8_t*)data;
      uint16_t                *to   = &g_vram[bounds.top * VRAM_WIDTH + bounds.left];
      uint32_t                 row;

      /* Both have lines that are as long. */
      if (uniforms.width == VRAM_WIDTH)
         memcpy(to, from, READBACK_PITCH * uniforms.height);
      else
         for (row = 0; row < uniforms.height; row++, from += READBACK_PITCH, to += VRAM_WIDTH)
            memcpy(to, from, uniforms.width * sizeof(uint16_t));
      ID3D12Resource_Unmap(s_d3d12.readback_buffer.resource, 0, &none);
   }
}

static void set_transfer_viewport(uint32_t position, uint32_t size, float max_depth)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;
   gpu_rect_t     bounds;
   uint32_t       x, y, width, height;

   gpu_hw_transfer_bounds(&bounds, position, size);
   x      = bounds.left * scale;
   y      = bounds.top * scale;
   width  = (bounds.right - bounds.left) * scale;
   height = (bounds.bottom - bounds.top) * scale;
   d3d12_set_viewport((int32_t)x, (int32_t)y, width, height, max_depth);
   d3d12_set_scissor(x, y, width, height);
}

static void fill_vram(uint32_t position, uint32_t size, uint32_t color)
{
   const bool             wrapped    = GPU_HW_IS_WRAPPED(position, size);
   const bool             interlaced = GPU_IS_INTERLACED_RENDERING_ENABLED();
   gpu_hw_fill_uniforms_t uniforms;

   gpu_hw_begin_fill(position, size, color);
   gpu_hw_fill_uniforms(&uniforms, position, size, color);
   if (!wrapped && !interlaced)
   {
      const LONG scale = (LONG)g_gpu_hw.resolution_scale;
      D3D12_RECT rect;

      rect.left   = (LONG)GPU_XY_W(position) * scale;
      rect.top    = (LONG)GPU_XY_H(position) * scale;
      rect.right  = rect.left + (LONG)GPU_XY_W(size) * scale;
      rect.bottom = rect.top + (LONG)GPU_XY_H(size) * scale;
      ID3D12GraphicsCommandList_ClearRenderTargetView(g_d3d12.commands, s_d3d12.vram.target.cpu, uniforms.fill_color,
            1, &rect);
      ID3D12GraphicsCommandList_ClearDepthStencilView(g_d3d12.commands, s_d3d12.vram_depth.target.cpu,
            D3D12_CLEAR_FLAG_DEPTH, g_gpu_hw.pgxp_depth_buffer ? 1.0f : uniforms.fill_color[3], 0, 1, &rect);
      return;
   }
   set_transfer_viewport(position, size, 1.0f);
   /* The shader takes no texture, but the signature has one. */
   draw_screen(GPU_HW_D3D_FILL(wrapped, interlaced), &uniforms, sizeof(uniforms),
         &s_d3d12.vram_read.srv);
   restore_batch_state();
}

/* The same as d3d12_stream_reserve(), after submitting what uses too much of it. */
static uint8_t *reserve(d3d12_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space)
{
   uint8_t *data = d3d12_stream_reserve(stream, size, alignment, space);
   if (data)
      return data;
   submit(false);
   return d3d12_stream_reserve(stream, size, alignment, space);
}

static bool draw_replacement(const texture_replacement_t *replacement, uint32_t position, uint32_t size)
{
   static const float whole[4]  = { 0.0f, 0.0f, 1.0f, 1.0f };
   const uint32_t     width     = replacement->width;
   const uint32_t     height    = replacement->height;
   const uint32_t     pitch     = D3D12_BUFFER_PITCH(width, (uint32_t)sizeof(uint32_t));
   const uint32_t     num_bytes = pitch * height;
   uint32_t           space, row;
   uint8_t           *data;

   if (!s_d3d12.replacement_stream.base.resource &&
         !d3d12_stream_create(&s_d3d12.replacement_stream, REPLACEMENT_BUFFER_SIZE))
      return false;
   /* One that is larger would have something else next to the edges, where it is filtered. */
   if ((s_d3d12.replacement.width != width || s_d3d12.replacement.height != height) &&
         !d3d12_texture_create(&s_d3d12.replacement, width, height, 1, 1, COLOR_FORMAT, D3D12_TEXTURE_SAMPLED))
      return false;
   if (!(data = reserve(&s_d3d12.replacement_stream, num_bytes, D3D12_BUFFER_ALIGNMENT, &space)))
      return false;
   for (row = 0; row < height; row++)
      memcpy(data + (size_t)row * pitch, replacement->pixels + (size_t)row * width, width * sizeof(uint32_t));

   d3d12_texture_upload(&s_d3d12.replacement, s_d3d12.replacement_stream.base.resource,
         s_d3d12.replacement_stream.position, width, height, pitch);
   d3d12_stream_commit(&s_d3d12.replacement_stream, num_bytes);
   d3d12_texture_transition(&s_d3d12.replacement, STATE_SAMPLED);
   set_transfer_viewport(position, size, 1.0f);
   draw_screen(GPU_HW_D3D_REPLACEMENT, whole, sizeof(whole), &s_d3d12.replacement.srv);
   restore_batch_state();
   g_gpu_hw.mask_depth_stale = true;
   return true;
}

static void update_vram(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask)
{
   const uint32_t               num_pixels = GPU_XY_W(size) * GPU_XY_H(size);
   const uint32_t               num_bytes  = num_pixels * (uint32_t)sizeof(uint16_t);
   const bool                   checked    = GPU_HW_D3D_CHECKED_DEPTH(check_mask) == GPU_HW_D3D_DEPTH_MASK;
   const texture_replacement_t *replacement;
   gpu_hw_write_uniforms_t      uniforms;
   uint32_t                     space;
   uint8_t                     *to;

   gpu_hw_begin_write(position, size, data, set_mask, check_mask);
   if (!check_mask && !GPU_HW_IS_WRAPPED(position, size) &&
         (replacement = texture_replacements_find(data, num_pixels)) &&
         draw_replacement(replacement, position, size))
      return;

   if (!(to = reserve(&s_d3d12.upload_stream, num_bytes, sizeof(uint32_t), &space)))
      return;
   memcpy(to, data, num_bytes);
   gpu_hw_write_uniforms(&uniforms, position, size, s_d3d12.upload_stream.position / (uint32_t)sizeof(uint16_t),
         set_mask);
   d3d12_stream_commit(&s_d3d12.upload_stream, num_bytes);
   set_transfer_viewport(position, size, 1.0f);
   draw_screen(checked ? PIPELINE_CHECKED_WRITE : GPU_HW_D3D_WRITE, &uniforms,
         sizeof(uniforms), &s_d3d12.upload_view);
   restore_batch_state();
}

static void copy_vram(uint32_t source, uint32_t destination, uint32_t size)
{
   if (gpu_hw_begin_copy(source, destination, size, g_gpu_hw.multisamples > 1, true))
   {
      const bool checked = GPU_HW_D3D_CHECKED_DEPTH(GPU_HW_IS_CHECKING_MASK()) == GPU_HW_D3D_DEPTH_MASK;
      gpu_hw_copy_uniforms_t uniforms;

      gpu_hw_copy_uniforms(&uniforms, source, destination, size);
      /* What it sets the bit for is to get the depth of the bit, while the shader has the largest one for it. */
      set_transfer_viewport(destination, size,
            (uniforms.set_mask_bit && !g_gpu_hw.pgxp_depth_buffer) ? uniforms.depth_value : 1.0f);
      draw_screen(checked ? PIPELINE_CHECKED_COPY : GPU_HW_D3D_COPY, &uniforms,
            sizeof(uniforms), &s_d3d12.vram_read.srv);
      restore_batch_state();
   }
   else
   {
      const uint32_t scale = g_gpu_hw.resolution_scale;

      d3d12_texture_transition(&s_d3d12.vram, D3D12_RESOURCE_STATE_COPY_DEST);
      d3d12_texture_transition(&s_d3d12.vram_read, D3D12_RESOURCE_STATE_COPY_SOURCE);
      d3d12_texture_copy(&s_d3d12.vram_read, GPU_XY_W(source) * scale, GPU_XY_H(source) * scale, &s_d3d12.vram,
            GPU_XY_W(destination) * scale, GPU_XY_H(destination) * scale, GPU_XY_W(size) * scale,
            GPU_XY_H(size) * scale);
      d3d12_texture_transition(&s_d3d12.vram_read, STATE_SAMPLED);
      d3d12_texture_transition(&s_d3d12.vram, STATE_DRAWN);
   }
}

/* Batches */

static void map_vertices(uint32_t count)
{
   uint32_t space = 0;
   g_gpu_hw.vertices     = (gpu_hw_vertex_t*)reserve(&s_d3d12.vertex_stream,
         count * (uint32_t)sizeof(gpu_hw_vertex_t), sizeof(gpu_hw_vertex_t), &space);
   g_gpu_hw.vertices_end = g_gpu_hw.vertices + space / sizeof(gpu_hw_vertex_t);
   g_gpu_hw.base_vertex  = s_d3d12.vertex_stream.position / (uint32_t)sizeof(gpu_hw_vertex_t);
}

static void unmap_vertices(uint32_t used)
{
   d3d12_stream_commit(&s_d3d12.vertex_stream, used * (uint32_t)sizeof(gpu_hw_vertex_t));
}

static void upload_batch_uniforms(void)
{
   ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(g_d3d12.commands, D3D12_ROOT_UNIFORMS,
         sizeof(g_gpu_hw.uniforms) / sizeof(uint32_t), &g_gpu_hw.uniforms, 0);
}

static void draw_batch(gpu_hw_render_mode_t mode, uint32_t base_vertex, uint32_t count)
{
   ID3D12PipelineState *pipeline = get_batch_pipeline(g_gpu_hw.texture_filter,
         gpu_hw_d3d_texturing(g_gpu_hw.batch.texture_mode),
         gpu_hw_d3d_blend(g_gpu_hw.texture_filter, mode, g_gpu_hw.batch.transparency_mode), GPU_HW_D3D_BATCH_DEPTH());

   if (!pipeline)
      return;
   bind_pipeline(pipeline);
   ID3D12GraphicsCommandList_DrawInstanced(g_d3d12.commands, count, 1, base_vertex, 0);
}

/* The picture */

static void show_texture(d3d12_texture_t *texture, uint32_t left, uint32_t top, uint32_t width, uint32_t height)
{
   gpu_hw_set_display_texture(texture, texture->width, texture->height, (int32_t)left, (int32_t)top, (int32_t)width,
         (int32_t)height);
}

/* Starts one with nothing in it */
static void begin_target(const d3d12_descriptor_t *target)
{
   static const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
   ID3D12GraphicsCommandList_ClearRenderTargetView(g_d3d12.commands, target->cpu, none, 0, NULL);
   ID3D12GraphicsCommandList_OMSetRenderTargets(g_d3d12.commands, 1, &target->cpu, FALSE, NULL);
}

/* The average of each block of pixels */
static void show_box_downsampled(d3d12_texture_t *source, uint32_t left, uint32_t top, uint32_t width,
      uint32_t height)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;

   left   /= scale;
   top    /= scale;
   width  /= scale;
   height /= scale;
   d3d12_texture_transition(source, STATE_SAMPLED);
   d3d12_texture_transition(&s_d3d12.downsample, STATE_DRAWN);
   begin_target(&s_d3d12.downsample.target);
   d3d12_set_viewport_and_scissor(left, top, width, height);
   draw_screen(GPU_HW_D3D_DOWNSAMPLE_BOX, NULL, 0, &source->srv);
   show_texture(&s_d3d12.downsample, left, top, width, height);
}

/* From a level, or from the one before it, to one that is as large as the level */
static void draw_downsample_level(unsigned draw, const d3d12_descriptor_t *target, uint32_t level,
      uint32_t from_level, const uint32_t area[4])
{
   gpu_hw_smoothing_uniforms_t uniforms;

   gpu_hw_smoothing_uniforms(&uniforms, level, area[0], area[1], area[2], area[3], s_d3d12.downsample.width,
         s_d3d12.downsample.height);
   begin_target(target);
   d3d12_set_viewport_and_scissor(area[0] >> level, area[1] >> level, area[2] >> level, area[3] >> level);
   draw_screen(draw, &uniforms, sizeof(uniforms), &s_d3d12.levels[from_level].srv);
}

/* Smaller and smaller, and then for each place the size that goes with how much there is to see */
static void show_adaptive_downsampled(d3d12_texture_t *source, uint32_t left, uint32_t top, uint32_t width,
      uint32_t height)
{
   ID3D12GraphicsCommandList *commands = g_d3d12.commands;
   ID3D12Resource            *levels   = s_d3d12.downsample.resource;
   const uint32_t             last     = s_d3d12.downsample.levels - 1u;
   ID3D12PipelineState       *composite;
   uint32_t                   area[4];
   uint32_t                   level;

   area[0] = left;
   area[1] = top;
   area[2] = width;
   area[3] = height;
   d3d12_texture_transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE);
   d3d12_barrier(levels, 0, STATE_SAMPLED, D3D12_RESOURCE_STATE_COPY_DEST);
   d3d12_texture_copy(source, left, top, &s_d3d12.downsample, left, top, width, height);
   d3d12_barrier(levels, 0, D3D12_RESOURCE_STATE_COPY_DEST, STATE_SAMPLED);

   for (level = 1; level <= last; level++)
   {
      d3d12_barrier(levels, level, STATE_SAMPLED, STATE_DRAWN);
      draw_downsample_level((level == 1) ? GPU_HW_D3D_DOWNSAMPLE_FIRST : GPU_HW_D3D_DOWNSAMPLE_NEXT,
            &s_d3d12.levels[level].target, level, level - 1u, area);
      d3d12_barrier(levels, level, STATE_DRAWN, STATE_SAMPLED);
   }
   d3d12_texture_transition(&s_d3d12.downsample_weight, STATE_DRAWN);
   draw_downsample_level(GPU_HW_D3D_DOWNSAMPLE_BLUR, &s_d3d12.downsample_weight.target, last, last, area);
   d3d12_texture_transition(&s_d3d12.downsample_weight, STATE_SAMPLED);

   d3d12_texture_transition(&s_d3d12.display, STATE_DRAWN);
   if ((composite = get_pipeline(GPU_HW_D3D_DOWNSAMPLE_COMPOSITE)) != NULL)
   {
      bind_target(&s_d3d12.display, NULL);
      d3d12_set_viewport_and_scissor(left, top, width, height);
      bind_pipeline(composite);
      bind_signature(s_d3d12.composite_signature);
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(commands, D3D12_ROOT_TEXTURE(0),
            s_d3d12.downsample.srv.gpu);
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(commands, D3D12_ROOT_TEXTURE(1),
            s_d3d12.downsample_weight.srv.gpu);
      ID3D12GraphicsCommandList_DrawInstanced(commands, 3, 1, 0, 0);
   }
   show_texture(&s_d3d12.display, left, top, width, height);
}

/* The display makes what it is shown one that is sampled. */
static void show(d3d12_texture_t *source, uint32_t left, uint32_t top, uint32_t width, uint32_t height)
{
   if (!GPU_HW_IS_DOWNSAMPLING())
      show_texture(source, left, top, width, height);
   else if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
      show_adaptive_downsampled(source, left, top, width, height);
   else
      show_box_downsampled(source, left, top, width, height);
}

static void update_display(void)
{
   const gpu_crtc_t              *crtc       = &g_gpu.crtc;
   const bool                     is_24bit   = GPU_HW_IS_DISPLAY_24BIT();
   const gpu_hw_interlaced_mode_t interlaced = GPU_HW_INTERLACED_MODE();
   const uint32_t                 scale      = is_24bit ? 1u : g_gpu_hw.resolution_scale;
   const uint32_t                 left       = crtc->display_vram_left * scale;
   const uint32_t                 top        = crtc->display_vram_top * scale;
   const uint32_t                 width      = crtc->display_vram_width * scale;
   const uint32_t                 height     = crtc->display_vram_height * scale;

   gpu_set_display_parameters();
   if (GPU_IS_DISPLAY_DISABLED())
   {
      host_display_clear_texture(g_gpu.display);
      return;
   }

   if (!is_24bit && interlaced == GPU_HW_INTERLACED_NONE && g_gpu_hw.multisamples == 1 &&
         left + width <= s_d3d12.vram.width && top + height <= s_d3d12.vram.height)
      show(&s_d3d12.vram, left, top, width, height);
   else
   {
      gpu_hw_display_uniforms_t uniforms;

      uniforms.field_offset     = (interlaced != GPU_HW_INTERLACED_NONE) ? crtc->interlaced_field : 0;
      uniforms.vram_x           = GPU_DISPLAY_START_X() * scale;
      uniforms.vram_y           = top + uniforms.field_offset;
      uniforms.crop_left        = GPU_DISPLAY_CROP_LEFT() * scale;
      uniforms.resolution_scale = g_gpu_hw.resolution_scale;
      uniforms.pad              = 0;
      d3d12_texture_transition(&s_d3d12.display, STATE_DRAWN);
      d3d12_texture_transition(&s_d3d12.vram, STATE_SAMPLED);
      bind_target(&s_d3d12.display, NULL);
      d3d12_set_viewport_and_scissor(0, 0, width, height);
      draw_screen(GPU_HW_D3D_DISPLAY(is_24bit, interlaced), &uniforms, sizeof(uniforms),
            &s_d3d12.vram.srv);
      show(&s_d3d12.display, 0, 0, width, height);
   }
   restore_batch_state();
}

/* Settings */

static void update_settings(void)
{
   const uint32_t whole = GPU_XY(VRAM_WIDTH, VRAM_HEIGHT);
   uint32_t       changed, scale;

   /* It uses the settings. */
   stop_worker();
   changed = gpu_hw_update_settings();
   scale   = g_gpu_hw.resolution_scale;

   /* With the textures and pipelines from before, which are at the old scale. */
   if (changed & GPU_HW_CHANGED_FRAMEBUFFER)
   {
      restore_api_state();
      read_vram(0, whole);
   }
   host_display_clear_texture(g_gpu.display);
   d3d12_submit(true);

   if (changed & GPU_HW_CHANGED_FRAMEBUFFER)
   {
      if (!create_largest_framebuffer())
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the framebuffer");
   }
   else if (changed & GPU_HW_CHANGED_DOWNSAMPLING)
   {
      destroy_downsample_textures();
      if (!create_downsample_textures())
      {
         destroy_downsample_textures();
         g_gpu_hw.downsample_mode = GPU_DOWNSAMPLE_MODE_DISABLED;
      }
   }

   /* The scale is only in those for downsampling. */
   if (changed & GPU_HW_CHANGED_SHADERS)
      destroy_pipelines();
   if ((changed & GPU_HW_CHANGED_SCALE) || g_gpu_hw.resolution_scale != scale)
      destroy_some_pipelines(GPU_HW_D3D_DOWNSAMPLE_BOX, GPU_HW_D3D_COUNT - GPU_HW_D3D_DOWNSAMPLE_BOX);
   if (changed & GPU_HW_CHANGED_CHROMA)
      destroy_some_pipelines(GPU_HW_D3D_DISPLAY(true, 0), GPU_HW_INTERLACED_COUNT);
   if (!compile_pipelines())
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the pipelines");

   if (changed & GPU_HW_CHANGED_FRAMEBUFFER)
   {
      restore_api_state();
      update_vram(0, whole, g_vram, false, false);
      update_depth_buffer_from_mask();
      update_display();
      reset_api_state();
   }
}

static bool supports_samples(DXGI_FORMAT format, uint32_t samples)
{
   D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels;

   memset(&levels, 0, sizeof(levels));
   levels.Format      = format;
   levels.SampleCount = samples;
   return SUCCEEDED(ID3D12Device_CheckFeatureSupport(g_d3d12.device, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
            sizeof(levels))) && levels.NumQualityLevels > 0;
}

static void find_capabilities(void)
{
   uint32_t samples;

   g_gpu_hw.max_resolution_scale               = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION / VRAM_WIDTH;
   g_gpu_hw.supports_dual_source_blend         = true;
   g_gpu_hw.supports_per_sample_shading        = true;
   g_gpu_hw.supports_adaptive_downsampling     = true;
   g_gpu_hw.supports_disable_color_perspective = true;
   g_gpu_hw.multisample_counts                 = 0;
   for (samples = 2; samples < (1u << D3D_NUM_SAMPLE_COUNTS); samples <<= 1)
      if (supports_samples(COLOR_FORMAT, samples) && supports_samples(DEPTH_FORMAT, samples))
         g_gpu_hw.multisample_counts |= samples;
}

static const gpu_hw_driver_t s_driver =
{
   update_vram_read_texture,
   update_depth_buffer_from_mask,
   clear_depth_buffer,
   set_scissor,
   map_vertices,
   unmap_vertices,
   upload_batch_uniforms,
   draw_batch
};

static bool initialize(void)
{
   memset(&s_d3d12, 0, sizeof(s_d3d12));
   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_D3D12)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The display is not a Direct3D 12 one");
      return false;
   }
   find_capabilities();
   gpu_hw_initialize(&s_driver);
   if (!create_signatures() || !create_buffers() || !create_largest_framebuffer())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the framebuffer or the buffers");
      return false;
   }
   if (!compile_pipelines())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the pipelines");
      return false;
   }
   restore_api_state();
   update_depth_buffer_from_mask();
   return true;
}

static void destroy(void)
{
   d3d12_garbage_t garbage;

   gpu_hw_destroy();
   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_D3D12)
      return;

   d3d12_submit(true);
   destroy_pipelines();
   destroy_framebuffer();
   d3d12_texture_destroy(&s_d3d12.replacement, false);
   memset(&garbage, 0, sizeof(garbage));
   garbage.descriptors[D3D12_HEAP_SRV] = s_d3d12.upload_view;
   d3d12_destroy_now(&garbage);
   d3d12_stream_destroy(&s_d3d12.vertex_stream);
   d3d12_stream_destroy(&s_d3d12.upload_stream);
   d3d12_stream_destroy(&s_d3d12.replacement_stream);
   d3d12_buffer_destroy(&s_d3d12.readback_buffer, false);
   D3D12_RELEASE(s_d3d12.signature);
   D3D12_RELEASE(s_d3d12.replacement_signature);
   D3D12_RELEASE(s_d3d12.composite_signature);
   memset(&s_d3d12, 0, sizeof(s_d3d12));
}

const gpu_renderer_t g_gpu_d3d12_renderer =
{
   initialize,
   destroy,
   reset,
   update_settings,
   do_vram_texture,
   gpu_hw_state_loaded,
   reset_api_state,
   restore_api_state,
   read_vram,
   fill_vram,
   update_vram,
   copy_vram,
   gpu_hw_draw,
   gpu_hw_flush,
   clear_display,
   update_display
};

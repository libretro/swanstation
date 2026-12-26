#include "gpu_hw_d3d.h"

#include <stddef.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "common/d3d11/context.h"
#include "common/log.h"
#include "common/thread_priority.h"
#include "gpu_backend.h"
#include "host_interface.h"
#include "texture_replacements.h"

static const char s_channel[] = "GPU_HW_D3D11";

#define COLOR_FORMAT DXGI_FORMAT_R8G8B8A8_UNORM
/* With PGXP's depth mode it holds a W that was worked out to be more precise than 16 bits. */
#define DEPTH_FORMAT DXGI_FORMAT_D32_FLOAT

/* As large as the largest uniforms there are */
#define UNIFORM_BUFFER_SIZE 64u
/* What is read back has two pixels in one of these. */
#define READBACK_WIDTH      (VRAM_WIDTH / 2u)
#define MAX_MIP_LEVELS      8u

/* A batch's shader is made when it is first used, or before that by the worker, so the two may be at the same one.
 * The first to have it puts it there. */
#if defined(RETRO_ATOMIC_BACKEND_CXX11) || !defined(RETRO_ATOMIC_LOCK_FREE) || !defined(RETRO_ATOMIC_HAS_CAS) || \
   !defined(RETRO_ATOMIC_HAS_PTR)
#error "swanstation needs a lock-free retro_atomic backend with pointers other than std::atomic (RETRO_ATOMIC_FORCE_*)"
#endif

typedef struct downsample_level
{
   ID3D11ShaderResourceView *srv;
   ID3D11RenderTargetView   *rtv;
} downsample_level_t;

static struct
{
   d3d11_texture_t           vram;
   d3d11_texture_t           vram_depth;
   d3d11_texture_t           vram_read; /* what textures come from */
   d3d11_texture_t           readback;
   ID3D11Texture2D          *readback_memory;
   d3d11_texture_t           display;
   d3d11_texture_t           downsample;
   d3d11_texture_t           downsample_weight;
   downsample_level_t        levels[MAX_MIP_LEVELS];
   d3d11_texture_t           replacement;

   d3d11_stream_t            vertex_stream;
   d3d11_stream_t            upload_stream;
   ID3D11ShaderResourceView *upload_view;
   ID3D11Buffer             *batch_uniforms;
   ID3D11Buffer             *draw_uniforms; /* for everything else */

   ID3D11RasterizerState    *raster_state;
   ID3D11DepthStencilState  *no_depth_state;
   ID3D11DepthStencilState  *depth_states[GPU_HW_D3D_DEPTH_COUNT];
   ID3D11BlendState         *blend_states[GPU_HW_D3D_BLEND_COUNT];
   ID3D11BlendState         *no_colors_state;
   ID3D11SamplerState       *point_sampler;
   ID3D11SamplerState       *linear_sampler;
   ID3D11SamplerState       *trilinear_sampler;
   ID3D11SamplerState       *replacement_sampler;

   ID3D11InputLayout        *input_layout;
   ID3D11VertexShader       *batch_vertex_shaders[2]; /* textured */
   ID3D11VertexShader       *screen_vertex_shader;
   ID3D11VertexShader       *screen_uv_vertex_shader;
   ID3D11PixelShader        *shaders[GPU_HW_D3D_COUNT];
   /* [filter][texturing][with a second source] */
   retro_atomic_ptr_t        batch_shaders[GPU_TEXTURE_FILTER_COUNT][GPU_HW_D3D_NUM_TEXTURINGS][2];

   /* What is set; NULL where that is not known */
   ID3D11VertexShader       *bound_vertex_shader;
   ID3D11PixelShader        *bound_pixel_shader;
   ID3D11BlendState         *bound_blend_state;
   ID3D11DepthStencilState  *bound_depth_state;

   sthread_t                *worker;
   retro_atomic_int_t        worker_quit;
} s_d3d11;

/* State */

static void bind_state(ID3D11VertexShader *vertex_shader, ID3D11PixelShader *pixel_shader, ID3D11BlendState *blend,
      ID3D11DepthStencilState *depth)
{
   ID3D11DeviceContext *context = g_d3d11.context;

   if (s_d3d11.bound_vertex_shader != vertex_shader)
      ID3D11DeviceContext_VSSetShader(context, vertex_shader, NULL, 0);
   if (s_d3d11.bound_pixel_shader != pixel_shader)
      ID3D11DeviceContext_PSSetShader(context, pixel_shader, NULL, 0);
   if (s_d3d11.bound_blend_state != blend)
      ID3D11DeviceContext_OMSetBlendState(context, blend, NULL, 0xFFFFFFFFu);
   if (s_d3d11.bound_depth_state != depth)
      ID3D11DeviceContext_OMSetDepthStencilState(context, depth, 0);
   s_d3d11.bound_vertex_shader = vertex_shader;
   s_d3d11.bound_pixel_shader  = pixel_shader;
   s_d3d11.bound_blend_state   = blend;
   s_d3d11.bound_depth_state   = depth;
}

static void bind_uniforms(ID3D11Buffer *buffer)
{
   ID3D11DeviceContext_VSSetConstantBuffers(g_d3d11.context, 0, 1, &buffer);
   ID3D11DeviceContext_PSSetConstantBuffers(g_d3d11.context, 0, 1, &buffer);
}

static void set_scissor(void)
{
   gpu_rect_t scissor;
   gpu_hw_scissor(&scissor);
   d3d11_set_scissor(scissor.left, scissor.top, scissor.right - scissor.left, scissor.bottom - scissor.top);
}

/* What batches need, after something else was drawn */
static void restore_batch_state(void)
{
   ID3D11DeviceContext *context = g_d3d11.context;

   /* The views first: VRAM cannot be drawn to while it is bound as one. */
   ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &s_d3d11.vram_read.srv);
   ID3D11DeviceContext_PSSetSamplers(context, 0, 1, &s_d3d11.point_sampler);
   ID3D11DeviceContext_OMSetRenderTargets(context, 1, &s_d3d11.vram.rtv, s_d3d11.vram_depth.dsv);
   d3d11_set_viewport(0, 0, s_d3d11.vram.width, s_d3d11.vram.height, 1.0f);
   set_scissor();
   bind_uniforms(s_d3d11.batch_uniforms);
}

/* The same after others used the context */
static void restore_api_state(void)
{
   static const UINT    stride  = sizeof(gpu_hw_vertex_t);
   static const UINT    offset  = 0;
   ID3D11DeviceContext *context = g_d3d11.context;

   s_d3d11.bound_vertex_shader = NULL;
   s_d3d11.bound_pixel_shader  = NULL;
   s_d3d11.bound_blend_state   = NULL;
   s_d3d11.bound_depth_state   = NULL;
   ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &s_d3d11.vertex_stream.buffer, &stride, &offset);
   ID3D11DeviceContext_IASetInputLayout(context, s_d3d11.input_layout);
   ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);
   ID3D11DeviceContext_RSSetState(context, s_d3d11.raster_state);
   g_gpu_hw.uniforms_dirty = true;
   restore_batch_state();
}

static void reset_api_state(void)
{
   ID3D11DeviceContext_GSSetShader(g_d3d11.context, NULL, NULL, 0);
   /* Nothing can stay mapped while the frontend presents. */
   gpu_hw_flush();
}

/* Shaders */

static ID3D11PixelShader *make_shader(const d3d_shader_t *shader)
{
   ID3D11PixelShader *made = NULL;
   return d3d11_check(ID3D11Device_CreatePixelShader(g_d3d11.device, shader->code, shader->size, NULL, &made),
         "CreatePixelShader") ? made : NULL;
}

static ID3D11PixelShader *get_shader(unsigned draw)
{
   if (!s_d3d11.shaders[draw])
      s_d3d11.shaders[draw] = make_shader(gpu_hw_d3d_shader(draw));
   return s_d3d11.shaders[draw];
}

/* Over the viewport, with uniforms if there are any; NULL for no depth at all */
static void draw_screen(unsigned draw, const void *uniforms, uint32_t uniforms_size, ID3D11DepthStencilState *depth)
{
   ID3D11PixelShader *shader = get_shader(draw);

   /* What there is to draw does not come out if there cannot be one. */
   if (!shader)
      return;
   if (uniforms)
   {
      d3d11_uniforms_update(s_d3d11.draw_uniforms, uniforms, uniforms_size);
      bind_uniforms(s_d3d11.draw_uniforms);
   }
   bind_state(GPU_HW_D3D_TAKES_UV(draw) ? s_d3d11.screen_uv_vertex_shader : s_d3d11.screen_vertex_shader, shader,
         (draw == GPU_HW_D3D_UPDATE_DEPTH) ? s_d3d11.no_colors_state : s_d3d11.blend_states[GPU_HW_D3D_BLEND_NONE],
         depth ? depth : s_d3d11.no_depth_state);
   ID3D11DeviceContext_Draw(g_d3d11.context, 3, 0);
}

static ID3D11PixelShader *get_batch_shader(GPUTextureFilter filter, unsigned texturing, bool dual)
{
   retro_atomic_ptr_t *slot   = &s_d3d11.batch_shaders[filter][texturing][dual];
   ID3D11PixelShader  *shader = (ID3D11PixelShader*)retro_atomic_load_acquire_ptr(slot);

   if (shader || !(shader = make_shader(gpu_hw_d3d_batch_shader(filter, texturing, dual))) ||
         retro_atomic_cas_ptr(slot, NULL, shader))
      return shader;
   ID3D11PixelShader_Release(shader);
   return (ID3D11PixelShader*)retro_atomic_load_acquire_ptr(slot);
}

/* All that batches can come to use with the filter in effect, up to when quit is set */
static bool compile_batch_shaders(retro_atomic_int_t *quit)
{
   const GPUTextureFilter filter = g_gpu_hw.texture_filter;
   unsigned               texturing, dual;

   for (texturing = 0; texturing < GPU_HW_D3D_NUM_TEXTURINGS; texturing++)
      /* A filter has all of its batches blend. */
      for (dual = (filter != GPU_TEXTURE_FILTER_NEAREST); dual < 2; dual++)
      {
         if (quit && retro_atomic_load_acquire_int(quit))
            return false;
         if (!get_batch_shader(filter, texturing, dual != 0) && !quit)
            return false;
      }
   return true;
}

static void run_worker(void *data)
{
   (void)data;
   thread_lower_priority();
   compile_batch_shaders(&s_d3d11.worker_quit);
}

static void stop_worker(void)
{
   if (!s_d3d11.worker)
      return;
   retro_atomic_store_release_int(&s_d3d11.worker_quit, 1);
   sthread_join(s_d3d11.worker);
   s_d3d11.worker = NULL;
}

/* Those that are not there and that the settings want to be before they are used. The worker does not run. */
static bool compile_shaders(void)
{
   const GPUShaderPrecompileMode mode = g_settings.gpu_shader_precompile_mode;
   unsigned                      i;

   for (i = 0; i < GPU_HW_D3D_COUNT; i++)
      if (!gpu_hw_d3d_is_unused(i) && !get_shader(i))
         return false;
   if (mode == GPU_SHADER_PRECOMPILE_MODE_ENABLED)
      return compile_batch_shaders(NULL);
   if (mode == GPU_SHADER_PRECOMPILE_MODE_LAZY)
   {
      retro_atomic_store_release_int(&s_d3d11.worker_quit, 0);
      s_d3d11.worker = sthread_create(run_worker, NULL);
   }
   return true;
}

static void destroy_some_shaders(unsigned first, unsigned count)
{
   for (; count > 0; first++, count--)
      D3D11_RELEASE(s_d3d11.shaders[first]);
}

static void destroy_shaders(void)
{
   unsigned filter, texturing, dual;

   stop_worker();
   destroy_some_shaders(0, GPU_HW_D3D_COUNT);
   for (filter = 0; filter < (unsigned)GPU_TEXTURE_FILTER_COUNT; filter++)
      for (texturing = 0; texturing < GPU_HW_D3D_NUM_TEXTURINGS; texturing++)
         for (dual = 0; dual < 2; dual++)
         {
            ID3D11PixelShader *shader = (ID3D11PixelShader*)retro_atomic_exchange_ptr(
                  &s_d3d11.batch_shaders[filter][texturing][dual], NULL);
            D3D11_RELEASE(shader);
         }
}

/* What stays the same whatever the settings */

static bool create_vertex_shaders(void)
{
   static const D3D11_INPUT_ELEMENT_DESC attributes[5] =
   {
      {
         "ATTR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(gpu_hw_vertex_t, x), D3D11_INPUT_PER_VERTEX_DATA, 0
      },
      {
         "ATTR", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(gpu_hw_vertex_t, r), D3D11_INPUT_PER_VERTEX_DATA, 0
      },
      {
         "ATTR", 2, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(gpu_hw_vertex_t, u), D3D11_INPUT_PER_VERTEX_DATA, 0
      },
      {
         "ATTR", 3, DXGI_FORMAT_R32_UINT, 0, offsetof(gpu_hw_vertex_t, texpage), D3D11_INPUT_PER_VERTEX_DATA, 0
      },
      {
         "ATTR", 4, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(gpu_hw_vertex_t, uv_limits), D3D11_INPUT_PER_VERTEX_DATA,
         0
      }
   };
   const d3d_shader_t *sources[4];
   ID3D11VertexShader **shaders[4];
   unsigned             i;

   sources[0] = &g_d3d_batch_vertex_shaders[0];
   sources[1] = &g_d3d_batch_vertex_shaders[1];
   sources[2] = &g_d3d_screen_vertex_shader;
   sources[3] = &g_d3d_screen_uv_vertex_shader;
   shaders[0] = &s_d3d11.batch_vertex_shaders[0];
   shaders[1] = &s_d3d11.batch_vertex_shaders[1];
   shaders[2] = &s_d3d11.screen_vertex_shader;
   shaders[3] = &s_d3d11.screen_uv_vertex_shader;
   for (i = 0; i < 4; i++)
      if (!d3d11_check(ID3D11Device_CreateVertexShader(g_d3d11.device, sources[i]->code, sources[i]->size, NULL,
                  shaders[i]), "CreateVertexShader"))
         return false;
   return d3d11_check(ID3D11Device_CreateInputLayout(g_d3d11.device, attributes, 5, sources[1]->code, sources[1]->size,
            &s_d3d11.input_layout), "CreateInputLayout");
}

static ID3D11SamplerState *create_sampler(D3D11_FILTER filter, D3D11_TEXTURE_ADDRESS_MODE address)
{
   ID3D11SamplerState *sampler = NULL;
   D3D11_SAMPLER_DESC  desc;

   memset(&desc, 0, sizeof(desc));
   desc.Filter         = filter;
   desc.AddressU       = address;
   desc.AddressV       = address;
   desc.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
   desc.MaxAnisotropy  = 1;
   desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
   desc.MaxLOD         = D3D11_FLOAT32_MAX;
   return d3d11_check(ID3D11Device_CreateSamplerState(g_d3d11.device, &desc, &sampler), "CreateSamplerState")
      ? sampler : NULL;
}

static bool create_states(void)
{
   static const D3D11_COMPARISON_FUNC depth_functions[GPU_HW_D3D_DEPTH_COUNT] =
   {
      D3D11_COMPARISON_ALWAYS, D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_LESS_EQUAL
   };
   D3D11_DEPTH_STENCIL_DESC        depth;
   D3D11_BLEND_DESC                blend;
   D3D11_RENDER_TARGET_BLEND_DESC *target = &blend.RenderTarget[0];
   unsigned                        i;

   memset(&depth, 0, sizeof(depth));
   depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
   depth.DepthFunc      = D3D11_COMPARISON_ALWAYS;
   if (!d3d11_check(ID3D11Device_CreateDepthStencilState(g_d3d11.device, &depth, &s_d3d11.no_depth_state),
            "CreateDepthStencilState"))
      return false;
   depth.DepthEnable    = TRUE;
   depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
   for (i = 0; i < GPU_HW_D3D_DEPTH_COUNT; i++)
   {
      depth.DepthFunc = depth_functions[i];
      if (!d3d11_check(ID3D11Device_CreateDepthStencilState(g_d3d11.device, &depth, &s_d3d11.depth_states[i]),
               "CreateDepthStencilState"))
         return false;
   }

   memset(&blend, 0, sizeof(blend));
   target->SrcBlend       = D3D11_BLEND_ONE;
   target->DestBlend      = D3D11_BLEND_SRC1_ALPHA;
   target->SrcBlendAlpha  = D3D11_BLEND_ONE;
   target->DestBlendAlpha = D3D11_BLEND_ZERO;
   target->BlendOp        = D3D11_BLEND_OP_ADD;
   target->BlendOpAlpha   = D3D11_BLEND_OP_ADD;
   if (!d3d11_check(ID3D11Device_CreateBlendState(g_d3d11.device, &blend, &s_d3d11.no_colors_state),
            "CreateBlendState"))
      return false;
   target->RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
   for (i = 0; i < GPU_HW_D3D_BLEND_COUNT; i++)
   {
      target->BlendEnable = (i != GPU_HW_D3D_BLEND_NONE);
      target->BlendOp     = (i == GPU_HW_D3D_BLEND_SUBTRACT) ? D3D11_BLEND_OP_REV_SUBTRACT : D3D11_BLEND_OP_ADD;
      if (!d3d11_check(ID3D11Device_CreateBlendState(g_d3d11.device, &blend, &s_d3d11.blend_states[i]),
               "CreateBlendState"))
         return false;
   }

   s_d3d11.point_sampler       = create_sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_WRAP);
   s_d3d11.linear_sampler      = create_sampler(D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, D3D11_TEXTURE_ADDRESS_WRAP);
   s_d3d11.trilinear_sampler   = create_sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP);
   s_d3d11.replacement_sampler = create_sampler(D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP);
   return s_d3d11.point_sampler && s_d3d11.linear_sampler && s_d3d11.trilinear_sampler && s_d3d11.replacement_sampler;
}

static bool create_buffers(void)
{
   D3D11_SHADER_RESOURCE_VIEW_DESC desc;

   memset(&desc, 0, sizeof(desc));
   desc.Format             = DXGI_FORMAT_R16_UINT;
   desc.ViewDimension      = D3D11_SRV_DIMENSION_BUFFER;
   desc.Buffer.NumElements = GPU_HW_UPLOAD_BUFFER_SIZE / (UINT)sizeof(uint16_t);
   return d3d11_stream_create(&s_d3d11.vertex_stream, GPU_HW_VERTEX_BUFFER_SIZE, D3D11_BIND_VERTEX_BUFFER)
      && d3d11_stream_create(&s_d3d11.upload_stream, GPU_HW_UPLOAD_BUFFER_SIZE, D3D11_BIND_SHADER_RESOURCE)
      && (s_d3d11.batch_uniforms = d3d11_uniforms_create(UNIFORM_BUFFER_SIZE)) != NULL
      && (s_d3d11.draw_uniforms = d3d11_uniforms_create(UNIFORM_BUFFER_SIZE)) != NULL
      && d3d11_check(ID3D11Device_CreateShaderResourceView(g_d3d11.device,
               (ID3D11Resource*)s_d3d11.upload_stream.buffer, &desc, &s_d3d11.upload_view),
            "CreateShaderResourceView");
}

/* Textures, and what else goes with the number of samples */

static bool create_raster_state(void)
{
   D3D11_RASTERIZER_DESC desc;

   memset(&desc, 0, sizeof(desc));
   desc.FillMode          = D3D11_FILL_SOLID;
   desc.CullMode          = D3D11_CULL_NONE;
   desc.ScissorEnable     = TRUE;
   desc.MultisampleEnable = (g_gpu_hw.multisamples > 1);
   D3D11_RELEASE(s_d3d11.raster_state);
   return d3d11_check(ID3D11Device_CreateRasterizerState(g_d3d11.device, &desc, &s_d3d11.raster_state),
         "CreateRasterizerState");
}

static void destroy_downsample_textures(void)
{
   unsigned i;
   for (i = 0; i < MAX_MIP_LEVELS; i++)
   {
      D3D11_RELEASE(s_d3d11.levels[i].srv);
      D3D11_RELEASE(s_d3d11.levels[i].rtv);
   }
   d3d11_texture_destroy(&s_d3d11.downsample);
   d3d11_texture_destroy(&s_d3d11.downsample_weight);
}

static bool create_downsample_level(unsigned index)
{
   ID3D11Resource                 *texture = D3D11_TEXTURE_RESOURCE(&s_d3d11.downsample);
   downsample_level_t             *level   = &s_d3d11.levels[index];
   D3D11_SHADER_RESOURCE_VIEW_DESC srv;
   D3D11_RENDER_TARGET_VIEW_DESC   rtv;

   memset(&srv, 0, sizeof(srv));
   memset(&rtv, 0, sizeof(rtv));
   srv.Format                    = COLOR_FORMAT;
   srv.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
   srv.Texture2D.MostDetailedMip = index;
   srv.Texture2D.MipLevels       = 1;
   rtv.Format                    = COLOR_FORMAT;
   rtv.ViewDimension             = D3D11_RTV_DIMENSION_TEXTURE2D;
   rtv.Texture2D.MipSlice        = index;
   return d3d11_check(ID3D11Device_CreateShaderResourceView(g_d3d11.device, texture, &srv, &level->srv),
            "CreateShaderResourceView")
      && d3d11_check(ID3D11Device_CreateRenderTargetView(g_d3d11.device, texture, &rtv, &level->rtv),
            "CreateRenderTargetView");
}

static bool create_downsample_textures(void)
{
   const UINT flags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
   uint32_t   levels, i;

   if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_DISABLED)
      return true;
   if (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_BOX)
      return d3d11_texture_create(&s_d3d11.downsample, VRAM_WIDTH, GPU_MAX_DISPLAY_HEIGHT, 1, 1, COLOR_FORMAT, flags,
            NULL, 0, false);

   levels = gpu_hw_adaptive_mip_levels();
   if (levels > MAX_MIP_LEVELS)
      levels = MAX_MIP_LEVELS;
   if (     !d3d11_texture_create(&s_d3d11.downsample, s_d3d11.vram.width, s_d3d11.vram.height, levels, 1,
               COLOR_FORMAT, flags, NULL, 0, false)
         || !d3d11_texture_create(&s_d3d11.downsample_weight, s_d3d11.vram.width >> (levels - 1u),
               s_d3d11.vram.height >> (levels - 1u), 1, 1, DXGI_FORMAT_R8_UNORM, flags, NULL, 0, false))
      return false;
   for (i = 0; i < levels; i++)
      if (!create_downsample_level(i))
         return false;
   return true;
}

static void destroy_framebuffer(void)
{
   destroy_downsample_textures();
   d3d11_texture_destroy(&s_d3d11.vram);
   d3d11_texture_destroy(&s_d3d11.vram_depth);
   d3d11_texture_destroy(&s_d3d11.vram_read);
   d3d11_texture_destroy(&s_d3d11.readback);
   d3d11_texture_destroy(&s_d3d11.display);
   D3D11_RELEASE(s_d3d11.readback_memory);
}

static void clear_display(void)
{
   static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   host_display_clear_texture(g_gpu.display);
   ID3D11DeviceContext_ClearRenderTargetView(g_d3d11.context, s_d3d11.display.rtv, black);
}

static bool create_readback_memory(void)
{
   D3D11_TEXTURE2D_DESC desc;

   memset(&desc, 0, sizeof(desc));
   desc.Width            = READBACK_WIDTH;
   desc.Height           = VRAM_HEIGHT;
   desc.MipLevels        = 1;
   desc.ArraySize        = 1;
   desc.Format           = COLOR_FORMAT;
   desc.SampleDesc.Count = 1;
   desc.Usage            = D3D11_USAGE_STAGING;
   desc.CPUAccessFlags   = D3D11_CPU_ACCESS_READ;
   return d3d11_check(ID3D11Device_CreateTexture2D(g_d3d11.device, &desc, NULL, &s_d3d11.readback_memory),
         "CreateTexture2D");
}

static bool create_framebuffer(void)
{
   const UINT     flags         = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
   const uint32_t scale         = g_gpu_hw.resolution_scale;
   const uint32_t samples       = g_gpu_hw.multisamples;
   const uint32_t width         = VRAM_WIDTH * scale;
   const uint32_t height        = VRAM_HEIGHT * scale;
   const uint32_t display_width = (g_gpu_hw.downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
      ? (uint32_t)VRAM_WIDTH : (uint32_t)GPU_MAX_DISPLAY_WIDTH;

   /* The old ones are to be gone before there are new ones, so nothing may have them bound. */
   ID3D11DeviceContext_ClearState(g_d3d11.context);
   destroy_framebuffer();
   if (     !d3d11_texture_create(&s_d3d11.vram, width, height, 1, samples, COLOR_FORMAT, flags, NULL, 0, false)
         || !d3d11_texture_create(&s_d3d11.vram_depth, width, height, 1, samples, DEPTH_FORMAT,
               D3D11_BIND_DEPTH_STENCIL, NULL, 0, false)
         || !d3d11_texture_create(&s_d3d11.vram_read, width, height, 1, 1, COLOR_FORMAT, D3D11_BIND_SHADER_RESOURCE,
               NULL, 0, false)
         || !d3d11_texture_create(&s_d3d11.readback, READBACK_WIDTH, VRAM_HEIGHT, 1, 1, COLOR_FORMAT,
               D3D11_BIND_RENDER_TARGET, NULL, 0, false)
         || !d3d11_texture_create(&s_d3d11.display, display_width * scale, GPU_MAX_DISPLAY_HEIGHT * scale, 1, 1,
               COLOR_FORMAT, flags, NULL, 0, false)
         || !create_readback_memory() || !create_downsample_textures())
      return false;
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

static void clear_depth(float depth)
{
   ID3D11DeviceContext_ClearDepthStencilView(g_d3d11.context, s_d3d11.vram_depth.dsv, D3D11_CLEAR_DEPTH, depth, 0);
   g_gpu_hw.last_depth_z = 1.0f;
}

static void clear_depth_buffer(void)
{
   clear_depth(1.0f);
}

static void reset(bool clear_vram)
{
   static const float black[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

   gpu_hw_reset(clear_vram);
   if (!clear_vram)
      return;
   ID3D11DeviceContext_ClearRenderTargetView(g_d3d11.context, s_d3d11.vram.rtv, black);
   clear_depth(g_gpu_hw.pgxp_depth_buffer ? 1.0f : 0.0f);
}

/* VRAM */

/* All of VRAM to or from a texture of the same kind */
static bool do_vram_texture(bool reading, host_display_texture_t **texture)
{
   const uint32_t   size    = HOST_SIZE(s_d3d11.vram.width, s_d3d11.vram.height);
   const uint32_t   samples = s_d3d11.vram.samples;
   d3d11_texture_t *copy;

   if (!*texture || (*texture)->size != size || (*texture)->samples != samples)
   {
      if (reading)
         return false;
      host_display_texture_destroy(*texture);
      if (!(*texture = host_display_texture_create(g_gpu.display, size, samples, NULL)))
         return false;
   }
   copy = (d3d11_texture_t*)(*texture)->handle;
   ID3D11DeviceContext_CopyResource(g_d3d11.context, D3D11_TEXTURE_RESOURCE(reading ? &s_d3d11.vram : copy),
         D3D11_TEXTURE_RESOURCE(reading ? copy : &s_d3d11.vram));
   return true;
}

static void copy_texture(d3d11_texture_t *to, uint32_t to_x, uint32_t to_y, d3d11_texture_t *from, uint32_t from_x,
      uint32_t from_y, uint32_t width, uint32_t height)
{
   D3D11_BOX box;

   box.left   = from_x;
   box.top    = from_y;
   box.front  = 0;
   box.right  = from_x + width;
   box.bottom = from_y + height;
   box.back   = 1;
   ID3D11DeviceContext_CopySubresourceRegion(g_d3d11.context, D3D11_TEXTURE_RESOURCE(to), 0, to_x, to_y, 0,
         D3D11_TEXTURE_RESOURCE(from), 0, &box);
}

static void update_vram_read_texture(void)
{
   const gpu_rect_t *dirty = &g_gpu_hw.dirty_rect;
   const uint32_t    scale = g_gpu_hw.resolution_scale;

   if (s_d3d11.vram.samples > 1)
      ID3D11DeviceContext_ResolveSubresource(g_d3d11.context, D3D11_TEXTURE_RESOURCE(&s_d3d11.vram_read), 0,
            D3D11_TEXTURE_RESOURCE(&s_d3d11.vram), 0, COLOR_FORMAT);
   else
      copy_texture(&s_d3d11.vram_read, dirty->left * scale, dirty->top * scale, &s_d3d11.vram, dirty->left * scale,
            dirty->top * scale, (dirty->right - dirty->left) * scale, (dirty->bottom - dirty->top) * scale);
}

static void update_depth_buffer_from_mask(void)
{
   ID3D11DeviceContext *context = g_d3d11.context;

   if (g_gpu_hw.pgxp_depth_buffer)
      return;
   ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, s_d3d11.vram_depth.dsv);
   ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &s_d3d11.vram.srv);
   d3d11_set_viewport_and_scissor(0, 0, s_d3d11.vram.width, s_d3d11.vram.height);
   draw_screen(GPU_HW_D3D_UPDATE_DEPTH, NULL, 0, s_d3d11.depth_states[GPU_HW_D3D_DEPTH_ALWAYS]);
   restore_batch_state();
}

static void read_vram(uint32_t position, uint32_t size)
{
   ID3D11DeviceContext     *context = g_d3d11.context;
   ID3D11Resource          *memory  = (ID3D11Resource*)s_d3d11.readback_memory;
   gpu_hw_read_uniforms_t   uniforms;
   gpu_rect_t               bounds;
   D3D11_BOX                box;
   D3D11_MAPPED_SUBRESOURCE map;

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
   ID3D11DeviceContext_OMSetRenderTargets(context, 1, &s_d3d11.readback.rtv, NULL);
   ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &s_d3d11.vram.srv);
   d3d11_set_viewport_and_scissor(0, 0, uniforms.width / 2u, uniforms.height);
   draw_screen(GPU_HW_D3D_READ, &uniforms, sizeof(uniforms), NULL);

   box.left   = 0;
   box.top    = 0;
   box.front  = 0;
   box.right  = uniforms.width / 2u;
   box.bottom = uniforms.height;
   box.back   = 1;
   ID3D11DeviceContext_CopySubresourceRegion(context, memory, 0, 0, 0, 0, D3D11_TEXTURE_RESOURCE(&s_d3d11.readback),
         0, &box);
   if (d3d11_check(ID3D11DeviceContext_Map(context, memory, 0, D3D11_MAP_READ, 0, &map), "Map"))
   {
      const uint8_t *from = (const uint8_t*)map.pData;
      uint16_t      *to   = &g_vram[bounds.top * VRAM_WIDTH + bounds.left];
      uint32_t       row;
      for (row = 0; row < uniforms.height; row++, from += map.RowPitch, to += VRAM_WIDTH)
         memcpy(to, from, uniforms.width * sizeof(uint16_t));
      ID3D11DeviceContext_Unmap(context, memory, 0);
   }
   restore_batch_state();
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
   d3d11_set_viewport((int32_t)x, (int32_t)y, width, height, max_depth);
   d3d11_set_scissor(x, y, width, height);
}

static void fill_vram(uint32_t position, uint32_t size, uint32_t color)
{
   gpu_hw_fill_uniforms_t uniforms;

   gpu_hw_begin_fill(position, size, color);
   gpu_hw_fill_uniforms(&uniforms, position, size, color);
   set_transfer_viewport(position, size, 1.0f);
   draw_screen(GPU_HW_D3D_FILL(GPU_HW_IS_WRAPPED(position, size), GPU_IS_INTERLACED_RENDERING_ENABLED()), &uniforms,
         sizeof(uniforms), s_d3d11.depth_states[GPU_HW_D3D_DEPTH_ALWAYS]);
   restore_batch_state();
}

static bool draw_replacement(const texture_replacement_t *replacement, uint32_t position, uint32_t size)
{
   static const float   whole[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
   ID3D11DeviceContext *context  = g_d3d11.context;
   const uint32_t       pitch    = replacement->width * (uint32_t)sizeof(uint32_t);
   d3d11_texture_t     *texture  = &s_d3d11.replacement;

   /* One that is larger would have something else next to the edges, where it is filtered. */
   if (texture->width != replacement->width || texture->height != replacement->height)
   {
      if (!d3d11_texture_create(texture, replacement->width, replacement->height, 1, 1, COLOR_FORMAT,
               D3D11_BIND_SHADER_RESOURCE, replacement->pixels, pitch, true))
         return false;
   }
   else if (!d3d11_texture_update(texture, replacement->pixels, pitch))
      return false;

   ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &texture->srv);
   ID3D11DeviceContext_PSSetSamplers(context, 0, 1, &s_d3d11.replacement_sampler);
   set_transfer_viewport(position, size, 1.0f);
   draw_screen(GPU_HW_D3D_REPLACEMENT, whole, sizeof(whole), NULL);
   restore_batch_state();
   g_gpu_hw.mask_depth_stale = true;
   return true;
}

static void update_vram(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask)
{
   const uint32_t               num_pixels = GPU_XY_W(size) * GPU_XY_H(size);
   const uint32_t               num_bytes  = num_pixels * (uint32_t)sizeof(uint16_t);
   const texture_replacement_t *replacement;
   gpu_hw_write_uniforms_t      uniforms;
   uint32_t                     space;
   uint8_t                     *to;

   gpu_hw_begin_write(position, size, data, set_mask, check_mask);
   if (!check_mask && !GPU_HW_IS_WRAPPED(position, size) &&
         (replacement = texture_replacements_find(data, num_pixels)) &&
         draw_replacement(replacement, position, size))
      return;

   if (!(to = d3d11_stream_map(&s_d3d11.upload_stream, num_bytes, sizeof(uint32_t), &space)))
      return;
   memcpy(to, data, num_bytes);
   gpu_hw_write_uniforms(&uniforms, position, size, s_d3d11.upload_stream.position / (uint32_t)sizeof(uint16_t),
         set_mask);
   d3d11_stream_unmap(&s_d3d11.upload_stream, num_bytes);
   ID3D11DeviceContext_PSSetShaderResources(g_d3d11.context, 0, 1, &s_d3d11.upload_view);
   set_transfer_viewport(position, size, 1.0f);
   draw_screen(GPU_HW_D3D_WRITE, &uniforms, sizeof(uniforms),
         s_d3d11.depth_states[GPU_HW_D3D_CHECKED_DEPTH(check_mask)]);
   restore_batch_state();
}

static void copy_vram(uint32_t source, uint32_t destination, uint32_t size)
{
   const uint32_t         scale = g_gpu_hw.resolution_scale;
   gpu_hw_copy_uniforms_t uniforms;

   if (!gpu_hw_begin_copy(source, destination, size, g_gpu_hw.multisamples > 1, true))
   {
      copy_texture(&s_d3d11.vram, GPU_XY_W(destination) * scale, GPU_XY_H(destination) * scale, &s_d3d11.vram_read,
            GPU_XY_W(source) * scale, GPU_XY_H(source) * scale, GPU_XY_W(size) * scale, GPU_XY_H(size) * scale);
      return;
   }

   gpu_hw_copy_uniforms(&uniforms, source, destination, size);
   /* What it sets the bit for is to get the depth of the bit, while the shader has the largest one for it. */
   set_transfer_viewport(destination, size,
         (uniforms.set_mask_bit && !g_gpu_hw.pgxp_depth_buffer) ? uniforms.depth_value : 1.0f);
   draw_screen(GPU_HW_D3D_COPY, &uniforms, sizeof(uniforms),
         s_d3d11.depth_states[GPU_HW_D3D_CHECKED_DEPTH(GPU_HW_IS_CHECKING_MASK())]);
   restore_batch_state();
}

/* Batches */

static void map_vertices(uint32_t count)
{
   uint32_t space = 0;
   g_gpu_hw.vertices     = (gpu_hw_vertex_t*)d3d11_stream_map(&s_d3d11.vertex_stream,
         count * (uint32_t)sizeof(gpu_hw_vertex_t), sizeof(gpu_hw_vertex_t), &space);
   g_gpu_hw.vertices_end = g_gpu_hw.vertices + space / sizeof(gpu_hw_vertex_t);
   g_gpu_hw.base_vertex  = s_d3d11.vertex_stream.position / (uint32_t)sizeof(gpu_hw_vertex_t);
}

static void unmap_vertices(uint32_t used)
{
   d3d11_stream_unmap(&s_d3d11.vertex_stream, used * (uint32_t)sizeof(gpu_hw_vertex_t));
}

static void upload_batch_uniforms(void)
{
   d3d11_uniforms_update(s_d3d11.batch_uniforms, &g_gpu_hw.uniforms, sizeof(g_gpu_hw.uniforms));
}

static void draw_batch(gpu_hw_render_mode_t mode, uint32_t base_vertex, uint32_t count)
{
   const gpu_hw_d3d_blend_t blend     = gpu_hw_d3d_blend(g_gpu_hw.texture_filter, mode,
         g_gpu_hw.batch.transparency_mode);
   const unsigned           texturing = gpu_hw_d3d_texturing(g_gpu_hw.batch.texture_mode);
   ID3D11PixelShader       *shader    = get_batch_shader(g_gpu_hw.texture_filter, texturing,
         blend != GPU_HW_D3D_BLEND_NONE);

   if (!shader)
      return;
   bind_state(s_d3d11.batch_vertex_shaders[texturing != GPU_HW_D3D_UNTEXTURED], shader, s_d3d11.blend_states[blend],
         s_d3d11.depth_states[GPU_HW_D3D_BATCH_DEPTH()]);
   ID3D11DeviceContext_Draw(g_d3d11.context, count, base_vertex);
}

/* The picture */

static void show_texture(d3d11_texture_t *texture, uint32_t left, uint32_t top, uint32_t width, uint32_t height)
{
   gpu_hw_set_display_texture(texture, texture->width, texture->height, (int32_t)left, (int32_t)top, (int32_t)width,
         (int32_t)height);
}

/* Starts one with nothing in it */
static void begin_target(ID3D11RenderTargetView *view)
{
   static const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
   ID3D11DeviceContext_ClearRenderTargetView(g_d3d11.context, view, none);
   ID3D11DeviceContext_OMSetRenderTargets(g_d3d11.context, 1, &view, NULL);
}

/* The average of each block of pixels */
static void show_box_downsampled(d3d11_texture_t *source, uint32_t left, uint32_t top, uint32_t width,
      uint32_t height)
{
   const uint32_t scale = g_gpu_hw.resolution_scale;

   left   /= scale;
   top    /= scale;
   width  /= scale;
   height /= scale;
   begin_target(s_d3d11.downsample.rtv);
   ID3D11DeviceContext_PSSetShaderResources(g_d3d11.context, 0, 1, &source->srv);
   d3d11_set_viewport_and_scissor(left, top, width, height);
   draw_screen(GPU_HW_D3D_DOWNSAMPLE_BOX, NULL, 0, NULL);
   show_texture(&s_d3d11.downsample, left, top, width, height);
}

/* From a level, or from the one before it, to one that is as large as the level */
static void draw_downsample_level(unsigned draw, ID3D11RenderTargetView *target, uint32_t level, uint32_t from_level,
      const uint32_t area[4])
{
   gpu_hw_smoothing_uniforms_t uniforms;

   gpu_hw_smoothing_uniforms(&uniforms, level, area[0], area[1], area[2], area[3], s_d3d11.downsample.width,
         s_d3d11.downsample.height);
   begin_target(target);
   ID3D11DeviceContext_PSSetShaderResources(g_d3d11.context, 0, 1, &s_d3d11.levels[from_level].srv);
   d3d11_set_viewport_and_scissor(area[0] >> level, area[1] >> level, area[2] >> level, area[3] >> level);
   draw_screen(draw, &uniforms, sizeof(uniforms), NULL);
}

/* Smaller and smaller, and then for each place the size that goes with how much there is to see */
static void show_adaptive_downsampled(d3d11_texture_t *source, uint32_t left, uint32_t top, uint32_t width,
      uint32_t height)
{
   ID3D11DeviceContext      *context = g_d3d11.context;
   const uint32_t            last    = s_d3d11.downsample.levels - 1u;
   ID3D11ShaderResourceView *views[2];
   ID3D11SamplerState       *samplers[2];
   uint32_t                  area[4];
   uint32_t                  level;

   area[0] = left;
   area[1] = top;
   area[2] = width;
   area[3] = height;
   copy_texture(&s_d3d11.downsample, left, top, source, left, top, width, height);
   for (level = 1; level <= last; level++)
      draw_downsample_level((level == 1) ? GPU_HW_D3D_DOWNSAMPLE_FIRST : GPU_HW_D3D_DOWNSAMPLE_NEXT,
            s_d3d11.levels[level].rtv, level, level - 1u, area);
   draw_downsample_level(GPU_HW_D3D_DOWNSAMPLE_BLUR, s_d3d11.downsample_weight.rtv, last, last, area);

   ID3D11DeviceContext_OMSetRenderTargets(context, 1, &s_d3d11.display.rtv, NULL);
   views[0]    = s_d3d11.downsample.srv;
   views[1]    = s_d3d11.downsample_weight.srv;
   samplers[0] = s_d3d11.trilinear_sampler;
   samplers[1] = s_d3d11.linear_sampler;
   ID3D11DeviceContext_PSSetShaderResources(context, 0, 2, views);
   ID3D11DeviceContext_PSSetSamplers(context, 0, 2, samplers);
   d3d11_set_viewport_and_scissor(left, top, width, height);
   draw_screen(GPU_HW_D3D_DOWNSAMPLE_COMPOSITE, NULL, 0, NULL);
   /* It is drawn to the next time. */
   views[1] = NULL;
   ID3D11DeviceContext_PSSetShaderResources(context, 1, 1, &views[1]);
   show_texture(&s_d3d11.display, left, top, width, height);
}

static void show(d3d11_texture_t *source, uint32_t left, uint32_t top, uint32_t width, uint32_t height)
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
         left + width <= s_d3d11.vram.width && top + height <= s_d3d11.vram.height)
   {
      show(&s_d3d11.vram, left, top, width, height);
      if (!GPU_HW_IS_DOWNSAMPLING())
         return;
   }
   else
   {
      gpu_hw_display_uniforms_t uniforms;

      uniforms.field_offset     = (interlaced != GPU_HW_INTERLACED_NONE) ? crtc->interlaced_field : 0;
      uniforms.vram_x           = GPU_DISPLAY_START_X() * scale;
      uniforms.vram_y           = top + uniforms.field_offset;
      uniforms.crop_left        = GPU_DISPLAY_CROP_LEFT() * scale;
      uniforms.resolution_scale = g_gpu_hw.resolution_scale;
      uniforms.pad              = 0;
      ID3D11DeviceContext_OMSetRenderTargets(g_d3d11.context, 1, &s_d3d11.display.rtv, NULL);
      ID3D11DeviceContext_PSSetShaderResources(g_d3d11.context, 0, 1, &s_d3d11.vram.srv);
      d3d11_set_viewport_and_scissor(0, 0, width, height);
      draw_screen(GPU_HW_D3D_DISPLAY(is_24bit, interlaced), &uniforms, sizeof(uniforms), NULL);
      show(&s_d3d11.display, 0, 0, width, height);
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

   /* With the textures and shaders from before, which are at the old scale. */
   if (changed & GPU_HW_CHANGED_FRAMEBUFFER)
   {
      restore_api_state();
      read_vram(0, whole);
   }
   if (changed & (GPU_HW_CHANGED_FRAMEBUFFER | GPU_HW_CHANGED_DOWNSAMPLING))
      host_display_clear_texture(g_gpu.display);

   if (changed & GPU_HW_CHANGED_FRAMEBUFFER)
   {
      if (!create_largest_framebuffer() || !create_raster_state())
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
      destroy_shaders();
   if ((changed & GPU_HW_CHANGED_SCALE) || g_gpu_hw.resolution_scale != scale)
      destroy_some_shaders(GPU_HW_D3D_DOWNSAMPLE_BOX, GPU_HW_D3D_COUNT - GPU_HW_D3D_DOWNSAMPLE_BOX);
   if (changed & GPU_HW_CHANGED_CHROMA)
      destroy_some_shaders(GPU_HW_D3D_DISPLAY(true, 0), GPU_HW_INTERLACED_COUNT);
   if (!compile_shaders())
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the shaders");

   if (changed & GPU_HW_CHANGED_FRAMEBUFFER)
   {
      restore_api_state();
      update_vram(0, whole, g_vram, false, false);
      update_depth_buffer_from_mask();
      update_display();
      reset_api_state();
   }
}

static void find_capabilities(void)
{
   uint32_t samples;

   g_gpu_hw.max_resolution_scale               = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION / VRAM_WIDTH;
   g_gpu_hw.supports_dual_source_blend         = true;
   g_gpu_hw.supports_per_sample_shading        =
      ID3D11Device_GetFeatureLevel(g_d3d11.device) >= D3D_FEATURE_LEVEL_10_1;
   g_gpu_hw.supports_adaptive_downsampling     = true;
   g_gpu_hw.supports_disable_color_perspective = true;
   g_gpu_hw.multisample_counts                 = 0;
   for (samples = 2; samples < (1u << D3D_NUM_SAMPLE_COUNTS); samples <<= 1)
   {
      UINT color = 0, depth = 0;
      if (     SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(g_d3d11.device, COLOR_FORMAT, samples, &color))
            && SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(g_d3d11.device, DEPTH_FORMAT, samples, &depth))
            && color > 0 && depth > 0)
         g_gpu_hw.multisample_counts |= samples;
   }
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
   memset(&s_d3d11, 0, sizeof(s_d3d11));
   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_D3D11)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "The display is not a Direct3D 11 one");
      return false;
   }
   find_capabilities();
   gpu_hw_initialize(&s_driver);
   if (!create_vertex_shaders() || !create_states() || !create_buffers() || !create_largest_framebuffer() ||
         !create_raster_state())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the framebuffer or the buffers");
      return false;
   }
   if (!compile_shaders())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to create the shaders");
      return false;
   }
   restore_api_state();
   update_depth_buffer_from_mask();
   return true;
}

static void destroy(void)
{
   unsigned i;

   gpu_hw_destroy();
   if (host_display_renderer(g_gpu.display) != GPU_RENDERER_HARDWARE_D3D11)
      return;

   ID3D11DeviceContext_ClearState(g_d3d11.context);
   destroy_shaders();
   destroy_framebuffer();
   d3d11_texture_destroy(&s_d3d11.replacement);
   D3D11_RELEASE(s_d3d11.upload_view);
   D3D11_RELEASE(s_d3d11.batch_uniforms);
   D3D11_RELEASE(s_d3d11.draw_uniforms);
   d3d11_stream_destroy(&s_d3d11.vertex_stream);
   d3d11_stream_destroy(&s_d3d11.upload_stream);
   for (i = 0; i < GPU_HW_D3D_DEPTH_COUNT; i++)
      D3D11_RELEASE(s_d3d11.depth_states[i]);
   for (i = 0; i < GPU_HW_D3D_BLEND_COUNT; i++)
      D3D11_RELEASE(s_d3d11.blend_states[i]);
   D3D11_RELEASE(s_d3d11.raster_state);
   D3D11_RELEASE(s_d3d11.no_depth_state);
   D3D11_RELEASE(s_d3d11.no_colors_state);
   D3D11_RELEASE(s_d3d11.point_sampler);
   D3D11_RELEASE(s_d3d11.linear_sampler);
   D3D11_RELEASE(s_d3d11.trilinear_sampler);
   D3D11_RELEASE(s_d3d11.replacement_sampler);
   D3D11_RELEASE(s_d3d11.input_layout);
   D3D11_RELEASE(s_d3d11.batch_vertex_shaders[0]);
   D3D11_RELEASE(s_d3d11.batch_vertex_shaders[1]);
   D3D11_RELEASE(s_d3d11.screen_vertex_shader);
   D3D11_RELEASE(s_d3d11.screen_uv_vertex_shader);
   memset(&s_d3d11, 0, sizeof(s_d3d11));
}

const gpu_renderer_t g_gpu_d3d11_renderer =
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

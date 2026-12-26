#include "pipeline.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/xxh3.h>
#include <file/file_path.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>

#include "common/log.h"

static const char s_channel[] = "D3D12";

static const GUID s_iid_device1 =
{
   0x77acce80, 0x638e, 0x4e65, { 0x88, 0x95, 0xc1, 0xf2, 0x33, 0x86, 0x86, 0x3e }
};
static const GUID s_iid_pipeline_library =
{
   0xc64226a8, 0x9201, 0x46af, { 0xb4, 0xcc, 0x53, 0xfb, 0x9f, 0xf7, 0x41, 0x4f }
};
static const GUID s_iid_pipeline_state =
{
   0x765a30f3, 0xf624, 0x4c6f, { 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45 }
};
static const GUID s_iid_root_signature =
{
   0xc54a6b66, 0x72df, 0x4ee8, { 0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14 }
};

/* Headers from MinGW can be without this one. */
#ifndef __ID3D12PipelineLibrary_INTERFACE_DEFINED__
#define __ID3D12PipelineLibrary_INTERFACE_DEFINED__
typedef struct ID3D12PipelineLibrary ID3D12PipelineLibrary;
typedef struct ID3D12PipelineLibraryVtbl
{
   HRESULT (STDMETHODCALLTYPE *QueryInterface)(ID3D12PipelineLibrary *library, REFIID iid, void **object);
   ULONG   (STDMETHODCALLTYPE *AddRef)(ID3D12PipelineLibrary *library);
   ULONG   (STDMETHODCALLTYPE *Release)(ID3D12PipelineLibrary *library);
   HRESULT (STDMETHODCALLTYPE *GetPrivateData)(ID3D12PipelineLibrary *library, REFGUID guid, UINT *size, void *data);
   HRESULT (STDMETHODCALLTYPE *SetPrivateData)(ID3D12PipelineLibrary *library, REFGUID guid, UINT size,
         const void *data);
   HRESULT (STDMETHODCALLTYPE *SetPrivateDataInterface)(ID3D12PipelineLibrary *library, REFGUID guid,
         const IUnknown *data);
   HRESULT (STDMETHODCALLTYPE *SetName)(ID3D12PipelineLibrary *library, LPCWSTR name);
   HRESULT (STDMETHODCALLTYPE *GetDevice)(ID3D12PipelineLibrary *library, REFIID iid, void **device);
   HRESULT (STDMETHODCALLTYPE *StorePipeline)(ID3D12PipelineLibrary *library, LPCWSTR name,
         ID3D12PipelineState *pipeline);
   HRESULT (STDMETHODCALLTYPE *LoadGraphicsPipeline)(ID3D12PipelineLibrary *library, LPCWSTR name,
         const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, REFIID iid, void **pipeline);
   HRESULT (STDMETHODCALLTYPE *LoadComputePipeline)(ID3D12PipelineLibrary *library, LPCWSTR name,
         const D3D12_COMPUTE_PIPELINE_STATE_DESC *desc, REFIID iid, void **pipeline);
   SIZE_T  (STDMETHODCALLTYPE *GetSerializedSize)(ID3D12PipelineLibrary *library);
   HRESULT (STDMETHODCALLTYPE *Serialize)(ID3D12PipelineLibrary *library, void *data, SIZE_T size);
} ID3D12PipelineLibraryVtbl;
struct ID3D12PipelineLibrary
{
   const ID3D12PipelineLibraryVtbl *lpVtbl;
};
#endif

/* Root signatures */

typedef HRESULT (WINAPI *serialize_root_signature_t)(const D3D12_ROOT_SIGNATURE_DESC *desc,
      D3D_ROOT_SIGNATURE_VERSION version, ID3DBlob **blob, ID3DBlob **error);

/* The one function of the library that is not a method of something: the frontend has loaded it, but might be able to
 * do without, so the core is not linked with it. */
static serialize_root_signature_t find_serialize(void)
{
#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
   HMODULE library = GetModuleHandleA("d3d12.dll");
   FARPROC address = library ? GetProcAddress(library, "D3D12SerializeRootSignature") : NULL;
   return (serialize_root_signature_t)(void (*)(void))address;
#else
   return D3D12SerializeRootSignature;
#endif
}

ID3D12RootSignature *d3d12_root_signature_create(uint32_t num_constants, const d3d12_sampler_t *samplers,
      uint32_t num_textures)
{
   const serialize_root_signature_t serialize = find_serialize();
   ID3D12RootSignature             *signature = NULL;
   ID3DBlob                        *blob      = NULL;
   ID3DBlob                        *error     = NULL;
   D3D12_ROOT_SIGNATURE_DESC        desc;
   D3D12_ROOT_PARAMETER             parameters[1u + D3D12_MAX_TEXTURES];
   D3D12_DESCRIPTOR_RANGE           ranges[D3D12_MAX_TEXTURES];
   D3D12_STATIC_SAMPLER_DESC        static_samplers[D3D12_MAX_TEXTURES];
   uint32_t                         i;

   if (!serialize)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "d3d12.dll is not loaded");
      return NULL;
   }
   memset(&desc, 0, sizeof(desc));
   memset(parameters, 0, sizeof(parameters));
   memset(ranges, 0, sizeof(ranges));
   memset(static_samplers, 0, sizeof(static_samplers));
   parameters[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   parameters[0].Constants.Num32BitValues = num_constants;
   parameters[0].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;
   for (i = 0; i < num_textures; i++)
   {
      D3D12_ROOT_PARAMETER *parameter = &parameters[D3D12_ROOT_TEXTURE(i)];

      ranges[i].RangeType                            = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
      ranges[i].NumDescriptors                       = 1;
      ranges[i].BaseShaderRegister                   = i;
      parameter->ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      parameter->DescriptorTable.NumDescriptorRanges = 1;
      parameter->DescriptorTable.pDescriptorRanges   = &ranges[i];
      parameter->ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
      static_samplers[i].Filter                      = samplers[i].filter;
      static_samplers[i].AddressU                    = samplers[i].address;
      static_samplers[i].AddressV                    = samplers[i].address;
      static_samplers[i].AddressW                    = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
      static_samplers[i].ComparisonFunc              = D3D12_COMPARISON_FUNC_NEVER;
      static_samplers[i].BorderColor                 = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
      static_samplers[i].MaxLOD                      = D3D12_FLOAT32_MAX;
      static_samplers[i].ShaderRegister              = i;
      static_samplers[i].ShaderVisibility            = D3D12_SHADER_VISIBILITY_PIXEL;
   }
   desc.NumParameters     = 1u + num_textures;
   desc.pParameters       = parameters;
   desc.NumStaticSamplers = num_textures;
   desc.pStaticSamplers   = static_samplers;
   desc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
   if (d3d12_check(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error), "D3D12SerializeRootSignature"))
      d3d12_check(ID3D12Device_CreateRootSignature(g_d3d12.device, 0, ID3D10Blob_GetBufferPointer(blob),
               ID3D10Blob_GetBufferSize(blob), &s_iid_root_signature, (void**)&signature), "CreateRootSignature");
   else if (error)
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, (const char*)ID3D10Blob_GetBufferPointer(error));
   D3D12_RELEASE(blob);
   D3D12_RELEASE(error);
   return signature;
}

/* Pipelines */

void d3d12_pipeline_init(D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, ID3D12RootSignature *signature,
      const d3d_shader_t *vertex_shader, const d3d_shader_t *pixel_shader, DXGI_FORMAT format)
{
   D3D12_RENDER_TARGET_BLEND_DESC *blend = &desc->BlendState.RenderTarget[0];

   memset(desc, 0, sizeof(*desc));
   desc->pRootSignature              = signature;
   desc->VS.pShaderBytecode          = vertex_shader->code;
   desc->VS.BytecodeLength           = vertex_shader->size;
   desc->PS.pShaderBytecode          = pixel_shader->code;
   desc->PS.BytecodeLength           = pixel_shader->size;
   blend->SrcBlend                   = D3D12_BLEND_ONE;
   blend->DestBlend                  = D3D12_BLEND_ZERO;
   blend->BlendOp                    = D3D12_BLEND_OP_ADD;
   blend->SrcBlendAlpha              = D3D12_BLEND_ONE;
   blend->DestBlendAlpha             = D3D12_BLEND_ZERO;
   blend->BlendOpAlpha               = D3D12_BLEND_OP_ADD;
   blend->RenderTargetWriteMask      = D3D12_COLOR_WRITE_ENABLE_ALL;
   desc->SampleMask                  = 0xFFFFFFFFu;
   desc->RasterizerState.FillMode    = D3D12_FILL_MODE_SOLID;
   desc->RasterizerState.CullMode    = D3D12_CULL_MODE_NONE;
   desc->DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
   desc->PrimitiveTopologyType       = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   desc->NumRenderTargets            = (format != DXGI_FORMAT_UNKNOWN);
   desc->RTVFormats[0]               = format;
   desc->SampleDesc.Count            = 1;
}

void d3d12_pipeline_depth(D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, DXGI_FORMAT format,
      D3D12_COMPARISON_FUNC function)
{
   desc->DSVFormat                        = format;
   desc->DepthStencilState.DepthEnable    = TRUE;
   desc->DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
   desc->DepthStencilState.DepthFunc      = function;
}

void d3d12_pipeline_blend(D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, D3D12_BLEND source, D3D12_BLEND destination,
      bool subtract)
{
   D3D12_RENDER_TARGET_BLEND_DESC *blend = &desc->BlendState.RenderTarget[0];
   blend->BlendEnable = TRUE;
   blend->SrcBlend    = source;
   blend->DestBlend   = destination;
   blend->BlendOp     = subtract ? D3D12_BLEND_OP_REV_SUBTRACT : D3D12_BLEND_OP_ADD;
}

/* The cache */

static struct
{
   ID3D12PipelineLibrary *library; /* NULL if there is none */
   void                  *data;    /* what it was made from, which it goes on using */
   slock_t               *lock;    /* the same pipeline cannot be loaded by two at a time */
   retro_atomic_int_t     changed;
   char                   path[4096];
} s_cache;

#define PIPELINE_NAME_LENGTH 32u

/* What the driver makes of it depends on this, and where the parts are does not matter. */
static void hash_pipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, WCHAR name[PIPELINE_NAME_LENGTH + 1u])
{
   static const char digits[] = "0123456789abcdef";
   xxh3_state_t      state;
   uint64_t          hash[2];
   unsigned          i;

   xxh3_reset(&state, 0);
   xxh3_update(&state, desc->VS.pShaderBytecode, desc->VS.BytecodeLength);
   xxh3_update(&state, desc->PS.pShaderBytecode, desc->PS.BytecodeLength);
   xxh3_update(&state, &desc->BlendState, sizeof(desc->BlendState));
   xxh3_update(&state, &desc->SampleMask, sizeof(desc->SampleMask));
   xxh3_update(&state, &desc->RasterizerState, sizeof(desc->RasterizerState));
   xxh3_update(&state, &desc->DepthStencilState, sizeof(desc->DepthStencilState));
   for (i = 0; i < desc->InputLayout.NumElements; i++)
   {
      const D3D12_INPUT_ELEMENT_DESC *element = &desc->InputLayout.pInputElementDescs[i];
      xxh3_update(&state, element->SemanticName, strlen(element->SemanticName));
      xxh3_update(&state, &element->SemanticIndex, sizeof(element->SemanticIndex));
      xxh3_update(&state, &element->Format, sizeof(element->Format));
      xxh3_update(&state, &element->InputSlot, sizeof(element->InputSlot));
      xxh3_update(&state, &element->AlignedByteOffset, sizeof(element->AlignedByteOffset));
      xxh3_update(&state, &element->InputSlotClass, sizeof(element->InputSlotClass));
      xxh3_update(&state, &element->InstanceDataStepRate, sizeof(element->InstanceDataStepRate));
   }
   xxh3_update(&state, &desc->IBStripCutValue, sizeof(desc->IBStripCutValue));
   xxh3_update(&state, &desc->PrimitiveTopologyType, sizeof(desc->PrimitiveTopologyType));
   xxh3_update(&state, &desc->NumRenderTargets, sizeof(desc->NumRenderTargets));
   xxh3_update(&state, desc->RTVFormats, sizeof(desc->RTVFormats));
   xxh3_update(&state, &desc->DSVFormat, sizeof(desc->DSVFormat));
   xxh3_update(&state, &desc->SampleDesc, sizeof(desc->SampleDesc));
   xxh3_update(&state, &desc->Flags, sizeof(desc->Flags));
   xxh3_digest128(&state, &hash[1], &hash[0]);
   for (i = 0; i < PIPELINE_NAME_LENGTH; i++)
      name[i] = (WCHAR)digits[(hash[i / 16u] >> (60u - 4u * (i % 16u))) & 15u];
   name[PIPELINE_NAME_LENGTH] = 0;
}

ID3D12PipelineState *d3d12_pipeline_create(const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc)
{
   ID3D12PipelineLibrary *library  = s_cache.library;
   ID3D12PipelineState   *pipeline = NULL;
   WCHAR                  name[PIPELINE_NAME_LENGTH + 1u];

   if (library)
   {
      HRESULT result;
      hash_pipeline(desc, name);
      slock_lock(s_cache.lock);
      result = library->lpVtbl->LoadGraphicsPipeline(library, name, desc, &s_iid_pipeline_state, (void**)&pipeline);
      slock_unlock(s_cache.lock);
      if (SUCCEEDED(result))
         return pipeline;
   }
   if (!d3d12_check(ID3D12Device_CreateGraphicsPipelineState(g_d3d12.device, desc, &s_iid_pipeline_state,
               (void**)&pipeline), "CreateGraphicsPipelineState"))
      return NULL;
   if (library)
   {
      /* It fails if the other thread has just stored the same. */
      slock_lock(s_cache.lock);
      if (SUCCEEDED(library->lpVtbl->StorePipeline(library, name, pipeline)))
         retro_atomic_store_release_int(&s_cache.changed, 1);
      slock_unlock(s_cache.lock);
   }
   return pipeline;
}

static bool create_library(ID3D12Device1 *device, const void *data, size_t size)
{
   return SUCCEEDED(ID3D12Device1_CreatePipelineLibrary(device, data, size, &s_iid_pipeline_library,
            (void**)&s_cache.library));
}

void d3d12_pipeline_cache_open(const char *directory)
{
   /* From when shaders were compiled at run time */
   static const char *const old_names[6] =
   {
      "d3d_shaders_sm50.idx",     "d3d_shaders_sm50.bin",   "d3d12_pipelines_sm50.idx",
      "d3d12_pipelines_sm50.bin", "d3d12_shaders_sm50.idx", "d3d12_shaders_sm50.bin"
   };
   ID3D12Device1 *device = NULL;
   int64_t        size   = 0;
   unsigned       i;

   memset(&s_cache, 0, sizeof(s_cache));
   if (!directory[0])
      return;
   for (i = 0; i < 6; i++)
   {
      strlcpy(s_cache.path, directory, sizeof(s_cache.path));
      strlcat(s_cache.path, old_names[i], sizeof(s_cache.path));
      if (path_is_valid(s_cache.path))
         filestream_delete(s_cache.path);
   }

   /* This came with the Anniversary Update of Windows 10. */
   if (FAILED(ID3D12Device_QueryInterface(g_d3d12.device, &s_iid_device1, (void**)&device)))
      return;
   strlcpy(s_cache.path, directory, sizeof(s_cache.path));
   strlcat(s_cache.path, "d3d12_pipeline_library_sm50.bin", sizeof(s_cache.path));
   if (     path_is_valid(s_cache.path) && filestream_read_file(s_cache.path, &s_cache.data, &size)
         && !create_library(device, s_cache.data, (size_t)size))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "'%s' is from another driver or damaged", s_cache.path);
      free(s_cache.data);
      s_cache.data = NULL;
   }
   if (!s_cache.library && !create_library(device, NULL, 0))
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING, "The driver has no cache for pipelines");
   ID3D12Device1_Release(device);
   if (s_cache.library && !(s_cache.lock = slock_new()))
      D3D12_RELEASE(s_cache.library);
}

void d3d12_pipeline_cache_close(void)
{
   ID3D12PipelineLibrary *library = s_cache.library;

   if (library && retro_atomic_load_acquire_int(&s_cache.changed))
   {
      const SIZE_T size = library->lpVtbl->GetSerializedSize(library);
      void        *data = size ? malloc(size) : NULL;
      if (data && (FAILED(library->lpVtbl->Serialize(library, data, size)) ||
               !filestream_write_file_atomic(s_cache.path, data, (int64_t)size)))
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to write '%s'", s_cache.path);
      free(data);
   }
   D3D12_RELEASE(library);
   if (s_cache.lock)
      slock_free(s_cache.lock);
   free(s_cache.data);
   memset(&s_cache, 0, sizeof(s_cache));
}

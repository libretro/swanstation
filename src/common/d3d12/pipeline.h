#ifndef SWANSTATION_D3D12_PIPELINE_H
#define SWANSTATION_D3D12_PIPELINE_H

#include "common/d3d_common/embedded_shaders.h"
#include "context.h"

RETRO_BEGIN_DECLS

/* Root signatures: the uniforms come first, in the command list itself, and
 * then each texture, with a sampler that never changes. */

typedef struct d3d12_sampler
{
   D3D12_FILTER               filter;
   D3D12_TEXTURE_ADDRESS_MODE address;
} d3d12_sampler_t;

#define D3D12_ROOT_UNIFORMS       0u
#define D3D12_ROOT_TEXTURE(index) (1u + (index))
#define D3D12_MAX_TEXTURES        2u

/* num_constants: how much room there is for uniforms, in 32 bits each. NULL if there cannot be one. */
ID3D12RootSignature *d3d12_root_signature_create(uint32_t num_constants, const d3d12_sampler_t *samplers,
      uint32_t num_textures);

/* Triangles, which all go to one colour target of the format, or to none if it is unknown, without blending or
 * depth. What is to be different is changed in it after. */
void d3d12_pipeline_init(D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, ID3D12RootSignature *signature,
      const d3d_shader_t *vertex_shader, const d3d_shader_t *pixel_shader, DXGI_FORMAT format);
/* Depths that pass are written. */
void d3d12_pipeline_depth(D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, DXGI_FORMAT format,
      D3D12_COMPARISON_FUNC function);
/* For the colours; the alpha is that of what is drawn. */
void d3d12_pipeline_blend(D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, D3D12_BLEND source, D3D12_BLEND destination,
      bool subtract);
/* From the cache if it is there. NULL if there cannot be one. Any thread can do this. */
ID3D12PipelineState *d3d12_pipeline_create(const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc);

/* The cache is a file in the directory; without a name of one, or if the driver has none of it, there is none. */
void d3d12_pipeline_cache_open(const char *directory);
void d3d12_pipeline_cache_close(void);

RETRO_END_DECLS

#endif

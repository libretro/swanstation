#ifndef SWANSTATION_D3D12_TEXTURE_H
#define SWANSTATION_D3D12_TEXTURE_H

#include "context.h"

RETRO_BEGIN_DECLS

/* What a texture is for besides being copied */
#define D3D12_TEXTURE_SAMPLED      (1u << 0)
#define D3D12_TEXTURE_COLOR_TARGET (1u << 1) /* starts out as one */
#define D3D12_TEXTURE_DEPTH_TARGET (1u << 2) /* the same */
#define D3D12_TEXTURE_OPAQUE       (1u << 3) /* it is cleared to black, others to nothing */

typedef struct d3d12_texture
{
   ID3D12Resource       *resource; /* NULL for none */
   d3d12_descriptor_t    srv;
   d3d12_descriptor_t    target;   /* a colour or a depth one */
   uint32_t              width;
   uint32_t              height;
   uint32_t              levels;
   uint32_t              samples;
   uint32_t              usage;
   DXGI_FORMAT           format;
   D3D12_RESOURCE_STATES state;
} d3d12_texture_t;

/* In place of what there was, only if it works. */
bool d3d12_texture_create(d3d12_texture_t *texture, uint32_t width, uint32_t height, uint32_t levels,
      uint32_t samples, DXGI_FORMAT format, uint32_t usage);
/* None is fine. in_use: what was recorded has something to do with it still. */
void d3d12_texture_destroy(d3d12_texture_t *texture, bool in_use);

void d3d12_texture_transition(d3d12_texture_t *texture, D3D12_RESOURCE_STATES state);
/* A view of levels of it, or of one to draw to */
void d3d12_texture_view(const d3d12_texture_t *texture, uint32_t first_level, uint32_t levels,
      const d3d12_descriptor_t *descriptor);
void d3d12_texture_target_view(const d3d12_texture_t *texture, uint32_t level, const d3d12_descriptor_t *descriptor);

/* Between the first levels. Both have the state for it. */
void d3d12_texture_copy(const d3d12_texture_t *from, uint32_t from_x, uint32_t from_y, const d3d12_texture_t *to,
      uint32_t to_x, uint32_t to_y, uint32_t width, uint32_t height);
/* How far apart lines are in a buffer that goes to a texture or comes from one */
#define D3D12_BUFFER_PITCH(width, pixel_size) (((width) * (pixel_size) + 255u) & ~255u)
#define D3D12_BUFFER_ALIGNMENT                512u /* and where they can start */
/* The top left part, which leaves the texture ready to be copied to or from */
void d3d12_texture_upload(d3d12_texture_t *texture, ID3D12Resource *buffer, uint32_t offset, uint32_t width,
      uint32_t height, uint32_t pitch);
void d3d12_texture_download(d3d12_texture_t *texture, ID3D12Resource *buffer, uint32_t width, uint32_t height,
      uint32_t pitch);

RETRO_END_DECLS

#endif

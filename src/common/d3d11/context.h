#ifndef SWANSTATION_D3D11_CONTEXT_H
#define SWANSTATION_D3D11_CONTEXT_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#ifndef COBJMACROS
#define COBJMACROS
#endif
#include "common/windows_headers.h"
#include <d3d11.h>

RETRO_BEGIN_DECLS

/* The frontend's device and its context, with a reference to each */
typedef struct d3d11_context
{
   ID3D11Device        *device; /* NULL without one */
   ID3D11DeviceContext *context;
} d3d11_context_t;

extern d3d11_context_t g_d3d11;

/* Whether it worked; says so in the log if not. */
#define d3d11_check(result, what) (SUCCEEDED(result) || (d3d11_log_failure(result, what), false))
void d3d11_log_failure(HRESULT result, const char *what);

/* NULL is fine, and what it is after. */
#define D3D11_RELEASE(object) \
   do \
   { \
      if (object) \
         IUnknown_Release((IUnknown*)(object)); \
      (object) = NULL; \
   } while (0)

/* With the views its bind flags ask for */
typedef struct d3d11_texture
{
   ID3D11Texture2D          *texture; /* NULL for none */
   ID3D11ShaderResourceView *srv;
   ID3D11RenderTargetView   *rtv;
   ID3D11DepthStencilView   *dsv;
   uint32_t                  width;
   uint32_t                  height;
   uint32_t                  levels;
   uint32_t                  samples;
   DXGI_FORMAT               format;
} d3d11_texture_t;

#define D3D11_TEXTURE_RESOURCE(object) ((ID3D11Resource*)(object)->texture)

/* In place of what there was, only if it works. pixels, without gaps, can be NULL. A dynamic one is for the CPU to
 * write to with d3d11_texture_update() or by mapping it. */
bool d3d11_texture_create(d3d11_texture_t *texture, uint32_t width, uint32_t height, uint32_t levels,
      uint32_t samples, DXGI_FORMAT format, UINT bind_flags, const void *pixels, uint32_t pitch, bool dynamic);
void d3d11_texture_destroy(d3d11_texture_t *texture);
/* All of a dynamic one */
bool d3d11_texture_update(d3d11_texture_t *texture, const void *pixels, uint32_t pitch);

/* Data that is written once and used by what is drawn next, going around in a buffer */
typedef struct d3d11_stream
{
   ID3D11Buffer *buffer;
   uint8_t      *spare; /* once mapping failed, as it does when the device is lost */
   uint32_t      size;
   uint32_t      position;
   bool          no_overwrite; /* whether it can be mapped while the GPU uses other parts of it */
} d3d11_stream_t;

bool d3d11_stream_create(d3d11_stream_t *stream, uint32_t size, UINT bind_flags);
void d3d11_stream_destroy(d3d11_stream_t *stream);
/* Room for at least size bytes, at position, which is then a multiple of alignment. NULL if there is none. */
uint8_t *d3d11_stream_map(d3d11_stream_t *stream, uint32_t size, uint32_t alignment, uint32_t *space);
void d3d11_stream_unmap(d3d11_stream_t *stream, uint32_t used);

/* A buffer for uniforms, which are replaced as a whole */
ID3D11Buffer *d3d11_uniforms_create(uint32_t size);
void d3d11_uniforms_update(ID3D11Buffer *buffer, const void *data, uint32_t size);

void d3d11_set_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
void d3d11_set_viewport(int32_t x, int32_t y, uint32_t width, uint32_t height, float max_depth);
void d3d11_set_viewport_and_scissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height);

RETRO_END_DECLS

#endif

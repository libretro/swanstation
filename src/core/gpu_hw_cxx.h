#pragma once
#include "common/rectangle.h"
#include "gpu_backend.h"
#include "gpu_hw.h"
#include "host_display.h"
#include "texture_replacements.h"
#include <memory>

/* What the hardware renderers that are still classes use to get at gpu_hw.h.
 * It goes away with the last of them. */

static inline Common::Rectangle<uint32_t> ToRectangle(const gpu_rect_t& rect)
{
  return Common::Rectangle<uint32_t>(rect.left, rect.top, rect.right, rect.bottom);
}

static inline Common::Rectangle<uint32_t> GetVRAMTransferBounds(uint32_t position, uint32_t size)
{
  gpu_rect_t bounds;
  gpu_hw_transfer_bounds(&bounds, position, size);
  return ToRectangle(bounds);
}

static inline Common::Rectangle<uint32_t> GetVRAMReadBounds(uint32_t position, uint32_t size)
{
  gpu_rect_t bounds;
  gpu_hw_read_bounds(&bounds, position, size);
  return ToRectangle(bounds);
}

static inline gpu_hw_fill_uniforms_t GetFillUniforms(uint32_t position, uint32_t size, uint32_t color)
{
  gpu_hw_fill_uniforms_t uniforms;
  gpu_hw_fill_uniforms(&uniforms, position, size, color);
  return uniforms;
}

static inline gpu_hw_write_uniforms_t GetWriteUniforms(uint32_t position, uint32_t size, uint32_t buffer_offset,
                                                       bool set_mask)
{
  gpu_hw_write_uniforms_t uniforms;
  gpu_hw_write_uniforms(&uniforms, position, size, buffer_offset, set_mask);
  return uniforms;
}

static inline gpu_hw_copy_uniforms_t GetCopyUniforms(uint32_t source, uint32_t destination, uint32_t size)
{
  gpu_hw_copy_uniforms_t uniforms;
  gpu_hw_copy_uniforms(&uniforms, source, destination, size);
  return uniforms;
}

static inline gpu_hw_smoothing_uniforms_t GetSmoothingUniforms(uint32_t level, uint32_t left, uint32_t top,
                                                               uint32_t width, uint32_t height, uint32_t texture_width,
                                                               uint32_t texture_height)
{
  gpu_hw_smoothing_uniforms_t uniforms;
  gpu_hw_smoothing_uniforms(&uniforms, level, left, top, width, height, texture_width, texture_height);
  return uniforms;
}

/* Whether *texture can hold all of VRAM, or can be made anew to. */
static inline bool PrepareVRAMTexture(host_display_texture_t** texture, uint32_t width, uint32_t height,
                                      uint32_t samples, bool make)
{
  const uint32_t size = HOST_SIZE(width, height);
  if (*texture && (*texture)->size == size && (*texture)->samples == samples)
    return true;
  if (!make)
    return false;
  host_display_texture_destroy(*texture);
  *texture = host_display_texture_create(g_gpu.display, size, samples, nullptr);
  return *texture != nullptr;
}

/* The table of a display class that has the functions of host_display.h as methods, and textures of its own. */
#define DEFINE_HARDWARE_DISPLAY(Class, Texture, table, renderer)                                                       \
  const host_display_driver_t table = {                                                                                \
    renderer,                                                                                                          \
    [](retro_hw_render_callback* callback, const char* shader_cache) -> host_display_t* {                              \
      std::unique_ptr<Class> display = std::make_unique<Class>();                                                      \
      if (display->Create(shader_cache))                                                                               \
        return display.release();                                                                                      \
      display->Destroy();                                                                                              \
      return nullptr;                                                                                                  \
    },                                                                                                                 \
    [](host_display_t* display) {                                                                                      \
      static_cast<Class*>(display)->Destroy();                                                                         \
      delete static_cast<Class*>(display);                                                                             \
    },                                                                                                                 \
    [](host_display_t* display) { static_cast<Class*>(display)->DestroyResources(); },                                 \
    [](host_display_t* display, retro_hw_render_callback* callback) {                                                  \
      return static_cast<Class*>(display)->Resume();                                                                   \
    },                                                                                                                 \
    [](host_display_t* display) { static_cast<Class*>(display)->Render(); },                                           \
    [](host_display_t* display, uint32_t size, uint32_t samples, const uint32_t* pixels) {                             \
      return static_cast<Class*>(display)->CreateTexture(size, samples, pixels);                                       \
    },                                                                                                                 \
    [](host_display_texture_t* texture) { delete static_cast<Texture*>(texture); },                                    \
    [](const host_display_t* display, host_pixel_format_t format) {                                                    \
      return static_cast<const Class*>(display)->SupportsDisplayPixelFormat(format);                                   \
    },                                                                                                                 \
    [](host_display_t* display, host_pixel_format_t format, uint32_t size, void** pixels, uint32_t* pitch) {           \
      return static_cast<Class*>(display)->BeginSetDisplayPixels(format, HOST_SIZE_WIDTH(size),                        \
                                                                 HOST_SIZE_HEIGHT(size), pixels, pitch);               \
    },                                                                                                                 \
    [](host_display_t* display) { static_cast<Class*>(display)->EndSetDisplayPixels(); }}

/* The table of a class that has the functions of gpu.h and gpu_hw.h as methods. There is one object of it at a
 * time, from initialize to destroy. */
#define DEFINE_HARDWARE_RENDERER(Class, table, do_vram_texture)                                                        \
  static std::unique_ptr<Class> s_renderer;                                                                            \
  static const gpu_hw_driver_t s_driver = {                                                                            \
    []() { s_renderer->UpdateVRAMReadTexture(); },                                                                     \
    []() { s_renderer->UpdateDepthBufferFromMaskBit(); },                                                              \
    []() { s_renderer->ClearDepthBuffer(); },                                                                          \
    []() { s_renderer->SetScissorFromDrawingArea(); },                                                                 \
    [](uint32_t count) { s_renderer->MapBatchVertexPointer(count); },                                                  \
    [](uint32_t used) { s_renderer->UnmapBatchVertexPointer(used); },                                                  \
    []() { s_renderer->UploadUniformBuffer(&g_gpu_hw.uniforms, sizeof(g_gpu_hw.uniforms)); },                          \
    [](gpu_hw_render_mode_t mode, uint32_t base_vertex, uint32_t count) {                                              \
      s_renderer->DrawBatchVertices(mode, base_vertex, count);                                                         \
    }};                                                                                                                \
  const gpu_renderer_t table = {                                                                                       \
    []() {                                                                                                             \
      s_renderer = std::make_unique<Class>();                                                                          \
      return s_renderer->Initialize(&s_driver);                                                                        \
    },                                                                                                                 \
    []() {                                                                                                             \
      gpu_hw_destroy();                                                                                                \
      s_renderer.reset();                                                                                              \
    },                                                                                                                 \
    [](bool clear_vram) { s_renderer->Reset(clear_vram); },                                                            \
    []() { s_renderer->UpdateSettings(); },                                                                            \
    do_vram_texture,                                                                                                   \
    gpu_hw_state_loaded,                                                                                               \
    []() { s_renderer->ResetGraphicsAPIState(); },                                                                     \
    []() { s_renderer->RestoreGraphicsAPIState(); },                                                                   \
    [](uint32_t position, uint32_t size) { s_renderer->ReadVRAM(position, size); },                                    \
    [](uint32_t position, uint32_t size, uint32_t color) { s_renderer->FillVRAM(position, size, color); },             \
    [](uint32_t position, uint32_t size, const void* data, bool set_mask, bool check_mask) {                           \
      s_renderer->UpdateVRAM(position, size, data, set_mask, check_mask);                                              \
    },                                                                                                                 \
    [](uint32_t source, uint32_t destination, uint32_t size) { s_renderer->CopyVRAM(source, destination, size); },     \
    gpu_hw_draw,                                                                                                       \
    gpu_hw_flush,                                                                                                      \
    []() { s_renderer->ClearDisplay(); },                                                                              \
    []() { s_renderer->UpdateDisplay(); }}

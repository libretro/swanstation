#include "libretro_host_display.h"
#include "common/align.h"
#include "common/log.h"
#include "core/c_bridge.h"
#include "core/gpu_hw_opengl.h"
#include "core/gpu_hw_vulkan.h"
#include "core/host_interface.h"
#include "core/resources.h"
#include <array>
#include <cstring>
#include <libretro.h>
#include <tuple>

#ifdef WIN32
#include "core/gpu_hw_d3d11.h"
#ifdef USE_D3D12
#include "core/gpu_hw_d3d12.h"
#endif
#endif

#ifdef __SWITCH__
#include "core/gpu_hw_deko3d.h"
#endif

#ifdef HAVE_METAL
#include "core/gpu_metal.h"
#include "core/settings.h"
#endif

Log_SetChannel(HostDisplay);

static retro_pixel_format GetRetroPixelFormat(HostDisplayPixelFormat format)
{
  switch (format)
  {
    case HostDisplayPixelFormat::BGRA8:
      return RETRO_PIXEL_FORMAT_XRGB8888;

    case HostDisplayPixelFormat::RGB565:
      return RETRO_PIXEL_FORMAT_RGB565;

    case HostDisplayPixelFormat::RGBA5551:
      return RETRO_PIXEL_FORMAT_0RGB1555;

    default:
      break;
  }
  return RETRO_PIXEL_FORMAT_UNKNOWN;
}

LibretroHostDisplay::LibretroHostDisplay()
{
  retro_pixel_format pf = RETRO_PIXEL_FORMAT_RGB565;
  if (g_retro_environment_callback(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &pf))
    m_current_pixel_format = pf;
}

LibretroHostDisplay::~LibretroHostDisplay() = default;

bool LibretroHostDisplay::CheckPixelFormat(retro_pixel_format new_format)
{
  if (new_format == RETRO_PIXEL_FORMAT_UNKNOWN || m_current_pixel_format == new_format)
    return true;

  if (!g_retro_environment_callback(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &new_format))
    return false;

  if (!host_update_system_av_info(false))
    return false;

  m_current_pixel_format = new_format;
  return true;
}

HostDisplay::RenderAPI LibretroHostDisplay::GetRenderAPI() const
{
  return RenderAPI::None;
}

void* LibretroHostDisplay::GetRenderDevice() const
{
  return nullptr;
}

void* LibretroHostDisplay::GetRenderContext() const
{
  return nullptr;
}

bool LibretroHostDisplay::CreateRenderDevice(const WindowInfo& wi, std::string_view adapter_name, bool debug_device,
                                             bool threaded_presentation)
{
  m_window_info = wi;
  return true;
}

bool LibretroHostDisplay::InitializeRenderDevice(std::string_view shader_cache_directory, bool debug_device,
                                                 bool threaded_presentation)
{
  return true;
}

void LibretroHostDisplay::DestroyRenderDevice()
{
  ClearSoftwareCursor();
}

bool LibretroHostDisplay::CreateResources()
{
  return true;
}

void LibretroHostDisplay::DestroyResources() {}

bool LibretroHostDisplay::ChangeRenderWindow(const WindowInfo& wi)
{
  m_window_info = wi;
  return true;
}

void LibretroHostDisplay::ResizeRenderWindow(int32_t new_window_width, int32_t new_window_height)
{
  m_window_info.surface_width = new_window_width;
  m_window_info.surface_height = new_window_height;
}

std::unique_ptr<HostDisplayTexture> LibretroHostDisplay::CreateTexture(uint32_t width, uint32_t height, uint32_t layers, uint32_t levels,
                                                                       uint32_t samples, HostDisplayPixelFormat format,
                                                                       const void* data, uint32_t data_stride,
                                                                       bool dynamic)
{
  return nullptr;
}

bool LibretroHostDisplay::SupportsDisplayPixelFormat(HostDisplayPixelFormat format) const
{
  // For when we can change the pixel format.
  // return (GetRetroPixelFormat(format) != RETRO_PIXEL_FORMAT_UNKNOWN);
  return (GetRetroPixelFormat(format) == m_current_pixel_format);
}

/* Blacks out what is around the picture of width x height at left, top. */
static void ClearBorders(uint8_t* pixels, uint32_t pitch, uint32_t pixel_size, uint32_t full_width, uint32_t full_height,
                         uint32_t left, uint32_t top, uint32_t width, uint32_t height)
{
  const uint32_t row_size = full_width * pixel_size;
  const uint32_t left_size = left * pixel_size;
  const uint32_t right_offset = (left + width) * pixel_size;
  uint32_t y;

  for (y = 0; y < full_height; y++, pixels += pitch)
  {
    if (y < top || y >= top + height)
    {
      std::memset(pixels, 0, row_size);
      continue;
    }
    if (left_size)
      std::memset(pixels, 0, left_size);
    if (right_offset < row_size)
      std::memset(pixels + right_offset, 0, row_size - right_offset);
  }
}

bool LibretroHostDisplay::BeginSetDisplayPixels(HostDisplayPixelFormat format, uint32_t width, uint32_t height, void** out_buffer,
                                                uint32_t* out_pitch)
{
  const retro_pixel_format retro_pf = GetRetroPixelFormat(format);
  if (!CheckPixelFormat(retro_pf))
    return false;

  const uint32_t full_width = (static_cast<uint32_t>(m_display_active_left) + static_cast<uint32_t>(m_display_width - m_display_active_left - m_display_active_width) + width);
  const uint32_t full_height = (static_cast<uint32_t>(m_display_active_top) + static_cast<uint32_t>(m_display_height - m_display_active_top - m_display_active_height) + height);
  m_software_fb.data = nullptr;
  m_software_fb.width = full_width;
  m_software_fb.height = full_height;
  m_software_fb.pitch = 0;
  m_software_fb.format = RETRO_PIXEL_FORMAT_UNKNOWN;
  m_software_fb.access_flags = RETRO_MEMORY_ACCESS_WRITE;
  m_software_fb.memory_flags = 0;
  const uint32_t pixel_size = GetDisplayPixelFormatSize(format);

  if (g_retro_environment_callback(RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER, &m_software_fb) &&
      m_software_fb.format == retro_pf)
  {
    const uint32_t active_left = static_cast<uint32_t>(m_display_active_left);
    const uint32_t active_top = static_cast<uint32_t>(m_display_active_top);
    const uint32_t pitch = static_cast<uint32_t>(m_software_fb.pitch);
    ClearBorders(static_cast<uint8_t*>(m_software_fb.data), pitch, pixel_size, full_width, full_height, active_left,
                 active_top, width, height);

    m_frame_buffer_pitch = m_software_fb.pitch;
    SetDisplayTexture(m_software_fb.data, format, m_software_fb.width, m_software_fb.height, 0, 0, m_software_fb.width,
                      m_software_fb.height);
    *out_buffer = reinterpret_cast<uint8_t*>(m_software_fb.data) + (active_left * pixel_size) + (active_top * pitch);
    *out_pitch = static_cast<uint32_t>(m_software_fb.pitch);
    return true;
  }

  const uint32_t pitch = Common::AlignUpPow2(full_width * GetDisplayPixelFormatSize(format), 4);
  const uint32_t required_size = full_height * pitch;
  if (m_frame_buffer.size() != (required_size / 4))
  {
    m_frame_buffer.clear();
    m_frame_buffer.resize(required_size / 4);
  }

  ClearBorders(reinterpret_cast<uint8_t*>(m_frame_buffer.data()), pitch, pixel_size, full_width, full_height,
               static_cast<uint32_t>(m_display_active_left), static_cast<uint32_t>(m_display_active_top), width, height);

  m_frame_buffer_pitch = pitch;
  SetDisplayTexture(m_frame_buffer.data(), format, full_width, full_height, 0, 0, full_width, full_height);
  *out_buffer = reinterpret_cast<uint8_t*>(m_frame_buffer.data()) + (static_cast<uint32_t>(m_display_active_top) * pitch) + (static_cast<uint32_t>(m_display_active_left) * pixel_size);
  *out_pitch = pitch;
  return true;
}

void LibretroHostDisplay::EndSetDisplayPixels()
{
  // noop
}

bool LibretroHostDisplay::Render()
{
  if (HasDisplayTexture())
  {
    // When the frontend has cleared RETRO_AV_ENABLE_VIDEO for this frame
    // (single-instance runahead skip frame, fast-forward, etc.), suppress
    // the refresh callback. The HW renderers' GPU state has already been
    // produced and remains intact for the next live frame; the SW
    // renderer's framebuffer pointer (m_software_fb.data) is owned by
    // the frontend and we still need to clear our handle below so the
    // next frame's SetDisplayTexture replaces it cleanly.
    if (!g_retro_skip_video_this_frame)
      g_retro_video_refresh_callback(m_display_texture_handle, m_display_texture_view_width,
                                     m_display_texture_view_height, m_frame_buffer_pitch);

    if (m_display_texture_handle == m_software_fb.data)
      ClearDisplayTexture();
  }
  else if (!g_retro_skip_video_this_frame)
    g_retro_video_refresh_callback(nullptr, 0, 0, 0);

  return true;
}

#ifdef HAVE_METAL
/* The glue between the display and the Metal renderer in gpu_metal.c. */
class LibretroMetalHostDisplayTexture final : public HostDisplayTexture
{
public:
  LibretroMetalHostDisplayTexture(mtl_context_t* ctx, mtl_texture_t* texture, uint32_t width, uint32_t height,
                                  uint32_t samples)
    : m_ctx(ctx), m_texture(texture), m_width(width), m_height(height), m_samples(samples)
  {
  }
  ~LibretroMetalHostDisplayTexture() override { mtl_texture_destroy(m_ctx, m_texture); }

  void* GetHandle() const override { return m_texture; }
  uint32_t GetWidth() const override { return m_width; }
  uint32_t GetHeight() const override { return m_height; }
  uint32_t GetSamples() const override { return m_samples; }

private:
  mtl_context_t* m_ctx;
  mtl_texture_t* m_texture;
  uint32_t m_width;
  uint32_t m_height;
  uint32_t m_samples;
};

class LibretroMetalHostDisplay final : public HostDisplay
{
public:
  static bool RequestHardwareRendererContext(retro_hw_render_callback* cb);

  RenderAPI GetRenderAPI() const override { return RenderAPI::Metal; }
  void* GetRenderDevice() const override { return m_ctx; }
  void* GetRenderContext() const override { return nullptr; }

  bool CreateRenderDevice(const WindowInfo& wi, std::string_view adapter_name, bool debug_device,
                          bool threaded_presentation) override;
  bool InitializeRenderDevice(std::string_view shader_cache_directory, bool debug_device,
                              bool threaded_presentation) override
  {
    return true;
  }
  void DestroyRenderDevice() override;

  void ResizeRenderWindow(int32_t new_window_width, int32_t new_window_height) override
  {
    m_window_info.surface_width = static_cast<uint32_t>(new_window_width);
    m_window_info.surface_height = static_cast<uint32_t>(new_window_height);
  }
  // What the context was made with stays valid until the frontend destroys it.
  bool ChangeRenderWindow(const WindowInfo& new_wi) override
  {
    m_window_info = new_wi;
    return true;
  }
  // Everything the display needs lives and dies with the context.
  bool CreateResources() override { return true; }
  void DestroyResources() override {}

  std::unique_ptr<HostDisplayTexture> CreateTexture(uint32_t width, uint32_t height, uint32_t layers, uint32_t levels,
                                                    uint32_t samples, HostDisplayPixelFormat format, const void* data,
                                                    uint32_t data_stride, bool dynamic = false) override;

  // The software renderer draws here when Metal refuses the hardware one.
  bool SupportsDisplayPixelFormat(HostDisplayPixelFormat format) const override
  {
    return format == HostDisplayPixelFormat::RGBA8;
  }
  bool BeginSetDisplayPixels(HostDisplayPixelFormat format, uint32_t width, uint32_t height, void** out_buffer,
                             uint32_t* out_pitch) override;
  void EndSetDisplayPixels() override { mtl_context_end_pixels(m_ctx); }

  bool Render() override;

private:
  mtl_context_t* m_ctx = nullptr;
};

bool LibretroMetalHostDisplay::RequestHardwareRendererContext(retro_hw_render_callback* cb)
{
  cb->cache_context = false;
  cb->bottom_left_origin = false;
  cb->context_type = RETRO_HW_CONTEXT_METAL;
  return g_retro_environment_callback(RETRO_ENVIRONMENT_SET_HW_RENDER, cb);
}

bool LibretroMetalHostDisplay::CreateRenderDevice(const WindowInfo& wi, std::string_view adapter_name,
                                                  bool debug_device, bool threaded_presentation)
{
  retro_hw_render_interface* ri = nullptr;
  if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &ri) || !ri)
  {
    Log_ErrorPrint("Failed to get HW render interface");
    return false;
  }
  if (ri->interface_type != RETRO_HW_RENDER_INTERFACE_METAL ||
      ri->interface_version < RETRO_HW_RENDER_INTERFACE_METAL_VERSION)
  {
    Log_ErrorPrintf("Unexpected HW interface - type %u version %u", static_cast<unsigned>(ri->interface_type),
                    static_cast<unsigned>(ri->interface_version));
    return false;
  }

  m_ctx = mtl_context_create(reinterpret_cast<const retro_hw_render_interface_metal*>(ri));
  if (!m_ctx)
  {
    Log_ErrorPrint("No Metal device, or no memory for its buffers");
    return false;
  }

  m_window_info = wi;
  return true;
}

void LibretroMetalHostDisplay::DestroyRenderDevice()
{
  ClearSoftwareCursor();
  mtl_context_destroy(m_ctx);
  m_ctx = nullptr;
}

std::unique_ptr<HostDisplayTexture> LibretroMetalHostDisplay::CreateTexture(uint32_t width, uint32_t height,
                                                                            uint32_t layers, uint32_t levels,
                                                                            uint32_t samples,
                                                                            HostDisplayPixelFormat format,
                                                                            const void* data, uint32_t data_stride,
                                                                            bool dynamic /* = false */)
{
  if (format != HostDisplayPixelFormat::RGBA8 || layers != 1 || levels != 1 || dynamic || width == 0 || height == 0 ||
      width > 0xFFFFu || height > 0xFFFFu)
  {
    return {};
  }

  mtl_texture_t* texture = mtl_texture_create(m_ctx, MTL_PAIR(width, height), samples, data, data_stride);
  if (!texture)
    return {};

  return std::make_unique<LibretroMetalHostDisplayTexture>(m_ctx, texture, width, height, samples);
}

bool LibretroMetalHostDisplay::BeginSetDisplayPixels(HostDisplayPixelFormat format, uint32_t width, uint32_t height,
                                                     void** out_buffer, uint32_t* out_pitch)
{
  if (format != HostDisplayPixelFormat::RGBA8 || width == 0 || height == 0)
    return false;

  // The picture with what is around it on the console's display
  const uint32_t left = static_cast<uint32_t>(m_display_active_left);
  const uint32_t top = static_cast<uint32_t>(m_display_active_top);
  const uint32_t full_width =
    left + static_cast<uint32_t>(m_display_width - m_display_active_left - m_display_active_width) + width;
  const uint32_t full_height =
    top + static_cast<uint32_t>(m_display_height - m_display_active_top - m_display_active_height) + height;
  uint8_t* pixels = static_cast<uint8_t*>(mtl_context_begin_pixels(m_ctx, MTL_PAIR(full_width, full_height), out_pitch));
  if (!pixels)
    return false;

  ClearBorders(pixels, *out_pitch, sizeof(uint32_t), full_width, full_height, left, top, width, height);
  SetDisplayTexture(m_ctx, format, full_width, full_height, 0, 0, full_width, full_height);
  *out_buffer = pixels + top * *out_pitch + left * sizeof(uint32_t);
  return true;
}

bool LibretroMetalHostDisplay::Render()
{
  const mtl_texture_t* cursor = nullptr;
  int32_t cursor_x = 0;
  int32_t cursor_y = 0;
  uint32_t cursor_dims = 0;

  // The lightgun position was cached at controller-update time; input is not polled from here.
  if (HasDisplayTexture() && g_settings.controller_show_crosshair && HasSoftwareCursor() && !IsLightgunOffscreen())
  {
    const int32_t frame_width = m_display_texture_width;
    const int32_t frame_height = m_display_texture_height;
    const int32_t pos_x = ((static_cast<int32_t>(GetLightgunRawX()) + 0x7FFF) * frame_width) / 0xFFFF;
    const int32_t pos_y = ((static_cast<int32_t>(GetLightgunRawY()) + 0x7FFF) * frame_height) / 0xFFFF;
    const int32_t extents_x =
      static_cast<int32_t>(static_cast<float>(m_cursor_texture->GetWidth()) * (static_cast<float>(frame_width) / 2400.0f));
    const int32_t extents_y =
      static_cast<int32_t>(static_cast<float>(m_cursor_texture->GetHeight()) * (static_cast<float>(frame_height) / 1920.0f));
    if ((pos_x > 0 || pos_y > 0) && extents_x > 0 && extents_y > 0)
    {
      cursor = static_cast<const mtl_texture_t*>(m_cursor_texture->GetHandle());
      cursor_x = pos_x - extents_x;
      cursor_y = pos_y - extents_y;
      cursor_dims = MTL_PAIR(extents_x * 2, extents_y * 2);
    }
  }

  // Without a new frame the frontend shows the last one again.
  const uint32_t dims = mtl_context_present(m_ctx, HasDisplayTexture(), cursor, cursor_x, cursor_y, cursor_dims);
  if (dims == 0)
    g_retro_video_refresh_callback(nullptr, 0, 0, 0);
  else
    g_retro_video_refresh_callback(RETRO_HW_FRAME_BUFFER_VALID, MTL_PAIR_A(dims), MTL_PAIR_B(dims), 0);
  return true;
}
#endif

/* The host holds displays as a type of its own. */
static HostDisplay* ToDisplay(host_display_t* display)
{
  return reinterpret_cast<HostDisplay*>(display);
}

static const HostDisplay* ToDisplay(const host_display_t* display)
{
  return reinterpret_cast<const HostDisplay*>(display);
}

static WindowInfo MakeWindowInfo(retro_hw_render_callback* callback, uint32_t size)
{
  WindowInfo wi;
  wi.display_connection = callback;
  wi.surface_width = HOST_SIZE_WIDTH(size);
  wi.surface_height = HOST_SIZE_HEIGHT(size);
  return wi;
}

host_display_t* host_display_create_software(uint32_t size)
{
  HostDisplay* display = new LibretroHostDisplay();
  display->CreateRenderDevice(MakeWindowInfo(nullptr, size), {}, false, false);
  display->InitializeRenderDevice({}, false, false);
  return reinterpret_cast<host_display_t*>(display);
}

bool host_display_request_context(GPURenderer renderer, retro_hw_render_callback* callback, bool prefer_gles)
{
  switch (renderer)
  {
#ifdef WIN32
    case GPU_RENDERER_HARDWARE_D3D11:
      return LibretroD3D11HostDisplay::RequestHardwareRendererContext(callback);
#ifdef USE_D3D12
    case GPU_RENDERER_HARDWARE_D3D12:
      return LibretroD3D12HostDisplay::RequestHardwareRendererContext(callback);
#endif
#endif

#ifdef __SWITCH__
    case GPU_RENDERER_HARDWARE_DEKO3D:
      return LibretroDeko3DHostDisplay::RequestHardwareRendererContext(callback);
#endif

#ifdef HAVE_METAL
    case GPU_RENDERER_HARDWARE_METAL:
      return LibretroMetalHostDisplay::RequestHardwareRendererContext(callback);
#endif

    case GPU_RENDERER_HARDWARE_VULKAN:
      return LibretroVulkanHostDisplay::RequestHardwareRendererContext(callback);

    case GPU_RENDERER_HARDWARE_OPENGL:
      return LibretroOpenGLHostDisplay::RequestHardwareRendererContext(callback, prefer_gles);

    default:
      Log_ErrorPrintf("Unhandled renderer %s", settings_renderer_name(renderer));
      return false;
  }
}

host_display_t* host_display_create_hardware(GPURenderer renderer, retro_hw_render_callback* callback, uint32_t size,
                                             const char* shader_cache)
{
  HostDisplay* display;
  switch (renderer)
  {
#ifdef WIN32
    case GPU_RENDERER_HARDWARE_D3D11:
      display = new LibretroD3D11HostDisplay();
      break;
#ifdef USE_D3D12
    case GPU_RENDERER_HARDWARE_D3D12:
      display = new LibretroD3D12HostDisplay();
      break;
#endif
#endif

#ifdef __SWITCH__
    case GPU_RENDERER_HARDWARE_DEKO3D:
      display = new LibretroDeko3DHostDisplay();
      break;
#endif

#ifdef HAVE_METAL
    case GPU_RENDERER_HARDWARE_METAL:
      display = new LibretroMetalHostDisplay();
      break;
#endif

    case GPU_RENDERER_HARDWARE_VULKAN:
      display = new LibretroVulkanHostDisplay();
      break;

    case GPU_RENDERER_HARDWARE_OPENGL:
      display = new LibretroOpenGLHostDisplay();
      break;

    default:
      Log_ErrorPrintf("Unhandled renderer %s", settings_renderer_name(renderer));
      return nullptr;
  }

  if (!display->CreateRenderDevice(MakeWindowInfo(callback, size), {}, false, false) ||
      !display->InitializeRenderDevice(shader_cache, false, false))
  {
    delete display;
    return nullptr;
  }
  return reinterpret_cast<host_display_t*>(display);
}

void host_display_destroy(host_display_t* display)
{
  if (!display)
    return;
  ToDisplay(display)->DestroyRenderDevice();
  delete ToDisplay(display);
}

void host_display_suspend(host_display_t* display)
{
  ToDisplay(display)->DestroyResources();
}

bool host_display_resume(host_display_t* display, retro_hw_render_callback* callback, uint32_t size)
{
  return ToDisplay(display)->ChangeRenderWindow(MakeWindowInfo(callback, size)) &&
         ToDisplay(display)->CreateResources();
}

GPURenderer host_display_renderer(const host_display_t* display)
{
  switch (ToDisplay(display)->GetRenderAPI())
  {
    case HostDisplay::RenderAPI::OpenGL:
    case HostDisplay::RenderAPI::OpenGLES:
      return GPU_RENDERER_HARDWARE_OPENGL;

    case HostDisplay::RenderAPI::Vulkan:
      return GPU_RENDERER_HARDWARE_VULKAN;

#ifdef __SWITCH__
    case HostDisplay::RenderAPI::Deko3D:
      return GPU_RENDERER_HARDWARE_DEKO3D;
#endif

#ifdef HAVE_METAL
    case HostDisplay::RenderAPI::Metal:
      return GPU_RENDERER_HARDWARE_METAL;
#endif

#ifdef WIN32
    case HostDisplay::RenderAPI::D3D11:
      return GPU_RENDERER_HARDWARE_D3D11;
#ifdef USE_D3D12
    case HostDisplay::RenderAPI::D3D12:
      return GPU_RENDERER_HARDWARE_D3D12;
#endif
#endif

    default:
      return GPU_RENDERER_SOFTWARE;
  }
}

void host_display_resize(host_display_t* display, uint32_t size)
{
  ToDisplay(display)->ResizeRenderWindow(HOST_SIZE_WIDTH(size), HOST_SIZE_HEIGHT(size));
}

void host_display_render(host_display_t* display)
{
  ToDisplay(display)->Render();
}

uint32_t host_display_size(const host_display_t* display)
{
  return HOST_SIZE(ToDisplay(display)->GetDisplayWidth(), ToDisplay(display)->GetDisplayHeight());
}

float host_display_aspect_ratio(const host_display_t* display)
{
  return ToDisplay(display)->GetDisplayAspectRatio();
}

void host_display_set_parameters(host_display_t* display, uint32_t size, uint32_t active_start, uint32_t active_size,
                                 float aspect_ratio)
{
  ToDisplay(display)->SetDisplayParameters(HOST_SIZE_WIDTH(size), HOST_SIZE_HEIGHT(size), HOST_SIZE_WIDTH(active_start),
                                           HOST_SIZE_HEIGHT(active_start), HOST_SIZE_WIDTH(active_size),
                                           HOST_SIZE_HEIGHT(active_size), aspect_ratio);
}

void host_display_clear_texture(host_display_t* display)
{
  ToDisplay(display)->ClearDisplayTexture();
}

/* The formats are the same, in the same order. */
static_assert(static_cast<int>(HostDisplayPixelFormat::RGBA5551) == HOST_PIXEL_FORMAT_RGBA5551 &&
              static_cast<int>(HostDisplayPixelFormat::RGBA8) == HOST_PIXEL_FORMAT_RGBA8, "Formats differ");

bool host_display_supports_format(const host_display_t* display, host_pixel_format_t format)
{
  return ToDisplay(display)->SupportsDisplayPixelFormat(static_cast<HostDisplayPixelFormat>(format));
}

bool host_display_begin_pixels(host_display_t* display, host_pixel_format_t format, uint32_t size, void** pixels,
                               uint32_t* pitch)
{
  return ToDisplay(display)->BeginSetDisplayPixels(static_cast<HostDisplayPixelFormat>(format), HOST_SIZE_WIDTH(size),
                                                   HOST_SIZE_HEIGHT(size), pixels, pitch);
}

void host_display_end_pixels(host_display_t* display)
{
  ToDisplay(display)->EndSetDisplayPixels();
}

void host_display_set_pixels(host_display_t* display, host_pixel_format_t format, uint32_t size, const void* pixels,
                             uint32_t pitch)
{
  ToDisplay(display)->SetDisplayPixels(static_cast<HostDisplayPixelFormat>(format), HOST_SIZE_WIDTH(size),
                                       HOST_SIZE_HEIGHT(size), pixels, pitch);
}

void host_display_window_to_picture(const host_display_t* display, int32_t window_x, int32_t window_y, float* x,
                                    float* y)
{
  std::tie(*x, *y) = ToDisplay(display)->ConvertWindowCoordinatesToDisplayCoordinates(
    window_x, window_y, ToDisplay(display)->GetWindowWidth(), ToDisplay(display)->GetWindowHeight(), 0);
}

void host_display_show_crosshair(host_display_t* display, bool show)
{
  if (show)
    ToDisplay(display)->SetSoftwareCursor(g_crosshair_image, CROSSHAIR_IMAGE_WIDTH, CROSSHAIR_IMAGE_HEIGHT,
                                          CROSSHAIR_IMAGE_WIDTH * sizeof(uint32_t), 1.0f);
  else
    ToDisplay(display)->ClearSoftwareCursor();
}

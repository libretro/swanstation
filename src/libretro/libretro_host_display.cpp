#include "libretro_host_display.h"
#include "common/align.h"
#include "core/host_interface.h"
#include <array>
#include <cstring>
#include <libretro.h>
#include <tuple>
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

  if (!g_host_interface_storage.UpdateSystemAVInfo(false))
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

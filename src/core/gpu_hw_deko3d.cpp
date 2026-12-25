#include "gpu_hw_deko3d.h"
#include "common/log.h"
#include "common/state_wrapper.h"
#include "host_interface.h"
#include "settings.h"
#include "system.h"
Log_SetChannel(GPU_HW_Deko3D);

class LibretroDeko3DHostDisplayTexture final : public HostDisplayTexture
{
public:
  LibretroDeko3DHostDisplayTexture(dk3d_context_t* ctx, dk3d_texture_t* texture, uint32_t width, uint32_t height)
    : m_ctx(ctx), m_texture(texture), m_width(width), m_height(height)
  {
  }
  ~LibretroDeko3DHostDisplayTexture() override { dk3d_texture_destroy(m_ctx, m_texture); }

  void* GetHandle() const override { return m_texture; }
  uint32_t GetWidth() const override { return m_width; }
  uint32_t GetHeight() const override { return m_height; }
  uint32_t GetSamples() const override { return 1; }

private:
  dk3d_context_t* m_ctx;
  dk3d_texture_t* m_texture;
  uint32_t m_width;
  uint32_t m_height;
};

LibretroDeko3DHostDisplay::LibretroDeko3DHostDisplay() = default;

LibretroDeko3DHostDisplay::~LibretroDeko3DHostDisplay() = default;

HostDisplay::RenderAPI LibretroDeko3DHostDisplay::GetRenderAPI() const
{
  return HostDisplay::RenderAPI::Deko3D;
}

void* LibretroDeko3DHostDisplay::GetRenderDevice() const
{
  return m_ctx;
}

void* LibretroDeko3DHostDisplay::GetRenderContext() const
{
  return nullptr;
}

bool LibretroDeko3DHostDisplay::RequestHardwareRendererContext(retro_hw_render_callback* cb)
{
  if (!dk3d_library_present())
  {
    Log_ErrorPrint("The frontend has no deko3d for its cores");
    return false;
  }

  cb->cache_context = false;
  cb->bottom_left_origin = false;
  cb->context_type = RETRO_HW_CONTEXT_DEKO3D;
  return g_retro_environment_callback(RETRO_ENVIRONMENT_SET_HW_RENDER, cb);
}

bool LibretroDeko3DHostDisplay::CreateRenderDevice(const WindowInfo& wi, std::string_view adapter_name,
                                                   bool debug_device, bool threaded_presentation)
{
  retro_hw_render_interface* ri = nullptr;
  if (!g_retro_environment_callback(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &ri) || !ri)
  {
    Log_ErrorPrint("Failed to get HW render interface");
    return false;
  }
  if (ri->interface_type != RETRO_HW_RENDER_INTERFACE_DEKO3D ||
      ri->interface_version != RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION)
  {
    Log_ErrorPrintf("Unexpected HW interface - type %u version %u", static_cast<unsigned>(ri->interface_type),
                    static_cast<unsigned>(ri->interface_version));
    return false;
  }

  m_ctx = dk3d_context_create(reinterpret_cast<const retro_hw_render_interface_deko3d*>(ri));
  if (!m_ctx)
  {
    Log_ErrorPrint("Failed to create the deko3d queue, command memory or shaders");
    return false;
  }

  m_window_info = wi;
  return true;
}

bool LibretroDeko3DHostDisplay::InitializeRenderDevice(std::string_view shader_cache_directory, bool debug_device,
                                                       bool threaded_presentation)
{
  return true;
}

void LibretroDeko3DHostDisplay::DestroyRenderDevice()
{
  if (!m_ctx)
    return;

  ClearSoftwareCursor();
  dk3d_context_destroy(m_ctx);
  m_ctx = nullptr;
}

void LibretroDeko3DHostDisplay::ResizeRenderWindow(int32_t new_window_width, int32_t new_window_height)
{
  m_window_info.surface_width = static_cast<uint32_t>(new_window_width);
  m_window_info.surface_height = static_cast<uint32_t>(new_window_height);
}

bool LibretroDeko3DHostDisplay::ChangeRenderWindow(const WindowInfo& new_wi)
{
  // The interface the context was made with stays valid until the frontend destroys the context.
  m_window_info = new_wi;
  return true;
}

bool LibretroDeko3DHostDisplay::CreateResources()
{
  // Everything the display needs lives and dies with the context.
  return true;
}

void LibretroDeko3DHostDisplay::DestroyResources() {}

std::unique_ptr<HostDisplayTexture> LibretroDeko3DHostDisplay::CreateTexture(uint32_t width, uint32_t height, uint32_t layers,
                                                                             uint32_t levels, uint32_t samples,
                                                                             HostDisplayPixelFormat format,
                                                                             const void* data, uint32_t data_stride,
                                                                             bool dynamic /* = false */)
{
  if (format != HostDisplayPixelFormat::RGBA8 || layers != 1 || levels != 1 || samples != 1 || dynamic || width == 0 ||
      height == 0 || width > 0xFFFFu || height > 0xFFFFu)
  {
    return {};
  }

  dk3d_texture_t* texture = dk3d_texture_create(m_ctx, DK3D_PAIR(width, height), data, data_stride);
  if (!texture)
    return {};

  return std::make_unique<LibretroDeko3DHostDisplayTexture>(m_ctx, texture, width, height);
}

// Display pixels come from the software renderer, which runs on LibretroHostDisplay.
bool LibretroDeko3DHostDisplay::SupportsDisplayPixelFormat(HostDisplayPixelFormat format) const
{
  return false;
}

bool LibretroDeko3DHostDisplay::BeginSetDisplayPixels(HostDisplayPixelFormat format, uint32_t width, uint32_t height,
                                                      void** out_buffer, uint32_t* out_pitch)
{
  return false;
}

void LibretroDeko3DHostDisplay::EndSetDisplayPixels() {}

bool LibretroDeko3DHostDisplay::Render()
{
  const dk3d_texture_t* cursor = nullptr;
  int32_t cursor_x = 0;
  int32_t cursor_y = 0;
  uint32_t cursor_dims = 0;

  // The lightgun position was cached at controller-update time; input is not polled from here.
  if (HasDisplayTexture() && g_settings.controller_show_crosshair && HasSoftwareCursor() && !IsLightgunOffscreen())
  {
    const uint32_t frame_width = static_cast<uint32_t>(m_display_texture_width);
    const uint32_t frame_height = static_cast<uint32_t>(m_display_texture_height);
    const int32_t pos_x = ((static_cast<int32_t>(GetLightgunRawX()) + 0x7FFF) * static_cast<int32_t>(frame_width)) / 0xFFFF;
    const int32_t pos_y = ((static_cast<int32_t>(GetLightgunRawY()) + 0x7FFF) * static_cast<int32_t>(frame_height)) / 0xFFFF;
    const uint32_t extents_x =
      static_cast<uint32_t>(static_cast<float>(m_cursor_texture->GetWidth()) * (static_cast<float>(frame_width) / 2400.0f));
    const uint32_t extents_y =
      static_cast<uint32_t>(static_cast<float>(m_cursor_texture->GetHeight()) * (static_cast<float>(frame_height) / 1920.0f));
    if ((pos_x > 0 || pos_y > 0) && extents_x > 0 && extents_y > 0)
    {
      cursor = static_cast<const dk3d_texture_t*>(m_cursor_texture->GetHandle());
      cursor_x = pos_x - static_cast<int32_t>(extents_x);
      cursor_y = pos_y - static_cast<int32_t>(extents_y);
      cursor_dims = DK3D_PAIR(extents_x * 2u, extents_y * 2u);
    }
  }

  // Without a new frame the frontend shows the last one again.
  const uint32_t dims = dk3d_context_present(m_ctx, HasDisplayTexture(), cursor, cursor_x, cursor_y, cursor_dims);
  if (dims == 0)
    g_retro_video_refresh_callback(nullptr, 0, 0, 0);
  else
    g_retro_video_refresh_callback(RETRO_HW_FRAME_BUFFER_VALID, DK3D_PAIR_A(dims), DK3D_PAIR_B(dims), 0);
  return true;
}

GPU_HW_Deko3D::GPU_HW_Deko3D() = default;

GPU_HW_Deko3D::~GPU_HW_Deko3D()
{
  if (m_host_display)
    m_host_display->ClearDisplayTexture();

  dk3d_gpu_destroy(m_gpu);
}

bool GPU_HW_Deko3D::Initialize(HostDisplay* host_display)
{
  if (host_display->GetRenderAPI() != HostDisplay::RenderAPI::Deko3D)
  {
    Log_ErrorPrintf("Host render API is incompatible");
    return false;
  }

  m_max_resolution_scale = DK3D_MAX_RESOLUTION_SCALE;
  m_max_multisamples = 1;
  m_supports_dual_source_blend = true;
  m_supports_per_sample_shading = false;
  m_supports_adaptive_downsampling = false;
  m_supports_disable_color_perspective = true;

  if (!GPU_HW::Initialize(host_display))
    return false;

  m_gpu = dk3d_gpu_create(static_cast<dk3d_context_t*>(host_display->GetRenderDevice()));
  if (!m_gpu || !CreateFramebuffer())
  {
    Log_ErrorPrintf("Failed to create framebuffer");
    return false;
  }

  SetFullVRAMDirtyRectangle();
  UpdateDepthBufferFromMaskBit();
  RestoreGraphicsAPIState();
  return true;
}

void GPU_HW_Deko3D::Reset(bool clear_vram)
{
  GPU_HW::Reset(clear_vram);

  if (clear_vram)
  {
    dk3d_gpu_clear_framebuffer(m_gpu, m_pgxp_depth_buffer ? 1.0f : 0.0f);
    m_last_depth_z = 1.0f;
    SetFullVRAMDirtyRectangle();
  }
}

bool GPU_HW_Deko3D::DoState(state_wrapper_t* sw, HostDisplayTexture** host_texture, bool update_display)
{
  if (host_texture)
  {
    const uint32_t width = VRAM_WIDTH * m_resolution_scale;
    const uint32_t height = VRAM_HEIGHT * m_resolution_scale;

    if (sw->reading)
    {
      if (!dk3d_gpu_load_vram(m_gpu, static_cast<const dk3d_texture_t*>((*host_texture)->GetHandle())))
        return false;
    }
    else
    {
      HostDisplayTexture* htex = *host_texture;
      if (!htex || htex->GetWidth() != width || htex->GetHeight() != height)
      {
        delete htex;

        htex = m_host_display->CreateTexture(width, height, 1, 1, 1, HostDisplayPixelFormat::RGBA8, nullptr, 0, false)
                 .release();
        *host_texture = htex;
        if (!htex)
          return false;
      }

      if (!dk3d_gpu_save_vram(m_gpu, static_cast<dk3d_texture_t*>(htex->GetHandle())))
        return false;
    }
  }

  return GPU_HW::DoState(sw, host_texture, update_display);
}

void GPU_HW_Deko3D::RestoreGraphicsAPIState()
{
  dk3d_gpu_restore_state(m_gpu);
}

uint32_t GPU_HW_Deko3D::GetFrameScale() const
{
  return (m_downsample_mode != GPU_DOWNSAMPLE_MODE_DISABLED) ? 1 : m_resolution_scale;
}

bool GPU_HW_Deko3D::CreateFramebuffer()
{
  const uint32_t wanted_scale = m_resolution_scale;

  // Where the memory does not go round, the largest scale it does for.
  while (!dk3d_gpu_create_framebuffer(m_gpu, m_resolution_scale, GetFrameScale()))
  {
    if (m_resolution_scale == 1)
      return false;

    m_resolution_scale--;
    m_downsample_mode = GetDownsampleMode(m_resolution_scale);
  }

  if (m_resolution_scale != wanted_scale)
  {
    Log_ErrorPrintf("No memory for a %ux framebuffer, using %ux", wanted_scale, m_resolution_scale);
    m_batch_ubo_data.u_resolution_scale = m_resolution_scale;
    m_batch_ubo_dirty = true;
  }
  return true;
}

void GPU_HW_Deko3D::UpdateSettings()
{
  GPU_HW::UpdateSettings();

  // The shaders read the settings from the uniform block and the draw state is chosen per batch,
  // so only a change of the framebuffer itself leaves anything to do.
  // Downsampling changes the size of the frames, which there has to be memory for as well.
  const uint32_t old_frame_scale = GetFrameScale();
  bool framebuffer_changed, shaders_changed;
  UpdateHWSettings(&framebuffer_changed, &shaders_changed);
  if (!framebuffer_changed && GetFrameScale() == old_frame_scale)
    return;

  RestoreGraphicsAPIState();
  ReadVRAM(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
  ResetGraphicsAPIState();

  m_host_display->ClearDisplayTexture();
  if (!CreateFramebuffer())
    return;

  RestoreGraphicsAPIState();
  UpdateVRAM(0, 0, VRAM_WIDTH, VRAM_HEIGHT, m_vram_ptr, false, false);
  UpdateDepthBufferFromMaskBit();
  UpdateDisplay();
  ResetGraphicsAPIState();
}

void GPU_HW_Deko3D::MapBatchVertexPointer(uint32_t required_vertices)
{
  static_assert(sizeof(BatchVertex) == DK3D_VERTEX_SIZE, "the vertex attributes describe a BatchVertex");
  uint32_t space, base_vertex;
  m_batch_start_vertex_ptr =
    static_cast<BatchVertex*>(dk3d_gpu_map_vertices(m_gpu, required_vertices, &space, &base_vertex));
  m_batch_current_vertex_ptr = m_batch_start_vertex_ptr;
  m_batch_end_vertex_ptr = m_batch_start_vertex_ptr + space;
  m_batch_base_vertex = base_vertex;
}

void GPU_HW_Deko3D::UnmapBatchVertexPointer(uint32_t used_vertices)
{
  dk3d_gpu_unmap_vertices(m_gpu, used_vertices);

  m_batch_start_vertex_ptr = nullptr;
  m_batch_end_vertex_ptr = nullptr;
  m_batch_current_vertex_ptr = nullptr;
}

void GPU_HW_Deko3D::UploadUniformBuffer(const void* data, uint32_t data_size)
{
  static_assert(sizeof(BatchUBOData) == 64, "the batch shaders declare these 64 bytes");
  dk3d_gpu_set_batch_uniforms(m_gpu, data, data_size);
}

void GPU_HW_Deko3D::DrawBatchVertices(BatchRenderMode render_mode, uint32_t base_vertex, uint32_t num_vertices)
{
  const uint32_t depth_test = m_batch.use_depth_buffer ?
                                DK3D_DEPTH_LEQUAL :
                                (m_batch.check_mask_before_draw ? DK3D_DEPTH_GEQUAL : DK3D_DEPTH_ALWAYS);
  dk3d_gpu_draw_batch(m_gpu,
                      DK3D_BATCH_KEY(m_texture_filtering, m_batch.texture_mode, render_mode, m_batch.transparency_mode,
                                     depth_test, static_cast<bool>(m_disable_color_perspective)),
                      base_vertex, num_vertices);
}

void GPU_HW_Deko3D::SetScissorFromDrawingArea()
{
  int left, top, right, bottom;
  CalcScissorRect(&left, &top, &right, &bottom);
  dk3d_gpu_set_scissor(m_gpu, DK3D_PAIR(left, top), DK3D_PAIR(right - left, bottom - top));
}

void GPU_HW_Deko3D::ClearDisplay()
{
  GPU_HW::ClearDisplay();

  m_host_display->ClearDisplayTexture();
  dk3d_gpu_clear_display(m_gpu);
}

void GPU_HW_Deko3D::UpdateDisplay()
{
  GPU_HW::UpdateDisplay();

  m_host_display->SetDisplayParameters(m_crtc_state.display_width, m_crtc_state.display_height,
                                       m_crtc_state.display_origin_left, m_crtc_state.display_origin_top,
                                       m_crtc_state.display_vram_width, m_crtc_state.display_vram_height,
                                       GetDisplayAspectRatio());

  // The frame is the whole display at the scale the frontend was told, with the active area drawn
  // into it. Downsampling brings it down to native resolution.
  const bool depth_24 = m_GPUSTAT.display_area_color_depth_24;
  const uint32_t resolution_scale = depth_24 ? 1 : m_resolution_scale;
  const uint32_t frame_scale = GetFrameScale();
  const uint32_t frame_width = m_crtc_state.display_width * frame_scale;
  const uint32_t frame_height = m_crtc_state.display_height * frame_scale;
  const InterlacedRenderMode interlaced = GetInterlacedRenderMode();
  const uint32_t field_offset = (interlaced != InterlacedRenderMode::None) ? GetInterlacedDisplayField() : 0;

  if (IsDisplayDisabled() || frame_width == 0 || frame_height == 0 || m_crtc_state.display_vram_width == 0 ||
      m_crtc_state.display_vram_height == 0)
  {
    m_host_display->ClearDisplayTexture();
    return;
  }

  dk3d_display_params params;
  params.frame_dims = DK3D_PAIR(frame_width, frame_height);
  params.draw_pos =
    DK3D_PAIR(m_crtc_state.display_origin_left * frame_scale, m_crtc_state.display_origin_top * frame_scale);
  params.draw_dims =
    DK3D_PAIR(m_crtc_state.display_vram_width * frame_scale, m_crtc_state.display_vram_height * frame_scale);
  params.vram_offset[0] = m_crtc_state.regs.X * resolution_scale;
  params.vram_offset[1] = m_crtc_state.display_vram_top * resolution_scale + field_offset;
  params.crop_left = (m_crtc_state.display_vram_left - m_crtc_state.regs.X) * resolution_scale;
  params.field_offset = field_offset;
  params.output_scale = frame_scale;
  params.source_dims = params.draw_dims;
  params.flags = 0;
  if (depth_24)
    params.flags |= m_chroma_smoothing ? (DK3D_DISPLAY_24BIT | DK3D_DISPLAY_SMOOTH_CHROMA) : DK3D_DISPLAY_24BIT;
  if (interlaced != InterlacedRenderMode::None)
    params.flags |= DK3D_DISPLAY_INTERLACED;
  if (interlaced == InterlacedRenderMode::InterleavedFields)
    params.flags |= DK3D_DISPLAY_INTERLEAVED;
  if (IsUsingDownsampling())
  {
    params.flags |= DK3D_DISPLAY_DOWNSAMPLE;
    params.source_dims = DK3D_PAIR(m_crtc_state.display_vram_width * m_resolution_scale,
                                   m_crtc_state.display_vram_height * m_resolution_scale);
  }

  dk3d_gpu_update_display(m_gpu, &params);

  m_host_display->SetDisplayTexture(m_gpu, HostDisplayPixelFormat::RGBA8, frame_width, frame_height, 0, 0, frame_width,
                                    frame_height);
}

void GPU_HW_Deko3D::ReadVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
  if (IsUsingSoftwareRendererForReadbacks())
  {
    ReadSoftwareRendererVRAM(x, y, width, height);
    return;
  }

  // Get bounds with wrap-around handled.
  const Common::Rectangle<uint32_t> copy_rect = GetVRAMTransferBounds(x, y, width, height);
  dk3d_gpu_read_vram(m_gpu, DK3D_PAIR(copy_rect.left, copy_rect.top),
                     DK3D_PAIR(copy_rect.GetWidth(), copy_rect.GetHeight()),
                     &m_vram_shadow[copy_rect.top * VRAM_WIDTH + copy_rect.left], VRAM_WIDTH);
}

void GPU_HW_Deko3D::FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color)
{
  if (IsUsingSoftwareRendererForReadbacks())
    FillSoftwareRendererVRAM(x, y, width, height, color);

  GPU_HW::FillVRAM(x, y, width, height, color);

  static_assert(sizeof(VRAMFillUBOData) == 36, "the renderer takes it as the head of its uniform block");
  const VRAMFillUBOData uniforms = GetVRAMFillUBOData(x, y, width, height, color);
  const Common::Rectangle<uint32_t> bounds(GetVRAMTransferBounds(x, y, width, height) * m_resolution_scale);
  uint32_t flags = 0;
  if (IsInterlacedRenderingEnabled())
    flags |= DK3D_FILL_INTERLACED;
  if (IsVRAMFillOversized(x, y, width, height))
    flags |= DK3D_FILL_WRAPPED;
  if (m_pgxp_depth_buffer)
    flags |= DK3D_FILL_PGXP_DEPTH;

  dk3d_gpu_fill_vram(m_gpu, &uniforms, flags, DK3D_PAIR(bounds.left, bounds.top),
                     DK3D_PAIR(bounds.GetWidth(), bounds.GetHeight()));
}

void GPU_HW_Deko3D::UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask, bool check_mask)
{
  if (IsUsingSoftwareRendererForReadbacks())
    UpdateSoftwareRendererVRAM(x, y, width, height, data, set_mask, check_mask);

  const Common::Rectangle<uint32_t> bounds = GetVRAMTransferBounds(x, y, width, height);
  GPU_HW::UpdateVRAM(bounds.left, bounds.top, bounds.GetWidth(), bounds.GetHeight(), data, set_mask, check_mask);

  // The pixels start at the beginning of the buffer the shader is given.
  static_assert(sizeof(VRAMWriteUBOData) == 44, "the renderer takes it as its uniform block");
  const VRAMWriteUBOData uniforms = GetVRAMWriteUBOData(x, y, width, height, 0, set_mask, check_mask);
  const Common::Rectangle<uint32_t> scaled_bounds = bounds * m_resolution_scale;
  uint32_t flags = 0;
  if (check_mask && !m_pgxp_depth_buffer)
    flags |= DK3D_OP_DEPTH_TEST;
  if (m_pgxp_depth_buffer)
    flags |= DK3D_OP_PGXP_DEPTH;

  dk3d_gpu_write_vram(m_gpu, data, width * height, &uniforms, flags, DK3D_PAIR(scaled_bounds.left, scaled_bounds.top),
                      DK3D_PAIR(scaled_bounds.GetWidth(), scaled_bounds.GetHeight()));
}

void GPU_HW_Deko3D::CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height)
{
  if (IsUsingSoftwareRendererForReadbacks())
    CopySoftwareRendererVRAM(src_x, src_y, dst_x, dst_y, width, height);

  if (UseVRAMCopyShader(src_x, src_y, dst_x, dst_y, width, height))
  {
    const Common::Rectangle<uint32_t> src_bounds = GetVRAMTransferBounds(src_x, src_y, width, height);
    const Common::Rectangle<uint32_t> dst_bounds = GetVRAMTransferBounds(dst_x, dst_y, width, height);
    if (m_vram_dirty_rect.Intersects(src_bounds))
      UpdateVRAMReadTexture();
    IncludeVRAMDirtyRectangle(dst_bounds);

    static_assert(sizeof(VRAMCopyUBOData) == 48, "the renderer takes it as its uniform block");
    const VRAMCopyUBOData uniforms(GetVRAMCopyUBOData(src_x, src_y, dst_x, dst_y, width, height));
    const Common::Rectangle<uint32_t> dst_bounds_scaled(dst_bounds * m_resolution_scale);
    uint32_t flags = 0;
    if (m_GPUSTAT.check_mask_before_draw && !m_pgxp_depth_buffer)
      flags |= DK3D_OP_DEPTH_TEST;
    if (m_pgxp_depth_buffer)
      flags |= DK3D_OP_PGXP_DEPTH;

    dk3d_gpu_copy_vram_masked(m_gpu, &uniforms, flags, DK3D_PAIR(dst_bounds_scaled.left, dst_bounds_scaled.top),
                              DK3D_PAIR(dst_bounds_scaled.GetWidth(), dst_bounds_scaled.GetHeight()));

    if (m_GPUSTAT.check_mask_before_draw)
      m_current_depth++;

    return;
  }

  GPU_HW::CopyVRAM(src_x, src_y, dst_x, dst_y, width, height);

  dk3d_gpu_copy_vram(m_gpu, DK3D_PAIR(src_x * m_resolution_scale, src_y * m_resolution_scale),
                     DK3D_PAIR(dst_x * m_resolution_scale, dst_y * m_resolution_scale),
                     DK3D_PAIR(width * m_resolution_scale, height * m_resolution_scale));
}

void GPU_HW_Deko3D::UpdateVRAMReadTexture()
{
  const Common::Rectangle<uint32_t> scaled_rect = m_vram_dirty_rect * m_resolution_scale;
  dk3d_gpu_update_read_texture(m_gpu, DK3D_PAIR(scaled_rect.left, scaled_rect.top),
                               DK3D_PAIR(scaled_rect.GetWidth(), scaled_rect.GetHeight()));
  GPU_HW::UpdateVRAMReadTexture();
}

void GPU_HW_Deko3D::UpdateDepthBufferFromMaskBit()
{
  if (m_pgxp_depth_buffer)
    return;

  dk3d_gpu_update_depth_from_mask(m_gpu);
}

void GPU_HW_Deko3D::ClearDepthBuffer()
{
  dk3d_gpu_clear_depth(m_gpu);
  m_last_depth_z = 1.0f;
}

std::unique_ptr<GPU> GPU::CreateHardwareDeko3DRenderer()
{
  return std::make_unique<GPU_HW_Deko3D>();
}

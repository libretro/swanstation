#include "gpu.h"
#include "common/heap_array.h"
#include "common/state_wrapper.h"
#include "common/string_util.h"
#include "dma.h"
#include "host_display.h"
#include "interrupt_controller.h"
#include "settings.h"
#include "system.h"
#include "timers.h"
#include <cmath>
#include <cstring>
std::unique_ptr<GPU> g_gpu;

const GPU::GP0CommandHandlerTable GPU::s_GP0_command_handler_table = GPU::GenerateGP0CommandHandlerTable();

GPU::GPU() = default;

GPU::~GPU()
{
  timing_event_shutdown(&m_crtc_tick_event);
  timing_event_shutdown(&m_command_tick_event);
}

bool GPU::Initialize(HostDisplay* host_display)
{
  m_host_display = host_display;
  m_force_progressive_scan = g_settings.gpu_disable_interlacing;
  m_force_ntsc_timings = g_settings.gpu_force_ntsc_timings;
  timing_event_init(&m_crtc_tick_event, "GPU CRTC Tick", 1, 1,
    [](void* param, TickCount ticks, TickCount ticks_late) { static_cast<GPU*>(param)->CRTCTickEvent(ticks); }, this,
    true);
  timing_event_init(&m_command_tick_event, "GPU Command Tick", 1, 1,
    [](void* param, TickCount ticks, TickCount ticks_late) { static_cast<GPU*>(param)->CommandTickEvent(ticks); }, this,
    true);
  m_fifo_size = g_settings.gpu_fifo_size;
  m_max_run_ahead = g_settings.gpu_max_run_ahead;
  m_console_is_pal = (g_system.region == CONSOLE_REGION_PAL);
  UpdateCRTCConfig();
  return true;
}

void GPU::UpdateSettings()
{
  m_force_progressive_scan = g_settings.gpu_disable_interlacing;
  m_fifo_size = g_settings.gpu_fifo_size;
  m_max_run_ahead = g_settings.gpu_max_run_ahead;

  if (m_force_ntsc_timings != g_settings.gpu_force_ntsc_timings || m_console_is_pal != (g_system.region == CONSOLE_REGION_PAL))
  {
    m_force_ntsc_timings = g_settings.gpu_force_ntsc_timings;
    m_console_is_pal = (g_system.region == CONSOLE_REGION_PAL);
    UpdateCRTCConfig();
  }

  // Crop mode calls this, so recalculate the display area
  UpdateCRTCDisplayParameters();
}

void GPU::CPUClockChanged()
{
  UpdateCRTCConfig();
}

void GPU::Reset(bool clear_vram)
{
  m_GPUSTAT.bits = 0x14802000;
  m_set_texture_disable_mask = false;
  m_GPUREAD_latch = 0;
  m_crtc_state.fractional_ticks = 0;
  m_crtc_state.fractional_dot_ticks = 0;
  m_crtc_state.current_tick_in_scanline = 0;
  m_crtc_state.current_scanline = 0;
  m_crtc_state.in_hblank = false;
  m_crtc_state.in_vblank = false;
  m_crtc_state.interlaced_field = 0;
  m_crtc_state.interlaced_display_field = 0;
  SoftReset();
  UpdateDisplay();
}

void GPU::SoftReset()
{
  FlushRender();
  if (m_blitter_state == BlitterState::WritingVRAM)
    FinishVRAMWrite();

  m_GPUSTAT.texture_page_x_base = 0;
  m_GPUSTAT.texture_page_y_base = 0;
  m_GPUSTAT.semi_transparency_mode = GPUTransparencyMode::HalfBackgroundPlusHalfForeground;
  m_GPUSTAT.texture_color_mode = GPUTextureMode::Palette4Bit;
  m_GPUSTAT.dither_enable = false;
  m_GPUSTAT.draw_to_displayed_field = false;
  m_GPUSTAT.set_mask_while_drawing = false;
  m_GPUSTAT.check_mask_before_draw = false;
  m_GPUSTAT.reverse_flag = false;
  m_GPUSTAT.texture_disable = false;
  m_GPUSTAT.horizontal_resolution_2 = 0;
  m_GPUSTAT.horizontal_resolution_1 = 0;
  m_GPUSTAT.vertical_resolution = false;
  m_GPUSTAT.pal_mode = (g_system.region == CONSOLE_REGION_PAL);
  m_GPUSTAT.display_area_color_depth_24 = false;
  m_GPUSTAT.vertical_interlace = false;
  m_GPUSTAT.display_disable = true;
  m_GPUSTAT.dma_direction = DMADirection::Off;
  m_drawing_area.Set(0, 0, 0, 0);
  m_drawing_area_changed = true;
  m_drawing_offset = {};
  std::memset(&m_crtc_state.regs, 0, sizeof(m_crtc_state.regs));
  m_crtc_state.regs.horizontal_display_range = 0xC60260;
  m_crtc_state.regs.vertical_display_range = 0x3FC10;
  m_blitter_state = BlitterState::Idle;
  m_pending_command_ticks = 0;
  m_command_total_words = 0;
  m_vram_transfer = {};
  m_fifo.Clear();
  m_blit_buffer.clear();
  m_blit_remaining_words = 0;
  m_draw_mode.texture_window_value = 0xFFFFFFFFu;
  SetDrawMode(0);
  SetTexturePalette(0);
  SetTextureWindow(0);
  UpdateDMARequest();
  UpdateCRTCConfig();
  UpdateCRTCTickEvent();
  UpdateCommandTickEvent();
  UpdateGPUIdle();
}

bool GPU::DoState(state_wrapper_t* sw, HostDisplayTexture** host_texture, bool update_display)
{
  if (sw->reading)
  {
    // perform a reset to discard all pending draws/fb state
    Reset(host_texture == nullptr);
  }

  STATE_DO(sw, m_GPUSTAT.bits);

  STATE_DO(sw, m_draw_mode.mode_reg.bits);
  STATE_DO(sw, m_draw_mode.palette_reg);
  STATE_DO(sw, m_draw_mode.texture_window_value);
  STATE_DO(sw, m_draw_mode.texture_page_x);
  STATE_DO(sw, m_draw_mode.texture_page_y);
  STATE_DO(sw, m_draw_mode.texture_palette_x);
  STATE_DO(sw, m_draw_mode.texture_palette_y);
  STATE_DO(sw, m_draw_mode.texture_window.and_x);
  STATE_DO(sw, m_draw_mode.texture_window.and_y);
  STATE_DO(sw, m_draw_mode.texture_window.or_x);
  STATE_DO(sw, m_draw_mode.texture_window.or_y);
  state_do_bool(sw, &m_draw_mode.texture_x_flip);
  state_do_bool(sw, &m_draw_mode.texture_y_flip);

  STATE_DO(sw, m_drawing_area.left);
  STATE_DO(sw, m_drawing_area.top);
  STATE_DO(sw, m_drawing_area.right);
  STATE_DO(sw, m_drawing_area.bottom);
  STATE_DO(sw, m_drawing_offset.x);
  STATE_DO(sw, m_drawing_offset.y);
  STATE_DO(sw, m_drawing_offset.x);

  state_do_bool(sw, &m_console_is_pal);
  state_do_bool(sw, &m_set_texture_disable_mask);

  STATE_DO(sw, m_crtc_state.regs.display_address_start);
  STATE_DO(sw, m_crtc_state.regs.horizontal_display_range);
  STATE_DO(sw, m_crtc_state.regs.vertical_display_range);
  STATE_DO(sw, m_crtc_state.dot_clock_divider);
  STATE_DO(sw, m_crtc_state.display_width);
  STATE_DO(sw, m_crtc_state.display_height);
  STATE_DO(sw, m_crtc_state.display_origin_left);
  STATE_DO(sw, m_crtc_state.display_origin_top);
  STATE_DO(sw, m_crtc_state.display_vram_left);
  STATE_DO(sw, m_crtc_state.display_vram_top);
  STATE_DO(sw, m_crtc_state.display_vram_width);
  STATE_DO(sw, m_crtc_state.display_vram_height);
  STATE_DO(sw, m_crtc_state.horizontal_total);
  STATE_DO(sw, m_crtc_state.horizontal_visible_start);
  STATE_DO(sw, m_crtc_state.horizontal_visible_end);
  STATE_DO(sw, m_crtc_state.horizontal_display_start);
  STATE_DO(sw, m_crtc_state.horizontal_display_end);
  STATE_DO(sw, m_crtc_state.vertical_total);
  STATE_DO(sw, m_crtc_state.vertical_visible_start);
  STATE_DO(sw, m_crtc_state.vertical_visible_end);
  STATE_DO(sw, m_crtc_state.vertical_display_start);
  STATE_DO(sw, m_crtc_state.vertical_display_end);
  STATE_DO(sw, m_crtc_state.fractional_ticks);
  STATE_DO(sw, m_crtc_state.current_tick_in_scanline);
  STATE_DO(sw, m_crtc_state.current_scanline);
  STATE_DO_EX(sw, m_crtc_state.fractional_dot_ticks, 46, 0);
  state_do_bool(sw, &m_crtc_state.in_hblank);
  state_do_bool(sw, &m_crtc_state.in_vblank);
  STATE_DO(sw, m_crtc_state.interlaced_field);
  STATE_DO(sw, m_crtc_state.interlaced_display_field);
  STATE_DO(sw, m_crtc_state.active_line_lsb);

  STATE_DO(sw, m_blitter_state);
  STATE_DO(sw, m_pending_command_ticks);
  STATE_DO(sw, m_command_total_words);
  STATE_DO(sw, m_GPUREAD_latch);

  STATE_DO(sw, m_vram_transfer.x);
  STATE_DO(sw, m_vram_transfer.y);
  STATE_DO(sw, m_vram_transfer.width);
  STATE_DO(sw, m_vram_transfer.height);
  STATE_DO(sw, m_vram_transfer.col);
  STATE_DO(sw, m_vram_transfer.row);

  DoStateFIFO(sw, &m_fifo);
  {
    /* The words of a transfer or poly-line in progress: their count, then the words. */
    uint32_t length = static_cast<uint32_t>(m_blit_buffer.size());
    STATE_DO(sw, length);
    if (sw->reading)
      m_blit_buffer.resize(state_check_read_count(sw, length) ? length : 0);
    STATE_DO_ARRAY(sw, m_blit_buffer.data(), m_blit_buffer.size());
  }
  STATE_DO(sw, m_blit_remaining_words);
  STATE_DO(sw, m_render_command.bits);

  STATE_DO(sw, m_max_run_ahead);
  STATE_DO(sw, m_fifo_size);

  if (sw->reading)
  {
    /* Rederive what the registers determine; a crafted state must not reach outside VRAM. */
    m_draw_mode.mode_reg.bits &= GPUDrawModeReg::MASK;
    m_draw_mode.texture_page_x = m_draw_mode.mode_reg.GetTexturePageBaseX();
    m_draw_mode.texture_page_y = m_draw_mode.mode_reg.GetTexturePageBaseY();
    const uint16_t palette = m_draw_mode.palette_reg & DrawMode::PALETTE_MASK;
    const uint32_t window = m_draw_mode.texture_window_value & DrawMode::TEXTURE_WINDOW_MASK;
    /* Force the setters to recompute. */
    m_draw_mode.palette_reg = static_cast<uint16_t>(~palette);
    m_draw_mode.texture_window_value = ~window;
    SetTexturePalette(palette);
    SetTextureWindow(window);
    m_drawing_area.left &= VRAM_WIDTH_MASK;
    m_drawing_area.top &= VRAM_HEIGHT_MASK;
    m_drawing_area.right &= VRAM_WIDTH_MASK;
    m_drawing_area.bottom &= VRAM_HEIGHT_MASK;

    bool valid = m_crtc_state.current_tick_in_scanline >= 0 && m_crtc_state.fractional_ticks >= 0 &&
                 m_crtc_state.fractional_dot_ticks >= 0 &&
                 m_drawing_offset.x == TruncateGPUVertexPosition(m_drawing_offset.x) &&
                 m_drawing_offset.y == TruncateGPUVertexPosition(m_drawing_offset.y) &&
                 m_blitter_state <= BlitterState::DrawingPolyLine;

    /* Only a VRAM write or a poly-line in progress holds words in the blit buffer; a poly-line
     * holds at least its first vertex, and its terminator dispatches the saved command. */
    if (m_blitter_state == BlitterState::DrawingPolyLine)
      valid = valid && m_render_command.primitive == GPUPrimitive::Line && m_render_command.polyline &&
              !m_blit_buffer.empty() && m_blit_buffer.size() <= (MAX_POLYLINE_VERTICES * 2u + MAX_FIFO_SIZE);
    else if (m_blitter_state != BlitterState::WritingVRAM)
      valid = valid && m_blit_buffer.empty();

    if (m_blitter_state == BlitterState::WritingVRAM)
    {
      const VRAMTransfer& vt = m_vram_transfer;
      valid = valid && vt.x <= VRAM_WIDTH_MASK && vt.y <= VRAM_HEIGHT_MASK && vt.width != 0 &&
              vt.width <= VRAM_WIDTH && vt.height != 0 && vt.height <= VRAM_HEIGHT &&
              m_blit_buffer.size() + m_blit_remaining_words ==
                (static_cast<uint32_t>(vt.width) * static_cast<uint32_t>(vt.height) + 1) / 2;
    }

    if (!valid)
    {
      /* The next reset finishes a pending VRAM write; do not leave it one of these sizes. */
      m_blitter_state = BlitterState::Idle;
      m_blit_buffer.clear();
      m_blit_remaining_words = 0;
      m_vram_transfer = {};
      return false;
    }

    m_draw_mode.texture_page_changed = true;
    m_draw_mode.texture_window_changed = true;
    m_drawing_area_changed = true;
    UpdateDMARequest();
  }

  if (!host_texture)
  {
    if (!state_do_marker(sw, "GPU-VRAM"))
      return false;

    if (sw->reading)
    {
      // Still need a temporary here.
      HeapArray<uint16_t, VRAM_WIDTH * VRAM_HEIGHT> temp;
      state_do_bytes(sw, temp.data(), VRAM_WIDTH * VRAM_HEIGHT * sizeof(uint16_t));
      UpdateVRAM(0, 0, VRAM_WIDTH, VRAM_HEIGHT, temp.data(), false, false);
    }
    else
    {
      ReadVRAM(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
      state_do_bytes(sw, m_vram_ptr, VRAM_WIDTH * VRAM_HEIGHT * sizeof(uint16_t));
    }
  }

  if (sw->reading)
  {
    /* A readback in progress takes its words from the VRAM copy on this side, as GP0(C0h) leaves it. */
    if (m_blitter_state == BlitterState::ReadingVRAM)
      ReadVRAM(0, 0, VRAM_WIDTH, VRAM_HEIGHT);

    UpdateCRTCConfig();
    if (update_display)
      UpdateDisplay();

    UpdateCRTCTickEvent();
    UpdateCommandTickEvent();
  }

  return !sw->error;
}

void GPU::ResetGraphicsAPIState() {}

void GPU::RestoreGraphicsAPIState() {}

void GPU::UpdateDMARequest()
{
  switch (m_blitter_state)
  {
    case BlitterState::Idle:
      m_GPUSTAT.ready_to_send_vram = false;
      m_GPUSTAT.ready_to_recieve_dma = (m_fifo.IsEmpty() || m_fifo.GetSize() < m_command_total_words);
      break;

    case BlitterState::WritingVRAM:
      m_GPUSTAT.ready_to_send_vram = false;
      m_GPUSTAT.ready_to_recieve_dma = (m_fifo.GetSize() < m_fifo_size);
      break;

    case BlitterState::ReadingVRAM:
      m_GPUSTAT.ready_to_send_vram = true;
      m_GPUSTAT.ready_to_recieve_dma = m_fifo.IsEmpty();
      break;

    case BlitterState::DrawingPolyLine:
      // Polyline draw drains FIFO words for vertices/colours and is not
      // exposing readable VRAM. From the DMA controller's perspective this
      // is equivalent to Idle - keep accepting words until the terminator
      // word (0x50005000) is seen by ExecuteCommands.
      m_GPUSTAT.ready_to_send_vram = false;
      m_GPUSTAT.ready_to_recieve_dma = (m_fifo.IsEmpty() || m_fifo.GetSize() < m_command_total_words);
      break;
  }

  bool dma_request;
  switch (m_GPUSTAT.dma_direction)
  {
    case DMADirection::Off:
      dma_request = false;
      break;

    case DMADirection::FIFO:
      dma_request = m_GPUSTAT.ready_to_recieve_dma;
      break;

    case DMADirection::CPUtoGP0:
      dma_request = m_GPUSTAT.ready_to_recieve_dma;
      break;

    case DMADirection::GPUREADtoCPU:
      dma_request = m_GPUSTAT.ready_to_send_vram;
      break;

    default:
      dma_request = false;
      break;
  }
  m_GPUSTAT.dma_data_request = dma_request;
  dma_set_request(DMA_CHANNEL_GPU, dma_request);
}

void GPU::UpdateGPUIdle()
{
  switch (m_blitter_state)
  {
    case BlitterState::Idle:
      m_GPUSTAT.gpu_idle = (m_pending_command_ticks <= 0 && m_fifo.IsEmpty());
      break;

    case BlitterState::WritingVRAM:
      m_GPUSTAT.gpu_idle = false;
      break;

    case BlitterState::ReadingVRAM:
      m_GPUSTAT.gpu_idle = false;
      break;

    case BlitterState::DrawingPolyLine:
      // Mid-polyline: the GPU is actively consuming FIFO words for the
      // current draw, so it is not idle.
      m_GPUSTAT.gpu_idle = false;
      break;
  }
}

uint32_t GPU::ReadRegister(uint32_t offset)
{
  switch (offset)
  {
    case 0x00:
      return ReadGPUREAD();

    case 0x04:
    {
      // code can be dependent on the odd/even bit, so update the GPU state when reading.
      // we can mitigate this slightly by only updating when the raster is actually hitting a new line
      if (IsCRTCScanlinePending())
        SynchronizeCRTC();
      if (IsCommandCompletionPending())
        timing_event_invoke_early(&m_command_tick_event, false);

      return m_GPUSTAT.bits;
    }

    default:
      break;
  }

  return UINT32_C(0xFFFFFFFF);
}

void GPU::WriteRegister(uint32_t offset, uint32_t value)
{
  switch (offset)
  {
    case 0x00:
      if (!m_fifo.IsFull())
        m_fifo.Push(value);
      ExecuteCommands();
      UpdateCommandTickEvent();
      return;

    case 0x04:
      WriteGP1(value);
      return;

    default:
      break;
  }
}

void GPU::DMARead(uint32_t* words, uint32_t word_count)
{
  if (m_GPUSTAT.dma_direction != DMADirection::GPUREADtoCPU)
  {
    std::fill_n(words, word_count, UINT32_C(0xFFFFFFFF));
    return;
  }

  for (uint32_t i = 0; i < word_count; i++)
    words[i] = ReadGPUREAD();
}

void GPU::EndDMAWrite()
{
  m_fifo_pushed = true;
  if (!m_syncing)
  {
    ExecuteCommands();
    UpdateCommandTickEvent();
  }
  else
  {
    UpdateDMARequest();
  }
}

/**
 * NTSC GPU clock 53.693175 MHz
 * PAL GPU clock 53.203425 MHz
 * courtesy of @ggrtk
 *
 * NTSC - sysclk * 715909 / 451584
 * PAL - sysclk * 709379 / 451584
 */

TickCount GPU::GetCRTCFrequency() const
{
  return m_console_is_pal ? 53203425 : 53693175;
}

TickCount GPU::CRTCTicksToSystemTicks(TickCount gpu_ticks, TickCount fractional_ticks) const
{
  // convert to master clock, rounding up as we want to overshoot not undershoot
  if (!m_console_is_pal)
    return static_cast<TickCount>((uint64_t(gpu_ticks) * uint64_t(451584) + fractional_ticks + uint64_t(715908)) / uint64_t(715909));
  else
    return static_cast<TickCount>((uint64_t(gpu_ticks) * uint64_t(451584) + fractional_ticks + uint64_t(709378)) / uint64_t(709379));
}

TickCount GPU::SystemTicksToCRTCTicks(TickCount sysclk_ticks, TickCount* fractional_ticks) const
{
  uint64_t mul = uint64_t(sysclk_ticks);
  mul *= !m_console_is_pal ? uint64_t(715909) : uint64_t(709379);
  mul += uint64_t(*fractional_ticks);

  const TickCount ticks = static_cast<TickCount>(mul / uint64_t(451584));
  *fractional_ticks = static_cast<TickCount>(mul % uint64_t(451584));
  return ticks;
}

void GPU::AddCommandTicks(TickCount ticks)
{
  m_pending_command_ticks += ticks;
}

void GPU::SynchronizeCRTC()
{
  timing_event_invoke_early(&m_crtc_tick_event, false);
}

float GPU::ComputeVerticalFrequency() const
{
  const CRTCState& cs = m_crtc_state;
  const TickCount ticks_per_frame = cs.horizontal_total * cs.vertical_total;
  TickCount fractional_ticks = 0;
  return static_cast<float>(
    static_cast<double>(SystemTicksToCRTCTicks(g_system.ticks_per_second, &fractional_ticks)) /
    static_cast<double>(ticks_per_frame));
}

float GPU::GetDisplayAspectRatio() const
{
  if (g_settings.display_force_4_3_for_24bit && m_GPUSTAT.display_area_color_depth_24)
  {
    return 4.0f / 3.0f;
  }
  else if (g_settings.display_aspect_ratio == DISPLAY_ASPECT_RATIO_NATIVE || g_settings.display_aspect_ratio == DISPLAY_ASPECT_RATIO_AUTO ||
           g_settings.controller_types[0] == CONTROLLER_TYPE_NAMCO_GUNCON || g_settings.controller_types[1] == CONTROLLER_TYPE_NAMCO_GUNCON)
  {
    const CRTCState& cs = m_crtc_state;
    float relative_width = static_cast<float>(cs.horizontal_visible_end - cs.horizontal_visible_start);
    float relative_height = static_cast<float>(cs.vertical_visible_end - cs.vertical_visible_start);

    if (relative_width <= 0 || relative_height <= 0)
      return 4.0f / 3.0f;

    if (m_GPUSTAT.pal_mode && g_settings.display_aspect_ratio == DISPLAY_ASPECT_RATIO_NATIVE)
    {
      relative_width /= static_cast<float>(PAL_HORIZONTAL_ACTIVE_END - PAL_HORIZONTAL_ACTIVE_START);
      relative_height /= static_cast<float>(PAL_VERTICAL_ACTIVE_END - PAL_VERTICAL_ACTIVE_START);
    }
    else
    {
      relative_width /= static_cast<float>(NTSC_HORIZONTAL_ACTIVE_END - NTSC_HORIZONTAL_ACTIVE_START);
      relative_height /= static_cast<float>(NTSC_VERTICAL_ACTIVE_END - NTSC_VERTICAL_ACTIVE_START);
    }
    return (relative_width / relative_height) * (4.0f / 3.0f);
  }
  else if (g_settings.display_aspect_ratio == DISPLAY_ASPECT_RATIO_PAR1_1)
  {
    if (m_crtc_state.display_width == 0 || m_crtc_state.display_height == 0)
      return 4.0f / 3.0f;

    return static_cast<float>(m_crtc_state.display_width) / static_cast<float>(m_crtc_state.display_height);
  }
  else
  {
    return settings_display_aspect_ratio_value();
  }
}

void GPU::UpdateCRTCConfig()
{
  static uint16_t dot_clock_dividers[8] = {10, 8, 5, 4, 7, 7, 7, 7};
  CRTCState& cs = m_crtc_state;

  if (m_GPUSTAT.pal_mode)
  {
    cs.vertical_total = PAL_TOTAL_LINES;
    cs.current_scanline %= PAL_TOTAL_LINES;
    cs.horizontal_total = PAL_TICKS_PER_LINE;
    cs.horizontal_sync_start = PAL_HSYNC_TICKS;
    cs.current_tick_in_scanline %= system_scale_ticks_to_overclock(PAL_TICKS_PER_LINE);
  }
  else
  {
    cs.vertical_total = NTSC_TOTAL_LINES;
    cs.current_scanline %= NTSC_TOTAL_LINES;
    cs.horizontal_total = NTSC_TICKS_PER_LINE;
    cs.horizontal_sync_start = NTSC_HSYNC_TICKS;
    cs.current_tick_in_scanline %= system_scale_ticks_to_overclock(NTSC_TICKS_PER_LINE);
  }

  cs.in_hblank = (cs.current_tick_in_scanline >= cs.horizontal_sync_start);

  const uint8_t horizontal_resolution_index = m_GPUSTAT.horizontal_resolution_1 | (m_GPUSTAT.horizontal_resolution_2 << 2);
  cs.dot_clock_divider = dot_clock_dividers[horizontal_resolution_index];
  cs.horizontal_display_start =
    (std::min<uint16_t>(cs.regs.X1, cs.horizontal_total) / cs.dot_clock_divider) * cs.dot_clock_divider;
  cs.horizontal_display_end =
    (std::min<uint16_t>(cs.regs.X2, cs.horizontal_total) / cs.dot_clock_divider) * cs.dot_clock_divider;
  cs.vertical_display_start = std::min<uint16_t>(cs.regs.Y1, cs.vertical_total);
  cs.vertical_display_end = std::min<uint16_t>(cs.regs.Y2, cs.vertical_total);

  if (m_GPUSTAT.pal_mode && m_force_ntsc_timings)
  {
    // scale to NTSC parameters
    cs.horizontal_display_start =
      static_cast<uint16_t>((static_cast<uint32_t>(cs.horizontal_display_start) * NTSC_TICKS_PER_LINE) / PAL_TICKS_PER_LINE);
    cs.horizontal_display_end = static_cast<uint16_t>(
      ((static_cast<uint32_t>(cs.horizontal_display_end) * NTSC_TICKS_PER_LINE) + (PAL_TICKS_PER_LINE - 1)) /
      PAL_TICKS_PER_LINE);
    cs.vertical_display_start =
      static_cast<uint16_t>((static_cast<uint32_t>(cs.vertical_display_start) * NTSC_TOTAL_LINES) / PAL_TOTAL_LINES);
    cs.vertical_display_end = static_cast<uint16_t>(
      ((static_cast<uint32_t>(cs.vertical_display_end) * NTSC_TOTAL_LINES) + (PAL_TOTAL_LINES - 1)) / PAL_TOTAL_LINES);

    cs.vertical_total = NTSC_TOTAL_LINES;
    cs.current_scanline %= NTSC_TOTAL_LINES;
    cs.horizontal_total = NTSC_TICKS_PER_LINE;
    cs.current_tick_in_scanline %= NTSC_TICKS_PER_LINE;
  }

  cs.horizontal_display_start =
    static_cast<uint16_t>(system_scale_ticks_to_overclock(static_cast<TickCount>(cs.horizontal_display_start)));
  cs.horizontal_display_end =
    static_cast<uint16_t>(system_scale_ticks_to_overclock(static_cast<TickCount>(cs.horizontal_display_end)));
  cs.horizontal_total = static_cast<uint16_t>(system_scale_ticks_to_overclock(static_cast<TickCount>(cs.horizontal_total)));

  g_system.vertical_frequency = ComputeVerticalFrequency();

  UpdateCRTCDisplayParameters();
  UpdateCRTCTickEvent();
}

void GPU::UpdateCRTCDisplayParameters()
{
  CRTCState& cs = m_crtc_state;
  const DisplayCropMode crop_mode = g_settings.display_crop_mode;

  const uint16_t horizontal_total = m_GPUSTAT.pal_mode ? PAL_TICKS_PER_LINE : NTSC_TICKS_PER_LINE;
  const uint16_t vertical_total = m_GPUSTAT.pal_mode ? PAL_TOTAL_LINES : NTSC_TOTAL_LINES;
  const uint16_t horizontal_display_start =
    (std::min<uint16_t>(cs.regs.X1, horizontal_total) / cs.dot_clock_divider) * cs.dot_clock_divider;
  const uint16_t horizontal_display_end =
    (std::min<uint16_t>(cs.regs.X2, horizontal_total) / cs.dot_clock_divider) * cs.dot_clock_divider;
  const uint16_t vertical_display_start = std::min<uint16_t>(cs.regs.Y1, vertical_total);
  const uint16_t vertical_display_end = std::min<uint16_t>(cs.regs.Y2, vertical_total);

  if (m_GPUSTAT.pal_mode)
  {
    // TODO: Verify PAL numbers.
    switch (crop_mode)
    {
      case DISPLAY_CROP_MODE_NONE:
        cs.horizontal_visible_start = PAL_HORIZONTAL_ACTIVE_START;
        cs.horizontal_visible_end = PAL_HORIZONTAL_ACTIVE_END;
        cs.vertical_visible_start = PAL_VERTICAL_ACTIVE_START;
        cs.vertical_visible_end = PAL_VERTICAL_ACTIVE_END;
        break;

      case DISPLAY_CROP_MODE_OVERSCAN:
        cs.horizontal_visible_start = static_cast<uint16_t>(std::max<int>(0, 628 + g_settings.display_active_start_offset));
        cs.horizontal_visible_end =
          static_cast<uint16_t>(std::max<int>(cs.horizontal_visible_start, 3188 + g_settings.display_active_end_offset));
        cs.vertical_visible_start = static_cast<uint16_t>(std::max<int>(0, 30 + g_settings.display_line_start_offset));
        cs.vertical_visible_end =
          static_cast<uint16_t>(std::max<int>(cs.vertical_visible_start, 298 + g_settings.display_line_end_offset));
        break;

      case DISPLAY_CROP_MODE_BORDERS:
      default:
        cs.horizontal_visible_start = (horizontal_display_start + g_settings.display_active_start_offset);
        cs.horizontal_visible_end = (horizontal_display_end + g_settings.display_active_end_offset);
        cs.vertical_visible_start = (vertical_display_start + g_settings.display_line_start_offset);
        cs.vertical_visible_end = (vertical_display_end + g_settings.display_line_end_offset);
        break;
    }
    cs.horizontal_visible_start =
      std::clamp<uint16_t>(cs.horizontal_visible_start, PAL_HORIZONTAL_ACTIVE_START, PAL_HORIZONTAL_ACTIVE_END);
    cs.horizontal_visible_end =
      std::clamp<uint16_t>(cs.horizontal_visible_end, cs.horizontal_visible_start, PAL_HORIZONTAL_ACTIVE_END);
    cs.vertical_visible_start =
      std::clamp<uint16_t>(cs.vertical_visible_start, PAL_VERTICAL_ACTIVE_START, PAL_VERTICAL_ACTIVE_END);
    cs.vertical_visible_end =
      std::clamp<uint16_t>(cs.vertical_visible_end, cs.vertical_visible_start, PAL_VERTICAL_ACTIVE_END);
  }
  else
  {
    switch (crop_mode)
    {
      case DISPLAY_CROP_MODE_NONE:
        cs.horizontal_visible_start = NTSC_HORIZONTAL_ACTIVE_START;
        cs.horizontal_visible_end = NTSC_HORIZONTAL_ACTIVE_END;
        cs.vertical_visible_start = NTSC_VERTICAL_ACTIVE_START;
        cs.vertical_visible_end = NTSC_VERTICAL_ACTIVE_END;
        break;

      case DISPLAY_CROP_MODE_OVERSCAN:
        cs.horizontal_visible_start = static_cast<uint16_t>(std::max<int>(0, 608 + g_settings.display_active_start_offset));
        cs.horizontal_visible_end =
          static_cast<uint16_t>(std::max<int>(cs.horizontal_visible_start, 3168 + g_settings.display_active_end_offset));
        cs.vertical_visible_start = static_cast<uint16_t>(std::max<int>(0, 24 + g_settings.display_line_start_offset));
        cs.vertical_visible_end =
          static_cast<uint16_t>(std::max<int>(cs.vertical_visible_start, 248 + g_settings.display_line_end_offset));
        break;

      case DISPLAY_CROP_MODE_BORDERS:
      default:
        cs.horizontal_visible_start = (horizontal_display_start + g_settings.display_active_start_offset);
        cs.horizontal_visible_end = (horizontal_display_end + g_settings.display_active_end_offset);
        cs.vertical_visible_start = (vertical_display_start + g_settings.display_line_start_offset);
        cs.vertical_visible_end = (vertical_display_end + g_settings.display_line_end_offset);
        break;
    }
    cs.horizontal_visible_start =
      std::clamp<uint16_t>(cs.horizontal_visible_start, NTSC_HORIZONTAL_ACTIVE_START, NTSC_HORIZONTAL_ACTIVE_END);
    cs.horizontal_visible_end =
      std::clamp<uint16_t>(cs.horizontal_visible_end, cs.horizontal_visible_start, NTSC_HORIZONTAL_ACTIVE_END);
    cs.vertical_visible_start =
      std::clamp<uint16_t>(cs.vertical_visible_start, NTSC_VERTICAL_ACTIVE_START, NTSC_VERTICAL_ACTIVE_END);
    cs.vertical_visible_end =
      std::clamp<uint16_t>(cs.vertical_visible_end, cs.vertical_visible_start, NTSC_VERTICAL_ACTIVE_END);
  }

  // If force-progressive is enabled, we only double the height in 480i mode. This way non-interleaved 480i framebuffers
  // won't be broken when displayed.
  const uint8_t y_shift = static_cast<uint8_t>(m_GPUSTAT.vertical_interlace && m_GPUSTAT.vertical_resolution);
  const uint8_t height_shift = m_force_progressive_scan ? y_shift : static_cast<uint8_t>(m_GPUSTAT.vertical_interlace);

  // Determine screen size.
  cs.display_width = (cs.horizontal_visible_end - cs.horizontal_visible_start) / cs.dot_clock_divider;
  cs.display_height = (cs.vertical_visible_end - cs.vertical_visible_start) << height_shift;

  // Determine number of pixels outputted from VRAM (in general, round to 4-pixel multiple).
  // TODO: Verify behavior if values are outside of the active video portion of scanline.
  const uint16_t horizontal_display_ticks =
    (horizontal_display_end < horizontal_display_start) ? 0 : (horizontal_display_end - horizontal_display_start);

  const uint16_t horizontal_display_pixels = horizontal_display_ticks / cs.dot_clock_divider;
  if (horizontal_display_pixels == 1u)
    cs.display_vram_width = 4u;
  else
    cs.display_vram_width = (horizontal_display_pixels + 2u) & ~3u;

  // Determine if we need to adjust the VRAM rectangle (because the display is starting outside the visible area) or add
  // padding.
  uint16_t horizontal_skip_pixels;
  if (horizontal_display_start >= cs.horizontal_visible_start)
  {
    cs.display_origin_left = (horizontal_display_start - cs.horizontal_visible_start) / cs.dot_clock_divider;
    cs.display_vram_left = cs.regs.X;
    horizontal_skip_pixels = 0;
  }
  else
  {
    horizontal_skip_pixels = (cs.horizontal_visible_start - horizontal_display_start) / cs.dot_clock_divider;
    cs.display_origin_left = 0;
    cs.display_vram_left = (cs.regs.X + horizontal_skip_pixels) % VRAM_WIDTH;
  }

  // apply the crop from the start (usually overscan)
  cs.display_vram_width -= std::min(cs.display_vram_width, horizontal_skip_pixels);

  // Apply crop from the end by shrinking VRAM rectangle width if display would end outside the visible area.
  /* A display start past the visible area must not put the origin outside the output, or the host buffer
   * size, which subtracts it, wraps around. */
  cs.display_origin_left = std::min<uint16_t>(cs.display_origin_left, cs.display_width);
  cs.display_vram_width = std::min<uint16_t>(cs.display_vram_width, cs.display_width - cs.display_origin_left);

  if (vertical_display_start >= cs.vertical_visible_start)
  {
    cs.display_origin_top = (vertical_display_start - cs.vertical_visible_start) << y_shift;
    cs.display_vram_top = cs.regs.Y;
  }
  else
  {
    cs.display_origin_top = 0;
    cs.display_vram_top = (cs.regs.Y + ((cs.vertical_visible_start - vertical_display_start) << y_shift)) % VRAM_HEIGHT;
  }

  if (vertical_display_end <= cs.vertical_visible_end)
  {
    cs.display_vram_height =
      (vertical_display_end -
       std::min(vertical_display_end, std::max(vertical_display_start, cs.vertical_visible_start)))
      << height_shift;
  }
  else
  {
    cs.display_vram_height =
      (cs.vertical_visible_end -
       std::min(cs.vertical_visible_end, std::max(vertical_display_start, cs.vertical_visible_start)))
      << height_shift;
  }

  cs.display_origin_top = std::min<uint16_t>(cs.display_origin_top, cs.display_height);
  cs.display_vram_height = std::min<uint16_t>(cs.display_vram_height, cs.display_height - cs.display_origin_top);
}

TickCount GPU::GetPendingCRTCTicks() const
{
  const TickCount pending_sysclk_ticks = timing_event_ticks_since_last_execution(&m_crtc_tick_event);
  TickCount fractional_ticks = m_crtc_state.fractional_ticks;
  return SystemTicksToCRTCTicks(pending_sysclk_ticks, &fractional_ticks);
}

TickCount GPU::GetPendingCommandTicks() const
{
  if (!m_command_tick_event.active)
    return 0;

  return SystemTicksToGPUTicks(timing_event_ticks_since_last_execution(&m_command_tick_event));
}

void GPU::UpdateCRTCTickEvent()
{
  // figure out how many GPU ticks until the next vblank or event
  TickCount lines_until_event;
  if (TIMERS_IS_SYNC_ENABLED(HBLANK_TIMER_INDEX))
  {
    // when the timer sync is enabled we need to sync at vblank start and end
    lines_until_event =
      (m_crtc_state.current_scanline >= m_crtc_state.vertical_display_end) ?
        (m_crtc_state.vertical_total - m_crtc_state.current_scanline + m_crtc_state.vertical_display_start) :
        (m_crtc_state.vertical_display_end - m_crtc_state.current_scanline);
  }
  else
  {
    lines_until_event =
      (m_crtc_state.current_scanline >= m_crtc_state.vertical_display_end ?
         (m_crtc_state.vertical_total - m_crtc_state.current_scanline + m_crtc_state.vertical_display_end) :
         (m_crtc_state.vertical_display_end - m_crtc_state.current_scanline));
  }
  if (TIMERS_IS_EXTERNAL_IRQ_ENABLED(HBLANK_TIMER_INDEX))
    lines_until_event = std::min(lines_until_event, timers_ticks_until_irq(HBLANK_TIMER_INDEX));

  TickCount ticks_until_event =
    lines_until_event * m_crtc_state.horizontal_total - m_crtc_state.current_tick_in_scanline;
  if (TIMERS_IS_EXTERNAL_IRQ_ENABLED(DOT_TIMER_INDEX))
  {
    const TickCount dots_until_irq = timers_ticks_until_irq(DOT_TIMER_INDEX);
    /* dots_until_irq is INT_MAX when the timer never fires; widen so it cannot overflow. */
    const int64_t ticks_until_irq = (static_cast<int64_t>(dots_until_irq) * m_crtc_state.dot_clock_divider) -
                                    m_crtc_state.fractional_dot_ticks;
    if (ticks_until_irq < ticks_until_event)
      ticks_until_event = static_cast<TickCount>(std::max<int64_t>(ticks_until_irq, 0));
  }

  timing_event_schedule(&m_crtc_tick_event, CRTCTicksToSystemTicks(ticks_until_event, m_crtc_state.fractional_ticks));
}

bool GPU::IsCRTCScanlinePending() const
{
  const TickCount ticks = (GetPendingCRTCTicks() + m_crtc_state.current_tick_in_scanline);
  return (ticks >= (m_crtc_state.in_hblank ? m_crtc_state.horizontal_total : m_crtc_state.horizontal_sync_start));
}

bool GPU::IsCommandCompletionPending() const
{
  return (m_pending_command_ticks > 0 && GetPendingCommandTicks() >= m_pending_command_ticks);
}

void GPU::CRTCTickEvent(TickCount ticks)
{
  // convert cpu/master clock to GPU ticks, accounting for partial cycles because of the non-integer divider
  {
    const TickCount gpu_ticks = SystemTicksToCRTCTicks(ticks, &m_crtc_state.fractional_ticks);
    m_crtc_state.current_tick_in_scanline += gpu_ticks;

    if (TIMERS_IS_USING_EXTERNAL_CLOCK(DOT_TIMER_INDEX))
    {
      m_crtc_state.fractional_dot_ticks += gpu_ticks;
      const TickCount dots = m_crtc_state.fractional_dot_ticks / m_crtc_state.dot_clock_divider;
      m_crtc_state.fractional_dot_ticks = m_crtc_state.fractional_dot_ticks % m_crtc_state.dot_clock_divider;
      if (dots > 0)
        timers_add_ticks(DOT_TIMER_INDEX, dots);
    }
  }

  if (m_crtc_state.current_tick_in_scanline < m_crtc_state.horizontal_total)
  {
    // short path when we execute <1 line.. this shouldn't occur often.
    const bool old_hblank = m_crtc_state.in_hblank;
    const bool new_hblank = (m_crtc_state.current_tick_in_scanline >= m_crtc_state.horizontal_sync_start);
    m_crtc_state.in_hblank = new_hblank;
    if (!old_hblank && new_hblank && TIMERS_IS_USING_EXTERNAL_CLOCK(HBLANK_TIMER_INDEX))
      timers_add_ticks(HBLANK_TIMER_INDEX, 1);

    UpdateCRTCTickEvent();
    return;
  }

  uint32_t lines_to_draw = m_crtc_state.current_tick_in_scanline / m_crtc_state.horizontal_total;
  m_crtc_state.current_tick_in_scanline %= m_crtc_state.horizontal_total;

  const bool old_hblank = m_crtc_state.in_hblank;
  const bool new_hblank = (m_crtc_state.current_tick_in_scanline >= m_crtc_state.horizontal_sync_start);
  m_crtc_state.in_hblank = new_hblank;
  if (TIMERS_IS_USING_EXTERNAL_CLOCK(HBLANK_TIMER_INDEX))
  {
    const uint32_t hblank_timer_ticks = static_cast<uint32_t>(!old_hblank) + static_cast<uint32_t>(new_hblank) + (lines_to_draw - 1);
    timers_add_ticks(HBLANK_TIMER_INDEX, static_cast<TickCount>(hblank_timer_ticks));
  }

  while (lines_to_draw > 0)
  {
    const uint32_t lines_to_draw_this_loop =
      std::min(lines_to_draw, m_crtc_state.vertical_total - m_crtc_state.current_scanline);
    const uint32_t prev_scanline = m_crtc_state.current_scanline;
    m_crtc_state.current_scanline += lines_to_draw_this_loop;
    lines_to_draw -= lines_to_draw_this_loop;

    // clear the vblank flag if the beam would pass through the display area
    if (prev_scanline < m_crtc_state.vertical_display_start &&
        m_crtc_state.current_scanline >= m_crtc_state.vertical_display_end)
    {
      timers_set_gate(HBLANK_TIMER_INDEX, false);
      m_crtc_state.in_vblank = false;
    }

    const bool new_vblank = m_crtc_state.current_scanline < m_crtc_state.vertical_display_start ||
                            m_crtc_state.current_scanline >= m_crtc_state.vertical_display_end;
    if (m_crtc_state.in_vblank != new_vblank)
    {
      if (new_vblank)
      {
        interrupt_controller_request(INTERRUPT_VBLANK);

        // flush any pending draws and "scan out" the image
        FlushRender();
        UpdateDisplay();
        system_frame_done();

        // switch fields early. this is needed so we draw to the correct one.
        if (m_GPUSTAT.InInterleaved480iMode())
          m_crtc_state.interlaced_display_field = m_crtc_state.interlaced_field ^ 1u;
        else
          m_crtc_state.interlaced_display_field = 0;
      }

      timers_set_gate(HBLANK_TIMER_INDEX, new_vblank);
      m_crtc_state.in_vblank = new_vblank;
    }

    // past the end of vblank?
    if (m_crtc_state.current_scanline == m_crtc_state.vertical_total)
    {
      // start the new frame
      m_crtc_state.current_scanline = 0;
      if (m_GPUSTAT.vertical_interlace)
      {
        m_crtc_state.interlaced_field ^= 1u;
        m_GPUSTAT.interlaced_field = !m_crtc_state.interlaced_field;
      }
      else
      {
        m_crtc_state.interlaced_field = 0;
        m_GPUSTAT.interlaced_field = 0u; // new GPU = 1, old GPU = 0
      }
    }
  }

  // alternating even line bit in 240-line mode
  if (m_GPUSTAT.InInterleaved480iMode())
  {
    m_crtc_state.active_line_lsb =
      static_cast<uint8_t>((m_crtc_state.regs.Y + static_cast<uint32_t>(m_crtc_state.interlaced_display_field)) & uint32_t(1));
    m_GPUSTAT.display_line_lsb = static_cast<bool>((m_crtc_state.regs.Y + (static_cast<uint8_t>(!m_crtc_state.in_vblank) & m_crtc_state.interlaced_display_field)) & uint32_t(1));
  }
  else
  {
    m_crtc_state.active_line_lsb = 0;
    m_GPUSTAT.display_line_lsb = static_cast<bool>((m_crtc_state.regs.Y + m_crtc_state.current_scanline) & uint32_t(1));
  }

  UpdateCRTCTickEvent();
}

void GPU::CommandTickEvent(TickCount ticks)
{
  m_pending_command_ticks -= SystemTicksToGPUTicks(ticks);
  timing_event_deactivate(&m_command_tick_event);

  // we can be syncing if this came from a DMA write. recursively executing commands would be bad.
  if (!m_syncing)
    ExecuteCommands();

  UpdateGPUIdle();

  if (m_pending_command_ticks <= 0)
    m_pending_command_ticks = 0;
  else
    timing_event_set_interval_and_schedule(&m_command_tick_event, GPUTicksToSystemTicks(m_pending_command_ticks));
}

void GPU::UpdateCommandTickEvent()
{
  if (m_pending_command_ticks <= 0)
    timing_event_deactivate(&m_command_tick_event);
  else if (!m_command_tick_event.active)
    timing_event_set_interval_and_schedule(&m_command_tick_event, GPUTicksToSystemTicks(m_pending_command_ticks));
}

bool GPU::ConvertScreenCoordinatesToBeamTicksAndLines(int32_t window_x, int32_t window_y, float x_scale, float y_scale,
                                                      uint32_t* out_tick, uint32_t* out_line) const
{
  auto [display_x, display_y] = m_host_display->ConvertWindowCoordinatesToDisplayCoordinates(
    window_x, window_y, m_host_display->GetWindowWidth(), m_host_display->GetWindowHeight(), 0 /* display top margin */);

  if (x_scale != 1.0f)
  {
    const float dw = static_cast<float>(m_crtc_state.display_width);
    float scaled_x = ((display_x / dw) * 2.0f) - 1.0f; // 0..1 -> -1..1
    scaled_x *= x_scale;
    display_x = (((scaled_x + 1.0f) * 0.5f) * dw); // -1..1 -> 0..1
  }

  if (y_scale != 1.0f)
  {
    const float dh = static_cast<float>(m_crtc_state.display_height);
    float scaled_y = ((display_y / dh) * 2.0f) - 1.0f; // 0..1 -> -1..1
    scaled_y *= y_scale;
    display_y = (((scaled_y + 1.0f) * 0.5f) * dh); // -1..1 -> 0..1
  }

  if (display_x < 0 || static_cast<uint32_t>(display_x) >= m_crtc_state.display_width || display_y < 0 ||
      static_cast<uint32_t>(display_y) >= m_crtc_state.display_height)
    return false;

  *out_line = (static_cast<uint32_t>(std::round(display_y)) >> static_cast<uint8_t>(m_GPUSTAT.vertical_interlace)) +
              m_crtc_state.vertical_visible_start;
  *out_tick = static_cast<uint32_t>(std::round(display_x * static_cast<float>(m_crtc_state.dot_clock_divider))) +
              m_crtc_state.horizontal_visible_start;
  return true;
}

uint32_t GPU::ReadGPUREAD()
{
  if (m_blitter_state != BlitterState::ReadingVRAM)
    return m_GPUREAD_latch;

  // Read two pixels out of VRAM and combine them. Zero fill odd pixel counts.
  uint32_t value = 0;
  for (uint32_t i = 0; i < 2; i++)
  {
    // Read with correct wrap-around behavior.
    const uint16_t read_x = (m_vram_transfer.x + m_vram_transfer.col) % VRAM_WIDTH;
    const uint16_t read_y = (m_vram_transfer.y + m_vram_transfer.row) % VRAM_HEIGHT;
    value |= static_cast<uint32_t>(m_vram_ptr[read_y * VRAM_WIDTH + read_x]) << (i * 16);

    if (++m_vram_transfer.col == m_vram_transfer.width)
    {
      m_vram_transfer.col = 0;

      if (++m_vram_transfer.row == m_vram_transfer.height)
      {
        m_vram_transfer = {};
        m_blitter_state = BlitterState::Idle;

        // end of transfer, catch up on any commands which were written (unlikely)
        ExecuteCommands();
        UpdateCommandTickEvent();
        break;
      }
    }
  }

  m_GPUREAD_latch = value;
  return value;
}

void GPU::WriteGP1(uint32_t value)
{
  const uint32_t command = (value >> 24) & 0x3Fu;
  const uint32_t param = value & UINT32_C(0x00FFFFFF);
  switch (command)
  {
    case 0x00: // Reset GPU
    {
      timing_event_invoke_early(&m_command_tick_event, false);
      SynchronizeCRTC();
      SoftReset();
    }
    break;

    case 0x01: // Clear FIFO
    {
      timing_event_invoke_early(&m_command_tick_event, false);
      SynchronizeCRTC();

      // flush partial writes
      if (m_blitter_state == BlitterState::WritingVRAM)
        FinishVRAMWrite();

      m_blitter_state = BlitterState::Idle;
      m_command_total_words = 0;
      m_vram_transfer = {};
      m_fifo.Clear();
      m_blit_buffer.clear();
      m_blit_remaining_words = 0;
      m_pending_command_ticks = 0;
      timing_event_deactivate(&m_command_tick_event);
      UpdateDMARequest();
      UpdateGPUIdle();
    }
    break;

    case 0x02: // Acknowledge Interrupt
    {
      m_GPUSTAT.interrupt_request = false;
    }
    break;

    case 0x03: // Display on/off
    {
      const bool disable = static_cast<bool>(value & 0x01);
      SynchronizeCRTC();

      if (!m_GPUSTAT.display_disable && disable && m_GPUSTAT.vertical_interlace && !m_force_progressive_scan)
        ClearDisplay();

      m_GPUSTAT.display_disable = disable;
    }
    break;

    case 0x04: // DMA Direction
    {
      if (m_GPUSTAT.dma_direction != static_cast<DMADirection>(param))
      {
        m_GPUSTAT.dma_direction = static_cast<DMADirection>(param);
        UpdateDMARequest();
      }
    }
    break;

    case 0x05: // Set display start address
    {
      const uint32_t new_value = param & CRTCState::Regs::DISPLAY_ADDRESS_START_MASK;

      if (m_crtc_state.regs.display_address_start != new_value)
      {
        SynchronizeCRTC();
        m_crtc_state.regs.display_address_start = new_value;
        UpdateCRTCDisplayParameters();
      }
    }
    break;

    case 0x06: // Set horizontal display range
    {
      const uint32_t new_value = param & CRTCState::Regs::HORIZONTAL_DISPLAY_RANGE_MASK;

      if (m_crtc_state.regs.horizontal_display_range != new_value)
      {
        SynchronizeCRTC();
        m_crtc_state.regs.horizontal_display_range = new_value;
        UpdateCRTCConfig();
      }
    }
    break;

    case 0x07: // Set vertical display range
    {
      const uint32_t new_value = param & CRTCState::Regs::VERTICAL_DISPLAY_RANGE_MASK;

      if (m_crtc_state.regs.vertical_display_range != new_value)
      {
        SynchronizeCRTC();
        m_crtc_state.regs.vertical_display_range = new_value;
        UpdateCRTCConfig();
      }
    }
    break;

    case 0x08: // Set display mode
    {
      union GP1_08h
      {
        uint32_t bits;

        BitField<uint32_t, uint8_t, 0, 2> horizontal_resolution_1;
        BitField<uint32_t, bool, 2, 1> vertical_resolution;
        BitField<uint32_t, bool, 3, 1> pal_mode;
        BitField<uint32_t, bool, 4, 1> display_area_color_depth;
        BitField<uint32_t, bool, 5, 1> vertical_interlace;
        BitField<uint32_t, bool, 6, 1> horizontal_resolution_2;
        BitField<uint32_t, bool, 7, 1> reverse_flag;
      };

      const GP1_08h dm{param};
      GPUSTAT new_GPUSTAT{m_GPUSTAT.bits};
      new_GPUSTAT.horizontal_resolution_1 = dm.horizontal_resolution_1;
      new_GPUSTAT.vertical_resolution = dm.vertical_resolution;
      new_GPUSTAT.pal_mode = dm.pal_mode;
      new_GPUSTAT.display_area_color_depth_24 = dm.display_area_color_depth;
      new_GPUSTAT.vertical_interlace = dm.vertical_interlace;
      new_GPUSTAT.horizontal_resolution_2 = dm.horizontal_resolution_2;
      new_GPUSTAT.reverse_flag = dm.reverse_flag;

      if (!m_GPUSTAT.vertical_interlace && dm.vertical_interlace && !m_force_progressive_scan)
      {
        // bit of a hack, technically we should pull the previous frame in, but this may not exist anymore
        ClearDisplay();
      }

      if (m_GPUSTAT.bits != new_GPUSTAT.bits)
      {
        // Have to be careful when setting this because Synchronize() can modify GPUSTAT.
        static constexpr uint32_t SET_MASK = UINT32_C(0b00000000011111110100000000000000);
        timing_event_invoke_early(&m_command_tick_event, false);
        SynchronizeCRTC();
        m_GPUSTAT.bits = (m_GPUSTAT.bits & ~SET_MASK) | (new_GPUSTAT.bits & SET_MASK);
        UpdateCRTCConfig();
      }
    }
    break;

    case 0x09: // Allow texture disable
    {
      m_set_texture_disable_mask = static_cast<bool>(param & 0x01);
    }
    break;

    case 0x10:
    case 0x11:
    case 0x12:
    case 0x13:
    case 0x14:
    case 0x15:
    case 0x16:
    case 0x17:
    case 0x18:
    case 0x19:
    case 0x1A:
    case 0x1B:
    case 0x1C:
    case 0x1D:
    case 0x1E:
    case 0x1F:
    {
	    const uint8_t subcommand = static_cast<uint8_t>(value & 0x07);
	    switch (subcommand)
	    {
		    case 0x00:
		    case 0x01:
		    case 0x06:
		    case 0x07:
			    // leave GPUREAD intact
			    break;

		    case 0x02: // Get Texture Window
			    {
				    m_GPUREAD_latch = m_draw_mode.texture_window_value;
			    }
			    break;

		    case 0x03: // Get Draw Area Top Left
			    {
				    m_GPUREAD_latch =
					    ((m_drawing_area.left & UINT32_C(0b1111111111)) | ((m_drawing_area.top & UINT32_C(0b1111111111)) << 10));
			    }
			    break;

		    case 0x04: // Get Draw Area Bottom Right
			    {
				    m_GPUREAD_latch =
					    ((m_drawing_area.right & UINT32_C(0b1111111111)) | ((m_drawing_area.bottom & UINT32_C(0b1111111111)) << 10));
			    }
			    break;

		    case 0x05: // Get Drawing Offset
			    {
				    m_GPUREAD_latch =
					    ((m_drawing_offset.x & INT32_C(0b11111111111)) | ((m_drawing_offset.y & INT32_C(0b11111111111)) << 11));
			    }
			    break;

		    default:
			    break;
	    }
    }
    break;

    default:
      break;
  }
}

void GPU::ClearDisplay() {}

void GPU::UpdateDisplay() {}

void GPU::ReadVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {}

void GPU::FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color)
{
  const uint16_t color16 = VRAMRGBA8888ToRGBA5551(color);
  if ((x + width) <= VRAM_WIDTH && !IsInterlacedRenderingEnabled())
  {
    for (uint32_t yoffs = 0; yoffs < height; yoffs++)
    {
      const uint32_t row = (y + yoffs) % VRAM_HEIGHT;
      std::fill_n(&m_vram_ptr[row * VRAM_WIDTH + x], width, color16);
    }
  }
  else if (IsInterlacedRenderingEnabled())
  {
    // Hardware tests show that fills seem to break on the first two lines when the offset matches the displayed field.
    if (IsCRTCScanlinePending())
      SynchronizeCRTC();

    const uint32_t active_field = GetActiveLineLSB();
    for (uint32_t yoffs = 0; yoffs < height; yoffs++)
    {
      const uint32_t row = (y + yoffs) % VRAM_HEIGHT;
      if ((row & uint32_t(1)) == active_field)
        continue;

      uint16_t* row_ptr = &m_vram_ptr[row * VRAM_WIDTH];
      for (uint32_t xoffs = 0; xoffs < width; xoffs++)
      {
        const uint32_t col = (x + xoffs) % VRAM_WIDTH;
        row_ptr[col] = color16;
      }
    }
  }
  else
  {
    for (uint32_t yoffs = 0; yoffs < height; yoffs++)
    {
      const uint32_t row = (y + yoffs) % VRAM_HEIGHT;
      uint16_t* row_ptr = &m_vram_ptr[row * VRAM_WIDTH];
      for (uint32_t xoffs = 0; xoffs < width; xoffs++)
      {
        const uint32_t col = (x + xoffs) % VRAM_WIDTH;
        row_ptr[col] = color16;
      }
    }
  }
}

void GPU::UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask, bool check_mask)
{
  // Fast path when the copy is not oversized.
  if ((x + width) <= VRAM_WIDTH && (y + height) <= VRAM_HEIGHT && !set_mask && !check_mask)
  {
    const uint16_t* src_ptr = static_cast<const uint16_t*>(data);
    uint16_t* dst_ptr = &m_vram_ptr[y * VRAM_WIDTH + x];
    for (uint32_t yoffs = 0; yoffs < height; yoffs++)
    {
      std::copy_n(src_ptr, width, dst_ptr);
      src_ptr += width;
      dst_ptr += VRAM_WIDTH;
    }
  }
  else
  {
    // Slow path when we need to handle wrap-around.
    // During transfer/render operations, if ((dst_pixel & mask_and) == 0) { pixel = src_pixel | mask_or }
    const uint16_t* src_ptr = static_cast<const uint16_t*>(data);
    const uint16_t mask_and = check_mask ? 0x8000 : 0;
    const uint16_t mask_or = set_mask ? 0x8000 : 0;

    for (uint32_t row = 0; row < height;)
    {
      uint16_t* dst_row_ptr = &m_vram_ptr[((y + row++) % VRAM_HEIGHT) * VRAM_WIDTH];
      for (uint32_t col = 0; col < width;)
      {
        // TODO: Handle unaligned reads...
        uint16_t* pixel_ptr = &dst_row_ptr[(x + col++) % VRAM_WIDTH];
        /* A protected pixel uses up its word of the image all the same. */
        const uint16_t src_pixel = *(src_ptr++);
        if (((*pixel_ptr) & mask_and) == 0)
          *pixel_ptr = src_pixel | mask_or;
      }
    }
  }
}

void GPU::CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height)
{
  // Break up oversized copies. This behavior has not been verified on console.
  if ((src_x + width) > VRAM_WIDTH || (dst_x + width) > VRAM_WIDTH)
  {
    uint32_t remaining_rows = height;
    uint32_t current_src_y = src_y;
    uint32_t current_dst_y = dst_y;
    while (remaining_rows > 0)
    {
      const uint32_t rows_to_copy =
        std::min<uint32_t>(remaining_rows, std::min<uint32_t>(VRAM_HEIGHT - current_src_y, VRAM_HEIGHT - current_dst_y));

      uint32_t remaining_columns = width;
      uint32_t current_src_x = src_x;
      uint32_t current_dst_x = dst_x;
      while (remaining_columns > 0)
      {
        const uint32_t columns_to_copy =
          std::min<uint32_t>(remaining_columns, std::min<uint32_t>(VRAM_WIDTH - current_src_x, VRAM_WIDTH - current_dst_x));
        CopyVRAM(current_src_x, current_src_y, current_dst_x, current_dst_y, columns_to_copy, rows_to_copy);
        current_src_x = (current_src_x + columns_to_copy) % VRAM_WIDTH;
        current_dst_x = (current_dst_x + columns_to_copy) % VRAM_WIDTH;
        remaining_columns -= columns_to_copy;
      }

      current_src_y = (current_src_y + rows_to_copy) % VRAM_HEIGHT;
      current_dst_y = (current_dst_y + rows_to_copy) % VRAM_HEIGHT;
      remaining_rows -= rows_to_copy;
    }

    return;
  }

  // This doesn't have a fast path, but do we really need one? It's not common.
  const uint16_t mask_and = m_GPUSTAT.GetMaskAND();
  const uint16_t mask_or = m_GPUSTAT.GetMaskOR();

  // Copy in reverse when src_x < dst_x, this is verified on console.
  if (src_x < dst_x || ((src_x + width - 1) % VRAM_WIDTH) < ((dst_x + width - 1) % VRAM_WIDTH))
  {
    for (uint32_t row = 0; row < height; row++)
    {
      const uint16_t* src_row_ptr = &m_vram_ptr[((src_y + row) % VRAM_HEIGHT) * VRAM_WIDTH];
      uint16_t* dst_row_ptr = &m_vram_ptr[((dst_y + row) % VRAM_HEIGHT) * VRAM_WIDTH];

      for (int32_t col = static_cast<int32_t>(width - 1); col >= 0; col--)
      {
        const uint16_t src_pixel = src_row_ptr[(src_x + static_cast<uint32_t>(col)) % VRAM_WIDTH];
        uint16_t* dst_pixel_ptr = &dst_row_ptr[(dst_x + static_cast<uint32_t>(col)) % VRAM_WIDTH];
        if ((*dst_pixel_ptr & mask_and) == 0)
          *dst_pixel_ptr = src_pixel | mask_or;
      }
    }
  }
  else
  {
    for (uint32_t row = 0; row < height; row++)
    {
      const uint16_t* src_row_ptr = &m_vram_ptr[((src_y + row) % VRAM_HEIGHT) * VRAM_WIDTH];
      uint16_t* dst_row_ptr = &m_vram_ptr[((dst_y + row) % VRAM_HEIGHT) * VRAM_WIDTH];

      for (uint32_t col = 0; col < width; col++)
      {
        const uint16_t src_pixel = src_row_ptr[(src_x + col) % VRAM_WIDTH];
        uint16_t* dst_pixel_ptr = &dst_row_ptr[(dst_x + col) % VRAM_WIDTH];
        if ((*dst_pixel_ptr & mask_and) == 0)
          *dst_pixel_ptr = src_pixel | mask_or;
      }
    }
  }
}

void GPU::DispatchRenderCommand() {}

void GPU::FlushRender() {}

void GPU::SetDrawMode(uint16_t value)
{
  GPUDrawModeReg new_mode_reg{static_cast<uint16_t>(value & GPUDrawModeReg::MASK)};
  if (!m_set_texture_disable_mask)
    new_mode_reg.texture_disable = false;

  if (new_mode_reg.bits == m_draw_mode.mode_reg.bits)
    return;

  if ((new_mode_reg.bits & GPUDrawModeReg::TEXTURE_PAGE_MASK) !=
      (m_draw_mode.mode_reg.bits & GPUDrawModeReg::TEXTURE_PAGE_MASK))
  {
    m_draw_mode.texture_page_x = new_mode_reg.GetTexturePageBaseX();
    m_draw_mode.texture_page_y = new_mode_reg.GetTexturePageBaseY();
    m_draw_mode.texture_page_changed = true;
  }

  m_draw_mode.mode_reg.bits = new_mode_reg.bits;

  if (m_GPUSTAT.draw_to_displayed_field != new_mode_reg.draw_to_displayed_field)
    FlushRender();

  // Bits 0..10 are returned in the GPU status register.
  m_GPUSTAT.bits = (m_GPUSTAT.bits & ~(GPUDrawModeReg::GPUSTAT_MASK)) |
                   (static_cast<uint32_t>(new_mode_reg.bits) & GPUDrawModeReg::GPUSTAT_MASK);
  m_GPUSTAT.texture_disable = m_draw_mode.mode_reg.texture_disable;
}

void GPU::SetTexturePalette(uint16_t value)
{
  value &= DrawMode::PALETTE_MASK;
  if (m_draw_mode.palette_reg == value)
    return;

  m_draw_mode.texture_palette_x = static_cast<uint32_t>(value & 0x3F) * 16;
  m_draw_mode.texture_palette_y = static_cast<uint32_t>(value >> 6);
  m_draw_mode.palette_reg = value;
  m_draw_mode.texture_page_changed = true;
}

void GPU::SetTextureWindow(uint32_t value)
{
  value &= DrawMode::TEXTURE_WINDOW_MASK;
  if (m_draw_mode.texture_window_value == value)
    return;

  FlushRender();

  const uint8_t mask_x = static_cast<uint8_t>(value & UINT32_C(0x1F));
  const uint8_t mask_y = static_cast<uint8_t>((value >> 5) & UINT32_C(0x1F));
  const uint8_t offset_x = static_cast<uint8_t>((value >> 10) & UINT32_C(0x1F));
  const uint8_t offset_y = static_cast<uint8_t>((value >> 15) & UINT32_C(0x1F));

  m_draw_mode.texture_window.and_x = ~(mask_x * 8);
  m_draw_mode.texture_window.and_y = ~(mask_y * 8);
  m_draw_mode.texture_window.or_x = (offset_x & mask_x) * 8u;
  m_draw_mode.texture_window.or_y = (offset_y & mask_y) * 8u;
  m_draw_mode.texture_window_value = value;
  m_draw_mode.texture_window_changed = true;
}

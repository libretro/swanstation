#include "c_bridge.h"

#include "bus.h"
#include "cpu_code_cache.h"
#include "cpu_core_private.h"
#include "gpu.h"
#include "gte.h"
#include "host_display.h"
#include "pgxp.h"
#include "settings.h"
#include "system.h"
#include "texture_replacements.h"

#include <cstring>

void cpu_raise_exception(uint32_t excode)
{
  CPU::RaiseException(static_cast<CPU::Exception>(excode));
}

void cpu_raise_exception_at(uint32_t cause, uint32_t epc)
{
  CPU::RaiseException(cause, epc);
}

void cpu_update_fastmem_base(void)
{
  CPU::UpdateFastmemBase();
}

void cpu_code_cache_invalidate_page(uint32_t page_index)
{
  CPU::CodeCache::InvalidateBlocksWithPageIndex(page_index);
}

uint32_t gpu_read_register(uint32_t offset)
{
  return g_gpu->ReadRegister(offset);
}

void gpu_write_register(uint32_t offset, uint32_t value)
{
  g_gpu->WriteRegister(offset, value);
}

void cpu_code_cache_invalidate_code_pages(PhysicalMemoryAddress address, uint32_t word_count)
{
  CPU::CodeCache::InvalidateCodePages(address, word_count);
}

bool gpu_is_crtc_scanline_pending(void)
{
  return g_gpu->IsCRTCScanlinePending();
}

void gpu_synchronize_crtc(void)
{
  g_gpu->SynchronizeCRTC();
}

void gpu_dma_read(uint32_t* words, uint32_t word_count)
{
  g_gpu->DMARead(words, word_count);
}

void gpu_dma_write_ram(uint32_t address, uint32_t increment, uint32_t mask, uint32_t word_count)
{
  if (!g_gpu->BeginDMAWrite())
    return;

  const uint8_t* ram_pointer = g_ram;
  for (uint32_t i = 0; i < word_count; i++)
  {
    uint32_t value;
    std::memcpy(&value, &ram_pointer[address], sizeof(uint32_t));
    g_gpu->DMAWrite(address, value);
    address = (address + increment) & mask;
  }
  g_gpu->EndDMAWrite();
}

bool gpu_convert_screen_coordinates_to_beam(int32_t window_x, int32_t window_y, float x_scale, float y_scale,
                                            uint32_t* tick, uint32_t* line)
{
  return g_gpu->ConvertScreenCoordinatesToBeamTicksAndLines(window_x, window_y, x_scale, y_scale, tick, line);
}

TickCount gpu_crtc_frequency(void)
{
  return g_gpu->GetCRTCFrequency();
}

/* The C side holds these as types of its own. */
static inline HostDisplayTexture** TexturePointer(host_display_texture_t** texture)
{
  return reinterpret_cast<HostDisplayTexture**>(texture);
}

static inline HostDisplay* CurrentDisplay()
{
  return reinterpret_cast<HostDisplay*>(g_host_display);
}

host_display_t* g_host_display;

void cpu_initialize(void)
{
  CPU::Initialize();
}

void cpu_shutdown(void)
{
  CPU::Shutdown();
}

void cpu_reset(void)
{
  CPU::Reset();
}

bool cpu_do_state(state_wrapper_t* sw)
{
  return CPU::DoState(sw);
}

void cpu_execute(void)
{
  if (g_state.use_debug_dispatcher)
    CPU::ExecuteDebug();
  else if (g_settings.cpu_execution_mode == CPU_EXECUTION_MODE_INTERPRETER)
    CPU::Execute();
#ifdef WITH_RECOMPILER
  else if (g_settings.cpu_execution_mode == CPU_EXECUTION_MODE_RECOMPILER)
    CPU::CodeCache::ExecuteRecompiler();
#endif
  else
    CPU::CodeCache::Execute();
}

void cpu_code_cache_initialize(void)
{
  CPU::CodeCache::Initialize();
}

void cpu_code_cache_shutdown(void)
{
  CPU::CodeCache::Shutdown();
}

void cpu_code_cache_reinitialize(void)
{
  CPU::CodeCache::Reinitialize();
}

void cpu_code_cache_flush(void)
{
  CPU::CodeCache::Flush();
}

void cpu_code_cache_invalidate_all(void)
{
  CPU::CodeCache::InvalidateAll();
}

void gte_update_aspect_ratio(void)
{
  GTE::UpdateAspectRatio();
}

void pgxp_initialize(void)
{
  PGXP::Initialize();
}

void pgxp_reset(void)
{
  PGXP::Reset();
}

void pgxp_shutdown(void)
{
  PGXP::Shutdown();
}

bool gpu_create(GPURenderer renderer)
{
  switch (renderer)
  {
    case GPU_RENDERER_HARDWARE_OPENGL:
      g_gpu = GPU::CreateHardwareOpenGLRenderer();
      break;

    case GPU_RENDERER_HARDWARE_VULKAN:
      g_gpu = GPU::CreateHardwareVulkanRenderer();
      break;

#ifdef __SWITCH__
    case GPU_RENDERER_HARDWARE_DEKO3D:
      g_gpu = GPU::CreateHardwareDeko3DRenderer();
      break;
#endif

#ifdef _WIN32
    case GPU_RENDERER_HARDWARE_D3D11:
      g_gpu = GPU::CreateHardwareD3D11Renderer();
      break;
#ifdef USE_D3D12
    case GPU_RENDERER_HARDWARE_D3D12:
      g_gpu = GPU::CreateHardwareD3D12Renderer();
      break;
#endif
#endif

    case GPU_RENDERER_SOFTWARE:
    default:
      g_gpu = GPU::CreateSoftwareRenderer();
      break;
  }

  if (g_gpu && g_gpu->Initialize(CurrentDisplay()))
    return true;

  g_gpu.reset();
  return false;
}

void gpu_destroy(void)
{
  g_gpu.reset();
}

void gpu_reset(void)
{
  g_gpu->Reset(true);
}

bool gpu_do_state(state_wrapper_t* sw, host_display_texture_t** vram_texture, bool update_display)
{
  return g_gpu->DoState(sw, TexturePointer(vram_texture), update_display);
}

void gpu_update_settings(void)
{
  g_gpu->UpdateSettings();
}

void gpu_cpu_clock_changed(void)
{
  g_gpu->CPUClockChanged();
}

void gpu_restore_graphics_api_state(void)
{
  g_gpu->RestoreGraphicsAPIState();
}

void gpu_reset_graphics_api_state(void)
{
  g_gpu->ResetGraphicsAPIState();
}

void texture_replacements_set_game(const char* code)
{
  g_texture_replacements.SetGameID(code);
}

void texture_replacements_reload(void)
{
  g_texture_replacements.Reload();
}

void texture_replacements_shutdown(void)
{
  g_texture_replacements.Shutdown();
}

void host_display_texture_destroy(host_display_texture_t* texture)
{
  delete reinterpret_cast<HostDisplayTexture*>(texture);
}

uint32_t host_display_window_size(void)
{
  const HostDisplay* display = CurrentDisplay();
  return display ? HOST_SIZE(display->GetWindowWidth(), display->GetWindowHeight()) : 0;
}

void host_display_get_mouse_position(int32_t* x, int32_t* y)
{
  const HostDisplay* display = CurrentDisplay();
  *x = display ? display->GetMousePositionX() : 0;
  *y = display ? display->GetMousePositionY() : 0;
}

void host_display_set_mouse_position(int32_t x, int32_t y)
{
  HostDisplay* display = CurrentDisplay();
  if (!display)
    return;
  if (x != display->GetMousePositionX() || y != display->GetMousePositionY())
    system_set_runahead_replay_flag();
  display->SetMousePosition(x, y);
}

void host_display_set_lightgun_state(int16_t raw_x, int16_t raw_y, bool offscreen)
{
  HostDisplay* display = CurrentDisplay();
  if (display)
    display->SetLightgunState(raw_x, raw_y, offscreen);
}

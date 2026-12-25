#include "c_bridge.h"

#include "cpu_code_cache.h"
#include "cpu_core_private.h"
#include "gte.h"
#include "host_display.h"
#include "pgxp.h"
#include "settings.h"
#include "system.h"
#include "texture_replacements.h"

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

void cpu_code_cache_invalidate_code_pages(PhysicalMemoryAddress address, uint32_t word_count)
{
  CPU::CodeCache::InvalidateCodePages(address, word_count);
}

/* The C side holds these as types of its own. */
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

#include "c_bridge.h"

#include "cpu_code_cache.h"
#include "cpu_core_private.h"
#include "gte.h"
#include "pgxp.h"
#include "settings.h"
#include "system.h"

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

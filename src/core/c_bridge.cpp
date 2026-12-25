#include "c_bridge.h"

#include "bus.h"
#include "cdrom.h"
#include "cpu_code_cache.h"
#include "gpu.h"
#include "controller.h"
#include "settings.h"
#include "spu.h"
#include "system.h"

#include <cstring>

void cpu_code_cache_invalidate_code_pages(PhysicalMemoryAddress address, uint32_t word_count)
{
  CPU::CodeCache::InvalidateCodePages(address, word_count);
}

TickCount system_max_slice_ticks(void)
{
  return System::GetMaxSliceTicks();
}

TickCount system_ticks_per_second(void)
{
  return System::g_ticks_per_second;
}

TickCount system_scale_ticks_to_overclock(TickCount ticks)
{
  return System::ScaleTicksToOverclock(ticks);
}

TickCount system_unscale_ticks_to_overclock(TickCount ticks, TickCount* remainder)
{
  if (!g_settings.cpu_overclock_active)
    return ticks;

  const uint64_t num = (static_cast<uint32_t>(ticks) * static_cast<uint64_t>(g_settings.cpu_overclock_denominator)) +
                       static_cast<uint32_t>(*remainder);
  *remainder = static_cast<uint32_t>(num % g_settings.cpu_overclock_numerator);
  return static_cast<uint32_t>(num / g_settings.cpu_overclock_numerator);
}

TickCount settings_dma_max_slice_ticks(void)
{
  return g_settings.dma_max_slice_ticks;
}

TickCount settings_dma_halt_ticks(void)
{
  return g_settings.dma_halt_ticks;
}

bool settings_use_old_mdec_routines(void)
{
  return g_settings.use_old_mdec_routines;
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

void cdrom_dma_read(uint32_t* words, uint32_t word_count)
{
  g_cdrom.DMARead(words, word_count);
}

void spu_dma_read(uint32_t* words, uint32_t word_count)
{
  g_spu.DMARead(words, word_count);
}

void spu_dma_write(const uint32_t* words, uint32_t word_count)
{
  g_spu.DMAWrite(words, word_count);
}

void controller_destroy(void* controller)
{
  delete static_cast<Controller*>(controller);
}

void controller_reset(void* controller)
{
  static_cast<Controller*>(controller)->Reset();
}

void controller_reset_transfer_state(void* controller)
{
  static_cast<Controller*>(controller)->ResetTransferState();
}

bool controller_transfer(void* controller, uint8_t data_in, uint8_t* data_out)
{
  return static_cast<Controller*>(controller)->Transfer(data_in, data_out);
}

uint32_t controller_type_of(void* controller)
{
  return static_cast<uint32_t>(static_cast<Controller*>(controller)->GetType());
}

bool controller_do_state(void* controller, state_wrapper_t* sw)
{
  return static_cast<Controller*>(controller)->DoState(sw, false);
}

bool controller_do_state_of_type(uint32_t type, uint32_t index, state_wrapper_t* sw)
{
  Controller* const dummy = Controller::Create(static_cast<ControllerType>(type), index).release();
  if (!dummy)
    return true;

  const bool result = dummy->DoState(sw, false);
  delete dummy;
  return result;
}

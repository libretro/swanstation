#include "c_bridge.h"

#include "bus.h"
#include "cdrom.h"
#include "cpu_code_cache.h"
#include "gpu.h"
#include "pad.h"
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

bool pad_is_transmitting(void)
{
  return g_pad.IsTransmitting();
}

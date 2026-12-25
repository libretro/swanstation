#include "c_bridge.h"

#include "bus.h"
#include "cpu_code_cache.h"
#include "gpu.h"
#include "host_display.h"
#include "host_interface.h"
#include "settings.h"
#include "system.h"

#include <cstring>

#include <compat/strl.h>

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

bool settings_audio_fast_hook(void)
{
  return g_settings.audio_fast_hook;
}

uint32_t settings_cdrom_readahead_sectors(void)
{
  return g_settings.cdrom_readahead_sectors;
}

uint32_t settings_cdrom_read_speedup(void)
{
  return g_settings.cdrom_read_speedup;
}

uint32_t settings_cdrom_seek_speedup(void)
{
  return g_settings.cdrom_seek_speedup;
}

bool settings_cdrom_region_check(void)
{
  return g_settings.cdrom_region_check;
}

bool settings_cdrom_mute_cd_audio(void)
{
  return g_settings.cdrom_mute_cd_audio;
}

int system_region(void)
{
  return static_cast<int>(System::GetRegion());
}

int system_console_region_for_disc_region(int disc_region)
{
  return static_cast<int>(System::GetConsoleRegionForDiscRegion(static_cast<DiscRegion>(disc_region)));
}

int system_disc_region_for_image(cd_image_t* image)
{
  return static_cast<int>(System::GetRegionForImage(image));
}

void settings_get_cpu_overclock(bool* active, uint32_t* numerator, uint32_t* denominator)
{
  *active = g_settings.cpu_overclock_active;
  *numerator = g_settings.cpu_overclock_numerator;
  *denominator = g_settings.cpu_overclock_denominator;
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

bool gpu_convert_screen_coordinates_to_beam(int32_t window_x, int32_t window_y, float x_scale, float y_scale,
                                            uint32_t* tick, uint32_t* line)
{
  return g_gpu->ConvertScreenCoordinatesToBeamTicksAndLines(window_x, window_y, x_scale, y_scale, tick, line);
}

TickCount gpu_crtc_frequency(void)
{
  return g_gpu->GetCRTCFrequency();
}

void host_controller_message(const char* format, unsigned number)
{
  g_host_interface->AddFormattedOSDMessage(5.0f, format, number);
}

bool host_get_bool_setting(const char* section, const char* key, bool default_value)
{
  return g_host_interface->GetBoolSettingValue(section, key, default_value);
}

int32_t host_get_int_setting(const char* section, const char* key, int32_t default_value)
{
  return g_host_interface->GetIntSettingValue(section, key, default_value);
}

float host_get_float_setting(const char* section, const char* key, float default_value)
{
  return g_host_interface->GetFloatSettingValue(section, key, default_value);
}

void host_get_string_setting(const char* section, const char* key, char* value, size_t size)
{
  strlcpy(value, g_host_interface->GetStringSettingValue(section, key).c_str(), size);
}

uint32_t settings_controller_analog_combo(void)
{
  return g_settings.controller_analog_combo;
}

bool settings_controller_enable_rumble(void)
{
  return g_settings.controller_enable_rumble;
}

void host_display_get_window_size(uint32_t* width, uint32_t* height)
{
  const HostDisplay* display = g_host_interface->GetDisplay();
  *width = display->GetWindowWidth();
  *height = display->GetWindowHeight();
}

void host_display_get_mouse_position(int32_t* x, int32_t* y)
{
  const HostDisplay* display = g_host_interface->GetDisplay();
  *x = display->GetMousePositionX();
  *y = display->GetMousePositionY();
}

void host_display_set_mouse_position(int32_t x, int32_t y)
{
  HostDisplay* display = g_host_interface->GetDisplay();
  if (x != display->GetMousePositionX() || y != display->GetMousePositionY())
    System::SetRunaheadReplayFlag();
  display->SetMousePosition(x, y);
}

void host_display_set_lightgun_state(int16_t raw_x, int16_t raw_y, bool offscreen)
{
  g_host_interface->GetDisplay()->SetLightgunState(raw_x, raw_y, offscreen);
}

void system_set_runahead_replay_flag(void)
{
  System::SetRunaheadReplayFlag();
}

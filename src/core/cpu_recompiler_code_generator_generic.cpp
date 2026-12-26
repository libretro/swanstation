#include "bios.h"
#include "cpu_core.h"
#include "cpu_core_private.h"
#include "cpu_recompiler_code_generator.h"
#include "settings.h"

namespace CPU::Recompiler {

void CodeGenerator::EmitLoadGuestRegister(HostReg host_reg, Reg guest_reg)
{
  EmitLoadCPUStructField(host_reg, RegSize_32, CPU_STATE_GPR_OFFSET(static_cast<uint32_t>(guest_reg)));
}

void CodeGenerator::EmitStoreGuestRegister(Reg guest_reg, const Value& value)
{
  EmitStoreCPUStructField(CPU_STATE_GPR_OFFSET(static_cast<uint32_t>(guest_reg)), value);
}

void CodeGenerator::EmitStoreInterpreterLoadDelay(Reg reg, const Value& value)
{
  EmitStoreCPUStructField(offsetof(State, load_delay_reg), Value::FromConstantU8(static_cast<uint8_t>(reg)));
  EmitStoreCPUStructField(offsetof(State, load_delay_value), value);
  m_load_delay_dirty = true;
}

// What an access is most likely to be to. The code for that calls the core where it is not.
CodeGenerator::FastmemUse CodeGenerator::GetFastmemUse(const Value& address, const SpeculativeValue& address_spec)
{
  // A constant address that gets here is neither.
  if (!SETTINGS_USING_FASTMEM() || address.IsConstant() || SpeculativeIsCacheIsolated())
    return FastmemUse::None;
  if (!address_spec || bus_can_use_fastmem_for_address(*address_spec))
    return FastmemUse::RAM;
  if ((*address_spec & UINT32_C(0x7FFFFFFF) & DCACHE_LOCATION_MASK) == DCACHE_LOCATION)
    return FastmemUse::Scratchpad;
  // What copies or reads something out of the BIOS once is there for RAM too.
  if ((*address_spec & CPU_PHYSICAL_MEMORY_ADDRESS_MASK) - BIOS_BASE < BIOS_SIZE &&
      g_settings.cpu_fastmem_mode == CPU_FASTMEM_MODE_LUT)
    return FastmemUse::RAM;
  return FastmemUse::None;
}

Value CodeGenerator::EmitLoadGuestMemory(const CodeBlockInstruction& cbi, const Value& address,
                                         const SpeculativeValue& address_spec, RegSize size)
{
  if (address.IsConstant() && !SpeculativeIsCacheIsolated())
  {
    TickCount read_ticks;
    void* ptr = cpu_direct_read_pointer(
      static_cast<uint32_t>(address.constant_value),
      (size == RegSize_8) ? MEMORY_ACCESS_SIZE_BYTE :
                            ((size == RegSize_16) ? MEMORY_ACCESS_SIZE_HALFWORD : MEMORY_ACCESS_SIZE_WORD),
      &read_ticks);
    if (ptr)
    {
      Value result = m_register_cache.AllocateScratch(size);

#ifdef WITH_MMAP_FASTMEM
      if (SETTINGS_USING_FASTMEM() && g_settings.cpu_fastmem_mode == CPU_FASTMEM_MODE_MMAP &&
          BUS_IS_RAM_ADDRESS(static_cast<uint32_t>(address.constant_value)))
      {
        // have to mask away the high bits for mirrors, since we don't map them in fastmem
        EmitLoadGuestRAMFastmem(static_cast<uint32_t>(address.constant_value) & g_ram_mask, size, result);
      }
      else
#endif
      {
        EmitLoadGlobal(result.GetHostRegister(), size, ptr);
      }

      m_delayed_cycles_add += read_ticks;
      return result;
    }
  }

  Value result = m_register_cache.AllocateScratch(HostPointerSize);

  const FastmemUse use = GetFastmemUse(address, address_spec);
  if (use != FastmemUse::None)
  {
    EmitLoadGuestMemoryFastmem(cbi, address, size, result, use == FastmemUse::Scratchpad);
  }
  else
  {
    AddPendingCycles(true);
    m_register_cache.FlushCallerSavedGuestRegisters(true, true);
    EmitLoadGuestMemorySlowmem(cbi, address, size, result, false);
  }

  // Downcast to ignore upper 56/48/32 bits. This should be a noop.
  if (result.size != size)
  {
    switch (size)
    {
      case RegSize_8:
        ConvertValueSizeInPlace(&result, RegSize_8, false);
        break;

      case RegSize_16:
        ConvertValueSizeInPlace(&result, RegSize_16, false);
        break;

      case RegSize_32:
        ConvertValueSizeInPlace(&result, RegSize_32, false);
        break;

      default:
        break;
    }
  }

  return result;
}

void CodeGenerator::EmitStoreGuestMemory(const CodeBlockInstruction& cbi, const Value& address,
                                         const SpeculativeValue& address_spec, RegSize size, const Value& value)
{
  if (address.IsConstant() && !SpeculativeIsCacheIsolated())
  {
    void* ptr = cpu_direct_write_pointer(static_cast<uint32_t>(address.constant_value));
    if (ptr)
    {
      if (value.size != size)
        EmitStoreGlobal(ptr, value.ViewAsSize(size));
      else
        EmitStoreGlobal(ptr, value);

      return;
    }
  }

  const FastmemUse use = GetFastmemUse(address, address_spec);
  if (use != FastmemUse::None)
  {
    EmitStoreGuestMemoryFastmem(cbi, address, size, value, use == FastmemUse::Scratchpad);
  }
  else
  {
    AddPendingCycles(true);
    m_register_cache.FlushCallerSavedGuestRegisters(true, true);
    EmitStoreGuestMemorySlowmem(cbi, address, size, value, false);
  }
}

} // namespace CPU::Recompiler

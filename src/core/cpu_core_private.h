#pragma once
#include "bus.h"
#include "cpu_core.h"

namespace CPU {

// exceptions
void RaiseException(Exception excode);
void RaiseException(uint32_t CAUSE_bits, uint32_t EPC);

ALWAYS_INLINE bool HasPendingInterrupt()
{
  return CPU_HAS_PENDING_INTERRUPT();
}

ALWAYS_INLINE void CheckForPendingInterrupt()
{
  if (HasPendingInterrupt())
    g_state.downcount = 0;
}

void DispatchInterrupt();
void UpdateDebugDispatcherFlag();

ALWAYS_INLINE Segment GetSegmentForAddress(VirtualMemoryAddress address)
{
  switch ((address >> 29))
  {
    case 0x00: // KUSEG 0M-512M
    case 0x01: // KUSEG 512M-1024M
    case 0x02: // KUSEG 1024M-1536M
    case 0x03: // KUSEG 1536M-2048M
      return CPU_SEGMENT_KUSEG;

    case 0x04: // KSEG0 - physical memory cached
      return CPU_SEGMENT_KSEG0;

    case 0x05: // KSEG1 - physical memory uncached
      return CPU_SEGMENT_KSEG1;

    case 0x06: // KSEG2
    case 0x07: // KSEG2
    default:
      break;
  }
  return CPU_SEGMENT_KSEG2;
}

ALWAYS_INLINE PhysicalMemoryAddress VirtualAddressToPhysical(VirtualMemoryAddress address)
{
  return (address & CPU_PHYSICAL_MEMORY_ADDRESS_MASK);
}

ALWAYS_INLINE void AddGTETicks(TickCount ticks)
{
  g_state.gte_completion_tick = g_state.pending_ticks + ticks + 1;
}

ALWAYS_INLINE void StallUntilGTEComplete()
{
  g_state.pending_ticks =
    (g_state.gte_completion_tick > g_state.pending_ticks) ? g_state.gte_completion_tick : g_state.pending_ticks;
}

} // namespace CPU

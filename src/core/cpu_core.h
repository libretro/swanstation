#ifndef SWANSTATION_CORE_CPU_CORE_H
#define SWANSTATION_CORE_CPU_CORE_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "cpu_types.h"
#include "gte_types.h"

#define CPU_DCACHE_SIZE      0x00000400u
#define CPU_ICACHE_SIZE      0x00001000u
#define CPU_ICACHE_LINE_SIZE 16u
#define CPU_ICACHE_LINES     (CPU_ICACHE_SIZE / CPU_ICACHE_LINE_SIZE)

typedef union cpu_cache_control
{
   uint32_t bits;
   struct
   {
#ifdef MSB_FIRST
      uint32_t                   : 20;
      uint32_t icache_enable     : 1;
      uint32_t                   : 1;
      uint32_t icache_fill_size  : 2;
      uint32_t dcache_enable     : 1;
      uint32_t                   : 3;
      uint32_t dcache_scratchpad : 1;
      uint32_t tag_test_mode     : 1;
      uint32_t invalidate_mode   : 1;
      uint32_t lock_mode         : 1;
#else
      uint32_t lock_mode         : 1;
      uint32_t invalidate_mode   : 1;
      uint32_t tag_test_mode     : 1;
      uint32_t dcache_scratchpad : 1;
      uint32_t                   : 3;
      uint32_t dcache_enable     : 1;
      uint32_t icache_fill_size  : 2;
      uint32_t                   : 1;
      uint32_t icache_enable     : 1;
      uint32_t                   : 20;
#endif
   };
} cpu_cache_control_t;

/* Everything the CPU holds. Generated code addresses it from a base register, so what it uses
 * most comes first. */
typedef struct cpu_state
{
   /* ticks the CPU has executed */
   TickCount           downcount;
   TickCount           pending_ticks;
   TickCount           gte_completion_tick;

   cpu_registers_t      regs;
   cpu_cop0_registers_t cop0_regs;
   cpu_instruction_t    next_instruction;

   /* the instruction being executed, and where it is */
   cpu_instruction_t    current_instruction;
   uint32_t             current_instruction_pc;
   bool                 current_instruction_in_branch_delay_slot;
   bool                 current_instruction_was_branch_taken;
   bool                 next_instruction_is_branch_delay_slot;
   bool                 branch_was_taken;
   bool                 exception_raised;
   bool                 interrupt_delay;
   bool                 frame_done;

   /* load delays; CPU_REG_COUNT when there is none */
   cpu_reg_t            load_delay_reg;
   uint32_t             load_delay_value;
   cpu_reg_t            next_load_delay_reg;
   uint32_t             next_load_delay_value;

   cpu_cache_control_t  cache_control;

   /* Kept here so that ARM reaches the GTE registers with a single instruction. */
   gte_regs_t           gte_regs;

   bool                 use_debug_dispatcher;

   uint8_t             *fastmem_base;

   /* The data cache is used as the scratchpad. */
   uint8_t              dcache[CPU_DCACHE_SIZE];
   uint32_t             icache_tags[CPU_ICACHE_LINES];
   uint8_t              icache_data[CPU_ICACHE_SIZE];
} cpu_state_t;

/* Where a register is in the state, for generated code. */
#define CPU_STATE_GPR_OFFSET(index) \
   ((uint32_t)(offsetof(cpu_state_t, regs) + (sizeof(uint32_t) * (index))))
#define CPU_STATE_GTE_OFFSET(index) \
   ((uint32_t)(offsetof(cpu_state_t, gte_regs) + (sizeof(uint32_t) * (index))))

RETRO_BEGIN_DECLS

extern cpu_state_t g_state;
extern bool g_using_interpreter;

/* Raises one of the CPU's interrupt lines. */
void cpu_set_external_interrupt(uint8_t bit);
#define CPU_CLEAR_EXTERNAL_INTERRUPT(bit) (g_state.cop0_regs.cause.Ip &= (uint8_t)~(1u << (bit)))

/* An interrupt is requested, unmasked and enabled. */
#define CPU_HAS_PENDING_INTERRUPT() \
   (g_state.cop0_regs.sr.IEc && ((g_state.cop0_regs.cause.bits & g_state.cop0_regs.sr.bits) & 0xFF00u) != 0)

/* The events have accounted for the time the CPU ran. */
#define CPU_RESET_PENDING_TICKS() \
   do \
   { \
      g_state.gte_completion_tick = (g_state.pending_ticks < g_state.gte_completion_tick) \
                                       ? (g_state.gte_completion_tick - g_state.pending_ticks) : 0; \
      g_state.pending_ticks       = 0; \
   } while (0)

RETRO_END_DECLS

#ifdef __cplusplus
#include "common/bitfield.h"
#include "types.h"
#include <array>
#include <optional>
#include <vector>

#include "common/state_wrapper.h"

namespace CPU {

inline constexpr VirtualMemoryAddress RESET_VECTOR = UINT32_C(0xBFC00000);

inline constexpr PhysicalMemoryAddress DCACHE_LOCATION = UINT32_C(0x1F800000),
                                       DCACHE_LOCATION_MASK = UINT32_C(0xFFFFFC00),
                                       DCACHE_OFFSET_MASK = UINT32_C(0x000003FF), DCACHE_SIZE = CPU_DCACHE_SIZE,
                                       ICACHE_SIZE = CPU_ICACHE_SIZE,
                                       ICACHE_LINE_SIZE = CPU_ICACHE_LINE_SIZE, ICACHE_LINES = ICACHE_SIZE / ICACHE_LINE_SIZE,
                                       ICACHE_TAG_ADDRESS_MASK = 0xFFFFFFF0u, ICACHE_INVALID_BITS = 0x0Fu;

typedef ::cpu_cache_control_t CacheControl;
typedef ::cpu_state_t State;
using ::g_state;
using ::g_using_interpreter;

void Initialize();
void Shutdown();
void Reset();
bool DoState(state_wrapper_t* sw);
void ClearICache();
void UpdateFastmemBase();

/// Executes interpreter loop.
void Execute();
void ExecuteDebug();

// Forces an early exit from the CPU dispatcher.
void ForceDispatcherExit();

ALWAYS_INLINE TickCount GetPendingTicks()
{
  return g_state.pending_ticks;
}
ALWAYS_INLINE void ResetPendingTicks()
{
  CPU_RESET_PENDING_TICKS();
}
ALWAYS_INLINE void AddPendingTicks(TickCount ticks)
{
  g_state.pending_ticks += ticks;
}

// state helpers
ALWAYS_INLINE bool InUserMode()
{
  return g_state.cop0_regs.sr.KUc;
}

// Memory reads variants which do not raise exceptions.
// These methods do not support writing to MMIO addresses with side effects, and are
// thus safe to call from the UI thread in debuggers, for example.
bool SafeReadMemoryByte(VirtualMemoryAddress addr, uint8_t* value);
bool SafeReadMemoryHalfWord(VirtualMemoryAddress addr, uint16_t* value);
bool SafeReadMemoryWord(VirtualMemoryAddress addr, uint32_t* value);
bool SafeWriteMemoryByte(VirtualMemoryAddress addr, uint8_t value);
bool SafeWriteMemoryHalfWord(VirtualMemoryAddress addr, uint16_t value);
bool SafeWriteMemoryWord(VirtualMemoryAddress addr, uint32_t value);

// External IRQs

// Breakpoints
void ClearBreakpoints();

} // namespace CPU
#endif

#endif

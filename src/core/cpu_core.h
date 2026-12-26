#ifndef SWANSTATION_CORE_CPU_CORE_H
#define SWANSTATION_CORE_CPU_CORE_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "common/state_wrapper.h"
#include "cpu_types.h"
#include "gte_types.h"

#define CPU_DCACHE_SIZE      0x00000400u
#define CPU_ICACHE_SIZE      0x00001000u
#define CPU_ICACHE_LINE_SIZE 16u
#define CPU_ICACHE_LINES     (CPU_ICACHE_SIZE / CPU_ICACHE_LINE_SIZE)

/* The data cache is memory at this physical address, but not in KSEG1. */
#define CPU_DCACHE_LOCATION      0x1F800000u
#define CPU_DCACHE_LOCATION_MASK 0xFFFFFC00u
#define CPU_DCACHE_OFFSET_MASK   0x000003FFu

/* A tag is the address of the line, with a bit set for each of its four words
 * that is not valid. KUSEG and KSEG0 go through the cache. */
#define CPU_ICACHE_TAG_ADDRESS_MASK 0xFFFFFFF0u
#define CPU_ICACHE_INVALID_BITS     0x0Fu
#define CPU_ICACHE_LINE(address)    (((address) >> 4) & 0xFFu)
#define CPU_IS_CACHED_ADDRESS(address) (((address) >> 29) <= 4)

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

/* A block of code, up to end, without the cost of fetching it. There has to be at least one instruction. */
typedef void (*cpu_interpret_cached_block_t)(const cpu_block_instruction_t *instructions,
      const cpu_block_instruction_t *end);
/* From pc on to the end of the block, without anything having been fetched before. */
typedef void (*cpu_interpret_uncached_block_t)(void);

/* For each PGXPMode */
extern const cpu_interpret_cached_block_t g_cpu_interpret_cached_block[3];
extern const cpu_interpret_uncached_block_t g_cpu_interpret_uncached_block[3];

void cpu_initialize(void);
void cpu_reset(void);
bool cpu_do_state(state_wrapper_t *sw);
/* Until the frame is done, in the mode the settings say. */
void cpu_execute(void);

/* The current instruction, for generated code. True if it raised an exception. */
bool cpu_interpret_instruction(void);
bool cpu_interpret_instruction_pgxp(void);

/* Exceptions flush the pipeline. */
void cpu_raise_exception(uint32_t excode);
/* With the bits of cause that say which exception it is, at epc. */
void cpu_raise_exception_at(uint32_t cause, uint32_t epc);
/* Raises the exception of the interrupt that is pending. */
void cpu_dispatch_interrupt(void);

/* After RAM was moved, or the cache isolated. */
void cpu_update_fastmem_base(void);
/* After DCIC was changed, which can end the frame early. */
void cpu_update_debug_dispatcher(void);

/* Raises one of the CPU's interrupt lines. */
void cpu_set_external_interrupt(uint8_t bit);
#define CPU_CLEAR_EXTERNAL_INTERRUPT(bit) (g_state.cop0_regs.cause.Ip &= (uint8_t)~(1u << (bit)))

/* An interrupt is requested, unmasked and enabled. */
#define CPU_HAS_PENDING_INTERRUPT() \
   (g_state.cop0_regs.sr.IEc && ((g_state.cop0_regs.cause.bits & g_state.cop0_regs.sr.bits) & 0xFF00u) != 0)

/* An interrupt that may be pending now is taken as soon as the events run. */
#define CPU_CHECK_FOR_PENDING_INTERRUPT() \
   do \
   { \
      if (CPU_HAS_PENDING_INTERRUPT()) \
         g_state.downcount = 0; \
   } while (0)

/* The CPU waits for the GTE before it uses it again. */
#define CPU_STALL_UNTIL_GTE_COMPLETE() \
   do \
   { \
      if (g_state.gte_completion_tick > g_state.pending_ticks) \
         g_state.pending_ticks = g_state.gte_completion_tick; \
   } while (0)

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
/* The names the C++ that is left knows these by. */
namespace CPU {
typedef ::cpu_state_t State;
} // namespace CPU
#endif

#endif

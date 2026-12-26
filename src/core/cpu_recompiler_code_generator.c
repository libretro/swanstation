#include <stdlib.h>
#include <string.h>

#include "common/log.h"

#include "bios.h"
#include "bus.h"
#include "cpu_core.h"
#include "cpu_recompiler_code_generator.h"
#include "gte.h"
#include "pgxp.h"
#include "settings.h"

static const char s_channel[] = "CPU::Recompiler";

#define STATE_OFFSET(field) ((uint32_t)offsetof(cpu_state_t, field))

static void compile_instruction(code_generator_t *cg, const cpu_block_instruction_t *cbi);

/* --- the code buffer --- */

static void jit_emitter_initialize(jit_emitter_t *emit, uint8_t *code, uint32_t size)
{
   emit->code   = code;
   emit->write  = (uint8_t*)JIT_CODE_BUFFER_WRITABLE(code);
   emit->size   = size;
   emit->pos    = 0;
   emit->failed = false;
}

void code_generator_initialize(code_generator_t *cg, jit_code_buffer_t *code_buffer)
{
   memset(cg, 0, offsetof(code_generator_t, regcache));
   cg->code_buffer = code_buffer;
   jit_emitter_initialize(&cg->near_emitter, code_buffer->free_code_ptr, JIT_CODE_BUFFER_FREE_CODE_SPACE(code_buffer));
   jit_emitter_initialize(&cg->far_emitter, code_buffer->free_far_code_ptr,
         JIT_CODE_BUFFER_FREE_FAR_CODE_SPACE(code_buffer));
   cg->emit = &cg->near_emitter;
   cg_initialize_registers(cg);
}

uint8_t *cg_near_code_pointer(const code_generator_t *cg)
{
   return cg->near_emitter.code + cg->near_emitter.pos;
}

uint8_t *cg_far_code_pointer(const code_generator_t *cg)
{
   return cg->far_emitter.code + cg->far_emitter.pos;
}

uint8_t *cg_code_pointer(const code_generator_t *cg)
{
   return cg->emit->code + cg->emit->pos;
}

void cg_switch_to_far_code(code_generator_t *cg)
{
   cg->emit = &cg->far_emitter;
}

void cg_switch_to_near_code(code_generator_t *cg)
{
   cg->emit = &cg->near_emitter;
}

uint8_t *cg_finalize_code(code_generator_t *cg, uint32_t *size)
{
   if (cg->failed || cg->near_emitter.failed || cg->far_emitter.failed)
      return NULL;

   *size = cg->near_emitter.pos;
   jit_code_buffer_commit_code(cg->code_buffer, cg->near_emitter.pos);
   jit_code_buffer_commit_far_code(cg->code_buffer, cg->far_emitter.pos);
   return cg->near_emitter.code;
}

/* --- calls --- */

void cg_call(code_generator_t *cg, jit_value_t *return_value, uintptr_t function, uint32_t num_args,
      const jit_value_t *args)
{
   uint32_t i;
   uint32_t adjust_size;

   if (return_value)
      regcache_discard_reg(cg, return_value->host_reg);

   adjust_size = cg_prepare_stack_for_call(cg);
   for (i = 0; i < num_args; i++)
      cg_copy(cg, cg_argument_register(i), args[i]);
   cg_call_function(cg, function);
   cg_restore_stack_after_call(cg, adjust_size);

   if (return_value)
   {
      regcache_undiscard_reg(cg, return_value->host_reg);
      cg_copy(cg, return_value->host_reg, value_host_reg(cg_return_register(), return_value->size));
   }
}

void cg_call0(code_generator_t *cg, jit_value_t *return_value, uintptr_t function)
{
   cg_call(cg, return_value, function, 0, NULL);
}

void cg_call1(code_generator_t *cg, jit_value_t *return_value, uintptr_t function, jit_value_t arg1)
{
   cg_call(cg, return_value, function, 1, &arg1);
}

void cg_call2(code_generator_t *cg, jit_value_t *return_value, uintptr_t function, jit_value_t arg1, jit_value_t arg2)
{
   jit_value_t args[2];
   args[0] = arg1;
   args[1] = arg2;
   cg_call(cg, return_value, function, 2, args);
}

void cg_call3(code_generator_t *cg, jit_value_t *return_value, uintptr_t function, jit_value_t arg1, jit_value_t arg2,
      jit_value_t arg3)
{
   jit_value_t args[3];
   args[0] = arg1;
   args[1] = arg2;
   args[2] = arg3;
   cg_call(cg, return_value, function, 3, args);
}

/* What PGXP is told of an instruction, with the values it uses. */
static void call_pgxp0(code_generator_t *cg, uintptr_t function, const cpu_block_instruction_t *cbi)
{
   cg_call1(cg, NULL, function, value_constant32(cbi->instruction.bits));
}

static void call_pgxp1(code_generator_t *cg, uintptr_t function, const cpu_block_instruction_t *cbi, jit_value_t arg)
{
   cg_call2(cg, NULL, function, value_constant32(cbi->instruction.bits), arg);
}

static void call_pgxp2(code_generator_t *cg, uintptr_t function, const cpu_block_instruction_t *cbi, jit_value_t arg1,
      jit_value_t arg2)
{
   cg_call3(cg, NULL, function, value_constant32(cbi->instruction.bits), arg1, arg2);
}

/* --- operations on values, which give a scratch value or a constant --- */

/* dest is the guest's register that the result is for, or CPU_REG_COUNT. If the value that the operation is done to is
 * what the cache has for it, nothing needs that afterwards, and the result is given in its place. regcache_write() is
 * to be next then. */
static bool is_in_register_of(const code_generator_t *cg, jit_value_t value, cpu_reg_t dest)
{
   const jit_value_t *cache = &cg->regcache.state.guest_reg_state[dest];
   return dest != CPU_REG_COUNT && VALUE_IS_IN_HOST_REG(value) && VALUE_IS_IN_HOST_REG(*cache)
      && cache->host_reg == value.host_reg;
}

static jit_value_t copy_value(code_generator_t *cg, jit_value_t value, cpu_reg_t dest)
{
   jit_value_t res;
   if (is_in_register_of(cg, value, dest))
      return value_view(value, REG_SIZE_32);
   res = regcache_allocate_scratch(cg, REG_SIZE_32);
   cg_copy(cg, res.host_reg, value);
   return res;
}

/* Allocates the result, and says where the left side is for an instruction that needs it in a register. */
static jit_value_t begin_operation(code_generator_t *cg, jit_value_t lhs, cpu_reg_t dest, uint32_t *lhs_reg)
{
   jit_value_t res;
   if (VALUE_IS_IN_HOST_REG(lhs))
   {
      res      = is_in_register_of(cg, lhs, dest) ? value_view(lhs, REG_SIZE_32)
         : regcache_allocate_scratch(cg, REG_SIZE_32);
      *lhs_reg = lhs.host_reg;
   }
   else
   {
      res      = copy_value(cg, lhs, CPU_REG_COUNT);
      *lhs_reg = res.host_reg;
   }
   return res;
}

/* For operations that do not care which side is which: a constant goes to the right, what can be replaced to the left. */
static void order_values(const code_generator_t *cg, jit_value_t *lhs, jit_value_t *rhs, cpu_reg_t dest)
{
   if (VALUE_IS_CONSTANT(*lhs) || (!VALUE_IS_CONSTANT(*rhs) && is_in_register_of(cg, *rhs, dest)))
   {
      const jit_value_t temp = *lhs;
      *lhs = *rhs;
      *rhs = temp;
   }
}

/* dest has to be CPU_REG_COUNT for one that may raise an exception. */
static jit_value_t add_values(code_generator_t *cg, jit_value_t lhs, jit_value_t rhs, cpu_reg_t dest, bool set_flags)
{
   uint32_t lhs_reg;
   jit_value_t res;

   order_values(cg, &lhs, &rhs, dest);
   if (!set_flags)
   {
      if (VALUE_IS_CONSTANT(lhs) && VALUE_IS_CONSTANT(rhs))
         return value_constant32(lhs.constant_value + rhs.constant_value);
      if (VALUE_IS(rhs, 0))
         return copy_value(cg, lhs, dest);
   }

   res = begin_operation(cg, lhs, dest, &lhs_reg);
   cg_add(cg, res.host_reg, lhs_reg, rhs, set_flags);
   return res;
}

static jit_value_t sub_values(code_generator_t *cg, jit_value_t lhs, jit_value_t rhs, cpu_reg_t dest, bool set_flags)
{
   uint32_t lhs_reg;
   jit_value_t res;

   if (!set_flags)
   {
      if (VALUE_IS_CONSTANT(lhs) && VALUE_IS_CONSTANT(rhs))
         return value_constant32(lhs.constant_value - rhs.constant_value);
      if (VALUE_IS(rhs, 0))
         return copy_value(cg, lhs, dest);
   }

   res = begin_operation(cg, lhs, dest, &lhs_reg);
   cg_sub(cg, res.host_reg, lhs_reg, rhs, set_flags);
   return res;
}

static jit_value_t shift_value(code_generator_t *cg, jit_shift_t op, jit_value_t value, jit_value_t amount,
      cpu_reg_t dest, bool assume_amount_masked)
{
   uint32_t value_reg;
   jit_value_t res;

   if (VALUE_IS_CONSTANT(value) && VALUE_IS_CONSTANT(amount))
   {
      const uint32_t bits  = (uint32_t)value.constant_value;
      const uint32_t shift = (uint32_t)amount.constant_value & 0x1Fu;
      switch (op)
      {
         case JIT_SHIFT_LEFT:
            return value_constant32(bits << shift);
         case JIT_SHIFT_RIGHT:
            return value_constant32(bits >> shift);
         default:
            return value_constant32((int32_t)bits >> shift);
      }
   }
   if (VALUE_IS(amount, 0))
      return copy_value(cg, value, dest);

   res = begin_operation(cg, value, dest, &value_reg);
   cg_shift(cg, op, res.host_reg, value_reg, amount, assume_amount_masked);
   return res;
}

static jit_value_t and_values(code_generator_t *cg, jit_value_t lhs, jit_value_t rhs, cpu_reg_t dest)
{
   uint32_t lhs_reg;
   jit_value_t res;

   order_values(cg, &lhs, &rhs, dest);
   if (VALUE_IS_CONSTANT(lhs) && VALUE_IS_CONSTANT(rhs))
      return value_constant32(lhs.constant_value & rhs.constant_value);
   if (VALUE_IS(rhs, 0))
      return value_constant32(0);

   res = begin_operation(cg, lhs, dest, &lhs_reg);
   cg_and(cg, res.host_reg, lhs_reg, rhs);
   return res;
}

static jit_value_t or_values(code_generator_t *cg, jit_value_t lhs, jit_value_t rhs, cpu_reg_t dest)
{
   uint32_t lhs_reg;
   jit_value_t res;

   order_values(cg, &lhs, &rhs, dest);
   if (VALUE_IS_CONSTANT(lhs) && VALUE_IS_CONSTANT(rhs))
      return value_constant32(lhs.constant_value | rhs.constant_value);
   if (VALUE_IS(rhs, 0))
      return copy_value(cg, lhs, dest);

   res = begin_operation(cg, lhs, dest, &lhs_reg);
   cg_or(cg, res.host_reg, lhs_reg, rhs);
   return res;
}

static jit_value_t xor_values(code_generator_t *cg, jit_value_t lhs, jit_value_t rhs, cpu_reg_t dest)
{
   uint32_t lhs_reg;
   jit_value_t res;

   order_values(cg, &lhs, &rhs, dest);
   if (VALUE_IS_CONSTANT(lhs) && VALUE_IS_CONSTANT(rhs))
      return value_constant32(lhs.constant_value ^ rhs.constant_value);
   if (VALUE_IS(rhs, 0))
      return copy_value(cg, lhs, dest);

   res = begin_operation(cg, lhs, dest, &lhs_reg);
   cg_xor(cg, res.host_reg, lhs_reg, rhs);
   return res;
}

/* Puts what comes out in place of *value, which it releases. */
static void replace_value(code_generator_t *cg, jit_value_t *value, jit_value_t new_value)
{
   value_release(cg, value);
   *value = new_value;
}

/* From the low bits of a value to 32. */
static jit_value_t extend_value(code_generator_t *cg, jit_value_t value, reg_size_t from_size, bool sign_extend)
{
   jit_value_t res;
   const jit_value_t part = value_view(value, from_size);
   if (VALUE_IS_CONSTANT(part))
      return value_constant32(sign_extend ? (uint64_t)value_signed_constant(part) : part.constant_value);

   res = regcache_allocate_scratch(cg, REG_SIZE_32);
   cg_extend(cg, res.host_reg, part.host_reg, from_size, sign_extend);
   return res;
}

/* --- what was in the CPU when the block was compiled --- */

static speculative_value_t speculative_none(void)
{
   speculative_value_t spec;
   spec.value = 0;
   spec.valid = false;
   return spec;
}

static speculative_value_t speculative_constant(uint32_t value)
{
   speculative_value_t spec;
   spec.value = value;
   spec.valid = true;
   return spec;
}

static void speculative_initialize(code_generator_t *cg)
{
   uint32_t i;
   for (i = 0; i < CPU_REG_COUNT; i++)
      cg->speculative_regs[i] = speculative_constant(g_state.regs.r[i]);
   cg->speculative_sr           = speculative_constant(g_state.cop0_regs.sr.bits);
   cg->speculative_memory_count = 0;
   cg->speculative_memory_lost  = false;
}

static void speculative_invalidate(code_generator_t *cg)
{
   uint32_t i;
   for (i = 1; i < CPU_REG_COUNT; i++)
      cg->speculative_regs[i] = speculative_none();
   cg->speculative_sr           = speculative_none();
   cg->speculative_memory_count = 0;
   cg->speculative_memory_lost  = false;
}

#define SPECULATIVE_READ_REG(cg, reg) ((cg)->speculative_regs[reg])

static void speculative_write_reg(code_generator_t *cg, cpu_reg_t reg, speculative_value_t spec)
{
   if (reg != CPU_REG_ZERO)
      cg->speculative_regs[reg] = spec;
}

/* The one address of all that a word in RAM or the scratchpad has. */
static bool speculative_memory_address(uint32_t address, uint32_t *out)
{
   const uint32_t physical = address & CPU_PHYSICAL_MEMORY_ADDRESS_MASK & ~3u;
   if (BUS_IS_RAM_ADDRESS(physical))
      *out = physical & g_ram_mask;
   else if ((physical & CPU_DCACHE_LOCATION_MASK) == CPU_DCACHE_LOCATION)
      *out = physical;
   else
      return false;
   return true;
}

static uint32_t speculative_find_memory(const code_generator_t *cg, uint32_t address)
{
   uint32_t i;
   for (i = 0; i < cg->speculative_memory_count; i++)
   {
      if (cg->speculative_memory_address[i] == address)
         break;
   }
   return i;
}

/* The word that the address is in. */
static speculative_value_t speculative_read_memory(const code_generator_t *cg, uint32_t address)
{
   uint32_t index;
   uint32_t value;

   if (!speculative_memory_address(address, &address))
      return speculative_none();

   index = speculative_find_memory(cg, address);
   if (index < cg->speculative_memory_count)
      return cg->speculative_memory[index];
   if (cg->speculative_memory_lost)
      return speculative_none();

   if (address >= CPU_DCACHE_LOCATION)
      memcpy(&value, &g_state.dcache[address & CPU_DCACHE_OFFSET_MASK], sizeof(value));
   else
      memcpy(&value, &g_ram[address], sizeof(value));
   return speculative_constant(value);
}

static void speculative_write_memory(code_generator_t *cg, uint32_t address, speculative_value_t spec)
{
   uint32_t index;

   if (!speculative_memory_address(address, &address))
      return;

   index = speculative_find_memory(cg, address);
   if (index == SPECULATIVE_MEMORY_SIZE)
   {
      cg->speculative_memory_lost = true;
      return;
   }
   if (index == cg->speculative_memory_count)
      cg->speculative_memory_count++;
   cg->speculative_memory_address[index] = address;
   cg->speculative_memory[index]         = spec;
}

/* What a load of less than a word gives. */
static speculative_value_t speculative_load(const code_generator_t *cg, speculative_value_t address, reg_size_t size,
      bool sign_extend)
{
   speculative_value_t spec;
   if (!address.valid)
      return speculative_none();

   spec = speculative_read_memory(cg, address.value);
   if (spec.valid && size != REG_SIZE_32)
   {
      const jit_value_t part = value_constant(spec.value >> ((address.value & 3u) * 8u), size);
      spec.value = (uint32_t)(sign_extend ? (uint64_t)value_signed_constant(part) : part.constant_value);
   }
   return spec;
}

static void speculative_store(code_generator_t *cg, speculative_value_t address, reg_size_t size,
      speculative_value_t value)
{
   if (!address.valid)
      return;

   if (size != REG_SIZE_32)
   {
      const uint32_t shift = (address.value & ((size == REG_SIZE_8) ? 3u : 2u)) * 8u;
      const uint32_t mask  = ((size == REG_SIZE_8) ? 0xFFu : 0xFFFFu) << shift;
      const speculative_value_t old_value = speculative_read_memory(cg, address.value);

      value.valid = (value.valid && old_value.valid);
      value.value = (old_value.value & ~mask) | ((value.value << shift) & mask);
   }
   speculative_write_memory(cg, address.value, value);
}

static bool speculative_is_cache_isolated(const code_generator_t *cg)
{
   cpu_cop0_sr_t sr;
   if (!cg->speculative_sr.valid)
      return false;
   sr.bits = cg->speculative_sr.value;
   return sr.Isc;
}

/* rs + sext(imm) */
static speculative_value_t speculative_address(const code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   speculative_value_t spec = SPECULATIVE_READ_REG(cg, cbi->instruction.i.rs);
   spec.value += CPU_INSTRUCTION_IMM_SEXT32(cbi->instruction);
   return spec;
}

/* --- cycles, the PC, and what is around instructions --- */

void cg_add_pending_cycles(code_generator_t *cg, bool commit)
{
   if (cg->gte_done_cycle > cg->delayed_cycles_add)
   {
      jit_value_t ticks = regcache_allocate_scratch(cg, REG_SIZE_32);
      cg_load_field(cg, ticks.host_reg, REG_SIZE_32, STATE_OFFSET(pending_ticks));
      if (cg->delayed_cycles_add > 0)
      {
         cg_add(cg, ticks.host_reg, ticks.host_reg, value_constant32(cg->delayed_cycles_add), false);
         cg_store_field(cg, STATE_OFFSET(pending_ticks), ticks);
      }
      cg_add(cg, ticks.host_reg, ticks.host_reg, value_constant32(cg->gte_done_cycle - cg->delayed_cycles_add), false);
      cg_store_field(cg, STATE_OFFSET(gte_completion_tick), ticks);
      value_release(cg, &ticks);
   }
   else
      cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)cg->delayed_cycles_add);

   if (commit)
   {
      cg->gte_done_cycle -= cg->delayed_cycles_add;
      if (cg->gte_done_cycle < 0)
         cg->gte_done_cycle = 0;
      cg->delayed_cycles_add = 0;
   }
}

/* At the end of a block, which needs to know what they come to. */
static jit_value_t add_and_get_pending_cycles(code_generator_t *cg)
{
   jit_value_t ticks;

   if (cg->gte_done_cycle > cg->delayed_cycles_add)
   {
      cg_add_pending_cycles(cg, true);
      ticks = regcache_allocate_scratch(cg, REG_SIZE_32);
      cg_load_field(cg, ticks.host_reg, REG_SIZE_32, STATE_OFFSET(pending_ticks));
      return ticks;
   }

   ticks = regcache_allocate_scratch(cg, REG_SIZE_32);
   cg_load_field(cg, ticks.host_reg, REG_SIZE_32, STATE_OFFSET(pending_ticks));
   if (cg->delayed_cycles_add > 0)
   {
      cg_add(cg, ticks.host_reg, ticks.host_reg, value_constant32(cg->delayed_cycles_add), false);
      cg_store_field(cg, STATE_OFFSET(pending_ticks), ticks);
   }
   cg->gte_done_cycle     = 0;
   cg->delayed_cycles_add = 0;
   return ticks;
}

static void stall_until_gte_complete(code_generator_t *cg)
{
   if (cg->gte_busy_cycles_dirty)
   {
      /* An earlier block may have started a command. */
      cg_stall_until_gte_complete(cg);
      cg->gte_done_cycle        = 0;
      cg->gte_busy_cycles_dirty = false;
   }
   else if (cg->gte_done_cycle > cg->delayed_cycles_add)
      cg->delayed_cycles_add = cg->gte_done_cycle;
}

static void write_new_pc(code_generator_t *cg, jit_value_t value, bool commit)
{
   cg_store_field(cg, CPU_STATE_GPR_OFFSET(CPU_REG_PC), value);
   if (commit)
   {
      cg->pc_valid = VALUE_IS_CONSTANT(value);
      if (cg->pc_valid)
         cg->pc = (uint32_t)value.constant_value;
   }
}

static jit_value_t current_instruction_pc(const code_generator_t *cg)
{
   return value_constant32(cg->current_instruction->pc);
}

static void block_prologue(code_generator_t *cg)
{
   speculative_initialize(cg);

   if (cg->block->uncached_fetch_ticks > 0 || cg->block->icache_line_count > 0)
      cg_check_and_update_icache(cg);

   /* The block before this one may have ended in anything. */
   cg->current_instruction_in_branch_delay_slot_dirty = g_settings.cpu_recompiler_memory_exceptions;
   cg->branch_was_taken_dirty                         = g_settings.cpu_recompiler_memory_exceptions;
   cg->current_instruction_was_branch_taken_dirty     = false;
   cg->load_delay_dirty                               = true;
   cg->gte_busy_cycles_dirty                          = true;
}

static void block_epilogue(code_generator_t *cg)
{
   regcache_flush_all(cg, true, true);
   regcache_write_load_delay_to_cpu(cg);
}

/* sync if the instruction needs the CPU's state as it is. */
static void instruction_prologue(code_generator_t *cg, const cpu_block_instruction_t *cbi, bool sync)
{
   if (cg->pc_valid)
      cg->pc += CPU_INSTRUCTION_SIZE;

   if (cg->branch_was_taken_dirty)
   {
      jit_value_t taken = regcache_allocate_scratch(cg, REG_SIZE_8);
      cg_load_field(cg, taken.host_reg, REG_SIZE_8, STATE_OFFSET(branch_was_taken));
      cg_store_field(cg, STATE_OFFSET(current_instruction_was_branch_taken), taken);
      cg_store_field(cg, STATE_OFFSET(branch_was_taken), value_constant8(0));
      value_release(cg, &taken);
      cg->current_instruction_was_branch_taken_dirty = true;
      cg->branch_was_taken_dirty                     = false;
   }
   else if (cg->current_instruction_was_branch_taken_dirty)
   {
      cg_store_field(cg, STATE_OFFSET(current_instruction_was_branch_taken), value_constant8(0));
      cg->current_instruction_was_branch_taken_dirty = false;
   }

   if (cg->current_instruction_in_branch_delay_slot_dirty && !cbi->is_branch_delay_slot)
   {
      cg_store_field(cg, STATE_OFFSET(current_instruction_in_branch_delay_slot), value_constant8(0));
      cg->current_instruction_in_branch_delay_slot_dirty = false;
   }

   cg->delayed_cycles_add++;
   if (sync)
      cg_add_pending_cycles(cg, true);
}

static void instruction_epilogue(code_generator_t *cg)
{
   regcache_update_load_delay(cg);

   if (cg->load_delay_dirty)
   {
      cg_flush_interpreter_load_delay(cg);
      cg->load_delay_dirty = false;
   }

   if (cg->next_load_delay_dirty)
   {
      cg_move_next_interpreter_load_delay(cg);
      cg->next_load_delay_dirty = false;
      cg->load_delay_dirty      = true;
   }
}

/* --- exceptions --- */

void cg_flush_for_exception_exit(code_generator_t *cg)
{
   regcache_flush_all(cg, false, false);
   /* cpu_raise_exception_at() flushed the pipeline, but the register does not have what was loaded yet. */
   regcache_flush_load_delay(cg, false);
}

static void exception_exit(code_generator_t *cg, const cpu_block_instruction_t *cbi, uint32_t excode)
{
   regcache_flush_all(cg, true, true);
   regcache_flush_load_delay(cg, true);
   cg_call2(cg, NULL, HOST_FUNCTION(cpu_raise_exception_at),
         value_constant32(CPU_COP0_CAUSE_FOR_EXCEPTION(excode, cbi->is_branch_delay_slot, false,
               cbi->instruction.cop.cop_n)), current_instruction_pc(cg));
}

static void exception_exit_on_overflow(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   jit_label_t skip_exception = JIT_LABEL_INIT;

   cg_branch_if(cg, COND_OVERFLOW, true, &skip_exception);

   regcache_push_state(cg);
   cg_jump(cg, cg_far_code_pointer(cg));

   cg_switch_to_far_code(cg);
   cg_call2(cg, NULL, HOST_FUNCTION(cpu_raise_exception_at),
         value_constant32(CPU_COP0_CAUSE_FOR_EXCEPTION(CPU_EXCEPTION_OV, cbi->is_branch_delay_slot, false,
               cbi->instruction.cop.cop_n)), current_instruction_pc(cg));
   cg_exception_exit(cg);
   cg_switch_to_near_code(cg);

   regcache_pop_state(cg);
   cg_bind_label(cg, &skip_exception);
}

/* --- memory --- */

uintptr_t cg_read_memory_function(reg_size_t size)
{
   if (g_settings.cpu_recompiler_memory_exceptions)
   {
      switch (size)
      {
         case REG_SIZE_8:
            return HOST_FUNCTION(cpu_thunk_read_memory_byte);
         case REG_SIZE_16:
            return HOST_FUNCTION(cpu_thunk_read_memory_halfword);
         default:
            return HOST_FUNCTION(cpu_thunk_read_memory_word);
      }
   }
   switch (size)
   {
      case REG_SIZE_8:
         return HOST_FUNCTION(cpu_thunk_unchecked_read_memory_byte);
      case REG_SIZE_16:
         return HOST_FUNCTION(cpu_thunk_unchecked_read_memory_halfword);
      default:
         return HOST_FUNCTION(cpu_thunk_unchecked_read_memory_word);
   }
}

uintptr_t cg_write_memory_function(reg_size_t size)
{
   if (g_settings.cpu_recompiler_memory_exceptions)
   {
      switch (size)
      {
         case REG_SIZE_8:
            return HOST_FUNCTION(cpu_thunk_write_memory_byte);
         case REG_SIZE_16:
            return HOST_FUNCTION(cpu_thunk_write_memory_halfword);
         default:
            return HOST_FUNCTION(cpu_thunk_write_memory_word);
      }
   }
   switch (size)
   {
      case REG_SIZE_8:
         return HOST_FUNCTION(cpu_thunk_unchecked_write_memory_byte);
      case REG_SIZE_16:
         return HOST_FUNCTION(cpu_thunk_unchecked_write_memory_halfword);
      default:
         return HOST_FUNCTION(cpu_thunk_unchecked_write_memory_word);
   }
}

uint32_t cg_memory_exception_cause(const cpu_block_instruction_t *cbi)
{
   return CPU_COP0_CAUSE_FOR_EXCEPTION(0, cbi->is_branch_delay_slot, false, cbi->instruction.cop.cop_n);
}

void cg_add_backpatch(code_generator_t *cg, uint8_t *host_pc, uint8_t *host_slowmem_pc, uint32_t host_code_size)
{
   cpu_code_block_t *block = cg->block;
   jit_backpatch_t *backpatch;

   if (block->num_backpatches == block->backpatches_capacity)
   {
      const uint32_t capacity = block->backpatches_capacity ? (block->backpatches_capacity * 2) : 8;
      jit_backpatch_t *backpatches = (jit_backpatch_t*)realloc(block->backpatches, capacity * sizeof(*backpatches));
      if (!backpatches)
      {
         cg->failed = true;
         return;
      }
      block->backpatches          = backpatches;
      block->backpatches_capacity = capacity;
   }

   backpatch = &block->backpatches[block->num_backpatches++];
   backpatch->host_pc         = host_pc;
   backpatch->host_slowmem_pc = host_slowmem_pc;
   backpatch->host_code_size  = host_code_size;
   backpatch->fault_count     = 0;
}

/* What an access is most likely to be to. The code for that calls the core where it is not. */
typedef enum
{
   FASTMEM_USE_NONE = 0,
   FASTMEM_USE_RAM,
   FASTMEM_USE_SCRATCHPAD
} fastmem_use_t;

static fastmem_use_t get_fastmem_use(const code_generator_t *cg, jit_value_t address, speculative_value_t address_spec)
{
   /* A constant address that gets here is neither. */
   if (!SETTINGS_USING_FASTMEM() || VALUE_IS_CONSTANT(address) || speculative_is_cache_isolated(cg))
      return FASTMEM_USE_NONE;
   if (!address_spec.valid || bus_can_use_fastmem_for_address(address_spec.value))
      return FASTMEM_USE_RAM;
   if ((address_spec.value & 0x7FFFFFFFu & CPU_DCACHE_LOCATION_MASK) == CPU_DCACHE_LOCATION)
      return FASTMEM_USE_SCRATCHPAD;
   /* What copies or reads something out of the BIOS once is there for RAM too. */
   if ((address_spec.value & CPU_PHYSICAL_MEMORY_ADDRESS_MASK) - BIOS_BASE < BIOS_SIZE
         && g_settings.cpu_fastmem_mode == CPU_FASTMEM_MODE_LUT)
      return FASTMEM_USE_RAM;
   return FASTMEM_USE_NONE;
}

/* Gives a scratch value, extended to 32 bits. */
static jit_value_t load_memory(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      speculative_value_t address_spec, reg_size_t size, bool sign_extend)
{
   jit_value_t result;
   fastmem_use_t use;

   if (VALUE_IS_CONSTANT(address) && !speculative_is_cache_isolated(cg))
   {
      const uint32_t constant_address = (uint32_t)address.constant_value;
      TickCount read_ticks;
      const void *ptr = cpu_direct_read_pointer(constant_address, (size == REG_SIZE_8) ? MEMORY_ACCESS_SIZE_BYTE :
            (size == REG_SIZE_16) ? MEMORY_ACCESS_SIZE_HALFWORD : MEMORY_ACCESS_SIZE_WORD, &read_ticks);
      if (ptr)
      {
         result = regcache_allocate_scratch(cg, REG_SIZE_32);
#ifdef WITH_MMAP_FASTMEM
         /* Its mirrors are not all mapped. */
         if (g_settings.cpu_fastmem_mode == CPU_FASTMEM_MODE_MMAP && SETTINGS_USING_FASTMEM()
               && BUS_IS_RAM_ADDRESS(constant_address))
            cg_load_ram(cg, result.host_reg, size, sign_extend, constant_address & g_ram_mask);
         else
#endif
            cg_load_global(cg, result.host_reg, size, sign_extend, ptr);
         cg->delayed_cycles_add += read_ticks;
         return result;
      }
   }

   /* With exceptions the core returns 64 bits, which are negative if there was one. */
   result = regcache_allocate_scratch(cg, g_settings.cpu_recompiler_memory_exceptions ? HOST_POINTER_SIZE : REG_SIZE_32);
   use    = get_fastmem_use(cg, address, address_spec);
   if (use != FASTMEM_USE_NONE)
      cg_load_memory_fast(cg, cbi, address, size, sign_extend, &result, use == FASTMEM_USE_SCRATCHPAD);
   else
   {
      cg_add_pending_cycles(cg, true);
      regcache_flush_caller_saved(cg);
      cg_load_memory_slow(cg, cbi, address, size, &result, false);
      if (size != REG_SIZE_32)
         cg_extend(cg, result.host_reg, result.host_reg, size, sign_extend);
   }

   result.size = REG_SIZE_32;
   return result;
}

static void store_memory(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      speculative_value_t address_spec, reg_size_t size, jit_value_t value)
{
   fastmem_use_t use;

   if (VALUE_IS_CONSTANT(address) && !speculative_is_cache_isolated(cg))
   {
      void *ptr = cpu_direct_write_pointer((uint32_t)address.constant_value);
      if (ptr)
      {
         cg_store_global(cg, ptr, value_view(value, size));
         return;
      }
   }

   use = get_fastmem_use(cg, address, address_spec);
   if (use != FASTMEM_USE_NONE)
      cg_store_memory_fast(cg, cbi, address, size, value, use == FASTMEM_USE_SCRATCHPAD);
   else
   {
      cg_add_pending_cycles(cg, true);
      regcache_flush_caller_saved(cg);
      cg_store_memory_slow(cg, cbi, address, size, value, false);
   }
}

/* rs + sext(imm) */
/* rs + sext(imm). Without an offset it is what the cache has for rs, which a call does not leave alone, unless a copy is
 * asked for: that is for something that needs it after the access. */
static jit_value_t calculate_address(code_generator_t *cg, const cpu_block_instruction_t *cbi, bool copy)
{
   const jit_value_t base = regcache_read(cg, cbi->instruction.i.rs);
   if (!copy && cbi->instruction.i.imm == 0)
      return value_view(base, REG_SIZE_32);
   return add_values(cg, base, value_constant32(CPU_INSTRUCTION_IMM_SEXT32(cbi->instruction)), CPU_REG_COUNT, false);
}

/* --- instructions --- */

static void compile_fallback(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   const uintptr_t function = g_settings.gpu_pgxp_enable ? HOST_FUNCTION(cpu_interpret_instruction_pgxp)
      : HOST_FUNCTION(cpu_interpret_instruction);

   instruction_prologue(cg, cbi, true);

   /* It may use and change any register. */
   regcache_flush_all(cg, true, true);
   regcache_write_load_delay_to_cpu(cg);

   cg_store_field(cg, STATE_OFFSET(current_instruction_pc), value_constant32(cbi->pc));
   cg_store_field(cg, STATE_OFFSET(current_instruction.bits), value_constant32(cbi->instruction.bits));

   /* The exception it may raise is one of the branch when it is in a delay slot, whatever the settings are. */
   cg_store_field(cg, STATE_OFFSET(current_instruction_in_branch_delay_slot), value_constant8(cbi->is_branch_delay_slot));

   if (cpu_instruction_can_trap(cbi->instruction, (cg->block->key & CPU_BLOCK_KEY_USER_MODE) != 0))
   {
      jit_value_t raised = regcache_allocate_scratch(cg, REG_SIZE_8);
      cg_call0(cg, &raised, function);
      cg_exception_exit_on_bool(cg, raised);
      value_release(cg, &raised);
   }
   else
      cg_call0(cg, NULL, function);

   cg->current_instruction_in_branch_delay_slot_dirty = cbi->is_branch_delay_slot;
   cg->branch_was_taken_dirty                         = cbi->is_branch_instruction;
   cg->next_load_delay_dirty                          = cbi->has_load_delay;
   speculative_invalidate(cg);
   instruction_epilogue(cg);
}

static void compile_bitwise(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   enum { BITWISE_AND, BITWISE_OR, BITWISE_XOR, BITWISE_NOR } op;
   uintptr_t pgxp_function;
   jit_value_t lhs, rhs, result;
   speculative_value_t lhs_spec, rhs_spec;
   cpu_reg_t dest;

   instruction_prologue(cg, cbi, false);

   lhs      = regcache_read(cg, cbi->instruction.r.rs);
   lhs_spec = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rs);
   if (cbi->instruction.op == CPU_OP_FUNCT)
   {
      dest     = cbi->instruction.r.rd;
      rhs      = regcache_read(cg, cbi->instruction.r.rt);
      rhs_spec = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rt);
      switch (cbi->instruction.r.funct)
      {
         case CPU_FUNCT_AND:
            op            = BITWISE_AND;
            pgxp_function = HOST_FUNCTION(pgxp_cpu_and);
            break;
         case CPU_FUNCT_OR:
            op            = BITWISE_OR;
            pgxp_function = HOST_FUNCTION(pgxp_cpu_or);
            break;
         case CPU_FUNCT_XOR:
            op            = BITWISE_XOR;
            pgxp_function = HOST_FUNCTION(pgxp_cpu_xor);
            break;
         default:
            op            = BITWISE_NOR;
            pgxp_function = HOST_FUNCTION(pgxp_cpu_nor);
            break;
      }
      if (SETTINGS_USING_PGXP_CPU_MODE())
         call_pgxp2(cg, pgxp_function, cbi, lhs, rhs);
   }
   else
   {
      dest     = cbi->instruction.i.rt;
      rhs      = value_constant32(CPU_INSTRUCTION_IMM_ZEXT32(cbi->instruction));
      rhs_spec = speculative_constant(CPU_INSTRUCTION_IMM_ZEXT32(cbi->instruction));
      switch (cbi->instruction.op)
      {
         case CPU_OP_ANDI:
            op            = BITWISE_AND;
            pgxp_function = HOST_FUNCTION(pgxp_cpu_andi);
            break;
         case CPU_OP_ORI:
            op            = BITWISE_OR;
            pgxp_function = HOST_FUNCTION(pgxp_cpu_ori);
            break;
         default:
            op            = BITWISE_XOR;
            pgxp_function = HOST_FUNCTION(pgxp_cpu_xori);
            break;
      }
      if (SETTINGS_USING_PGXP_CPU_MODE())
         call_pgxp1(cg, pgxp_function, cbi, lhs);
   }

   lhs_spec.valid = (lhs_spec.valid && rhs_spec.valid);
   switch (op)
   {
      case BITWISE_AND:
         result          = and_values(cg, lhs, rhs, dest);
         lhs_spec.value &= rhs_spec.value;
         break;
      case BITWISE_XOR:
         result          = xor_values(cg, lhs, rhs, dest);
         lhs_spec.value ^= rhs_spec.value;
         break;
      default:
         result          = or_values(cg, lhs, rhs, dest);
         lhs_spec.value |= rhs_spec.value;
         if (op == BITWISE_NOR)
         {
            if (VALUE_IS_CONSTANT(result))
               result = value_constant32(~result.constant_value);
            else
               cg_not(cg, result.host_reg);
            lhs_spec.value = ~lhs_spec.value;
         }
         break;
   }

   regcache_write(cg, dest, result);
   speculative_write_reg(cg, dest, lhs_spec);
   instruction_epilogue(cg);
}

static void compile_shift(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   jit_shift_t op;
   uintptr_t pgxp_function;
   bool variable = false;
   jit_value_t rt, amount, result;
   speculative_value_t spec, amount_spec;

   switch (cbi->instruction.r.funct)
   {
      case CPU_FUNCT_SLL:
         op            = JIT_SHIFT_LEFT;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_sll);
         break;
      case CPU_FUNCT_SRL:
         op            = JIT_SHIFT_RIGHT;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_srl);
         break;
      case CPU_FUNCT_SRA:
         op            = JIT_SHIFT_RIGHT_ARITHMETIC;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_sra);
         break;
      case CPU_FUNCT_SLLV:
         op            = JIT_SHIFT_LEFT;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_sllv);
         variable      = true;
         break;
      case CPU_FUNCT_SRLV:
         op            = JIT_SHIFT_RIGHT;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_srlv);
         variable      = true;
         break;
      default:
         op            = JIT_SHIFT_RIGHT_ARITHMETIC;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_srav);
         variable      = true;
         break;
   }

   instruction_prologue(cg, cbi, false);

   rt   = regcache_read(cg, cbi->instruction.r.rt);
   spec = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rt);
   if (variable)
   {
      amount      = regcache_read(cg, cbi->instruction.r.rs);
      amount_spec = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rs);
      if (SETTINGS_USING_PGXP_CPU_MODE())
         call_pgxp2(cg, pgxp_function, cbi, rt, amount);
   }
   else
   {
      amount      = value_constant32(cbi->instruction.r.shamt);
      amount_spec = speculative_constant(cbi->instruction.r.shamt);
      if (SETTINGS_USING_PGXP_CPU_MODE())
         call_pgxp1(cg, pgxp_function, cbi, rt);
   }

   result = shift_value(cg, op, rt, amount, cbi->instruction.r.rd, false);
   spec.valid = (spec.valid && amount_spec.valid);
   amount_spec.value &= 0x1Fu;
   switch (op)
   {
      case JIT_SHIFT_LEFT:
         spec.value <<= amount_spec.value;
         break;
      case JIT_SHIFT_RIGHT:
         spec.value >>= amount_spec.value;
         break;
      default:
         spec.value = (uint32_t)((int32_t)spec.value >> amount_spec.value);
         break;
   }

   regcache_write(cg, cbi->instruction.r.rd, result);
   speculative_write_reg(cg, cbi->instruction.r.rd, spec);
   instruction_epilogue(cg);
}

static void compile_load(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   reg_size_t size;
   bool sign_extend = false;
   uintptr_t pgxp_function;
   jit_value_t address, result;
   speculative_value_t address_spec;

   switch (cbi->instruction.op)
   {
      case CPU_OP_LB:
      case CPU_OP_LBU:
         size          = REG_SIZE_8;
         sign_extend   = (cbi->instruction.op == CPU_OP_LB);
         pgxp_function = HOST_FUNCTION(pgxp_cpu_lb);
         break;
      case CPU_OP_LH:
      case CPU_OP_LHU:
         size          = REG_SIZE_16;
         sign_extend   = (cbi->instruction.op == CPU_OP_LH);
         pgxp_function = HOST_FUNCTION(pgxp_cpu_lh);
         break;
      default:
         size          = REG_SIZE_32;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_lw);
         break;
   }

   instruction_prologue(cg, cbi, false);

   address      = calculate_address(cg, cbi, g_settings.gpu_pgxp_enable);
   address_spec = speculative_address(cg, cbi);

   result = load_memory(cg, cbi, address, address_spec, size, sign_extend);
   if (g_settings.gpu_pgxp_enable)
      call_pgxp2(cg, pgxp_function, cbi, result, address);
   value_release(cg, &address);

   regcache_write_delayed(cg, cbi->instruction.i.rt, result);
   speculative_write_reg(cg, cbi->instruction.i.rt, speculative_load(cg, address_spec, size, sign_extend));
   instruction_epilogue(cg);
}

static void compile_store(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   reg_size_t size;
   uintptr_t pgxp_function;
   jit_value_t address, value;
   speculative_value_t address_spec;

   switch (cbi->instruction.op)
   {
      case CPU_OP_SB:
         size          = REG_SIZE_8;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_sb);
         break;
      case CPU_OP_SH:
         size          = REG_SIZE_16;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_sh);
         break;
      default:
         size          = REG_SIZE_32;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_sw);
         break;
   }

   instruction_prologue(cg, cbi, false);

   address      = calculate_address(cg, cbi, false);
   value        = regcache_read(cg, cbi->instruction.i.rt);
   address_spec = speculative_address(cg, cbi);

   if (g_settings.gpu_pgxp_enable)
      call_pgxp2(cg, pgxp_function, cbi, value_view(value, size), address);
   store_memory(cg, cbi, address, address_spec, size, value);
   value_release(cg, &address);
   speculative_store(cg, address_spec, size, SPECULATIVE_READ_REG(cg, cbi->instruction.i.rt));

   instruction_epilogue(cg);

   /* The block ends with a delay slot anyway, and the branch has set the PC. */
   if (address_spec.valid && !cbi->is_branch_delay_slot
         && CPU_SEGMENT_FOR_ADDRESS(address_spec.value) != CPU_SEGMENT_KSEG2)
   {
      const uint32_t physical    = CPU_VIRTUAL_TO_PHYSICAL(address_spec.value);
      const uint32_t block_start = CPU_BLOCK_KEY_PHYSICAL_PC(cg->block->key);
      const uint32_t block_size  = cg->block->num_instructions * CPU_INSTRUCTION_SIZE;
      if (physical - block_start < block_size)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING,
               "Instruction %08X speculatively writes to %08X inside block %08X-%08X. Truncating block.",
               cbi->pc, physical, block_start, block_start + block_size);
         cg->block_end = cg->current_instruction + 1;
         write_new_pc(cg, value_constant32(cg->pc), true);
      }
   }
}

/* The amount of bits an unaligned access is off by. */
static jit_value_t calculate_unaligned_shift(code_generator_t *cg, jit_value_t address)
{
   jit_value_t offset = and_values(cg, address, value_constant32(3), CPU_REG_COUNT);
   const jit_value_t shift = shift_value(cg, JIT_SHIFT_LEFT, offset, value_constant32(3), CPU_REG_COUNT, true);
   value_release(cg, &offset);
   return shift;
}

static void compile_load_left_right(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   const cpu_reg_t rt = cbi->instruction.i.rt;
   const bool left    = (cbi->instruction.op == CPU_OP_LWL);
   jit_value_t address, shift, value, kept, mem;
   speculative_value_t address_spec;

   instruction_prologue(cg, cbi, false);

   address      = calculate_address(cg, cbi, true);
   address_spec = speculative_address(cg, cbi);
   shift        = calculate_unaligned_shift(cg, address);
   replace_value(cg, &address, and_values(cg, address, value_constant32(~(uint32_t)3), CPU_REG_COUNT));

   /* There is no load delay between the two halves of an unaligned load. */
   if (rt == cg->regcache.state.load_delay_register)
      value = value_view(cg->regcache.state.load_delay_value, REG_SIZE_32);
   else
   {
      if (cg->load_delay_dirty)
      {
         /* The other half may be in the block before this one. */
         cg_flush_interpreter_load_delay(cg);
         cg->load_delay_dirty = false;
      }
      value = regcache_read(cg, rt);
   }

   if (left)
   {
      kept = shift_value(cg, JIT_SHIFT_RIGHT, value_constant32(0x00FFFFFF), shift, CPU_REG_COUNT, true);
      if (VALUE_IS_CONSTANT(kept))
         kept = and_values(cg, value, kept, CPU_REG_COUNT);
      else
         cg_and(cg, kept.host_reg, kept.host_reg, value);
      replace_value(cg, &shift, sub_values(cg, value_constant32(24), shift, CPU_REG_COUNT, false));
   }
   else
   {
      jit_value_t kept_shift = sub_values(cg, value_constant32(24), shift, CPU_REG_COUNT, false);
      kept = shift_value(cg, JIT_SHIFT_LEFT, value_constant32(0xFFFFFF00u), kept_shift, CPU_REG_COUNT, true);
      value_release(cg, &kept_shift);
      if (VALUE_IS_CONSTANT(kept))
         kept = and_values(cg, value, kept, CPU_REG_COUNT);
      else
         cg_and(cg, kept.host_reg, kept.host_reg, value);
   }

   mem = load_memory(cg, cbi, address, address_spec, REG_SIZE_32, false);
   cg_shift(cg, left ? JIT_SHIFT_LEFT : JIT_SHIFT_RIGHT, mem.host_reg, mem.host_reg, shift, true);
   cg_or(cg, mem.host_reg, mem.host_reg, kept);
   value_release(cg, &shift);
   value_release(cg, &kept);

   if (g_settings.gpu_pgxp_enable)
      call_pgxp2(cg, HOST_FUNCTION(pgxp_cpu_lw), cbi, mem, address);
   value_release(cg, &address);

   regcache_write_delayed(cg, rt, mem);
   speculative_write_reg(cg, rt, speculative_none());
   instruction_epilogue(cg);
}

static void compile_store_left_right(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   const bool left = (cbi->instruction.op == CPU_OP_SWL);
   jit_value_t address, aligned_address, shift, inverse_shift, mask, value, mem;
   speculative_value_t address_spec;

   instruction_prologue(cg, cbi, false);

   address      = calculate_address(cg, cbi, true);
   address_spec = speculative_address(cg, cbi);
   speculative_store(cg, address_spec, REG_SIZE_32, speculative_none());

   /* 32-bit ARM has seven registers to allocate, and in a delay slot the branch holds on to two of them. So at any
    * time this needs five at most, the guest's included. */
   aligned_address = and_values(cg, address, value_constant32(~(uint32_t)3), CPU_REG_COUNT);
   mem             = load_memory(cg, cbi, aligned_address, address_spec, REG_SIZE_32, false);
   value_release(cg, &aligned_address);

   shift = calculate_unaligned_shift(cg, address);
   if (left)
   {
      mask = shift_value(cg, JIT_SHIFT_LEFT, value_constant32(0xFFFFFF00u), shift, CPU_REG_COUNT, true);
      cg_and(cg, mem.host_reg, mem.host_reg, mask);
      value_release(cg, &mask);
      replace_value(cg, &shift, sub_values(cg, value_constant32(24), shift, CPU_REG_COUNT, false));
   }
   else
   {
      inverse_shift = sub_values(cg, value_constant32(24), shift, CPU_REG_COUNT, false);
      mask          = shift_value(cg, JIT_SHIFT_RIGHT, value_constant32(0x00FFFFFF), inverse_shift, CPU_REG_COUNT, true);
      value_release(cg, &inverse_shift);
      cg_and(cg, mem.host_reg, mem.host_reg, mask);
      value_release(cg, &mask);
   }

   value = shift_value(cg, left ? JIT_SHIFT_RIGHT : JIT_SHIFT_LEFT, regcache_read(cg, cbi->instruction.i.rt), shift, CPU_REG_COUNT, true);
   cg_or(cg, mem.host_reg, mem.host_reg, value);
   value_release(cg, &value);
   value_release(cg, &shift);

   replace_value(cg, &address, and_values(cg, address, value_constant32(~(uint32_t)3), CPU_REG_COUNT));
   store_memory(cg, cbi, address, address_spec, REG_SIZE_32, mem);
   if (g_settings.gpu_pgxp_enable)
      call_pgxp2(cg, HOST_FUNCTION(pgxp_cpu_sw), cbi, mem, address);
   value_release(cg, &address);
   value_release(cg, &mem);

   instruction_epilogue(cg);
}

static void compile_move_hi_lo(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   uintptr_t pgxp_function;
   cpu_reg_t from, to;
   jit_value_t value;

   switch (cbi->instruction.r.funct)
   {
      case CPU_FUNCT_MFHI:
         from          = CPU_REG_HI;
         to            = cbi->instruction.r.rd;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_mfhi);
         break;
      case CPU_FUNCT_MFLO:
         from          = CPU_REG_LO;
         to            = cbi->instruction.r.rd;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_mflo);
         break;
      case CPU_FUNCT_MTHI:
         from          = cbi->instruction.r.rs;
         to            = CPU_REG_HI;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_mthi);
         break;
      default:
         from          = cbi->instruction.r.rs;
         to            = CPU_REG_LO;
         pgxp_function = HOST_FUNCTION(pgxp_cpu_mtlo);
         break;
   }

   instruction_prologue(cg, cbi, false);

   value = regcache_read(cg, from);
   if (SETTINGS_USING_PGXP_CPU_MODE())
      call_pgxp1(cg, pgxp_function, cbi, value);

   regcache_write(cg, to, value);
   /* Multiplying and dividing are not followed. */
   speculative_write_reg(cg, to, speculative_none());
   instruction_epilogue(cg);
}

static void compile_add(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   const bool immediate      = (cbi->instruction.op != CPU_OP_FUNCT);
   const bool check_overflow = immediate ? (cbi->instruction.op == CPU_OP_ADDI)
      : (cbi->instruction.r.funct == CPU_FUNCT_ADD);
   const cpu_reg_t dest      = immediate ? cbi->instruction.i.rt : cbi->instruction.r.rd;
   jit_value_t lhs, rhs, result;
   speculative_value_t spec, rhs_spec;

   instruction_prologue(cg, cbi, false);

   lhs  = regcache_read(cg, cbi->instruction.r.rs);
   spec = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rs);
   if (immediate)
   {
      rhs      = value_constant32(CPU_INSTRUCTION_IMM_SEXT32(cbi->instruction));
      rhs_spec = speculative_constant(CPU_INSTRUCTION_IMM_SEXT32(cbi->instruction));
   }
   else
   {
      rhs      = regcache_read(cg, cbi->instruction.r.rt);
      rhs_spec = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rt);
   }

   if (g_settings.gpu_pgxp_enable && VALUE_IS(rhs, 0))
   {
      cg_call2(cg, NULL, HOST_FUNCTION(pgxp_cpu_move),
            value_constant32(((uint32_t)dest << 8) | (uint32_t)cbi->instruction.r.rs), lhs);
   }
   else if (SETTINGS_USING_PGXP_CPU_MODE())
   {
      if (immediate)
         call_pgxp1(cg, HOST_FUNCTION(pgxp_cpu_addi), cbi, lhs);
      else
         call_pgxp2(cg, HOST_FUNCTION(pgxp_cpu_add), cbi, lhs, rhs);
   }

   result = add_values(cg, lhs, rhs, check_overflow ? CPU_REG_COUNT : dest, check_overflow);
   if (check_overflow)
      exception_exit_on_overflow(cg, cbi);

   spec.valid  = (spec.valid && rhs_spec.valid);
   spec.value += rhs_spec.value;
   regcache_write(cg, dest, result);
   speculative_write_reg(cg, dest, spec);
   instruction_epilogue(cg);
}

static void compile_subtract(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   const bool check_overflow = (cbi->instruction.r.funct == CPU_FUNCT_SUB);
   jit_value_t lhs, rhs, result;
   speculative_value_t spec, rhs_spec;

   instruction_prologue(cg, cbi, false);

   lhs      = regcache_read(cg, cbi->instruction.r.rs);
   rhs      = regcache_read(cg, cbi->instruction.r.rt);
   spec     = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rs);
   rhs_spec = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rt);
   if (SETTINGS_USING_PGXP_CPU_MODE())
      call_pgxp2(cg, HOST_FUNCTION(pgxp_cpu_sub), cbi, lhs, rhs);

   result = sub_values(cg, lhs, rhs, check_overflow ? CPU_REG_COUNT : cbi->instruction.r.rd, check_overflow);
   if (check_overflow)
      exception_exit_on_overflow(cg, cbi);

   spec.valid  = (spec.valid && rhs_spec.valid);
   spec.value -= rhs_spec.value;
   regcache_write(cg, cbi->instruction.r.rd, result);
   speculative_write_reg(cg, cbi->instruction.r.rd, spec);
   instruction_epilogue(cg);
}

static void compile_multiply(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   const bool is_signed = (cbi->instruction.r.funct == CPU_FUNCT_MULT);
   jit_value_t rs, rt, hi, lo;

   instruction_prologue(cg, cbi, false);

   rs = regcache_read(cg, cbi->instruction.r.rs);
   rt = regcache_read(cg, cbi->instruction.r.rt);
   if (SETTINGS_USING_PGXP_CPU_MODE())
      call_pgxp2(cg, is_signed ? HOST_FUNCTION(pgxp_cpu_mult) : HOST_FUNCTION(pgxp_cpu_multu), cbi, rs, rt);

   if (VALUE_IS_CONSTANT(rs) && VALUE_IS_CONSTANT(rt))
   {
      const uint64_t result = is_signed ? (uint64_t)(value_signed_constant(rs) * value_signed_constant(rt))
         : (rs.constant_value * rt.constant_value);
      hi = value_constant32(result >> 32);
      lo = value_constant32(result);
   }
   else
   {
      hi = regcache_allocate_scratch(cg, REG_SIZE_32);
      lo = regcache_allocate_scratch(cg, REG_SIZE_32);
      cg_mul(cg, hi.host_reg, lo.host_reg, rs, rt, is_signed);
   }

   regcache_write(cg, CPU_REG_HI, hi);
   regcache_write(cg, CPU_REG_LO, lo);
   instruction_epilogue(cg);
}

static void divide_constants(uint32_t num, uint32_t denom, bool is_signed, uint32_t *lo, uint32_t *hi)
{
   if (denom == 0)
   {
      *lo = (is_signed && (num & 0x80000000u)) ? 1u : 0xFFFFFFFFu;
      *hi = num;
   }
   else if (!is_signed)
   {
      *lo = num / denom;
      *hi = num % denom;
   }
   else if (num == 0x80000000u && denom == 0xFFFFFFFFu)
   {
      *lo = 0x80000000u;
      *hi = 0;
   }
   else
   {
      *lo = (uint32_t)((int32_t)num / (int32_t)denom);
      *hi = (uint32_t)((int32_t)num % (int32_t)denom);
   }
}

static void compile_divide(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   const bool is_signed = (cbi->instruction.r.funct == CPU_FUNCT_DIV);
   jit_value_t num, denom, num_reg, denom_reg, hi, lo;
   jit_label_t not_zero           = JIT_LABEL_INIT;
   jit_label_t not_negative       = JIT_LABEL_INIT;
   jit_label_t do_divide          = JIT_LABEL_INIT;
   jit_label_t done               = JIT_LABEL_INIT;

   instruction_prologue(cg, cbi, false);

   num   = regcache_read(cg, cbi->instruction.r.rs);
   denom = regcache_read(cg, cbi->instruction.r.rt);
   if (SETTINGS_USING_PGXP_CPU_MODE())
      call_pgxp2(cg, is_signed ? HOST_FUNCTION(pgxp_cpu_div) : HOST_FUNCTION(pgxp_cpu_divu), cbi, num, denom);

   if (VALUE_IS_CONSTANT(num) && VALUE_IS_CONSTANT(denom))
   {
      uint32_t quotient, remainder;
      divide_constants((uint32_t)num.constant_value, (uint32_t)denom.constant_value, is_signed, &quotient, &remainder);
      regcache_write(cg, CPU_REG_LO, value_constant32(quotient));
      regcache_write(cg, CPU_REG_HI, value_constant32(remainder));
      instruction_epilogue(cg);
      return;
   }

   num_reg   = cg_value_in_host_reg(cg, num, false);
   denom_reg = cg_value_in_host_reg(cg, denom, false);

   /* which may free registers */
   regcache_invalidate(cg, CPU_REG_LO);
   regcache_invalidate(cg, CPU_REG_HI);

   lo = regcache_allocate_scratch(cg, REG_SIZE_32);
   hi = regcache_allocate_scratch(cg, REG_SIZE_32);

   /* It has to be in a register to be compared with on ARM. */
   if (is_signed)
      cg_copy(cg, lo.host_reg, value_constant32(0x80000000u));

   if (!VALUE_IS_CONSTANT(denom) || VALUE_IS(denom, 0))
   {
      cg_compare_and_branch_if(cg, COND_NOT_EQUAL, false, denom_reg.host_reg, value_constant32(0), &not_zero);
      cg_copy(cg, hi.host_reg, num_reg);
      if (is_signed)
      {
         cg_compare_and_branch_if(cg, COND_GREATER_EQUAL, false, num_reg.host_reg, value_constant32(0), &not_negative);
         cg_copy(cg, lo.host_reg, value_constant32(1));
         cg_branch(cg, &done);
         cg_bind_label(cg, &not_negative);
      }
      cg_copy(cg, lo.host_reg, value_constant32(0xFFFFFFFFu));
      cg_branch(cg, &done);
      cg_bind_label(cg, &not_zero);
   }

   if (is_signed && (!VALUE_IS_CONSTANT(denom) || VALUE_IS(denom, 0xFFFFFFFFu)))
   {
      /* The result of 80000000h / -1 does not fit, which some hosts raise an exception for. */
      cg_compare_and_branch_if(cg, COND_NOT_EQUAL, false, denom_reg.host_reg, value_constant32(0xFFFFFFFFu), &do_divide);
      cg_compare_and_branch_if(cg, COND_NOT_EQUAL, false, num_reg.host_reg, lo, &do_divide);
      cg_copy(cg, hi.host_reg, value_constant32(0));
      cg_branch(cg, &done);
      cg_bind_label(cg, &do_divide);
   }

   cg_div(cg, lo.host_reg, hi.host_reg, num_reg.host_reg, denom_reg.host_reg, is_signed);
   cg_bind_label(cg, &done);

   regcache_write(cg, CPU_REG_LO, lo);
   regcache_write(cg, CPU_REG_HI, hi);
   value_release(cg, &denom_reg);
   value_release(cg, &num_reg);
   instruction_epilogue(cg);
}

static void compile_set_less(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   const bool immediate = (cbi->instruction.op != CPU_OP_FUNCT);
   const bool is_signed = immediate ? (cbi->instruction.op == CPU_OP_SLTI) : (cbi->instruction.r.funct == CPU_FUNCT_SLT);
   const cpu_reg_t rs   = cbi->instruction.r.rs;
   const cpu_reg_t dest = immediate ? cbi->instruction.i.rt : cbi->instruction.r.rd;
   jit_value_t lhs, rhs, result;
   speculative_value_t spec, rhs_spec;

   instruction_prologue(cg, cbi, false);

   lhs  = regcache_read_host(cg, rs);
   spec = SPECULATIVE_READ_REG(cg, rs);
   if (immediate)
   {
      rhs      = value_constant32(CPU_INSTRUCTION_IMM_SEXT32(cbi->instruction));
      rhs_spec = speculative_constant(CPU_INSTRUCTION_IMM_SEXT32(cbi->instruction));
   }
   else
   {
      rhs      = regcache_read(cg, cbi->instruction.r.rt);
      rhs_spec = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rt);
   }

   /* which may free a register */
   if (dest != rs && (immediate || dest != cbi->instruction.r.rt))
      regcache_invalidate(cg, dest);

   if (SETTINGS_USING_PGXP_CPU_MODE())
   {
      if (immediate)
         call_pgxp1(cg, is_signed ? HOST_FUNCTION(pgxp_cpu_slti) : HOST_FUNCTION(pgxp_cpu_sltiu), cbi, lhs);
      else
         call_pgxp2(cg, is_signed ? HOST_FUNCTION(pgxp_cpu_slt) : HOST_FUNCTION(pgxp_cpu_sltu), cbi, lhs, rhs);
   }

   result = regcache_allocate_scratch(cg, REG_SIZE_32);
   cg_cmp(cg, lhs.host_reg, rhs);
   cg_set_condition(cg, result.host_reg, is_signed ? COND_LESS : COND_BELOW);
   value_release(cg, &lhs);

   spec.valid = (spec.valid && rhs_spec.valid);
   spec.value = is_signed ? ((int32_t)spec.value < (int32_t)rhs_spec.value) : (spec.value < rhs_spec.value);
   regcache_write(cg, dest, result);
   speculative_write_reg(cg, dest, spec);
   instruction_epilogue(cg);
}

/* Leaves the block with its PC set, for the block at it. That is looked up the first time it gets here, and the jump
 * made to go there. Falls through to nothing. */
static void jump_to_linked_block(code_generator_t *cg, jit_value_t pending_ticks, jit_value_t downcount,
      jit_label_t *return_to_dispatcher)
{
   uint8_t *jump_pointer;
   uint8_t *resolve_pointer;
   jit_value_t args[4];

   cg_compare_and_branch_if(cg, COND_GREATER_EQUAL, false, pending_ticks.host_reg, downcount, return_to_dispatcher);
   cg_end_block(cg, false);

   jump_pointer    = cg_code_pointer(cg);
   resolve_pointer = cg_far_code_pointer(cg);
   cg_jump(cg, resolve_pointer);

   args[0] = value_constant_ptr(cg->block);
   args[1] = value_constant_ptr(jump_pointer);
   args[2] = value_constant_ptr(resolve_pointer);
   args[3] = value_constant32(cg_code_pointer(cg) - jump_pointer);

   cg_switch_to_far_code(cg);
   cg_begin_block(cg);
   cg_call(cg, NULL, HOST_FUNCTION(cpu_code_cache_resolve_branch), 4, args);
   cg_end_block(cg, true);
   cg_switch_to_near_code(cg);
}

static void take_register(code_generator_t *cg, jit_value_t *value)
{
   regcache_allocate_reg(cg, value->host_reg);
   value->flags = VALUE_VALID | VALUE_IN_HOST_REG | VALUE_SCRATCH;
}

/* Whether a register is certain to be the same after an instruction. */
static bool leaves_register_alone(cpu_instruction_t instruction, cpu_reg_t reg)
{
   switch (instruction.op)
   {
      case CPU_OP_ADDI:
      case CPU_OP_ADDIU:
      case CPU_OP_SLTI:
      case CPU_OP_SLTIU:
      case CPU_OP_ANDI:
      case CPU_OP_ORI:
      case CPU_OP_XORI:
      case CPU_OP_LUI:
         return instruction.i.rt != reg;

      /* What they load arrives later. */
      case CPU_OP_LB:
      case CPU_OP_LBU:
      case CPU_OP_LH:
      case CPU_OP_LHU:
      case CPU_OP_LW:
      case CPU_OP_LWL:
      case CPU_OP_LWR:
      case CPU_OP_SB:
      case CPU_OP_SH:
      case CPU_OP_SW:
      case CPU_OP_SWL:
      case CPU_OP_SWR:
         return true;

      case CPU_OP_FUNCT:
         switch (instruction.r.funct)
         {
            case CPU_FUNCT_SLL:
            case CPU_FUNCT_SRL:
            case CPU_FUNCT_SRA:
            case CPU_FUNCT_SLLV:
            case CPU_FUNCT_SRLV:
            case CPU_FUNCT_SRAV:
            case CPU_FUNCT_MFHI:
            case CPU_FUNCT_MFLO:
            case CPU_FUNCT_ADD:
            case CPU_FUNCT_ADDU:
            case CPU_FUNCT_SUB:
            case CPU_FUNCT_SUBU:
            case CPU_FUNCT_AND:
            case CPU_FUNCT_OR:
            case CPU_FUNCT_XOR:
            case CPU_FUNCT_NOR:
            case CPU_FUNCT_SLT:
            case CPU_FUNCT_SLTU:
               return instruction.r.rd != reg;
            default:
               return false;
         }

      default:
         return false;
   }
}

/* Whether the registers of a branch can be compared after its delay slot, right before the jump that depends on it,
 * so that nothing has to remember what came out. */
static bool can_compare_late(const code_generator_t *cg, const cpu_block_instruction_t *cbi, cpu_reg_t rs, cpu_reg_t rt)
{
   const cpu_reg_t loaded = cg->regcache.state.load_delay_register;
   return cbi->is_direct_branch_instruction && g_settings.cpu_recompiler_block_linking && rs != CPU_REG_ZERO
      && !cg->load_delay_dirty && loaded != rs && loaded != rt
      && leaves_register_alone(cbi[1].instruction, rs)
      && (rt == CPU_REG_ZERO || leaves_register_alone(cbi[1].instruction, rt));
}

/* A condition other than COND_ALWAYS is about lhs, which this takes, and rhs. If lhs is nothing they are rs and rt, for
 * which can_compare_late() is true. lr_reg is the register to link to, or CPU_REG_COUNT. branch_target is not a scratch
 * value. */
static void compile_branch_to(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_cond_t condition,
      cpu_reg_t rs, cpu_reg_t rt, jit_value_t lhs, jit_value_t rhs, cpu_reg_t lr_reg, jit_value_t branch_target)
{
   const bool conditional = (condition != COND_ALWAYS);
   const bool link_block  = (cbi->is_direct_branch_instruction && g_settings.cpu_recompiler_block_linking);
   const bool late        = (conditional && !VALUE_IS_VALID(lhs));
   const bool link        = (lr_reg != CPU_REG_COUNT && lr_reg != CPU_REG_ZERO);
   jit_label_t branch_not_taken     = JIT_LABEL_INIT;
   jit_label_t return_to_dispatcher = JIT_LABEL_INIT;
   const jit_value_t next_pc        = value_constant32(cg->pc + CPU_INSTRUCTION_SIZE);
   jit_value_t new_pc               = value_none();
   jit_value_t take_branch          = value_none();
   jit_value_t pending_ticks, downcount;

   /* It is invalidated below, but jalr may jump to it. */
   if (link)
      regcache_flush(cg, lr_reg, false, true);

   if (conditional && !link_block)
   {
      new_pc = copy_value(cg, next_pc, CPU_REG_COUNT);
      cg_compare_and_branch_if(cg, condition, true, lhs.host_reg, rhs, &branch_not_taken);
   }
   else if (conditional && !late)
   {
      take_branch = regcache_allocate_scratch(cg, REG_SIZE_32);
      if (COND_IS_OF_ONE_VALUE(condition))
         cg_test(cg, lhs.host_reg, value_view(lhs, REG_SIZE_32));
      else
         cg_cmp(cg, lhs.host_reg, rhs);
      cg_set_condition(cg, take_branch.host_reg, condition);
   }
   value_release(cg, &lhs);

   if (link)
   {
      /* There may be two ways on from here, so it cannot be left in the cache, and a load that is under way must not
       * arrive after it. */
      cg_cancel_interpreter_load_delay(cg, lr_reg);
      regcache_cancel_load_delay(cg, lr_reg);
      cg_store_field(cg, CPU_STATE_GPR_OFFSET(lr_reg), next_pc);
      regcache_invalidate(cg, lr_reg);
   }

   /* Checked even without memory exceptions: the dispatcher indexes its block table with the PC, and a misaligned one
    * (jr to a pointer read from unmapped memory, say) makes it read outside the table. */
   if (!VALUE_IS_CONSTANT(branch_target) || (branch_target.constant_value & 3u) != 0)
   {
      jit_label_t aligned = JIT_LABEL_INIT;

      if (!VALUE_IS_CONSTANT(branch_target))
      {
         cg_test(cg, branch_target.host_reg, value_constant32(3));
         cg_branch_if(cg, COND_ZERO, false, &aligned);
      }

      regcache_push_state(cg);
      cg_jump(cg, cg_far_code_pointer(cg));
      cg_bind_label(cg, &aligned);

      cg_switch_to_far_code(cg);
      cg_store_field(cg, STATE_OFFSET(cop0_regs.BadVaddr), branch_target);
      cg_call2(cg, NULL, HOST_FUNCTION(cpu_raise_exception_at),
            value_constant32(CPU_COP0_CAUSE_FOR_EXCEPTION(CPU_EXCEPTION_ADEL, false, false, 0)), branch_target);
      cg_exception_exit(cg);
      cg_switch_to_near_code(cg);
      regcache_pop_state(cg);
   }

   if (!link_block)
   {
      if (conditional)
      {
         cg_copy(cg, new_pc.host_reg, branch_target);
         cg_bind_label(cg, &branch_not_taken);
         write_new_pc(cg, new_pc, true);
         value_release(cg, &new_pc);
      }
      else
         write_new_pc(cg, branch_target, true);
      instruction_epilogue(cg);
      return;
   }

   /* The delay slot comes before the two ways the block can end. */
   instruction_epilogue(cg);
   cg->current_instruction++;
   compile_instruction(cg, cg->current_instruction);

   /* syscall and break have raised their exception by now, and execution goes on there. */
   if (cpu_instruction_flags(cg->current_instruction->instruction) & CPU_INSTRUCTION_EXIT_BLOCK)
   {
      value_release(cg, &take_branch);
      return;
   }

   if (late)
   {
      lhs = regcache_read_host(cg, rs);
      rhs = regcache_read(cg, rt);
   }
   block_epilogue(cg);
   cg->block_linked = true;
   if (late)
   {
      /* They are not in the cache any more, but still in their registers. */
      take_register(cg, &lhs);
      if (VALUE_IS_IN_HOST_REG(rhs) && rhs.host_reg != lhs.host_reg)
         take_register(cg, &rhs);
   }

   pending_ticks = add_and_get_pending_cycles(cg);
   downcount     = regcache_allocate_scratch(cg, REG_SIZE_32);
   cg_load_field(cg, downcount.host_reg, REG_SIZE_32, STATE_OFFSET(downcount));

   if (conditional)
   {
      if (late)
         cg_compare_and_branch_if(cg, condition, true, lhs.host_reg, rhs, &branch_not_taken);
      else
         cg_branch_if_bit_clear(cg, take_branch.host_reg, 0, &branch_not_taken);
      regcache_push_state(cg);
      write_new_pc(cg, branch_target, false);
      jump_to_linked_block(cg, pending_ticks, downcount, &return_to_dispatcher);
      regcache_pop_state(cg);
      cg_bind_label(cg, &branch_not_taken);
   }

   regcache_push_state(cg);
   write_new_pc(cg, conditional ? next_pc : branch_target, true);
   jump_to_linked_block(cg, pending_ticks, downcount, &return_to_dispatcher);
   regcache_pop_state(cg);

   cg_bind_label(cg, &return_to_dispatcher);
   cg_end_block(cg, true);

   value_release(cg, &downcount);
   value_release(cg, &pending_ticks);
   value_release(cg, &take_branch);
   value_release(cg, &rhs);
   value_release(cg, &lhs);
}

static void compile_branch(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   cpu_reg_t rs         = cbi->instruction.i.rs;
   cpu_reg_t rt         = cbi->instruction.i.rt;
   cpu_reg_t lr_reg     = CPU_REG_COUNT;
   jit_cond_t condition = COND_ALWAYS;
   jit_value_t lhs      = value_none();
   jit_value_t rhs      = value_none();
   jit_value_t branch_target;

   instruction_prologue(cg, cbi, false);

   branch_target = value_constant32(cg->pc + (CPU_INSTRUCTION_IMM_SEXT32(cbi->instruction) << 2));

   switch (cbi->instruction.op)
   {
      case CPU_OP_J:
      case CPU_OP_JAL:
         branch_target = value_constant32((cg->pc & 0xF0000000u) | (cbi->instruction.j.target << 2));
         if (cbi->instruction.op == CPU_OP_JAL)
            lr_reg = CPU_REG_RA;
         break;

      case CPU_OP_BEQ:
      case CPU_OP_BNE:
         if (rs == CPU_REG_ZERO)
         {
            rs = rt;
            rt = CPU_REG_ZERO;
         }
         if (cbi->instruction.op == CPU_OP_BNE)
            condition = COND_NOT_EQUAL;
         else if (rs != CPU_REG_ZERO)
            condition = COND_EQUAL;
         break;

      case CPU_OP_BGTZ:
      case CPU_OP_BLEZ:
         condition = (cbi->instruction.op == CPU_OP_BGTZ) ? COND_GREATER : COND_LESS_EQUAL;
         rt        = CPU_REG_ZERO;
         break;

      case CPU_OP_B:
      {
         const bool bgez = (rt & 1u) != 0;
         const bool link = (rt & 0x1Eu) == 0x10u;

         if (!bgez || rs != CPU_REG_ZERO)
            condition = bgez ? COND_POSITIVE_OR_ZERO : COND_NEGATIVE;
         rt = CPU_REG_ZERO;
         if (link)
         {
            /* It may be ra, which is linked to whether the branch is taken or not. */
            if (condition != COND_ALWAYS)
               lhs = regcache_read_scratch(cg, rs);
            cg_cancel_interpreter_load_delay(cg, CPU_REG_RA);
            regcache_write(cg, CPU_REG_RA, value_constant32(cg->pc + CPU_INSTRUCTION_SIZE));
         }
         break;
      }

      default:
         switch (cbi->instruction.r.funct)
         {
            case CPU_FUNCT_JR:
            case CPU_FUNCT_JALR:
               branch_target = regcache_read(cg, rs);
               if (cbi->instruction.r.funct == CPU_FUNCT_JALR)
                  lr_reg = cbi->instruction.r.rd;
               break;
            default:
               exception_exit(cg, cbi,
                     (cbi->instruction.r.funct == CPU_FUNCT_SYSCALL) ? CPU_EXCEPTION_SYSCALL : CPU_EXCEPTION_BP);
               instruction_epilogue(cg);
               return;
         }
         break;
   }

   if (condition != COND_ALWAYS && !VALUE_IS_VALID(lhs) && !can_compare_late(cg, cbi, rs, rt))
   {
      lhs = regcache_read_host(cg, rs);
      rhs = regcache_read(cg, rt);
   }
   compile_branch_to(cg, cbi, condition, rs, rt, lhs, rhs, lr_reg, branch_target);
}

static void compile_lui(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   const uint32_t value = CPU_INSTRUCTION_IMM_ZEXT32(cbi->instruction) << 16;

   instruction_prologue(cg, cbi, false);

   if (SETTINGS_USING_PGXP_CPU_MODE())
      call_pgxp0(cg, HOST_FUNCTION(pgxp_cpu_lui), cbi);

   regcache_write(cg, cbi->instruction.i.rt, value_constant32(value));
   speculative_write_reg(cg, cbi->instruction.i.rt, speculative_constant(value));
   instruction_epilogue(cg);
}

/* --- coprocessor 0 --- */

/* What can be moved to a register and from it without anything else happening. */
static bool get_cop0_register(cpu_cop0_reg_t reg, uint32_t *offset, uint32_t *write_mask)
{
   *write_mask = 0;
   switch (reg)
   {
      case CPU_COP0_REG_BPC:
         *offset     = STATE_OFFSET(cop0_regs.BPC);
         *write_mask = 0xFFFFFFFFu;
         return true;
      case CPU_COP0_REG_BPCM:
         *offset     = STATE_OFFSET(cop0_regs.BPCM);
         *write_mask = 0xFFFFFFFFu;
         return true;
      case CPU_COP0_REG_BDA:
         *offset     = STATE_OFFSET(cop0_regs.BDA);
         *write_mask = 0xFFFFFFFFu;
         return true;
      case CPU_COP0_REG_BDAM:
         *offset     = STATE_OFFSET(cop0_regs.BDAM);
         *write_mask = 0xFFFFFFFFu;
         return true;
      case CPU_COP0_REG_DCIC:
         *offset     = STATE_OFFSET(cop0_regs.dcic.bits);
         *write_mask = CPU_COP0_DCIC_WRITE_MASK;
         return true;
      case CPU_COP0_REG_SR:
         *offset     = STATE_OFFSET(cop0_regs.sr.bits);
         *write_mask = CPU_COP0_SR_WRITE_MASK;
         return true;
      case CPU_COP0_REG_CAUSE:
         *offset     = STATE_OFFSET(cop0_regs.cause.bits);
         *write_mask = CPU_COP0_CAUSE_WRITE_MASK;
         return true;
      case CPU_COP0_REG_JUMPDEST:
         *offset = STATE_OFFSET(cop0_regs.TAR);
         return true;
      case CPU_COP0_REG_BADVADDR:
         *offset = STATE_OFFSET(cop0_regs.BadVaddr);
         return true;
      case CPU_COP0_REG_EPC:
         *offset = STATE_OFFSET(cop0_regs.EPC);
         return true;
      case CPU_COP0_REG_PRID:
         *offset = STATE_OFFSET(cop0_regs.PRID);
         return true;
      default:
         return false;
   }
}

/* Has the events run after this block if an interrupt that is enabled and pending is not masked. sr_reg has SR and is
 * changed. */
static void check_for_interrupt(code_generator_t *cg, uint32_t sr_reg, bool check_enabled)
{
   jit_label_t no_interrupt = JIT_LABEL_INIT;
   jit_value_t cause = regcache_allocate_scratch(cg, REG_SIZE_32);

   cg_load_field(cg, cause.host_reg, REG_SIZE_32, STATE_OFFSET(cop0_regs.cause.bits));
   if (check_enabled)
      cg_branch_if_bit_clear(cg, sr_reg, 0, &no_interrupt);
   cg_and(cg, sr_reg, sr_reg, cause);
   cg_test(cg, sr_reg, value_constant32(0xFF00));
   cg_branch_if(cg, COND_ZERO, false, &no_interrupt);
   cg_store_field(cg, STATE_OFFSET(downcount), value_constant32(0));
   cg_bind_label(cg, &no_interrupt);
   value_release(cg, &cause);
}

/* Leaves the block if there are breakpoints now. */
static void check_for_breakpoints(code_generator_t *cg)
{
   jit_label_t not_enabled = JIT_LABEL_INIT;
   jit_value_t dcic = regcache_allocate_scratch(cg, REG_SIZE_32);

   cg_load_field(cg, dcic.host_reg, REG_SIZE_32, STATE_OFFSET(cop0_regs.dcic.bits));
   cg_and(cg, dcic.host_reg, dcic.host_reg, value_constant32(CPU_COP0_DCIC_MASTER_ENABLE_BITS));
   cg_compare_and_branch_if(cg, COND_NOT_EQUAL, false, dcic.host_reg, value_constant32(CPU_COP0_DCIC_MASTER_ENABLE_BITS),
         &not_enabled);

   cg_load_field(cg, dcic.host_reg, REG_SIZE_32, STATE_OFFSET(cop0_regs.dcic.bits));
   cg_test(cg, dcic.host_reg, value_constant32(CPU_COP0_DCIC_ANY_BREAKPOINTS_ENABLED_BITS));
   cg_branch_if(cg, COND_ZERO, false, &not_enabled);

   cg_call0(cg, NULL, HOST_FUNCTION(cpu_update_debug_dispatcher));
   cg_load_field(cg, dcic.host_reg, REG_SIZE_8, STATE_OFFSET(use_debug_dispatcher));
   cg_branch_if_bit_clear(cg, dcic.host_reg, 0, &not_enabled);

   cg_jump(cg, cg_far_code_pointer(cg));
   cg_switch_to_far_code(cg);
   regcache_push_state(cg);
   write_new_pc(cg, value_constant32(cg->pc), false);
   cg_exception_exit(cg);
   regcache_pop_state(cg);
   cg_switch_to_near_code(cg);

   cg_bind_label(cg, &not_enabled);
   value_release(cg, &dcic);
}

static void compile_mfc0(code_generator_t *cg, const cpu_block_instruction_t *cbi, uint32_t offset)
{
   const cpu_reg_t rt = cbi->instruction.r.rt;
   jit_value_t value  = regcache_allocate_scratch(cg, REG_SIZE_32);

   cg_load_field(cg, value.host_reg, REG_SIZE_32, offset);
   if (SETTINGS_USING_PGXP_CPU_MODE())
      call_pgxp1(cg, HOST_FUNCTION(pgxp_cpu_mfc0), cbi, value);

   regcache_write_delayed(cg, rt, value);
   speculative_write_reg(cg, rt, (cbi->instruction.r.rd == CPU_COP0_REG_SR) ? cg->speculative_sr : speculative_none());
}

static void compile_mtc0(code_generator_t *cg, const cpu_block_instruction_t *cbi, uint32_t offset, uint32_t write_mask)
{
   const cpu_cop0_reg_t reg = cbi->instruction.r.rd;
   jit_value_t value, new_value, old_value;

   if (write_mask == 0)
      return;

   value     = regcache_read(cg, cbi->instruction.r.rt);
   new_value = value;
   if (write_mask != 0xFFFFFFFFu)
   {
      new_value = and_values(cg, value, value_constant32(write_mask), CPU_REG_COUNT);
      old_value = regcache_allocate_scratch(cg, REG_SIZE_32);
      cg_load_field(cg, old_value.host_reg, REG_SIZE_32, offset);
      cg_and(cg, old_value.host_reg, old_value.host_reg, value_constant32(~write_mask));
      if (VALUE_IS_CONSTANT(new_value))
      {
         if (new_value.constant_value != 0)
            cg_or(cg, old_value.host_reg, old_value.host_reg, new_value);
         new_value = old_value;
      }
      else
      {
         cg_or(cg, new_value.host_reg, new_value.host_reg, old_value);
         value_release(cg, &old_value);
      }
   }
   if (SETTINGS_USING_PGXP_CPU_MODE())
      call_pgxp2(cg, HOST_FUNCTION(pgxp_cpu_mtc0), cbi, new_value, value);

   if (reg == CPU_COP0_REG_SR)
   {
      cg->speculative_sr = SPECULATIVE_READ_REG(cg, cbi->instruction.r.rt);
      if (SETTINGS_USING_FASTMEM())
      {
         /* What generated code uses of memory depends on whether the cache is isolated. */
         jit_label_t not_changed = JIT_LABEL_INIT;
         old_value = regcache_allocate_scratch(cg, REG_SIZE_32);
         cg_load_field(cg, old_value.host_reg, REG_SIZE_32, offset);
         cg_store_field(cg, offset, new_value);
         cg_xor(cg, old_value.host_reg, old_value.host_reg, new_value);
         cg_branch_if_bit_clear(cg, old_value.host_reg, 16, &not_changed);
         cg_call0(cg, NULL, HOST_FUNCTION(cpu_update_fastmem_base));
         cg_update_fastmem_base(cg);
         cg_bind_label(cg, &not_changed);
         value_release(cg, &old_value);
      }
      else
         cg_store_field(cg, offset, new_value);
   }
   else
      cg_store_field(cg, offset, new_value);

   if (write_mask != 0xFFFFFFFFu)
      value_release(cg, &new_value);

   if (reg == CPU_COP0_REG_CAUSE || reg == CPU_COP0_REG_SR)
   {
      jit_value_t sr = regcache_allocate_scratch(cg, REG_SIZE_32);
      cg_load_field(cg, sr.host_reg, REG_SIZE_32, STATE_OFFSET(cop0_regs.sr.bits));
      check_for_interrupt(cg, sr.host_reg, true);
      value_release(cg, &sr);
   }
   else if (reg == CPU_COP0_REG_DCIC && g_settings.cpu_recompiler_memory_exceptions && !cbi->is_branch_delay_slot)
      check_for_breakpoints(cg);
}

static void compile_rfe(code_generator_t *cg)
{
   jit_value_t sr       = regcache_allocate_scratch(cg, REG_SIZE_32);
   jit_value_t new_mode = regcache_allocate_scratch(cg, REG_SIZE_32);

   /* Pops the lower two of the three pairs of mode bits. */
   cg_load_field(cg, sr.host_reg, REG_SIZE_32, STATE_OFFSET(cop0_regs.sr.bits));
   cg_shift(cg, JIT_SHIFT_RIGHT, new_mode.host_reg, sr.host_reg, value_constant32(2), true);
   cg_and(cg, new_mode.host_reg, new_mode.host_reg, value_constant32(0x0F));
   cg_and(cg, sr.host_reg, sr.host_reg, value_constant32(~(uint32_t)0x0F));
   cg_or(cg, sr.host_reg, sr.host_reg, new_mode);
   value_release(cg, &new_mode);
   cg_store_field(cg, STATE_OFFSET(cop0_regs.sr.bits), sr);

   check_for_interrupt(cg, sr.host_reg, false);
   value_release(cg, &sr);
}

static void compile_cop0(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   if (CPU_INSTRUCTION_IS_COP_COMMON(cbi->instruction))
   {
      const uint32_t op = CPU_INSTRUCTION_COP_COMMON_OP(cbi->instruction);
      uint32_t offset, write_mask;
      if ((op == CPU_COP_MFCN || op == CPU_COP_MTCN)
            && get_cop0_register((cpu_cop0_reg_t)cbi->instruction.r.rd, &offset, &write_mask))
      {
         instruction_prologue(cg, cbi, false);
         if (op == CPU_COP_MFCN)
            compile_mfc0(cg, cbi, offset);
         else
            compile_mtc0(cg, cbi, offset, write_mask);
         instruction_epilogue(cg);
         return;
      }
   }
   else if (CPU_INSTRUCTION_COP0_OP(cbi->instruction) == CPU_COP0_RFE)
   {
      instruction_prologue(cg, cbi, false);
      compile_rfe(cg);
      instruction_epilogue(cg);
      return;
   }

   compile_fallback(cg, cbi);
}

/* --- the GTE --- */

static jit_value_t read_gte_register(code_generator_t *cg, uint32_t index)
{
   jit_value_t value = regcache_allocate_scratch(cg, REG_SIZE_32);
   switch (index)
   {
      case 28: /* IRGB */
      case 29: /* ORGB */
         cg_call1(cg, &value, HOST_FUNCTION(gte_read_register), value_constant32(index));
         break;
      case 15: /* SXYP is SXY2 */
         cg_load_field(cg, value.host_reg, REG_SIZE_32, CPU_STATE_GTE_OFFSET(14));
         break;
      default:
         cg_load_field(cg, value.host_reg, REG_SIZE_32, CPU_STATE_GTE_OFFSET(index));
         break;
   }
   return value;
}

static void write_gte_register(code_generator_t *cg, uint32_t index, jit_value_t value)
{
   jit_value_t temp;
   switch (index)
   {
      case 1:  /* V0 z */
      case 3:  /* V1 z */
      case 5:  /* V2 z */
      case 8:  /* IR0 */
      case 9:  /* IR1 */
      case 10: /* IR2 */
      case 11: /* IR3 */
      case 36: /* RT33 */
      case 44: /* L33 */
      case 52: /* LR33 */
      case 58: /* H, which is read as signed but used as unsigned */
      case 59: /* DQA */
      case 61: /* ZSF3 */
      case 62: /* ZSF4 */
         temp = extend_value(cg, value, REG_SIZE_16, true);
         cg_store_field(cg, CPU_STATE_GTE_OFFSET(index), temp);
         value_release(cg, &temp);
         break;

      case 7:  /* OTZ */
      case 16: /* SZ0 */
      case 17: /* SZ1 */
      case 18: /* SZ2 */
      case 19: /* SZ3 */
         temp = extend_value(cg, value, REG_SIZE_16, false);
         cg_store_field(cg, CPU_STATE_GTE_OFFSET(index), temp);
         value_release(cg, &temp);
         break;

      case 15: /* SXYP pushes the others along */
         temp = regcache_allocate_scratch(cg, REG_SIZE_32);
         cg_load_field(cg, temp.host_reg, REG_SIZE_32, CPU_STATE_GTE_OFFSET(13));
         cg_store_field(cg, CPU_STATE_GTE_OFFSET(12), temp);
         cg_load_field(cg, temp.host_reg, REG_SIZE_32, CPU_STATE_GTE_OFFSET(14));
         cg_store_field(cg, CPU_STATE_GTE_OFFSET(13), temp);
         cg_store_field(cg, CPU_STATE_GTE_OFFSET(14), value);
         value_release(cg, &temp);
         break;

      case 28: /* IRGB */
      case 30: /* LZCS */
      case 63: /* FLAG */
         cg_call2(cg, NULL, HOST_FUNCTION(gte_write_register), value_constant32(index), value);
         break;

      case 29: /* ORGB */
      case 31: /* LZCR */
         break;

      default:
         cg_store_field(cg, CPU_STATE_GTE_OFFSET(index), value);
         break;
   }
}

static void compile_cop2(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   jit_value_t address, value;
   uint32_t reg;

   if (cbi->instruction.op == CPU_OP_COP2 && CPU_INSTRUCTION_IS_COP_COMMON(cbi->instruction))
   {
      const uint32_t op = CPU_INSTRUCTION_COP_COMMON_OP(cbi->instruction);
      if (op != CPU_COP_MFCN && op != CPU_COP_CFCN && op != CPU_COP_MTCN && op != CPU_COP_CTCN)
      {
         compile_fallback(cg, cbi);
         return;
      }
   }

   stall_until_gte_complete(cg);
   instruction_prologue(cg, cbi, false);

   if (cbi->instruction.op != CPU_OP_COP2)
   {
      const speculative_value_t address_spec = speculative_address(cg, cbi);
      reg     = cbi->instruction.i.rt;
      address = calculate_address(cg, cbi, g_settings.gpu_pgxp_enable);
      if (cbi->instruction.op == CPU_OP_LWC2)
      {
         value = load_memory(cg, cbi, address, address_spec, REG_SIZE_32, false);
         write_gte_register(cg, reg, value);
         if (g_settings.gpu_pgxp_enable)
            call_pgxp2(cg, HOST_FUNCTION(pgxp_cpu_lwc2), cbi, value, address);
      }
      else
      {
         value = read_gte_register(cg, reg);
         store_memory(cg, cbi, address, address_spec, REG_SIZE_32, value);
         if (g_settings.gpu_pgxp_enable)
            call_pgxp2(cg, HOST_FUNCTION(pgxp_cpu_swc2), cbi, value, address);
         speculative_store(cg, address_spec, REG_SIZE_32, speculative_none());
      }
      value_release(cg, &value);
      value_release(cg, &address);
   }
   else if (CPU_INSTRUCTION_IS_COP_COMMON(cbi->instruction))
   {
      const uint32_t op  = CPU_INSTRUCTION_COP_COMMON_OP(cbi->instruction);
      const cpu_reg_t rt = cbi->instruction.r.rt;
      reg = cbi->instruction.r.rd + ((op == CPU_COP_CFCN || op == CPU_COP_CTCN) ? 32u : 0u);
      if (op == CPU_COP_MFCN || op == CPU_COP_CFCN)
      {
         value = read_gte_register(cg, reg);
         if (g_settings.gpu_pgxp_enable)
            call_pgxp1(cg, (op == CPU_COP_CFCN) ? HOST_FUNCTION(pgxp_cpu_cfc2) : HOST_FUNCTION(pgxp_cpu_mfc2), cbi, value);
         regcache_write_delayed(cg, rt, value);
         speculative_write_reg(cg, rt, speculative_none());
      }
      else
      {
         value = regcache_read(cg, rt);
         write_gte_register(cg, reg, value);
         if (g_settings.gpu_pgxp_enable)
            call_pgxp1(cg, (op == CPU_COP_CTCN) ? HOST_FUNCTION(pgxp_cpu_ctc2) : HOST_FUNCTION(pgxp_cpu_mtc2), cbi, value);
      }
   }
   else
   {
      TickCount ticks;
      const gte_command_t command = gte_get_command(cbi->instruction.bits, &ticks);
      /* Not every command does something. */
      if (command)
      {
         cg_call1(cg, NULL, HOST_FUNCTION(command),
               value_constant32(cbi->instruction.bits & GTE_INSTRUCTION_REQUIRED_BITS_MASK));
         cg->gte_done_cycle = cg->delayed_cycles_add + ticks;
      }
   }

   instruction_epilogue(cg);
}

/* --- blocks --- */

static void compile_instruction(code_generator_t *cg, const cpu_block_instruction_t *cbi)
{
   if (cbi->instruction.bits == 0)
   {
      instruction_prologue(cg, cbi, false);
      instruction_epilogue(cg);
      return;
   }

   switch (cbi->instruction.op)
   {
      case CPU_OP_ANDI:
      case CPU_OP_ORI:
      case CPU_OP_XORI:
         compile_bitwise(cg, cbi);
         return;

      case CPU_OP_LB:
      case CPU_OP_LBU:
      case CPU_OP_LH:
      case CPU_OP_LHU:
      case CPU_OP_LW:
         compile_load(cg, cbi);
         return;

      case CPU_OP_LWL:
      case CPU_OP_LWR:
         compile_load_left_right(cg, cbi);
         return;

      case CPU_OP_SB:
      case CPU_OP_SH:
      case CPU_OP_SW:
         compile_store(cg, cbi);
         return;

      case CPU_OP_SWL:
      case CPU_OP_SWR:
         compile_store_left_right(cg, cbi);
         return;

      case CPU_OP_J:
      case CPU_OP_JAL:
      case CPU_OP_B:
      case CPU_OP_BEQ:
      case CPU_OP_BNE:
      case CPU_OP_BGTZ:
      case CPU_OP_BLEZ:
         compile_branch(cg, cbi);
         return;

      case CPU_OP_ADDI:
      case CPU_OP_ADDIU:
         compile_add(cg, cbi);
         return;

      case CPU_OP_SLTI:
      case CPU_OP_SLTIU:
         compile_set_less(cg, cbi);
         return;

      case CPU_OP_LUI:
         compile_lui(cg, cbi);
         return;

      case CPU_OP_COP0:
         compile_cop0(cg, cbi);
         return;

      case CPU_OP_COP2:
      case CPU_OP_LWC2:
      case CPU_OP_SWC2:
         compile_cop2(cg, cbi);
         return;

      case CPU_OP_FUNCT:
         break;

      default:
         compile_fallback(cg, cbi);
         return;
   }

   switch (cbi->instruction.r.funct)
   {
      case CPU_FUNCT_AND:
      case CPU_FUNCT_OR:
      case CPU_FUNCT_XOR:
      case CPU_FUNCT_NOR:
         compile_bitwise(cg, cbi);
         break;

      case CPU_FUNCT_SLL:
      case CPU_FUNCT_SRL:
      case CPU_FUNCT_SRA:
      case CPU_FUNCT_SLLV:
      case CPU_FUNCT_SRLV:
      case CPU_FUNCT_SRAV:
         compile_shift(cg, cbi);
         break;

      case CPU_FUNCT_MFHI:
      case CPU_FUNCT_MFLO:
      case CPU_FUNCT_MTHI:
      case CPU_FUNCT_MTLO:
         compile_move_hi_lo(cg, cbi);
         break;

      case CPU_FUNCT_ADD:
      case CPU_FUNCT_ADDU:
         compile_add(cg, cbi);
         break;

      case CPU_FUNCT_SUB:
      case CPU_FUNCT_SUBU:
         compile_subtract(cg, cbi);
         break;

      case CPU_FUNCT_MULT:
      case CPU_FUNCT_MULTU:
         compile_multiply(cg, cbi);
         break;

      case CPU_FUNCT_DIV:
      case CPU_FUNCT_DIVU:
         compile_divide(cg, cbi);
         break;

      case CPU_FUNCT_SLT:
      case CPU_FUNCT_SLTU:
         compile_set_less(cg, cbi);
         break;

      case CPU_FUNCT_JR:
      case CPU_FUNCT_JALR:
      case CPU_FUNCT_SYSCALL:
      case CPU_FUNCT_BREAK:
         compile_branch(cg, cbi);
         break;

      default:
         compile_fallback(cg, cbi);
         break;
   }
}

bool code_generator_compile_block(code_generator_t *cg, cpu_code_block_t *block)
{
   uint8_t *code;

   cg->block           = block;
   cg->block_end       = block->instructions + block->num_instructions;
   cg->pc              = CPU_BLOCK_KEY_PC(block->key);
   cg->pc_valid        = true;
   block->num_backpatches = 0;

   cg_begin_block(cg);
   block_prologue(cg);

   for (cg->current_instruction = block->instructions; cg->current_instruction != cg->block_end; cg->current_instruction++)
   {
      compile_instruction(cg, cg->current_instruction);
      if (cg->failed)
         return false;
   }

   if (!cg->block_linked)
   {
      /* A block that stops in straight-line code (too long, or before an instruction that cannot be read) carries on
       * at the next instruction; branches and exceptions have set the PC themselves. */
      const cpu_block_instruction_t *last = cg->block_end - 1;
      if (cg->pc_valid && !last->is_branch_instruction && !last->is_branch_delay_slot
            && !(cpu_instruction_flags(last->instruction) & CPU_INSTRUCTION_EXIT_BLOCK))
         write_new_pc(cg, value_constant32(cg->pc), true);

      block_epilogue(cg);
      cg_add_pending_cycles(cg, true);
      cg_end_block(cg, true);
   }

   code = cg_finalize_code(cg, &block->host_code_size);
   if (!code)
      return false;
   block->host_code = (cpu_host_code_t)(uintptr_t)code;
   return true;
}

#include "common/jit_code_buffer.h"

#include "bus.h"
#include "cpu_core.h"
#include "cpu_recompiler_code_generator.h"
#include "cpu_recompiler_emitter_x64.h"
#include "settings.h"
#include "timing_event.h"

/* What addresses the CPU's state and RAM. Both are preserved by calls. */
#define RCPUPTR     X64_RBP
#define RMEMBASEPTR X64_RBX

/* These are not allocated, so that anything can use them within an instruction. */
#define RRETURN     X64_RAX
#ifdef ABI_WIN64
#define RARG1       X64_RCX
static const uint8_t s_argument_registers[4] = { X64_RCX, X64_RDX, X64_R8, X64_R9 };
#define FUNCTION_CALL_SHADOW_SPACE 32
#else
#define RARG1       X64_RDI
static const uint8_t s_argument_registers[4] = { X64_RDI, X64_RSI, X64_RDX, X64_RCX };
#define FUNCTION_CALL_SHADOW_SPACE 0
#endif

#define REG_BIT(reg) (1u << (reg))

#define STATE_OFFSET(field) ((uint32_t)offsetof(cpu_state_t, field))
#define STATE_MEM(field)    x64_mem_base(RCPUPTR, (int32_t)STATE_OFFSET(field))

void cg_initialize_registers(code_generator_t *cg)
{
   /* Those that calls preserve come first. */
#ifdef ABI_WIN64
   static const uint8_t allocation_order[] = { X64_RBX, X64_RBP, X64_RDI, X64_RSI, X64_R12, X64_R13, X64_R14, X64_R15,
      X64_R10, X64_R11 };
   const uint32_t callee_saved = REG_BIT(X64_RBX) | REG_BIT(X64_RBP) | REG_BIT(X64_RDI) | REG_BIT(X64_RSI)
      | REG_BIT(X64_R12) | REG_BIT(X64_R13) | REG_BIT(X64_R14) | REG_BIT(X64_R15);
#else
   static const uint8_t allocation_order[] = { X64_RBX, X64_RBP, X64_R12, X64_R13, X64_R14, X64_R15, X64_R8, X64_R9,
      X64_R10, X64_R11 };
   const uint32_t callee_saved = REG_BIT(X64_RBX) | REG_BIT(X64_RBP) | REG_BIT(X64_R12)
      | REG_BIT(X64_R13) | REG_BIT(X64_R14) | REG_BIT(X64_R15);
#endif
   regcache_initialize(cg, allocation_order, sizeof(allocation_order), 0xFFFFu & ~(callee_saved | REG_BIT(X64_RSP)), callee_saved);
}

uint32_t cg_argument_register(uint32_t index)
{
   return s_argument_registers[index];
}

uint32_t cg_return_register(void)
{
   return RRETURN;
}

jit_value_t cg_value_in_host_reg(code_generator_t *cg, jit_value_t value, bool allow_zero_register)
{
   jit_value_t reg;
   if (VALUE_IS_IN_HOST_REG(value))
      return value_host_reg(value.host_reg, value.size);
   reg = regcache_allocate_scratch(cg, value.size);
   cg_copy(cg, reg.host_reg, value);
   return reg;
}

/* --- blocks --- */

void cg_begin_block(code_generator_t *cg)
{
   /* The dispatcher has set the first one. */
   regcache_assume_callee_saved(cg);
   regcache_allocate_reg(cg, RCPUPTR);
   if (cg->block->contains_loadstore_instructions)
   {
      regcache_allocate_reg(cg, RMEMBASEPTR);
      x64_mov_rm(cg->emit, REG_SIZE_64, RMEMBASEPTR, STATE_MEM(fastmem_base));
   }
}

void cg_end_block(code_generator_t *cg, bool emit_return)
{
   regcache_free_reg(cg, RCPUPTR);
   if (cg->block->contains_loadstore_instructions)
      regcache_free_reg(cg, RMEMBASEPTR);
   regcache_pop_callee_saved(cg, true);
   if (emit_return)
      x64_ret(cg->emit);
}

void cg_exception_exit(code_generator_t *cg)
{
   cg_add_pending_cycles(cg, false);
   cg_flush_for_exception_exit(cg);
   regcache_pop_callee_saved(cg, false);
   x64_ret(cg->emit);
}

void cg_exception_exit_on_bool(code_generator_t *cg, jit_value_t value)
{
   x64_test_rr(cg->emit, REG_SIZE_8, value.host_reg, value.host_reg);
   x64_jcc(cg->emit, X64_CC_NE, cg_far_code_pointer(cg));

   regcache_push_state(cg);
   cg_switch_to_far_code(cg);
   cg_exception_exit(cg);
   cg_switch_to_near_code(cg);
   regcache_pop_state(cg);
}

/* --- operations --- */

void cg_extend(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, reg_size_t from_size,
      bool sign_extend)
{
   x64_movx_rr(cg->emit, to_reg, from_reg, from_size, sign_extend);
}

void cg_copy(code_generator_t *cg, uint32_t to_reg, jit_value_t value)
{
   if (!VALUE_IS_CONSTANT(value))
   {
      if (value.size < REG_SIZE_32)
         x64_movx_rr(cg->emit, to_reg, value.host_reg, value.size, false);
      else
         x64_mov_rr(cg->emit, value.size, to_reg, value.host_reg);
   }
   else if (value.constant_value == 0)
      x64_alu_rr(cg->emit, X64_XOR, REG_SIZE_32, to_reg, to_reg);
   else
      x64_mov_ri(cg->emit, (value.size == REG_SIZE_64) ? REG_SIZE_64 : REG_SIZE_32, to_reg, value.constant_value);
}

static void alu_operation(code_generator_t *cg, x64_alu_op_t op, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   if (to_reg != from_reg)
      x64_mov_rr(cg->emit, REG_SIZE_32, to_reg, from_reg);
   if (VALUE_IS_CONSTANT(value))
      x64_alu_ri(cg->emit, op, REG_SIZE_32, to_reg, (int32_t)value.constant_value);
   else
      x64_alu_rr(cg->emit, op, REG_SIZE_32, to_reg, value.host_reg);
}

void cg_add(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value, bool set_flags)
{
   if (set_flags || to_reg == from_reg)
      alu_operation(cg, X64_ADD, to_reg, from_reg, value);
   else if (VALUE_IS_CONSTANT(value))
      x64_lea(cg->emit, REG_SIZE_32, to_reg, x64_mem_base(from_reg, (int32_t)value.constant_value));
   else
      x64_lea(cg->emit, REG_SIZE_32, to_reg, x64_mem_index(from_reg, value.host_reg, 0, 0));
}

void cg_sub(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value, bool set_flags)
{
   alu_operation(cg, X64_SUB, to_reg, from_reg, value);
}

void cg_cmp(code_generator_t *cg, uint32_t reg, jit_value_t value)
{
   if (VALUE_IS(value, 0))
      x64_test_rr(cg->emit, REG_SIZE_32, reg, reg);
   else
      alu_operation(cg, X64_CMP, reg, reg, value);
}

void cg_and(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   if (VALUE_IS(value, 0xFFu) || VALUE_IS(value, 0xFFFFu))
   {
      x64_movx_rr(cg->emit, to_reg, from_reg, (value.constant_value == 0xFFu) ? REG_SIZE_8 : REG_SIZE_16, false);
      return;
   }
   alu_operation(cg, X64_AND, to_reg, from_reg, value);
}

void cg_or(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   alu_operation(cg, X64_OR, to_reg, from_reg, value);
}

void cg_xor(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   alu_operation(cg, X64_XOR, to_reg, from_reg, value);
}

void cg_test(code_generator_t *cg, uint32_t reg, jit_value_t value)
{
   if (!VALUE_IS_CONSTANT(value))
      x64_test_rr(cg->emit, REG_SIZE_32, reg, value.host_reg);
   else if (value.constant_value < 0x80u)
      x64_test_ri(cg->emit, REG_SIZE_8, reg, (uint32_t)value.constant_value);
   else
      x64_test_ri(cg->emit, REG_SIZE_32, reg, (uint32_t)value.constant_value);
}

void cg_not(code_generator_t *cg, uint32_t reg)
{
   x64_unary(cg->emit, X64_NOT, REG_SIZE_32, reg);
}

void cg_mul(code_generator_t *cg, uint32_t to_reg_hi, uint32_t to_reg_lo, jit_value_t lhs, jit_value_t rhs,
      bool signed_multiply)
{
   /* One of them has to be in a register, and not both are constants. */
   if (VALUE_IS_CONSTANT(rhs))
   {
      const jit_value_t temp = lhs;
      lhs = rhs;
      rhs = temp;
   }
   cg_copy(cg, X64_RAX, lhs);
   x64_unary(cg->emit, signed_multiply ? X64_IMUL : X64_MUL, REG_SIZE_32, rhs.host_reg);
   x64_mov_rr(cg->emit, REG_SIZE_32, to_reg_hi, X64_RDX);
   x64_mov_rr(cg->emit, REG_SIZE_32, to_reg_lo, X64_RAX);
}

void cg_div(code_generator_t *cg, uint32_t to_reg_quotient, uint32_t to_reg_remainder, uint32_t num, uint32_t denom,
      bool signed_divide)
{
   x64_mov_rr(cg->emit, REG_SIZE_32, X64_RAX, num);
   if (signed_divide)
      x64_cdq(cg->emit);
   else
      x64_alu_rr(cg->emit, X64_XOR, REG_SIZE_32, X64_RDX, X64_RDX);
   x64_unary(cg->emit, signed_divide ? X64_IDIV : X64_DIV, REG_SIZE_32, denom);
   x64_mov_rr(cg->emit, REG_SIZE_32, to_reg_quotient, X64_RAX);
   x64_mov_rr(cg->emit, REG_SIZE_32, to_reg_remainder, X64_RDX);
}

void cg_shift(code_generator_t *cg, jit_shift_t op, uint32_t to_reg, uint32_t from_reg, jit_value_t amount,
      bool assume_amount_masked)
{
   static const uint8_t ops[3] = { X64_SHL, X64_SHR, X64_SAR };

   if (!VALUE_IS_CONSTANT(amount))
      x64_mov_rr(cg->emit, REG_SIZE_32, X64_RCX, amount.host_reg);
   if (to_reg != from_reg)
      x64_mov_rr(cg->emit, REG_SIZE_32, to_reg, from_reg);
   if (VALUE_IS_CONSTANT(amount))
      x64_shift_ri(cg->emit, (x64_shift_op_t)ops[op], REG_SIZE_32, to_reg, (uint32_t)amount.constant_value & 0x1Fu);
   else
      x64_shift_cl(cg->emit, (x64_shift_op_t)ops[op], REG_SIZE_32, to_reg);
}

static x64_cc_t get_condition_code(jit_cond_t condition, bool invert)
{
   uint32_t cc;
   switch (condition)
   {
      case COND_EQUAL:
      case COND_ZERO:
         cc = X64_CC_E;
         break;
      case COND_OVERFLOW:
         cc = X64_CC_O;
         break;
      case COND_GREATER:
         cc = X64_CC_G;
         break;
      case COND_GREATER_EQUAL:
         cc = X64_CC_GE;
         break;
      case COND_LESS_EQUAL:
         cc = X64_CC_LE;
         break;
      case COND_LESS:
         cc = X64_CC_L;
         break;
      case COND_ABOVE:
         cc = X64_CC_A;
         break;
      case COND_ABOVE_EQUAL:
         cc = X64_CC_AE;
         break;
      case COND_BELOW:
         cc = X64_CC_B;
         break;
      case COND_BELOW_EQUAL:
         cc = X64_CC_BE;
         break;
      case COND_NEGATIVE:
         cc = X64_CC_S;
         break;
      case COND_POSITIVE_OR_ZERO:
         cc = X64_CC_NS;
         break;
      default:
         cc = X64_CC_NE;
         break;
   }
   return (x64_cc_t)(cc ^ (invert ? 1u : 0u));
}

void cg_set_condition(code_generator_t *cg, uint32_t to_reg, jit_cond_t condition)
{
   x64_setcc(cg->emit, get_condition_code(condition, false), to_reg);
   x64_movx_rr(cg->emit, to_reg, to_reg, REG_SIZE_8, false);
}

/* --- calls --- */

uint32_t cg_prepare_stack_for_call(code_generator_t *cg)
{
   /* The return address has made it unaligned. */
   const uint32_t num_callee_saved = cg->regcache.state.callee_saved_order_count;
   const uint32_t num_caller_saved = regcache_push_caller_saved(cg);
   const uint32_t current_offset   = 8 + (num_callee_saved + num_caller_saved) * 8;
   const uint32_t aligned_offset   = (current_offset + FUNCTION_CALL_SHADOW_SPACE + 15u) & ~15u;
   const uint32_t adjust_size      = aligned_offset - current_offset;
   if (adjust_size > 0)
      x64_alu_ri(cg->emit, X64_SUB, REG_SIZE_64, X64_RSP, (int32_t)adjust_size);
   return adjust_size;
}

void cg_restore_stack_after_call(code_generator_t *cg, uint32_t adjust_size)
{
   if (adjust_size > 0)
      x64_alu_ri(cg->emit, X64_ADD, REG_SIZE_64, X64_RSP, (int32_t)adjust_size);
   regcache_pop_caller_saved(cg);
}

void cg_call_function(code_generator_t *cg, uintptr_t function)
{
   if (x64_is_in_reach(cg->emit, (const void*)function))
      x64_call(cg->emit, (const uint8_t*)function);
   else
   {
      x64_mov_ri(cg->emit, REG_SIZE_64, RRETURN, function);
      x64_call_r(cg->emit, RRETURN);
   }
}

void cg_push_host_reg(code_generator_t *cg, uint32_t reg, uint32_t position)
{
   x64_push(cg->emit, reg);
}

void cg_push_host_reg_pair(code_generator_t *cg, uint32_t reg, uint32_t reg2, uint32_t position)
{
   x64_push(cg->emit, reg);
   x64_push(cg->emit, reg2);
}

void cg_pop_host_reg(code_generator_t *cg, uint32_t reg, uint32_t position)
{
   x64_pop(cg->emit, reg);
}

void cg_pop_host_reg_pair(code_generator_t *cg, uint32_t reg, uint32_t reg2, uint32_t position)
{
   x64_pop(cg->emit, reg2);
   x64_pop(cg->emit, reg);
}

/* --- the CPU's state and other variables --- */

static void store_to(code_generator_t *cg, x64_mem_t mem, jit_value_t value)
{
   if (VALUE_IS_CONSTANT(value))
      x64_mov_mi(cg->emit, value.size, mem, (uint32_t)value.constant_value);
   else
      x64_mov_mr(cg->emit, value.size, mem, value.host_reg);
}

/* Always all of the register, which would wait for what was in it before otherwise. */
static void load_from(code_generator_t *cg, uint32_t to_reg, x64_mem_t mem, reg_size_t size, bool sign_extend)
{
   if (size < REG_SIZE_32)
      x64_movx_rm(cg->emit, to_reg, mem, size, sign_extend);
   else
      x64_mov_rm(cg->emit, size, to_reg, mem);
}

void cg_load_field(code_generator_t *cg, uint32_t to_reg, reg_size_t size, uint32_t offset)
{
   load_from(cg, to_reg, x64_mem_base(RCPUPTR, (int32_t)offset), size, false);
}

void cg_store_field(code_generator_t *cg, uint32_t offset, jit_value_t value)
{
   store_to(cg, x64_mem_base(RCPUPTR, (int32_t)offset), value);
}

void cg_add_to_field(code_generator_t *cg, uint32_t offset, uint32_t value)
{
   const x64_mem_t mem = x64_mem_base(RCPUPTR, (int32_t)offset);
   if (value == 1)
      x64_inc_m(cg->emit, REG_SIZE_32, mem);
   else if (value != 0)
      x64_alu_mi(cg->emit, X64_ADD, REG_SIZE_32, mem, (int32_t)value);
}

/* Uses RARG1 if it is too far away. */
static x64_mem_t global_mem(code_generator_t *cg, const void *ptr)
{
   if (x64_is_in_reach(cg->emit, ptr))
      return x64_mem_address(ptr);
   x64_mov_ri(cg->emit, REG_SIZE_64, RARG1, (uintptr_t)ptr);
   return x64_mem_base(RARG1, 0);
}

void cg_load_global(code_generator_t *cg, uint32_t to_reg, reg_size_t size, bool sign_extend, const void *ptr)
{
   load_from(cg, to_reg, global_mem(cg, ptr), size, sign_extend);
}

void cg_store_global(code_generator_t *cg, void *ptr, jit_value_t value)
{
   store_to(cg, global_mem(cg, ptr), value);
}

static void load_global_address(code_generator_t *cg, uint32_t to_reg, uintptr_t address)
{
   if (x64_is_in_reach(cg->emit, (const void*)address))
      x64_lea(cg->emit, REG_SIZE_64, to_reg, x64_mem_address((const void*)address));
   else
      x64_mov_ri(cg->emit, REG_SIZE_64, to_reg, address);
}

/* --- memory --- */

#ifdef WITH_MMAP_FASTMEM
void cg_load_ram(code_generator_t *cg, uint32_t to_reg, reg_size_t size, bool sign_extend, uint32_t address)
{
   /* which fits in a displacement */
   load_from(cg, to_reg, x64_mem_base(RMEMBASEPTR, (int32_t)address), size, sign_extend);
}
#endif

/* The far code comes right after this. Leaves what the lookup table has for the page of an address in RARG1, which is
 * how far RAM is from the address, and goes on in far code if that is nothing. */
static void lookup_fastmem_table(code_generator_t *cg, uint32_t address_reg, bool store)
{
   x64_mov_rr(cg->emit, REG_SIZE_32, RARG1, address_reg);
   x64_shift_ri(cg->emit, X64_SHR, REG_SIZE_32, RARG1, 12);
   x64_mov_rm(cg->emit, REG_SIZE_64, RARG1,
         x64_mem_index(RMEMBASEPTR, RARG1, 3, store ? (int32_t)(FASTMEM_LUT_NUM_PAGES * 8u) : 0));
   x64_test_rr(cg->emit, REG_SIZE_64, RARG1, RARG1);
   x64_jcc(cg->emit, X64_CC_E, cg_far_code_pointer(cg));
}

/* The same for the scratchpad: leaves the offset in it, and goes on in far code if the address is not in there, or for
 * a store, if the cache is isolated. */
static void lookup_scratchpad(code_generator_t *cg, uint32_t address_reg, bool store)
{
   /* The upper bit is for a segment. */
   x64_lea(cg->emit, REG_SIZE_32, RARG1, x64_mem_base(address_reg, -(int32_t)CPU_DCACHE_LOCATION));
   x64_alu_ri(cg->emit, X64_AND, REG_SIZE_32, RARG1, 0x7FFFFFFF);
   x64_alu_ri(cg->emit, X64_CMP, REG_SIZE_32, RARG1, CPU_DCACHE_OFFSET_MASK + 1);
   x64_jcc(cg->emit, X64_CC_AE, cg_far_code_pointer(cg));
   if (store)
   {
      x64_test_mi(cg->emit, REG_SIZE_32, STATE_MEM(cop0_regs.sr.bits), 1u << 16);
      x64_jcc(cg->emit, X64_CC_NE, cg_far_code_pointer(cg));
   }
}

/* Where the access goes. With the MMU of the host nothing has to be looked up, but it may fault. */
static x64_mem_t get_fast_mem(code_generator_t *cg, uint32_t address_reg, bool store, bool scratchpad, bool *may_fault)
{
   *may_fault = false;
   x64_align(&cg->far_emitter, 16);
   if (scratchpad)
   {
      lookup_scratchpad(cg, address_reg, store);
      return x64_mem_index(RCPUPTR, RARG1, 0, (int32_t)STATE_OFFSET(dcache));
   }
   if (g_settings.cpu_fastmem_mode == CPU_FASTMEM_MODE_LUT)
   {
      lookup_fastmem_table(cg, address_reg, store);
      return x64_mem_index(RARG1, address_reg, 0, 0);
   }
   *may_fault = true;
   return x64_mem_index(RMEMBASEPTR, address_reg, 0, 0);
}

/* After the access at host_pc, which has to become a jump if it faults. */
static void end_fast_access(code_generator_t *cg, uint8_t *host_pc)
{
   const uint32_t jump_size = 5;
   uint32_t size = (uint32_t)(cg_near_code_pointer(cg) - host_pc);
   if (size < jump_size)
   {
      x64_nops(cg->emit, jump_size - size);
      size = jump_size;
   }
   cg_add_backpatch(cg, host_pc, cg_far_code_pointer(cg), size);
}

void cg_load_memory_fast(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address, reg_size_t size,
      bool sign_extend, jit_value_t *result, bool scratchpad)
{
   bool may_fault;
   const x64_mem_t mem = get_fast_mem(cg, address.host_reg, false, scratchpad, &may_fault);
   uint8_t *host_pc    = cg_near_code_pointer(cg);

   load_from(cg, result->host_reg, mem, size, sign_extend);
   if (may_fault)
      end_fast_access(cg, host_pc);

   /* The core counts the ticks of the access itself, so those of this one are taken off again after it. */
   cg_switch_to_far_code(cg);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)cg->delayed_cycles_add);
   if (!scratchpad)
      cg->delayed_cycles_add += RAM_READ_TICKS;
   cg_load_memory_slow(cg, cbi, address, size, result, true);
   if (size != REG_SIZE_32)
      cg_extend(cg, result->host_reg, result->host_reg, size, sign_extend);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)-cg->delayed_cycles_add);
   x64_jmp(cg->emit, cg_near_code_pointer(cg));
   cg_switch_to_near_code(cg);
}

void cg_store_memory_fast(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      reg_size_t size, jit_value_t value, bool scratchpad)
{
   bool may_fault;
   const x64_mem_t mem = get_fast_mem(cg, address.host_reg, true, scratchpad, &may_fault);
   uint8_t *host_pc    = cg_near_code_pointer(cg);

   store_to(cg, mem, value_view(value, size));
   if (may_fault)
      end_fast_access(cg, host_pc);

   cg_switch_to_far_code(cg);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)cg->delayed_cycles_add);
   cg_store_memory_slow(cg, cbi, address, size, value, true);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)-cg->delayed_cycles_add);
   x64_jmp(cg->emit, cg_near_code_pointer(cg));
   cg_switch_to_near_code(cg);
}

/* reg has the code of the exception. */
static void raise_memory_exception(code_generator_t *cg, const cpu_block_instruction_t *cbi, uint32_t reg)
{
   x64_shift_ri(cg->emit, X64_SHL, REG_SIZE_32, reg, 2);
   x64_alu_ri(cg->emit, X64_OR, REG_SIZE_32, reg, (int32_t)cg_memory_exception_cause(cbi));
   cg_call2(cg, NULL, HOST_FUNCTION(cpu_raise_exception_at), value_host_reg(reg, REG_SIZE_32),
         value_constant32(cg->current_instruction->pc));
   cg_exception_exit(cg);
}

void cg_load_memory_slow(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address, reg_size_t size,
      jit_value_t *result, bool in_far_code)
{
   jit_label_t okay = JIT_LABEL_INIT;

   cg_call1(cg, result, cg_read_memory_function(size), address);
   if (!g_settings.cpu_recompiler_memory_exceptions)
      return;

   /* It is the negative code of an exception then. */
   x64_test_rr(cg->emit, REG_SIZE_64, result->host_reg, result->host_reg);
   regcache_push_state(cg);
   if (in_far_code)
      x64_jcc_label_near(cg->emit, X64_CC_NS, &okay);
   else
   {
      x64_jcc(cg->emit, X64_CC_S, cg_far_code_pointer(cg));
      cg_switch_to_far_code(cg);
   }
   x64_unary(cg->emit, X64_NEG, REG_SIZE_32, result->host_reg);
   raise_memory_exception(cg, cbi, result->host_reg);
   if (in_far_code)
      x64_bind(cg->emit, &okay);
   else
      cg_switch_to_near_code(cg);
   regcache_pop_state(cg);
}

void cg_store_memory_slow(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      reg_size_t size, jit_value_t value, bool in_far_code)
{
   jit_label_t okay = JIT_LABEL_INIT;

   cg_call2(cg, NULL, cg_write_memory_function(size), address, value);
   if (!g_settings.cpu_recompiler_memory_exceptions)
      return;

   /* It returns the code of an exception, or zero. */
   x64_test_rr(cg->emit, REG_SIZE_32, RRETURN, RRETURN);
   regcache_push_state(cg);
   if (in_far_code)
      x64_jcc_label_near(cg->emit, X64_CC_E, &okay);
   else
   {
      x64_jcc(cg->emit, X64_CC_NE, cg_far_code_pointer(cg));
      cg_switch_to_far_code(cg);
   }
   raise_memory_exception(cg, cbi, RRETURN);
   if (in_far_code)
      x64_bind(cg->emit, &okay);
   else
      cg_switch_to_near_code(cg);
   regcache_pop_state(cg);
}

void cg_update_fastmem_base(code_generator_t *cg)
{
   /* The register is for something else in a block without loads and stores. */
   if (cg->block->contains_loadstore_instructions)
      x64_mov_rm(cg->emit, REG_SIZE_64, RMEMBASEPTR, STATE_MEM(fastmem_base));
}

/* --- patching --- */

static void patch_code(uint8_t *pc, uint32_t pc_size, const uint8_t *target)
{
   jit_emitter_t e;
   e.code   = pc;
   e.write  = (uint8_t*)JIT_CODE_BUFFER_WRITABLE(pc);
   e.size   = pc_size;
   e.pos    = 0;
   e.failed = false;
   if (target)
      x64_jmp(&e, target);
   else
      x64_ret(&e);
   x64_nops(&e, pc_size - e.pos);
   jit_code_buffer_flush_instruction_cache(pc, pc_size);
}

void code_generator_backpatch_load_store(const jit_backpatch_t *backpatch)
{
   patch_code(backpatch->host_pc, backpatch->host_code_size, backpatch->host_slowmem_pc);
}

void code_generator_backpatch_return(uint8_t *pc, uint32_t pc_size)
{
   patch_code(pc, pc_size, NULL);
}

void code_generator_backpatch_branch(uint8_t *pc, uint32_t pc_size, const uint8_t *target)
{
   patch_code(pc, pc_size, target);
}

/* --- load delays, the instruction cache and the GTE --- */

void cg_flush_interpreter_load_delay(code_generator_t *cg)
{
   jit_label_t skip_flush = JIT_LABEL_INIT;
   jit_emitter_t *e       = cg->emit;

   x64_alu_mi(e, X64_CMP, REG_SIZE_8, STATE_MEM(load_delay_reg), CPU_REG_COUNT);
   x64_jcc_label(e, X64_CC_E, &skip_flush);
   x64_movx_rm(e, X64_RAX, STATE_MEM(load_delay_reg), REG_SIZE_8, false);
   x64_mov_rm(e, REG_SIZE_32, X64_RCX, STATE_MEM(load_delay_value));
   x64_mov_mr(e, REG_SIZE_32, x64_mem_index(RCPUPTR, X64_RAX, 2, (int32_t)CPU_STATE_GPR_OFFSET(0)), X64_RCX);
   x64_mov_mi(e, REG_SIZE_8, STATE_MEM(load_delay_reg), CPU_REG_COUNT);
   regcache_reload_not_dirty(cg);
   x64_bind(e, &skip_flush);
}

void cg_move_next_interpreter_load_delay(code_generator_t *cg)
{
   jit_emitter_t *e = cg->emit;

   x64_mov_rm(e, REG_SIZE_32, X64_RCX, STATE_MEM(next_load_delay_value));
   x64_movx_rm(e, X64_RAX, STATE_MEM(next_load_delay_reg), REG_SIZE_8, false);
   x64_mov_mr(e, REG_SIZE_32, STATE_MEM(load_delay_value), X64_RCX);
   x64_mov_mr(e, REG_SIZE_8, STATE_MEM(load_delay_reg), X64_RAX);
   x64_mov_mi(e, REG_SIZE_8, STATE_MEM(next_load_delay_reg), CPU_REG_COUNT);
}

void cg_cancel_interpreter_load_delay(code_generator_t *cg, cpu_reg_t reg)
{
   jit_label_t skip_cancel = JIT_LABEL_INIT;

   if (!cg->load_delay_dirty)
      return;

   x64_alu_mi(cg->emit, X64_CMP, REG_SIZE_8, STATE_MEM(load_delay_reg), reg);
   x64_jcc_label(cg->emit, X64_CC_NE, &skip_cancel);
   x64_mov_mi(cg->emit, REG_SIZE_8, STATE_MEM(load_delay_reg), CPU_REG_COUNT);
   x64_bind(cg->emit, &skip_cancel);
}

void cg_check_and_update_icache(code_generator_t *cg)
{
   uint32_t i;
   uint32_t pc      = cg->pc & CPU_ICACHE_TAG_ADDRESS_MASK;
   jit_emitter_t *e = cg->emit;

   if (CPU_SEGMENT_FOR_ADDRESS(cg->pc) >= CPU_SEGMENT_KSEG1)
   {
      cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)cg->block->uncached_fetch_ticks);
      return;
   }

   for (i = 0; i < cg->block->icache_line_count; i++, pc += CPU_ICACHE_LINE_SIZE)
   {
      jit_label_t cache_hit      = JIT_LABEL_INIT;
      const TickCount fill_ticks = cpu_icache_fill_ticks(pc);
      const x64_mem_t tag        = x64_mem_base(RCPUPTR,
            (int32_t)(STATE_OFFSET(icache_tags) + CPU_ICACHE_LINE(pc) * sizeof(uint32_t)));
      if (fill_ticks <= 0)
         continue;

      x64_alu_mi(e, X64_CMP, REG_SIZE_32, tag, (int32_t)pc);
      x64_jcc_label(e, X64_CC_E, &cache_hit);
      x64_mov_mi(e, REG_SIZE_32, tag, pc);
      x64_alu_mi(e, X64_ADD, REG_SIZE_32, STATE_MEM(pending_ticks), fill_ticks);
      x64_bind(e, &cache_hit);
   }
}

void cg_stall_until_gte_complete(code_generator_t *cg)
{
   jit_emitter_t *e = cg->emit;

   x64_mov_rm(e, REG_SIZE_32, X64_RAX, STATE_MEM(pending_ticks));
   x64_mov_rm(e, REG_SIZE_32, X64_RCX, STATE_MEM(gte_completion_tick));
   if (cg->delayed_cycles_add > 0)
   {
      x64_alu_ri(e, X64_ADD, REG_SIZE_32, X64_RAX, cg->delayed_cycles_add);
      cg->delayed_cycles_add = 0;
   }
   x64_alu_rr(e, X64_CMP, REG_SIZE_32, X64_RCX, X64_RAX);
   x64_cmov_rr(e, X64_CC_G, REG_SIZE_32, X64_RAX, X64_RCX);
   x64_mov_mr(e, REG_SIZE_32, STATE_MEM(pending_ticks), X64_RAX);
}

/* --- branches --- */

void cg_jump(code_generator_t *cg, const uint8_t *address)
{
   x64_jmp(cg->emit, address);
}

void cg_branch(code_generator_t *cg, jit_label_t *label)
{
   x64_jmp_label(cg->emit, label);
}

void cg_branch_if(code_generator_t *cg, jit_cond_t condition, bool invert, jit_label_t *label)
{
   x64_jcc_label(cg->emit, get_condition_code(condition, invert), label);
}

void cg_compare_and_branch_if(code_generator_t *cg, jit_cond_t condition, bool invert, uint32_t lhs, jit_value_t rhs,
      jit_label_t *label)
{
   if (COND_IS_OF_ONE_VALUE(condition))
      x64_test_rr(cg->emit, REG_SIZE_32, lhs, lhs);
   else
      cg_cmp(cg, lhs, rhs);
   cg_branch_if(cg, condition, invert, label);
}

void cg_branch_if_bit_clear(code_generator_t *cg, uint32_t reg, uint32_t bit, jit_label_t *label)
{
   if (bit < 8)
   {
      x64_test_ri(cg->emit, REG_SIZE_8, reg, 1u << bit);
      x64_jcc_label(cg->emit, X64_CC_E, label);
   }
   else
   {
      x64_bt_ri(cg->emit, REG_SIZE_32, reg, bit);
      x64_jcc_label(cg->emit, X64_CC_AE, label);
   }
}

void cg_bind_label(code_generator_t *cg, jit_label_t *label)
{
   x64_bind(cg->emit, label);
}

/* --- the dispatcher --- */

/* eax <- the downcount of the next event */
static void load_event_downcount(code_generator_t *cg)
{
   load_global_address(cg, X64_RAX, (uintptr_t)&g_timing_events_head);
   x64_mov_rm(cg->emit, REG_SIZE_64, X64_RAX, x64_mem_base(X64_RAX, 0));
   x64_mov_rm(cg->emit, REG_SIZE_32, X64_RAX, x64_mem_base(X64_RAX, (int32_t)offsetof(timing_event_t, downcount)));
}

static uint32_t begin_dispatcher(code_generator_t *cg)
{
   uint32_t adjust_size;
   regcache_reserve_callee_saved(cg);
   adjust_size = cg_prepare_stack_for_call(cg);
   load_global_address(cg, RCPUPTR, (uintptr_t)&g_state);
   return adjust_size;
}

static uint8_t *end_dispatcher(code_generator_t *cg, uint32_t adjust_size)
{
   uint32_t size;
   cg_restore_stack_after_call(cg, adjust_size);
   regcache_pop_callee_saved(cg, true);
   x64_ret(cg->emit);
   return cg_finalize_code(cg, &size);
}

cpu_host_code_t code_generator_compile_dispatcher(code_generator_t *cg)
{
   jit_label_t frame_done_loop = JIT_LABEL_INIT;
   jit_label_t exit_dispatcher = JIT_LABEL_INIT;
   jit_label_t no_interrupt    = JIT_LABEL_INIT;
   jit_label_t main_loop       = JIT_LABEL_INIT;
   jit_label_t downcount_hit   = JIT_LABEL_INIT;
   jit_emitter_t *e            = cg->emit;
   const uint32_t adjust_size  = begin_dispatcher(cg);

   /* while (!frame_done) */
   x64_bind(e, &frame_done_loop);
   x64_test_mi(e, REG_SIZE_8, STATE_MEM(frame_done), 1);
   x64_jcc_label_near(e, X64_CC_NE, &exit_dispatcher);

   /* if (CPU_HAS_PENDING_INTERRUPT()) cpu_dispatch_interrupt(); */
   x64_mov_rm(e, REG_SIZE_32, X64_RAX, STATE_MEM(cop0_regs.sr.bits));
   x64_test_ri(e, REG_SIZE_8, X64_RAX, 1);
   x64_jcc_label(e, X64_CC_E, &no_interrupt);
   x64_alu_rm(e, X64_AND, REG_SIZE_32, X64_RAX, STATE_MEM(cop0_regs.cause.bits));
   x64_test_ri(e, REG_SIZE_32, X64_RAX, 0xFF00);
   x64_jcc_label(e, X64_CC_E, &no_interrupt);
   cg_call_function(cg, HOST_FUNCTION(cpu_dispatch_interrupt));
   x64_bind(e, &no_interrupt);

   /* timing_events_update_cpu_downcount(); */
   load_event_downcount(cg);
   x64_mov_mr(e, REG_SIZE_32, STATE_MEM(downcount), X64_RAX);

   /* while (pending_ticks < downcount) */
   x64_align(e, 16);
   x64_bind(e, &main_loop);
   x64_mov_rm(e, REG_SIZE_32, X64_RAX, STATE_MEM(pending_ticks));
   x64_alu_rm(e, X64_CMP, REG_SIZE_32, X64_RAX, STATE_MEM(downcount));
   x64_jcc_label(e, X64_CC_GE, &downcount_hit);

   /* g_cpu_code_fast_map[pc >> 16] + pc * 2, with a pointer of 8 bytes for each instruction of 4 */
   x64_mov_rm(e, REG_SIZE_32, X64_RAX, STATE_MEM(regs.pc));
   load_global_address(cg, X64_RBX, (uintptr_t)g_cpu_code_fast_map);
   x64_mov_rr(e, REG_SIZE_32, X64_RCX, X64_RAX);
   x64_shift_ri(e, X64_SHR, REG_SIZE_32, X64_RCX, 16);
   x64_mov_rm(e, REG_SIZE_64, X64_RCX, x64_mem_index(X64_RBX, X64_RCX, 3, 0));
   x64_call_m(e, x64_mem_index(X64_RCX, X64_RAX, 1, 0));
   x64_jmp_label(e, &main_loop);
   x64_bind(e, &downcount_hit);

   /* The next event may have changed while the block ran. */
   load_event_downcount(cg);
   x64_alu_rm(e, X64_CMP, REG_SIZE_32, X64_RAX, STATE_MEM(pending_ticks));
   x64_jcc_label(e, X64_CC_G, &frame_done_loop);
   cg_call_function(cg, HOST_FUNCTION(timing_events_run));
   x64_jmp_label(e, &frame_done_loop);

   x64_bind(e, &exit_dispatcher);
   return (cpu_host_code_t)(uintptr_t)end_dispatcher(cg, adjust_size);
}

cpu_single_block_dispatcher_t code_generator_compile_single_block_dispatcher(code_generator_t *cg)
{
   const uint32_t adjust_size = begin_dispatcher(cg);
   x64_call_r(cg->emit, RARG1);
   return (cpu_single_block_dispatcher_t)(uintptr_t)end_dispatcher(cg, adjust_size);
}

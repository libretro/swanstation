#if defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

#include "common/jit_code_buffer.h"

#include "bus.h"
#include "cpu_core.h"
#include "cpu_recompiler_code_generator.h"
#include "cpu_recompiler_emitter_aarch32.h"
#include "settings.h"
#include "timing_event.h"

/* What addresses the CPU's state. It is preserved by calls. */
#define RCPUPTR 4

/* These are not allocated, so that anything can use them within an instruction. RSCRATCH is for what a single
 * operation needs, and the last two have where the lookup tables are until the next call. */
#define RRETURN         0
#define RRETURN_HI      1
#define RARG1           0
#define RARG2           1
#define RSTOREBASEPTR   2
#define RLOADBASEPTR    3
#define RSCRATCH        12

#define REG_BIT(reg) (1u << (reg))

/* Every block has a frame, where the registers are saved that it has to put back. */
#define FUNCTION_STACK_SIZE             64
#define FUNCTION_STACK_OFFSET(position) (FUNCTION_STACK_SIZE - 4u - (position) * 4u)

#define STATE_OFFSET(field) ((uint32_t)offsetof(cpu_state_t, field))

void cg_initialize_registers(code_generator_t *cg)
{
   static const uint8_t allocation_order[] = { 4, 5, 6, 7, 8, 9, 10, 11 };
   regcache_initialize(cg, allocation_order, sizeof(allocation_order), 0x100Fu, 0x0FF0u | REG_BIT(A32_LR));
}

uint32_t cg_argument_register(uint32_t index)
{
   return RARG1 + index;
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

/* Where the value is, or temp_reg with it in there. */
static uint32_t get_value_register(code_generator_t *cg, jit_value_t value, uint32_t temp_reg)
{
   if (VALUE_IS_IN_HOST_REG(value))
      return value.host_reg;
   a32_mov_imm(cg->emit, temp_reg, (uint32_t)value.constant_value);
   return temp_reg;
}

/* --- blocks --- */

void cg_begin_block(code_generator_t *cg)
{
   a32_op_imm(cg->emit, A32_SUB, false, A32_SP, A32_SP, FUNCTION_STACK_SIZE);

   /* The dispatcher has saved everything but where the block returns to. */
   regcache_allocate_reg(cg, A32_LR);
   regcache_assume_callee_saved(cg);
   regcache_allocate_reg(cg, RCPUPTR);
}

static void end_frame(code_generator_t *cg)
{
   a32_op_imm(cg->emit, A32_ADD, false, A32_SP, A32_SP, FUNCTION_STACK_SIZE);
}

void cg_end_block(code_generator_t *cg, bool emit_return)
{
   regcache_free_reg(cg, RCPUPTR);
   regcache_free_reg(cg, A32_LR);
   regcache_pop_callee_saved(cg, true);
   end_frame(cg);
   if (emit_return)
      a32_bx(cg->emit, A32_LR);
}

void cg_exception_exit(code_generator_t *cg)
{
   cg_add_pending_cycles(cg, false);
   cg_flush_for_exception_exit(cg);
   regcache_pop_callee_saved(cg, false);
   end_frame(cg);
   a32_bx(cg->emit, A32_LR);
}

void cg_exception_exit_on_bool(code_generator_t *cg, jit_value_t value)
{
   jit_label_t skip_exit = JIT_LABEL_INIT;

   a32_op_imm(cg->emit, A32_CMP, false, 0, value.host_reg, 0);
   a32_b_cond_label(cg->emit, A32_CC_EQ, &skip_exit);
   cg_jump(cg, cg_far_code_pointer(cg));
   a32_bind(cg->emit, &skip_exit);

   regcache_push_state(cg);
   cg_switch_to_far_code(cg);
   cg_exception_exit(cg);
   cg_switch_to_near_code(cg);
   regcache_pop_state(cg);
}

/* --- operations --- */

void cg_extend(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, reg_size_t from_size, bool sign_extend)
{
   a32_extend(cg->emit, sign_extend, from_size, to_reg, from_reg);
}

void cg_copy(code_generator_t *cg, uint32_t to_reg, jit_value_t value)
{
   if (VALUE_IS_CONSTANT(value))
      a32_mov_imm(cg->emit, to_reg, (uint32_t)value.constant_value);
   else if (value.size < REG_SIZE_32)
      cg_extend(cg, to_reg, value.host_reg, value.size, false);
   else
      a32_op_reg(cg->emit, A32_MOV, false, to_reg, 0, value.host_reg);
}

/* With a constant that cannot be one of the instruction, but of another one when it is changed by it. */
static void do_operation(code_generator_t *cg, a32_op_t op, a32_op_t other_op, uint32_t other_constant, bool set_flags,
      uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   uint32_t encoding;
   if (VALUE_IS_CONSTANT(value))
   {
      if (a32_encode_imm((uint32_t)value.constant_value, &encoding))
      {
         a32_op_imm(cg->emit, op, set_flags, to_reg, from_reg, (uint32_t)value.constant_value);
         return;
      }
      if (other_op != op && a32_encode_imm(other_constant, &encoding))
      {
         a32_op_imm(cg->emit, other_op, set_flags, to_reg, from_reg, other_constant);
         return;
      }
   }
   a32_op_reg(cg->emit, op, set_flags, to_reg, from_reg, get_value_register(cg, value, RSCRATCH));
}

void cg_add(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value, bool set_flags)
{
   do_operation(cg, A32_ADD, A32_SUB, 0u - (uint32_t)value.constant_value, set_flags, to_reg, from_reg, value);
}

void cg_sub(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value, bool set_flags)
{
   do_operation(cg, A32_SUB, A32_ADD, 0u - (uint32_t)value.constant_value, set_flags, to_reg, from_reg, value);
}

void cg_cmp(code_generator_t *cg, uint32_t reg, jit_value_t value)
{
   do_operation(cg, A32_CMP, A32_CMN, 0u - (uint32_t)value.constant_value, true, 0, reg, value);
}

void cg_and(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   if (VALUE_IS(value, 0xFFFFu))
      cg_extend(cg, to_reg, from_reg, REG_SIZE_16, false);
   else
      do_operation(cg, A32_AND, A32_BIC, ~(uint32_t)value.constant_value, false, to_reg, from_reg, value);
}

void cg_or(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   do_operation(cg, A32_ORR, A32_ORR, 0, false, to_reg, from_reg, value);
}

void cg_xor(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   do_operation(cg, A32_EOR, A32_EOR, 0, false, to_reg, from_reg, value);
}

void cg_test(code_generator_t *cg, uint32_t reg, jit_value_t value)
{
   do_operation(cg, A32_TST, A32_TST, 0, true, 0, reg, value);
}

void cg_not(code_generator_t *cg, uint32_t reg)
{
   a32_op_reg(cg->emit, A32_MVN, false, reg, 0, reg);
}

void cg_mul(code_generator_t *cg, uint32_t to_reg_hi, uint32_t to_reg_lo, jit_value_t lhs, jit_value_t rhs,
      bool signed_multiply)
{
   /* Not both are constants. */
   const uint32_t lhs_reg = get_value_register(cg, lhs, RSCRATCH);
   const uint32_t rhs_reg = get_value_register(cg, rhs, RSCRATCH);
   a32_mull(cg->emit, signed_multiply, to_reg_lo, to_reg_hi, lhs_reg, rhs_reg);
}

/* ARMv7-A does not have to have instructions for it. */
#if defined(__ARM_ARCH_EXT_IDIV__) || (defined(__ARM_ARCH) && __ARM_ARCH >= 8)
#define has_divide() true
#elif defined(__linux__)
#define has_divide() ((getauxval(AT_HWCAP) & HWCAP_IDIVA) != 0)
#else
#define has_divide() false
#endif

/* The quotient in the lower half, and the remainder. It is not by zero, and there is no overflow. */
static uint64_t divide_signed(int32_t num, int32_t denom)
{
   return (uint32_t)(num / denom) | ((uint64_t)(uint32_t)(num % denom) << 32);
}

static uint64_t divide_unsigned(uint32_t num, uint32_t denom)
{
   return (num / denom) | ((uint64_t)(num % denom) << 32);
}

void cg_div(code_generator_t *cg, uint32_t to_reg_quotient, uint32_t to_reg_remainder, uint32_t num, uint32_t denom,
      bool signed_divide)
{
   if (!has_divide())
   {
      cg_call2(cg, NULL, signed_divide ? HOST_FUNCTION(divide_signed) : HOST_FUNCTION(divide_unsigned),
            value_host_reg(num, REG_SIZE_32), value_host_reg(denom, REG_SIZE_32));
      cg_copy(cg, to_reg_quotient, value_host_reg(RRETURN, REG_SIZE_32));
      cg_copy(cg, to_reg_remainder, value_host_reg(RRETURN_HI, REG_SIZE_32));
      return;
   }
   a32_div(cg->emit, signed_divide, to_reg_quotient, num, denom);
   a32_mls(cg->emit, to_reg_remainder, to_reg_quotient, denom, num);
}

void cg_shift(code_generator_t *cg, jit_shift_t op, uint32_t to_reg, uint32_t from_reg, jit_value_t amount,
      bool assume_amount_masked)
{
   static const uint8_t ops[3] = { A32_LSL, A32_LSR, A32_ASR };
   uint32_t amount_reg = amount.host_reg;

   if (VALUE_IS_CONSTANT(amount))
   {
      const uint32_t bits = (uint32_t)amount.constant_value & 0x1Fu;
      a32_shift_imm(cg->emit, bits ? (a32_shift_op_t)ops[op] : A32_LSL, to_reg, from_reg, bits);
      return;
   }
   if (!assume_amount_masked)
   {
      amount_reg = RSCRATCH;
      a32_op_imm(cg->emit, A32_AND, false, RSCRATCH, amount.host_reg, 0x1F);
   }
   a32_shift_reg(cg->emit, (a32_shift_op_t)ops[op], to_reg, from_reg, amount_reg);
}

static a32_cc_t get_condition_code(jit_cond_t condition, bool invert)
{
   uint32_t cc;
   switch (condition)
   {
      case COND_EQUAL:
      case COND_ZERO:
         cc = A32_CC_EQ;
         break;
      case COND_OVERFLOW:
         cc = A32_CC_VS;
         break;
      case COND_GREATER:
         cc = A32_CC_GT;
         break;
      case COND_GREATER_EQUAL:
         cc = A32_CC_GE;
         break;
      case COND_LESS_EQUAL:
         cc = A32_CC_LE;
         break;
      case COND_LESS:
         cc = A32_CC_LT;
         break;
      case COND_ABOVE:
         cc = A32_CC_HI;
         break;
      case COND_ABOVE_EQUAL:
         cc = A32_CC_CS;
         break;
      case COND_BELOW:
         cc = A32_CC_CC;
         break;
      case COND_BELOW_EQUAL:
         cc = A32_CC_LS;
         break;
      case COND_NEGATIVE:
         cc = A32_CC_MI;
         break;
      case COND_POSITIVE_OR_ZERO:
         cc = A32_CC_PL;
         break;
      default:
         cc = A32_CC_NE;
         break;
   }
   return (a32_cc_t)(cc ^ (invert ? 1u : 0u));
}

void cg_set_condition(code_generator_t *cg, uint32_t to_reg, jit_cond_t condition)
{
   a32_op_imm(cg->emit, A32_MOV, false, to_reg, 0, 0);
   a32_op_imm_if(cg->emit, get_condition_code(condition, false), A32_MOV, false, to_reg, 0, 1);
}

/* --- calls --- */

uint32_t cg_prepare_stack_for_call(code_generator_t *cg)
{
   cg->fastmem_load_base_in_register  = false;
   cg->fastmem_store_base_in_register = false;
   regcache_push_caller_saved(cg);
   return 0;
}

void cg_restore_stack_after_call(code_generator_t *cg, uint32_t adjust_size)
{
   regcache_pop_caller_saved(cg);
}

void cg_call_function(code_generator_t *cg, uintptr_t function)
{
   if (a32_is_in_reach(cg->emit, function))
      a32_branch_address(cg->emit, A32_BL, function);
   else
   {
      a32_mov_imm(cg->emit, RSCRATCH, function);
      a32_blx(cg->emit, RSCRATCH);
   }
}

void cg_push_host_reg(code_generator_t *cg, uint32_t reg, uint32_t position)
{
   a32_load_store(cg->emit, false, REG_SIZE_32, reg, A32_SP, FUNCTION_STACK_OFFSET(position));
}

void cg_push_host_reg_pair(code_generator_t *cg, uint32_t reg, uint32_t reg2, uint32_t position)
{
   cg_push_host_reg(cg, reg, position);
   cg_push_host_reg(cg, reg2, position + 1);
}

void cg_pop_host_reg(code_generator_t *cg, uint32_t reg, uint32_t position)
{
   a32_load_store(cg->emit, true, REG_SIZE_32, reg, A32_SP, FUNCTION_STACK_OFFSET(position));
}

void cg_pop_host_reg_pair(code_generator_t *cg, uint32_t reg, uint32_t reg2, uint32_t position)
{
   cg_pop_host_reg(cg, reg2, position);
   cg_pop_host_reg(cg, reg, position - 1);
}

/* --- the CPU's state and other variables --- */

void cg_load_field(code_generator_t *cg, uint32_t to_reg, reg_size_t size, uint32_t offset)
{
   a32_load_store(cg->emit, true, size, to_reg, RCPUPTR, offset);
}

void cg_store_field(code_generator_t *cg, uint32_t offset, jit_value_t value)
{
   a32_load_store(cg->emit, false, value.size, get_value_register(cg, value, RSCRATCH), RCPUPTR, offset);
}

void cg_add_to_field(code_generator_t *cg, uint32_t offset, uint32_t value)
{
   if (value == 0)
      return;
   cg_load_field(cg, RARG1, REG_SIZE_32, offset);
   cg_add(cg, RARG1, RARG1, value_constant32(value), false);
   cg_store_field(cg, offset, value_host_reg(RARG1, REG_SIZE_32));
}

void cg_load_global(code_generator_t *cg, uint32_t to_reg, reg_size_t size, bool sign_extend, const void *ptr)
{
   a32_mov_imm(cg->emit, RSCRATCH, (uintptr_t)ptr);
   a32_load_store(cg->emit, true, size, to_reg, RSCRATCH, 0);
   if (sign_extend && size != REG_SIZE_32)
      a32_extend(cg->emit, true, size, to_reg, to_reg);
}

void cg_store_global(code_generator_t *cg, void *ptr, jit_value_t value)
{
   const uint32_t value_reg = get_value_register(cg, value, RARG1);
   a32_mov_imm(cg->emit, RSCRATCH, (uintptr_t)ptr);
   a32_load_store(cg->emit, false, value.size, value_reg, RSCRATCH, 0);
}

/* --- memory --- */

/* The table for loads or the one for stores, which comes after it. */
static uint32_t get_table_register(code_generator_t *cg, bool store)
{
   if (store)
   {
      if (!cg->fastmem_store_base_in_register)
      {
         cg_load_field(cg, RSTOREBASEPTR, REG_SIZE_32, STATE_OFFSET(fastmem_base));
         a32_op_imm(cg->emit, A32_ADD, false, RSTOREBASEPTR, RSTOREBASEPTR, FASTMEM_LUT_NUM_PAGES * 4u);
         cg->fastmem_store_base_in_register = true;
      }
      return RSTOREBASEPTR;
   }

   if (!cg->fastmem_load_base_in_register)
   {
      cg_load_field(cg, RLOADBASEPTR, REG_SIZE_32, STATE_OFFSET(fastmem_base));
      cg->fastmem_load_base_in_register = true;
   }
   return RLOADBASEPTR;
}

/* Leaves what the table has for the page of an address in RARG1, which is how far RAM is from the address, and goes on
 * in far code if that is nothing. */
static void lookup_fastmem_table(code_generator_t *cg, uint32_t address_reg, bool store)
{
   jit_label_t is_ram       = JIT_LABEL_INIT;
   const uint32_t table_reg = get_table_register(cg, store);

   a32_shift_imm(cg->emit, A32_LSR, RARG1, address_reg, 12);
   a32_load_store_index(cg->emit, true, REG_SIZE_32, RARG1, table_reg, RARG1, 2);
   a32_op_imm(cg->emit, A32_CMP, false, 0, RARG1, 0);
   a32_b_cond_label(cg->emit, A32_CC_NE, &is_ram);
   cg_jump(cg, cg_far_code_pointer(cg));
   a32_bind(cg->emit, &is_ram);
}

/* The same for the scratchpad: leaves where it is in RARG1 and the offset in it in RARG2, and goes on in far code if
 * the address is not in there, or for a store, if the cache is isolated. */
static void lookup_scratchpad(code_generator_t *cg, uint32_t address_reg, bool store)
{
   jit_label_t is_scratchpad = JIT_LABEL_INIT;
   jit_label_t is_other      = JIT_LABEL_INIT;
   jit_emitter_t *e          = cg->emit;

   /* All but the lower ten bits of an address in 1 KB, and the upper one, which is for a segment. */
   a32_ubfx(e, RARG1, address_reg, 10, 21);
   cg_cmp(cg, RARG1, value_constant32(CPU_DCACHE_LOCATION >> 10));
   if (store)
   {
      a32_b_cond_label(e, A32_CC_NE, &is_other);
      cg_load_field(cg, RARG1, REG_SIZE_32, STATE_OFFSET(cop0_regs.sr.bits));
      a32_op_imm(e, A32_TST, false, 0, RARG1, 1u << 16);
   }
   a32_b_cond_label(e, A32_CC_EQ, &is_scratchpad);
   a32_bind(e, &is_other);
   cg_jump(cg, cg_far_code_pointer(cg));
   a32_bind(e, &is_scratchpad);
   cg_add(cg, RARG1, RCPUPTR, value_constant32(STATE_OFFSET(dcache)), false);
   a32_ubfx(e, RARG2, address_reg, 0, 10);
}

/* What the slow path of an access ends in: the near code after it counts on the tables being where they were. */
static void end_slow_access(code_generator_t *cg, bool load_base_in_register, bool store_base_in_register)
{
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)-cg->delayed_cycles_add);
   if (load_base_in_register)
      get_table_register(cg, false);
   if (store_base_in_register)
      get_table_register(cg, true);
   cg_jump(cg, cg_near_code_pointer(cg));
   cg_switch_to_near_code(cg);
}

void cg_load_memory_fast(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address, reg_size_t size,
      bool sign_extend, jit_value_t *result, bool scratchpad)
{
   bool load_base_in_register, store_base_in_register;

   if (scratchpad)
      lookup_scratchpad(cg, address.host_reg, false);
   else
      lookup_fastmem_table(cg, address.host_reg, false);
   if (sign_extend && size != REG_SIZE_32)
      a32_load_sign_extended(cg->emit, size, result->host_reg, RARG1, scratchpad ? RARG2 : address.host_reg);
   else
      a32_load_store_index(cg->emit, true, size, result->host_reg, RARG1, scratchpad ? RARG2 : address.host_reg, 0);

   /* The core counts the ticks of the access itself, so those of this one are taken off again after it. */
   load_base_in_register  = cg->fastmem_load_base_in_register;
   store_base_in_register = cg->fastmem_store_base_in_register;
   cg_switch_to_far_code(cg);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)cg->delayed_cycles_add);
   if (!scratchpad)
      cg->delayed_cycles_add += RAM_READ_TICKS;
   cg_load_memory_slow(cg, cbi, address, size, result, true);
   if (size != REG_SIZE_32)
      cg_extend(cg, result->host_reg, result->host_reg, size, sign_extend);
   end_slow_access(cg, load_base_in_register, store_base_in_register);
}

void cg_store_memory_fast(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      reg_size_t size, jit_value_t value, bool scratchpad)
{
   bool load_base_in_register, store_base_in_register;

   if (scratchpad)
      lookup_scratchpad(cg, address.host_reg, true);
   else
      lookup_fastmem_table(cg, address.host_reg, true);
   a32_load_store_index(cg->emit, false, size, get_value_register(cg, value, RSCRATCH), RARG1,
         scratchpad ? RARG2 : address.host_reg, 0);

   load_base_in_register  = cg->fastmem_load_base_in_register;
   store_base_in_register = cg->fastmem_store_base_in_register;
   cg_switch_to_far_code(cg);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)cg->delayed_cycles_add);
   cg_store_memory_slow(cg, cbi, address, size, value, true);
   end_slow_access(cg, load_base_in_register, store_base_in_register);
}

/* Goes on after this if skip was jumped to. RRETURN has the code of the exception. */
static void raise_memory_exception(code_generator_t *cg, const cpu_block_instruction_t *cbi, bool in_far_code,
      jit_label_t *skip)
{
   regcache_push_state(cg);
   if (!in_far_code)
   {
      cg_jump(cg, cg_far_code_pointer(cg));
      a32_bind(cg->emit, skip);
      cg_switch_to_far_code(cg);
   }
   a32_shift_imm(cg->emit, A32_LSL, RRETURN, RRETURN, 2);
   cg_or(cg, RRETURN, RRETURN, value_constant32(cg_memory_exception_cause(cbi)));
   cg_call2(cg, NULL, HOST_FUNCTION(cpu_raise_exception_at), value_host_reg(RRETURN, REG_SIZE_32),
         value_constant32(cg->current_instruction->pc));
   cg_exception_exit(cg);
   if (in_far_code)
      a32_bind(cg->emit, skip);
   else
      cg_switch_to_near_code(cg);
   regcache_pop_state(cg);
}

void cg_load_memory_slow(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address, reg_size_t size,
      jit_value_t *result, bool in_far_code)
{
   jit_label_t okay = JIT_LABEL_INIT;

   cg_call1(cg, result, cg_read_memory_function(size), address);
   if (!g_settings.cpu_recompiler_memory_exceptions)
      return;

   /* It is the negative code of an exception then, of 64 bits. */
   a32_op_imm(cg->emit, A32_CMP, false, 0, RRETURN_HI, 0);
   a32_b_cond_label(cg->emit, A32_CC_GE, &okay);
   a32_op_imm(cg->emit, A32_RSB, false, RRETURN, RRETURN, 0);
   raise_memory_exception(cg, cbi, in_far_code, &okay);
}

void cg_store_memory_slow(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      reg_size_t size, jit_value_t value, bool in_far_code)
{
   jit_label_t okay = JIT_LABEL_INIT;

   cg_call2(cg, NULL, cg_write_memory_function(size), address, value);
   if (!g_settings.cpu_recompiler_memory_exceptions)
      return;

   /* It returns the code of an exception, or zero. */
   a32_op_imm(cg->emit, A32_CMP, false, 0, RRETURN, 0);
   a32_b_cond_label(cg->emit, A32_CC_EQ, &okay);
   raise_memory_exception(cg, cbi, in_far_code, &okay);
}

void cg_update_fastmem_base(code_generator_t *cg)
{
   /* The call that came before this has left nothing in the registers. */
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
      a32_branch_address(&e, A32_B, (uintptr_t)target);
   else
      a32_bx(&e, A32_LR);
   a32_nops(&e, (pc_size - e.pos) / 4u);
   jit_code_buffer_flush_instruction_cache(pc, pc_size);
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

   cg_load_field(cg, RARG1, REG_SIZE_8, STATE_OFFSET(load_delay_reg));
   cg_cmp(cg, RARG1, value_constant32(CPU_REG_COUNT));
   a32_b_cond_label(e, A32_CC_EQ, &skip_flush);
   cg_load_field(cg, RARG2, REG_SIZE_32, STATE_OFFSET(load_delay_value));
   cg_add(cg, RSCRATCH, RCPUPTR, value_constant32(CPU_STATE_GPR_OFFSET(0)), false);
   a32_load_store_index(e, false, REG_SIZE_32, RARG2, RSCRATCH, RARG1, 2);
   cg_store_field(cg, STATE_OFFSET(load_delay_reg), value_constant8(CPU_REG_COUNT));
   regcache_reload_not_dirty(cg);
   a32_bind(e, &skip_flush);
}

void cg_move_next_interpreter_load_delay(code_generator_t *cg)
{
   cg_load_field(cg, RARG1, REG_SIZE_8, STATE_OFFSET(next_load_delay_reg));
   cg_load_field(cg, RARG2, REG_SIZE_32, STATE_OFFSET(next_load_delay_value));
   cg_store_field(cg, STATE_OFFSET(load_delay_reg), value_host_reg(RARG1, REG_SIZE_8));
   cg_store_field(cg, STATE_OFFSET(load_delay_value), value_host_reg(RARG2, REG_SIZE_32));
   cg_store_field(cg, STATE_OFFSET(next_load_delay_reg), value_constant8(CPU_REG_COUNT));
}

void cg_cancel_interpreter_load_delay(code_generator_t *cg, cpu_reg_t reg)
{
   jit_label_t skip_cancel = JIT_LABEL_INIT;

   if (!cg->load_delay_dirty)
      return;

   cg_load_field(cg, RARG1, REG_SIZE_8, STATE_OFFSET(load_delay_reg));
   cg_cmp(cg, RARG1, value_constant32(reg));
   a32_b_cond_label(cg->emit, A32_CC_NE, &skip_cancel);
   cg_store_field(cg, STATE_OFFSET(load_delay_reg), value_constant8(CPU_REG_COUNT));
   a32_bind(cg->emit, &skip_cancel);
}

void cg_check_and_update_icache(code_generator_t *cg)
{
   uint32_t i;
   uint32_t pc                = cg->pc & CPU_ICACHE_TAG_ADDRESS_MASK;
   const TickCount fill_ticks = cpu_icache_fill_ticks(pc);
   jit_emitter_t *e           = cg->emit;

   if (CPU_SEGMENT_FOR_ADDRESS(cg->pc) >= CPU_SEGMENT_KSEG1)
   {
      cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)cg->block->uncached_fetch_ticks);
      return;
   }
   if (fill_ticks <= 0)
      return;

   cg_load_field(cg, RARG1, REG_SIZE_32, STATE_OFFSET(pending_ticks));
   a32_mov_imm(e, RARG2, pc);
   for (i = 0; i < cg->block->icache_line_count; i++, pc += CPU_ICACHE_LINE_SIZE)
   {
      jit_label_t cache_hit = JIT_LABEL_INIT;
      const uint32_t tag    = STATE_OFFSET(icache_tags) + CPU_ICACHE_LINE(pc) * (uint32_t)sizeof(uint32_t);

      if (i > 0)
         a32_op_imm(e, A32_ADD, false, RARG2, RARG2, CPU_ICACHE_LINE_SIZE);
      cg_load_field(cg, RSCRATCH, REG_SIZE_32, tag);
      a32_op_reg(e, A32_CMP, false, 0, RSCRATCH, RARG2);
      a32_b_cond_label(e, A32_CC_EQ, &cache_hit);
      cg_store_field(cg, tag, value_host_reg(RARG2, REG_SIZE_32));
      cg_add(cg, RARG1, RARG1, value_constant32(fill_ticks), false);
      a32_bind(e, &cache_hit);
   }
   cg_store_field(cg, STATE_OFFSET(pending_ticks), value_host_reg(RARG1, REG_SIZE_32));
}

void cg_stall_until_gte_complete(code_generator_t *cg)
{
   cg_load_field(cg, RARG1, REG_SIZE_32, STATE_OFFSET(pending_ticks));
   cg_load_field(cg, RARG2, REG_SIZE_32, STATE_OFFSET(gte_completion_tick));
   if (cg->delayed_cycles_add > 0)
   {
      cg_add(cg, RARG1, RARG1, value_constant32(cg->delayed_cycles_add), false);
      cg->delayed_cycles_add = 0;
   }
   a32_op_reg(cg->emit, A32_CMP, false, 0, RARG2, RARG1);
   a32_op_reg_if(cg->emit, A32_CC_GT, A32_MOV, false, RARG1, 0, RARG2);
   cg_store_field(cg, STATE_OFFSET(pending_ticks), value_host_reg(RARG1, REG_SIZE_32));
}

/* --- branches --- */

void cg_jump(code_generator_t *cg, const uint8_t *address)
{
   a32_branch_address(cg->emit, A32_B, (uintptr_t)address);
}

void cg_branch(code_generator_t *cg, jit_label_t *label)
{
   a32_b_label(cg->emit, label);
}

void cg_branch_if(code_generator_t *cg, jit_cond_t condition, bool invert, jit_label_t *label)
{
   a32_b_cond_label(cg->emit, get_condition_code(condition, invert), label);
}

void cg_compare_and_branch_if(code_generator_t *cg, jit_cond_t condition, bool invert, uint32_t lhs, jit_value_t rhs,
      jit_label_t *label)
{
   cg_cmp(cg, lhs, COND_IS_OF_ONE_VALUE(condition) ? value_constant32(0) : rhs);
   cg_branch_if(cg, condition, invert, label);
}

void cg_branch_if_bit_clear(code_generator_t *cg, uint32_t reg, uint32_t bit, jit_label_t *label)
{
   a32_op_imm(cg->emit, A32_TST, false, 0, reg, 1u << bit);
   a32_b_cond_label(cg->emit, A32_CC_EQ, label);
}

void cg_bind_label(code_generator_t *cg, jit_label_t *label)
{
   a32_bind(cg->emit, label);
}

/* --- the dispatcher --- */

/* to_reg <- the downcount of the next event */
static void load_event_downcount(code_generator_t *cg, uint32_t to_reg)
{
   cg_load_global(cg, to_reg, REG_SIZE_32, false, &g_timing_events_head);
   a32_load_store(cg->emit, true, REG_SIZE_32, to_reg, to_reg, (uint32_t)offsetof(timing_event_t, downcount));
}

static void begin_dispatcher(code_generator_t *cg)
{
   a32_op_imm(cg->emit, A32_SUB, false, A32_SP, A32_SP, FUNCTION_STACK_SIZE);
   regcache_reserve_callee_saved(cg);
   a32_mov_imm(cg->emit, RCPUPTR, (uintptr_t)&g_state);
}

static uint8_t *end_dispatcher(code_generator_t *cg)
{
   uint32_t size;
   regcache_pop_callee_saved(cg, true);
   end_frame(cg);
   a32_bx(cg->emit, A32_LR);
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

   begin_dispatcher(cg);

   /* while (!frame_done) */
   a32_bind(e, &frame_done_loop);
   cg_load_field(cg, 0, REG_SIZE_8, STATE_OFFSET(frame_done));
   a32_op_imm(e, A32_CMP, false, 0, 0, 0);
   a32_b_cond_label(e, A32_CC_NE, &exit_dispatcher);

   /* if (CPU_HAS_PENDING_INTERRUPT()) cpu_dispatch_interrupt(); */
   cg_load_field(cg, 0, REG_SIZE_32, STATE_OFFSET(cop0_regs.sr.bits));
   a32_op_imm(e, A32_TST, false, 0, 0, 1);
   a32_b_cond_label(e, A32_CC_EQ, &no_interrupt);
   cg_load_field(cg, 1, REG_SIZE_32, STATE_OFFSET(cop0_regs.cause.bits));
   a32_op_reg(e, A32_AND, false, 0, 0, 1);
   a32_op_imm(e, A32_TST, false, 0, 0, 0xFF00);
   a32_b_cond_label(e, A32_CC_EQ, &no_interrupt);
   cg_call_function(cg, HOST_FUNCTION(cpu_dispatch_interrupt));
   a32_bind(e, &no_interrupt);

   /* timing_events_update_cpu_downcount(); */
   load_event_downcount(cg, 0);
   cg_store_field(cg, STATE_OFFSET(downcount), value_host_reg(0, REG_SIZE_32));

   /* while (pending_ticks < downcount) */
   a32_bind(e, &main_loop);
   cg_load_field(cg, 0, REG_SIZE_32, STATE_OFFSET(pending_ticks));
   cg_load_field(cg, 1, REG_SIZE_32, STATE_OFFSET(downcount));
   a32_op_reg(e, A32_CMP, false, 0, 0, 1);
   a32_b_cond_label(e, A32_CC_GE, &downcount_hit);

   /* g_cpu_code_fast_map[pc >> 16] + pc, with a pointer of 4 bytes for each instruction */
   cg_load_field(cg, 0, REG_SIZE_32, STATE_OFFSET(regs.pc));
   a32_mov_imm(e, 2, (uintptr_t)g_cpu_code_fast_map);
   a32_shift_imm(e, A32_LSR, 1, 0, 16);
   a32_load_store_index(e, true, REG_SIZE_32, 1, 2, 1, 2);
   a32_load_store_index(e, true, REG_SIZE_32, 0, 1, 0, 0);
   a32_blx(e, 0);
   a32_b_label(e, &main_loop);
   a32_bind(e, &downcount_hit);

   /* The next event may have changed while the block ran. */
   cg_load_field(cg, 0, REG_SIZE_32, STATE_OFFSET(pending_ticks));
   load_event_downcount(cg, 1);
   a32_op_reg(e, A32_CMP, false, 0, 0, 1);
   a32_b_cond_label(e, A32_CC_LT, &frame_done_loop);
   cg_call_function(cg, HOST_FUNCTION(timing_events_run));
   a32_b_label(e, &frame_done_loop);

   a32_bind(e, &exit_dispatcher);
   return (cpu_host_code_t)(uintptr_t)end_dispatcher(cg);
}

cpu_single_block_dispatcher_t code_generator_compile_single_block_dispatcher(code_generator_t *cg)
{
   begin_dispatcher(cg);
   a32_blx(cg->emit, RARG1);
   return (cpu_single_block_dispatcher_t)(uintptr_t)end_dispatcher(cg);
}

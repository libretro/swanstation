#include "common/jit_code_buffer.h"

#include "bus.h"
#include "cpu_core.h"
#include "cpu_recompiler_code_generator.h"
#include "cpu_recompiler_emitter_aarch64.h"
#include "settings.h"
#include "timing_event.h"

/* What addresses the CPU's state and RAM. Both are preserved by calls. */
#define RCPUPTR     19
#define RMEMBASEPTR 20

/* These are not allocated, so that anything can use them within an instruction. RSCRATCH is for what a single
 * operation needs. */
#define RRETURN  0
#define RARG1    0
#define RARG2    1
#define RARG3    2
#define RARG4    3
#define RSCRATCH 8

#define REG_BIT(reg) (1u << (reg))

/* Every block has a frame, where calls find registers to save: up to 11 that are callee-saved and 14 others. */
#define FUNCTION_STACK_SIZE           256
#define FUNCTION_STACK_OFFSET(position) (224u - (position) * 8u)

#define STATE_OFFSET(field) ((uint32_t)offsetof(cpu_state_t, field))

void cg_initialize_registers(code_generator_t *cg)
{
   /* Those that calls preserve come first. 18 is the platform's. */
   static const uint8_t allocation_order[] = { 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 4, 5, 6, 7, 9, 10, 11, 12, 13, 14,
      15, 16, 17 };
   regcache_initialize(cg, allocation_order, sizeof(allocation_order), 0x0003FFFFu, 0x1FF80000u | REG_BIT(A64_LR));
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
   if (allow_zero_register && value.constant_value == 0)
      return value_host_reg(A64_ZR, value.size);
   reg = regcache_allocate_scratch(cg, value.size);
   cg_copy(cg, reg.host_reg, value);
   return reg;
}

/* Where the value is, or temp_reg with it in there. */
static uint32_t get_value_register(code_generator_t *cg, jit_value_t value, uint32_t temp_reg)
{
   if (VALUE_IS_IN_HOST_REG(value))
      return value.host_reg;
   if (value.constant_value == 0)
      return A64_ZR;
   a64_mov_imm(cg->emit, value.size == REG_SIZE_64, temp_reg, value.constant_value);
   return temp_reg;
}

/* --- blocks --- */

void cg_begin_block(code_generator_t *cg)
{
   a64_add_sub_imm(cg->emit, true, false, true, A64_SP, A64_SP, FUNCTION_STACK_SIZE);

   /* The dispatcher has saved everything but where the block returns to. */
   regcache_allocate_reg(cg, A64_LR);
   regcache_assume_callee_saved(cg);
   regcache_allocate_reg(cg, RCPUPTR);
   if (cg->block->contains_loadstore_instructions)
   {
      regcache_allocate_reg(cg, RMEMBASEPTR);
      cg_load_field(cg, RMEMBASEPTR, REG_SIZE_64, STATE_OFFSET(fastmem_base));
   }
}

static void end_frame(code_generator_t *cg)
{
   a64_add_sub_imm(cg->emit, false, false, true, A64_SP, A64_SP, FUNCTION_STACK_SIZE);
}

void cg_end_block(code_generator_t *cg, bool emit_return)
{
   if (cg->block->contains_loadstore_instructions)
      regcache_free_reg(cg, RMEMBASEPTR);
   regcache_free_reg(cg, RCPUPTR);
   regcache_free_reg(cg, A64_LR);
   regcache_pop_callee_saved(cg, true);
   end_frame(cg);
   if (emit_return)
      a64_ret(cg->emit);
}

void cg_exception_exit(code_generator_t *cg)
{
   cg_add_pending_cycles(cg, false);
   cg_flush_for_exception_exit(cg);
   regcache_pop_callee_saved(cg, false);
   end_frame(cg);
   a64_ret(cg->emit);
}

void cg_exception_exit_on_bool(code_generator_t *cg, jit_value_t value)
{
   jit_label_t skip_exit = JIT_LABEL_INIT;

   a64_cbz_label(cg->emit, false, value.host_reg, &skip_exit);
   cg_jump(cg, cg_far_code_pointer(cg));
   a64_bind(cg->emit, &skip_exit);

   regcache_push_state(cg);
   cg_switch_to_far_code(cg);
   cg_exception_exit(cg);
   cg_switch_to_near_code(cg);
   regcache_pop_state(cg);
}

/* --- operations --- */

void cg_extend(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, reg_size_t from_size, bool sign_extend)
{
   a64_bitfield_extract(cg->emit, sign_extend, to_reg, from_reg, 0, 8u << from_size);
}

void cg_copy(code_generator_t *cg, uint32_t to_reg, jit_value_t value)
{
   if (VALUE_IS_CONSTANT(value))
      a64_mov_imm(cg->emit, value.size == REG_SIZE_64, to_reg, value.constant_value);
   else if (value.size < REG_SIZE_32)
      cg_extend(cg, to_reg, value.host_reg, value.size, false);
   else
      a64_mov(cg->emit, value.size == REG_SIZE_64, to_reg, value.host_reg);
}

static void add_or_subtract(code_generator_t *cg, bool subtract, bool set_flags, uint32_t to_reg, uint32_t from_reg,
      jit_value_t value)
{
   if (VALUE_IS_CONSTANT(value))
   {
      const uint32_t imm     = (uint32_t)value.constant_value;
      const uint32_t negated = 0u - imm;
      if (A64_IS_ADD_SUB_IMM(imm))
      {
         a64_add_sub_imm(cg->emit, subtract, set_flags, false, to_reg, from_reg, imm);
         return;
      }
      if (A64_IS_ADD_SUB_IMM(negated))
      {
         a64_add_sub_imm(cg->emit, !subtract, set_flags, false, to_reg, from_reg, negated);
         return;
      }
   }
   a64_add_sub_reg(cg->emit, subtract, set_flags, false, to_reg, from_reg, get_value_register(cg, value, RSCRATCH));
}

void cg_add(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value, bool set_flags)
{
   add_or_subtract(cg, false, set_flags, to_reg, from_reg, value);
}

void cg_sub(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value, bool set_flags)
{
   add_or_subtract(cg, true, set_flags, to_reg, from_reg, value);
}

void cg_cmp(code_generator_t *cg, uint32_t reg, jit_value_t value)
{
   add_or_subtract(cg, true, true, A64_ZR, reg, value);
}

static void logical_operation(code_generator_t *cg, a64_logical_op_t op, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   uint32_t encoding;
   if (VALUE_IS_CONSTANT(value) && a64_encode_logical_imm(value.constant_value, false, &encoding))
      a64_logical_imm_encoded(cg->emit, op, false, to_reg, from_reg, encoding);
   else
      a64_logical_reg(cg->emit, op, false, false, to_reg, from_reg, get_value_register(cg, value, RSCRATCH));
}

void cg_and(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   logical_operation(cg, A64_AND, to_reg, from_reg, value);
}

void cg_or(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   logical_operation(cg, A64_ORR, to_reg, from_reg, value);
}

void cg_xor(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value)
{
   logical_operation(cg, A64_EOR, to_reg, from_reg, value);
}

void cg_test(code_generator_t *cg, uint32_t reg, jit_value_t value)
{
   logical_operation(cg, A64_ANDS, A64_ZR, reg, value);
}

void cg_not(code_generator_t *cg, uint32_t reg)
{
   a64_mvn(cg->emit, false, reg, reg);
}

void cg_mul(code_generator_t *cg, uint32_t to_reg_hi, uint32_t to_reg_lo, jit_value_t lhs, jit_value_t rhs,
      bool signed_multiply)
{
   /* Not both are constants. */
   const uint32_t lhs_reg = get_value_register(cg, lhs, RSCRATCH);
   const uint32_t rhs_reg = get_value_register(cg, rhs, RSCRATCH);
   a64_mull(cg->emit, signed_multiply, to_reg_lo, lhs_reg, rhs_reg);
   a64_shift_imm(cg->emit, A64_LSR, true, to_reg_hi, to_reg_lo, 32);
}

void cg_div(code_generator_t *cg, uint32_t to_reg_quotient, uint32_t to_reg_remainder, uint32_t num, uint32_t denom,
      bool signed_divide)
{
   a64_div(cg->emit, signed_divide, to_reg_quotient, num, denom);
   a64_msub(cg->emit, to_reg_remainder, to_reg_quotient, denom, num);
}

void cg_shift(code_generator_t *cg, jit_shift_t op, uint32_t to_reg, uint32_t from_reg, jit_value_t amount,
      bool assume_amount_masked)
{
   static const uint8_t ops[3] = { A64_LSL, A64_LSR, A64_ASR };
   if (VALUE_IS_CONSTANT(amount))
      a64_shift_imm(cg->emit, (a64_shift_op_t)ops[op], false, to_reg, from_reg, (uint32_t)amount.constant_value & 0x1Fu);
   else
      a64_shift_reg(cg->emit, (a64_shift_op_t)ops[op], to_reg, from_reg, amount.host_reg);
}

static a64_cc_t get_condition_code(jit_cond_t condition, bool invert)
{
   uint32_t cc;
   switch (condition)
   {
      case COND_EQUAL:
      case COND_ZERO:
         cc = A64_CC_EQ;
         break;
      case COND_OVERFLOW:
         cc = A64_CC_VS;
         break;
      case COND_GREATER:
         cc = A64_CC_GT;
         break;
      case COND_GREATER_EQUAL:
         cc = A64_CC_GE;
         break;
      case COND_LESS_EQUAL:
         cc = A64_CC_LE;
         break;
      case COND_LESS:
         cc = A64_CC_LT;
         break;
      case COND_ABOVE:
         cc = A64_CC_HI;
         break;
      case COND_ABOVE_EQUAL:
         cc = A64_CC_CS;
         break;
      case COND_BELOW:
         cc = A64_CC_CC;
         break;
      case COND_BELOW_EQUAL:
         cc = A64_CC_LS;
         break;
      case COND_NEGATIVE:
         cc = A64_CC_MI;
         break;
      case COND_POSITIVE_OR_ZERO:
         cc = A64_CC_PL;
         break;
      default:
         cc = A64_CC_NE;
         break;
   }
   return (a64_cc_t)(cc ^ (invert ? 1u : 0u));
}

void cg_set_condition(code_generator_t *cg, uint32_t to_reg, jit_cond_t condition)
{
   a64_cset(cg->emit, to_reg, get_condition_code(condition, false));
}

/* --- calls --- */

static void load_global_address(code_generator_t *cg, uint32_t to_reg, uintptr_t address)
{
   uint32_t offset;
   a64_load_address_page(cg->emit, to_reg, address, &offset);
   if (offset != 0)
      a64_add_sub_imm(cg->emit, false, false, true, to_reg, to_reg, offset);
}

uint32_t cg_prepare_stack_for_call(code_generator_t *cg)
{
   regcache_push_caller_saved(cg);
   return 0;
}

void cg_restore_stack_after_call(code_generator_t *cg, uint32_t adjust_size)
{
   regcache_pop_caller_saved(cg);
}

void cg_call_function(code_generator_t *cg, uintptr_t function)
{
   if (a64_is_in_reach(cg->emit, function))
      a64_branch_address(cg->emit, A64_BL, function);
   else
   {
      load_global_address(cg, RSCRATCH, function);
      a64_blr(cg->emit, RSCRATCH);
   }
}

void cg_push_host_reg(code_generator_t *cg, uint32_t reg, uint32_t position)
{
   a64_load_store(cg->emit, false, REG_SIZE_64, reg, A64_SP, FUNCTION_STACK_OFFSET(position));
}

void cg_push_host_reg_pair(code_generator_t *cg, uint32_t reg, uint32_t reg2, uint32_t position)
{
   a64_load_store_pair(cg->emit, false, true, reg2, reg, A64_SP, FUNCTION_STACK_OFFSET(position + 1));
}

void cg_pop_host_reg(code_generator_t *cg, uint32_t reg, uint32_t position)
{
   a64_load_store(cg->emit, true, REG_SIZE_64, reg, A64_SP, FUNCTION_STACK_OFFSET(position));
}

void cg_pop_host_reg_pair(code_generator_t *cg, uint32_t reg, uint32_t reg2, uint32_t position)
{
   a64_load_store_pair(cg->emit, true, true, reg2, reg, A64_SP, FUNCTION_STACK_OFFSET(position));
}

/* --- the CPU's state and other variables --- */

void cg_load_field(code_generator_t *cg, uint32_t to_reg, reg_size_t size, uint32_t offset)
{
   a64_load_store(cg->emit, true, size, to_reg, RCPUPTR, offset);
}

void cg_store_field(code_generator_t *cg, uint32_t offset, jit_value_t value)
{
   a64_load_store(cg->emit, false, value.size, get_value_register(cg, value, RSCRATCH), RCPUPTR, offset);
}

void cg_add_to_field(code_generator_t *cg, uint32_t offset, uint32_t value)
{
   if (value == 0)
      return;
   cg_load_field(cg, RARG4, REG_SIZE_32, offset);
   cg_add(cg, RARG4, RARG4, value_constant32(value), false);
   cg_store_field(cg, offset, value_host_reg(RARG4, REG_SIZE_32));
}

/* Uses RSCRATCH for the address, and leaves an offset for the access. */
static uint32_t load_global_base(code_generator_t *cg, reg_size_t size, const void *ptr)
{
   uint32_t offset;
   a64_load_address_page(cg->emit, RSCRATCH, (uintptr_t)ptr, &offset);
   if (A64_LOAD_STORE_REACHES(size, offset))
      return offset;
   a64_add_sub_imm(cg->emit, false, false, true, RSCRATCH, RSCRATCH, offset);
   return 0;
}

void cg_load_global(code_generator_t *cg, uint32_t to_reg, reg_size_t size, bool sign_extend, const void *ptr)
{
   const uint32_t offset = load_global_base(cg, size, ptr);
   a64_load_extend(cg->emit, size, sign_extend, to_reg, RSCRATCH, offset);
}

void cg_store_global(code_generator_t *cg, void *ptr, jit_value_t value)
{
   const uint32_t value_reg = get_value_register(cg, value, RARG1);
   const uint32_t offset    = load_global_base(cg, value.size, ptr);
   a64_load_store(cg->emit, false, value.size, value_reg, RSCRATCH, offset);
}

/* --- memory --- */

#ifdef WITH_MMAP_FASTMEM
void cg_load_ram(code_generator_t *cg, uint32_t to_reg, reg_size_t size, bool sign_extend, uint32_t address)
{
   if (A64_LOAD_STORE_REACHES(size, address))
      a64_load_extend(cg->emit, size, sign_extend, to_reg, RMEMBASEPTR, address);
   else
   {
      a64_mov_imm(cg->emit, false, to_reg, address);
      a64_load_extend_index(cg->emit, size, sign_extend, to_reg, RMEMBASEPTR, to_reg);
   }
}
#endif

/* Leaves what the lookup table has for the page of an address in RARG1, which is how far RAM is from the address, and
 * goes on in far code if that is nothing. */
static void lookup_fastmem_table(code_generator_t *cg, uint32_t address_reg, bool store)
{
   jit_label_t is_ram = JIT_LABEL_INIT;
   uint32_t base_reg  = RMEMBASEPTR;

   a64_shift_imm(cg->emit, A64_LSR, false, RARG1, address_reg, 12);
   if (store)
   {
      base_reg = RARG2;
      a64_add_sub_imm(cg->emit, false, false, true, RARG2, RMEMBASEPTR, FASTMEM_LUT_NUM_PAGES * 8u);
   }
   a64_load_store_index(cg->emit, true, REG_SIZE_64, RARG1, base_reg, RARG1, true);
   a64_cbnz_label(cg->emit, true, RARG1, &is_ram);
   cg_jump(cg, cg_far_code_pointer(cg));
   a64_bind(cg->emit, &is_ram);
}

/* The same for the scratchpad: leaves where it is in RARG1 and the offset in it in RARG2, and goes on in far code if
 * the address is not in there, or for a store, if the cache is isolated. */
static void lookup_scratchpad(code_generator_t *cg, uint32_t address_reg, bool store)
{
   jit_label_t is_scratchpad = JIT_LABEL_INIT;
   jit_label_t is_other      = JIT_LABEL_INIT;
   jit_emitter_t *e          = cg->emit;

   /* All but the lower ten bits of an address in 1 KB, and the upper one, which is for a segment. */
   a64_bitfield_extract(e, false, RARG1, address_reg, 10, 21);
   cg_cmp(cg, RARG1, value_constant32(CPU_DCACHE_LOCATION >> 10));
   if (store)
   {
      a64_b_cond_label(e, A64_CC_NE, &is_other);
      cg_load_field(cg, RARG1, REG_SIZE_32, STATE_OFFSET(cop0_regs.sr.bits));
      a64_tbz_label(e, RARG1, 16, &is_scratchpad);
   }
   else
      a64_b_cond_label(e, A64_CC_EQ, &is_scratchpad);
   a64_bind(e, &is_other);
   cg_jump(cg, cg_far_code_pointer(cg));
   a64_bind(e, &is_scratchpad);
   a64_add_sub_imm(e, false, false, true, RARG1, RCPUPTR, STATE_OFFSET(dcache));
   a64_bitfield_extract(e, false, RARG2, address_reg, 0, 10);
}

/* The registers that the access is at the sum of. With the MMU of the host nothing has to be looked up, but it may
 * fault. */
static bool get_fast_base(code_generator_t *cg, uint32_t address_reg, bool store, bool scratchpad, uint32_t *base_reg,
      uint32_t *index_reg)
{
   *index_reg = address_reg;
   *base_reg  = RARG1;
   if (scratchpad)
   {
      lookup_scratchpad(cg, address_reg, store);
      *index_reg = RARG2;
      return false;
   }
   if (g_settings.cpu_fastmem_mode == CPU_FASTMEM_MODE_LUT)
   {
      lookup_fastmem_table(cg, address_reg, store);
      return false;
   }
   *base_reg = RMEMBASEPTR;
   return true;
}

void cg_load_memory_fast(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address, reg_size_t size,
      bool sign_extend, jit_value_t *result, bool scratchpad)
{
   uint32_t base_reg, index_reg;
   if (get_fast_base(cg, address.host_reg, false, scratchpad, &base_reg, &index_reg))
      cg_add_backpatch(cg, cg_near_code_pointer(cg), cg_far_code_pointer(cg), 4);
   a64_load_extend_index(cg->emit, size, sign_extend, result->host_reg, base_reg, index_reg);

   /* The core counts the ticks of the access itself, so those of this one are taken off again after it. */
   cg_switch_to_far_code(cg);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)cg->delayed_cycles_add);
   if (!scratchpad)
      cg->delayed_cycles_add += RAM_READ_TICKS;
   cg_load_memory_slow(cg, cbi, address, size, result, true);
   if (size != REG_SIZE_32)
      cg_extend(cg, result->host_reg, result->host_reg, size, sign_extend);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)-cg->delayed_cycles_add);
   cg_jump(cg, cg_near_code_pointer(cg));
   cg_switch_to_near_code(cg);
}

void cg_store_memory_fast(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      reg_size_t size, jit_value_t value, bool scratchpad)
{
   uint32_t base_reg, index_reg;
   const bool may_fault     = get_fast_base(cg, address.host_reg, true, scratchpad, &base_reg, &index_reg);
   const uint32_t value_reg = get_value_register(cg, value, RSCRATCH);
   if (may_fault)
      cg_add_backpatch(cg, cg_near_code_pointer(cg), cg_far_code_pointer(cg), 4);
   a64_load_store_index(cg->emit, false, size, value_reg, base_reg, index_reg, false);

   cg_switch_to_far_code(cg);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)cg->delayed_cycles_add);
   cg_store_memory_slow(cg, cbi, address, size, value, true);
   cg_add_to_field(cg, STATE_OFFSET(pending_ticks), (uint32_t)-cg->delayed_cycles_add);
   cg_jump(cg, cg_near_code_pointer(cg));
   cg_switch_to_near_code(cg);
}

/* Goes on after this if skip was jumped to. reg has the code of the exception. */
static void raise_memory_exception(code_generator_t *cg, const cpu_block_instruction_t *cbi, uint32_t reg, bool in_far_code,
      jit_label_t *skip)
{
   regcache_push_state(cg);
   if (!in_far_code)
   {
      cg_jump(cg, cg_far_code_pointer(cg));
      a64_bind(cg->emit, skip);
      cg_switch_to_far_code(cg);
   }
   a64_shift_imm(cg->emit, A64_LSL, false, reg, reg, 2);
   cg_or(cg, reg, reg, value_constant32(cg_memory_exception_cause(cbi)));
   cg_call2(cg, NULL, HOST_FUNCTION(cpu_raise_exception_at), value_host_reg(reg, REG_SIZE_32),
         value_constant32(cg->current_instruction->pc));
   cg_exception_exit(cg);
   if (in_far_code)
      a64_bind(cg->emit, skip);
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

   /* It is the negative code of an exception then. */
   a64_tbz_label(cg->emit, result->host_reg, 63, &okay);
   a64_add_sub_reg(cg->emit, true, false, false, RARG1, A64_ZR, result->host_reg);
   raise_memory_exception(cg, cbi, RARG1, in_far_code, &okay);
}

void cg_store_memory_slow(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      reg_size_t size, jit_value_t value, bool in_far_code)
{
   jit_label_t okay = JIT_LABEL_INIT;

   cg_call2(cg, NULL, cg_write_memory_function(size), address, value);
   if (!g_settings.cpu_recompiler_memory_exceptions)
      return;

   /* It returns the code of an exception, or zero. */
   a64_cbz_label(cg->emit, false, RRETURN, &okay);
   raise_memory_exception(cg, cbi, RRETURN, in_far_code, &okay);
}

void cg_update_fastmem_base(code_generator_t *cg)
{
   /* The register is for something else in a block without loads and stores. */
   if (cg->block->contains_loadstore_instructions)
      cg_load_field(cg, RMEMBASEPTR, REG_SIZE_64, STATE_OFFSET(fastmem_base));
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
      a64_branch_address(&e, A64_B, (uintptr_t)target);
   else
      a64_ret(&e);
   a64_nops(&e, (pc_size - e.pos) / 4u);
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

   cg_load_field(cg, RARG1, REG_SIZE_8, STATE_OFFSET(load_delay_reg));
   cg_cmp(cg, RARG1, value_constant32(CPU_REG_COUNT));
   a64_b_cond_label(e, A64_CC_EQ, &skip_flush);
   cg_load_field(cg, RARG2, REG_SIZE_32, STATE_OFFSET(load_delay_value));
   a64_add_sub_imm(e, false, false, true, RARG3, RCPUPTR, CPU_STATE_GPR_OFFSET(0));
   a64_load_store_index(e, false, REG_SIZE_32, RARG2, RARG3, RARG1, true);
   cg_store_field(cg, STATE_OFFSET(load_delay_reg), value_constant8(CPU_REG_COUNT));
   regcache_reload_not_dirty(cg);
   a64_bind(e, &skip_flush);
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
   a64_b_cond_label(cg->emit, A64_CC_NE, &skip_cancel);
   cg_store_field(cg, STATE_OFFSET(load_delay_reg), value_constant8(CPU_REG_COUNT));
   a64_bind(cg->emit, &skip_cancel);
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
   a64_mov_imm(e, false, RARG2, pc);
   for (i = 0; i < cg->block->icache_line_count; i++, pc += CPU_ICACHE_LINE_SIZE)
   {
      jit_label_t cache_hit = JIT_LABEL_INIT;
      const uint32_t tag    = STATE_OFFSET(icache_tags) + CPU_ICACHE_LINE(pc) * (uint32_t)sizeof(uint32_t);

      if (i > 0)
         a64_add_sub_imm(e, false, false, false, RARG2, RARG2, CPU_ICACHE_LINE_SIZE);
      cg_load_field(cg, RARG3, REG_SIZE_32, tag);
      cg_cmp(cg, RARG3, value_host_reg(RARG2, REG_SIZE_32));
      a64_b_cond_label(e, A64_CC_EQ, &cache_hit);
      cg_store_field(cg, tag, value_host_reg(RARG2, REG_SIZE_32));
      cg_add(cg, RARG1, RARG1, value_constant32(fill_ticks), false);
      a64_bind(e, &cache_hit);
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
   cg_cmp(cg, RARG2, value_host_reg(RARG1, REG_SIZE_32));
   a64_csel(cg->emit, RARG1, RARG2, RARG1, A64_CC_GT);
   cg_store_field(cg, STATE_OFFSET(pending_ticks), value_host_reg(RARG1, REG_SIZE_32));
}

/* --- branches --- */

void cg_jump(code_generator_t *cg, const uint8_t *address)
{
   a64_branch_address(cg->emit, A64_B, (uintptr_t)address);
}

void cg_branch(code_generator_t *cg, jit_label_t *label)
{
   a64_b_label(cg->emit, label);
}

void cg_branch_if(code_generator_t *cg, jit_cond_t condition, bool invert, jit_label_t *label)
{
   a64_b_cond_label(cg->emit, get_condition_code(condition, invert), label);
}

void cg_compare_and_branch_if(code_generator_t *cg, jit_cond_t condition, bool invert, uint32_t lhs, jit_value_t rhs,
      jit_label_t *label)
{
   const bool rhs_is_zero = VALUE_IS(rhs, 0);

   if (condition == COND_NOT_ZERO || (condition == COND_NOT_EQUAL && rhs_is_zero))
   {
      condition = COND_ZERO;
      invert    = !invert;
   }
   else if (condition == COND_POSITIVE_OR_ZERO || (condition == COND_GREATER_EQUAL && rhs_is_zero))
   {
      condition = COND_NEGATIVE;
      invert    = !invert;
   }

   if (condition == COND_ZERO || (condition == COND_EQUAL && rhs_is_zero))
   {
      if (invert)
         a64_cbnz_label(cg->emit, false, lhs, label);
      else
         a64_cbz_label(cg->emit, false, lhs, label);
   }
   else if (condition == COND_NEGATIVE || (condition == COND_LESS && rhs_is_zero))
   {
      if (invert)
         a64_tbz_label(cg->emit, lhs, 31, label);
      else
         a64_tbnz_label(cg->emit, lhs, 31, label);
   }
   else
   {
      cg_cmp(cg, lhs, rhs);
      cg_branch_if(cg, condition, invert, label);
   }
}

void cg_branch_if_bit_clear(code_generator_t *cg, uint32_t reg, uint32_t bit, jit_label_t *label)
{
   a64_tbz_label(cg->emit, reg, bit, label);
}

void cg_bind_label(code_generator_t *cg, jit_label_t *label)
{
   a64_bind(cg->emit, label);
}

/* --- the dispatcher --- */

/* to_reg <- the downcount of the next event */
static void load_event_downcount(code_generator_t *cg, uint32_t to_reg)
{
   cg_load_global(cg, to_reg, REG_SIZE_64, false, &g_timing_events_head);
   a64_load_store(cg->emit, true, REG_SIZE_32, to_reg, to_reg, (uint32_t)offsetof(timing_event_t, downcount));
}

static void begin_dispatcher(code_generator_t *cg)
{
   a64_add_sub_imm(cg->emit, true, false, true, A64_SP, A64_SP, FUNCTION_STACK_SIZE);
   regcache_reserve_callee_saved(cg);
   load_global_address(cg, RCPUPTR, (uintptr_t)&g_state);
}

static uint8_t *end_dispatcher(code_generator_t *cg)
{
   uint32_t size;
   regcache_pop_callee_saved(cg, true);
   end_frame(cg);
   a64_ret(cg->emit);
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
   a64_bind(e, &frame_done_loop);
   cg_load_field(cg, 0, REG_SIZE_8, STATE_OFFSET(frame_done));
   a64_cbnz_label(e, false, 0, &exit_dispatcher);

   /* if (CPU_HAS_PENDING_INTERRUPT()) cpu_dispatch_interrupt(); */
   cg_load_field(cg, 0, REG_SIZE_32, STATE_OFFSET(cop0_regs.sr.bits));
   a64_tbz_label(e, 0, 0, &no_interrupt);
   cg_load_field(cg, 1, REG_SIZE_32, STATE_OFFSET(cop0_regs.cause.bits));
   a64_logical_reg(e, A64_AND, false, false, 0, 0, 1);
   cg_test(cg, 0, value_constant32(0xFF00));
   a64_b_cond_label(e, A64_CC_EQ, &no_interrupt);
   cg_call_function(cg, HOST_FUNCTION(cpu_dispatch_interrupt));
   a64_bind(e, &no_interrupt);

   /* timing_events_update_cpu_downcount(); */
   load_event_downcount(cg, 0);
   cg_store_field(cg, STATE_OFFSET(downcount), value_host_reg(0, REG_SIZE_32));

   /* while (pending_ticks < downcount) */
   a64_bind(e, &main_loop);
   cg_load_field(cg, 0, REG_SIZE_32, STATE_OFFSET(pending_ticks));
   cg_load_field(cg, 1, REG_SIZE_32, STATE_OFFSET(downcount));
   cg_cmp(cg, 0, value_host_reg(1, REG_SIZE_32));
   a64_b_cond_label(e, A64_CC_GE, &downcount_hit);

   /* g_cpu_code_fast_map[pc >> 16][pc >> 2] */
   cg_load_field(cg, 0, REG_SIZE_32, STATE_OFFSET(regs.pc));
   a64_shift_imm(e, A64_LSR, false, 1, 0, 16);
   a64_shift_imm(e, A64_LSR, false, 0, 0, 2);
   load_global_address(cg, 2, (uintptr_t)g_cpu_code_fast_map);
   a64_load_store_index(e, true, REG_SIZE_64, 1, 2, 1, true);
   a64_load_store_index(e, true, REG_SIZE_64, 0, 1, 0, true);
   a64_blr(e, 0);
   a64_b_label(e, &main_loop);
   a64_bind(e, &downcount_hit);

   /* The next event may have changed while the block ran. */
   cg_load_field(cg, 0, REG_SIZE_32, STATE_OFFSET(pending_ticks));
   load_event_downcount(cg, 1);
   cg_cmp(cg, 0, value_host_reg(1, REG_SIZE_32));
   a64_b_cond_label(e, A64_CC_LT, &frame_done_loop);
   cg_call_function(cg, HOST_FUNCTION(timing_events_run));
   a64_b_label(e, &frame_done_loop);

   a64_bind(e, &exit_dispatcher);
   return (cpu_host_code_t)(uintptr_t)end_dispatcher(cg);
}

cpu_single_block_dispatcher_t code_generator_compile_single_block_dispatcher(code_generator_t *cg)
{
   begin_dispatcher(cg);
   a64_blr(cg->emit, RARG1);
   return (cpu_single_block_dispatcher_t)(uintptr_t)end_dispatcher(cg);
}

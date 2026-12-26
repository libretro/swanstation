#ifndef SWANSTATION_CORE_CPU_RECOMPILER_CODE_GENERATOR_H
#define SWANSTATION_CORE_CPU_RECOMPILER_CODE_GENERATOR_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "common/jit_code_buffer.h"

#include "c_types.h"
#include "cpu_code_block.h"
#include "cpu_recompiler_register_cache.h"
#include "cpu_recompiler_types.h"
#include "cpu_types.h"

/* What a register most likely has when the block runs, going by what is in the CPU as it is compiled. */
typedef struct speculative_value
{
   uint32_t value;
   bool     valid;
} speculative_value_t;

#define SPECULATIVE_MEMORY_SIZE 64

typedef struct code_generator
{
   jit_code_buffer_t *code_buffer;
   jit_emitter_t      near_emitter;
   jit_emitter_t      far_emitter;
   jit_emitter_t     *emit; /* one of these */

   cpu_code_block_t              *block;
   const cpu_block_instruction_t *current_instruction;
   const cpu_block_instruction_t *block_end;

   /* Something could not be done and the code is not to be used. */
   bool failed;

   /* what has not been added to pending_ticks yet, and when the GTE is done */
   TickCount delayed_cycles_add;
   TickCount gte_done_cycle;

   uint32_t pc;
   bool     pc_valid;
   /* The end of the block has been written with its last branch. */
   bool     block_linked;

   /* what has to be put back in the CPU's state */
   bool current_instruction_in_branch_delay_slot_dirty;
   bool branch_was_taken_dirty;
   bool current_instruction_was_branch_taken_dirty;
   bool load_delay_dirty;
   bool next_load_delay_dirty;
   bool gte_busy_cycles_dirty;

#ifdef CPU_AARCH32
   /* RARG4 and RARG3 have where the lookup tables are */
   bool fastmem_load_base_in_register;
   bool fastmem_store_base_in_register;
#endif

   speculative_value_t speculative_regs[CPU_REG_COUNT];
   speculative_value_t speculative_sr;
   /* what stores left in memory */
   uint32_t            speculative_memory_address[SPECULATIVE_MEMORY_SIZE];
   speculative_value_t speculative_memory[SPECULATIVE_MEMORY_SIZE];
   uint32_t            speculative_memory_count;
   /* there were more than that */
   bool                speculative_memory_lost;

   register_cache_t regcache;
} code_generator_t;

RETRO_BEGIN_DECLS

void code_generator_initialize(code_generator_t *cg, jit_code_buffer_t *code_buffer);
/* Sets the block's code. */
bool code_generator_compile_block(code_generator_t *cg, cpu_code_block_t *block);

/* Each is for a generator that was just initialized. Runs blocks until the frame is done. */
cpu_host_code_t code_generator_compile_dispatcher(code_generator_t *cg);
/* Calls the code in its argument the way the dispatcher does. NULL if there is no space. */
typedef void (*cpu_single_block_dispatcher_t)(cpu_host_code_t code);
cpu_single_block_dispatcher_t code_generator_compile_single_block_dispatcher(code_generator_t *cg);

/* Turns a jump into one to target, or into the end of the block. */
void code_generator_backpatch_branch(uint8_t *pc, uint32_t pc_size, const uint8_t *target);
void code_generator_backpatch_return(uint8_t *pc, uint32_t pc_size);
/* Turns an access to memory into a jump to its slow path. */
void code_generator_backpatch_load_store(const jit_backpatch_t *backpatch);

/* For the two halves of the generator: what does not depend on the host. */

/* An address as calls need it. */
#define HOST_FUNCTION(function) ((uintptr_t)(function))

uint8_t *cg_near_code_pointer(const code_generator_t *cg);
uint8_t *cg_far_code_pointer(const code_generator_t *cg);
uint8_t *cg_code_pointer(const code_generator_t *cg);
void cg_switch_to_far_code(code_generator_t *cg);
void cg_switch_to_near_code(code_generator_t *cg);
/* Takes the code out of the buffer and gives where it starts; NULL if it failed. */
uint8_t *cg_finalize_code(code_generator_t *cg, uint32_t *size);

/* The arguments are not released. */
void cg_call(code_generator_t *cg, jit_value_t *return_value, uintptr_t function, uint32_t num_args,
      const jit_value_t *args);
void cg_call0(code_generator_t *cg, jit_value_t *return_value, uintptr_t function);
void cg_call1(code_generator_t *cg, jit_value_t *return_value, uintptr_t function, jit_value_t arg1);
void cg_call2(code_generator_t *cg, jit_value_t *return_value, uintptr_t function, jit_value_t arg1,
      jit_value_t arg2);
void cg_call3(code_generator_t *cg, jit_value_t *return_value, uintptr_t function, jit_value_t arg1,
      jit_value_t arg2, jit_value_t arg3);

void cg_add_pending_cycles(code_generator_t *cg, bool commit);
/* The function that does an access of a size, with memory exceptions or without. */
uintptr_t cg_read_memory_function(reg_size_t size);
uintptr_t cg_write_memory_function(reg_size_t size);
/* The cause for raising an exception of an access, but for the code that says which. */
uint32_t cg_memory_exception_cause(const cpu_block_instruction_t *cbi);
/* Writes back what the cache has, for an exception that has been raised, and leaves the block. */
void cg_flush_for_exception_exit(code_generator_t *cg);
/* Remembers an access that may fault. */
void cg_add_backpatch(code_generator_t *cg, uint8_t *host_pc, uint8_t *host_slowmem_pc, uint32_t host_code_size);

/* What does, in cpu_recompiler_code_generator_<host>.c. */

void cg_initialize_registers(code_generator_t *cg);
uint32_t cg_argument_register(uint32_t index);
uint32_t cg_return_register(void);

/* A register that may be written if the value is not in one already; the caller releases it. */
jit_value_t cg_value_in_host_reg(code_generator_t *cg, jit_value_t value, bool allow_zero_register);

void cg_begin_block(code_generator_t *cg);
void cg_end_block(code_generator_t *cg, bool emit_return);
void cg_exception_exit(code_generator_t *cg);
/* If the value, a bool, is true. */
void cg_exception_exit_on_bool(code_generator_t *cg, jit_value_t value);

/* Registers are ones of size to_size; the rest of them is undefined for less than 32 bits. */
void cg_extend(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, reg_size_t from_size,
      bool sign_extend);
void cg_copy(code_generator_t *cg, uint32_t to_reg, jit_value_t value);
void cg_add(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value, bool set_flags);
void cg_sub(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value, bool set_flags);
void cg_cmp(code_generator_t *cg, uint32_t reg, jit_value_t value);
/* 32 bits each */
void cg_mul(code_generator_t *cg, uint32_t to_reg_hi, uint32_t to_reg_lo, jit_value_t lhs, jit_value_t rhs,
      bool signed_multiply);
void cg_div(code_generator_t *cg, uint32_t to_reg_quotient, uint32_t to_reg_remainder, uint32_t num, uint32_t denom,
      bool signed_divide);
/* The amount is one of a register's size, and its other bits do not count unless they are said to be clear. */
typedef enum
{
   JIT_SHIFT_LEFT = 0,
   JIT_SHIFT_RIGHT,
   JIT_SHIFT_RIGHT_ARITHMETIC
} jit_shift_t;
void cg_shift(code_generator_t *cg, jit_shift_t op, uint32_t to_reg, uint32_t from_reg, jit_value_t amount,
      bool assume_amount_masked);
void cg_and(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value);
void cg_or(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value);
void cg_xor(code_generator_t *cg, uint32_t to_reg, uint32_t from_reg, jit_value_t value);
void cg_test(code_generator_t *cg, uint32_t reg, jit_value_t value);
void cg_not(code_generator_t *cg, uint32_t reg);
/* 1 if the condition is met, 0 otherwise, in 32 bits */
void cg_set_condition(code_generator_t *cg, uint32_t to_reg, jit_cond_t condition);

/* offset is one into cpu_state_t */
void cg_load_field(code_generator_t *cg, uint32_t to_reg, reg_size_t size, uint32_t offset);
void cg_store_field(code_generator_t *cg, uint32_t offset, jit_value_t value);
/* 32 bits */
void cg_add_to_field(code_generator_t *cg, uint32_t offset, uint32_t value);
/* What is loaded from memory is extended to 32 bits. */
void cg_load_global(code_generator_t *cg, uint32_t to_reg, reg_size_t size, bool sign_extend, const void *ptr);
void cg_store_global(code_generator_t *cg, void *ptr, jit_value_t value);

/* What the cache has is right after that. */
void cg_flush_interpreter_load_delay(code_generator_t *cg);
void cg_move_next_interpreter_load_delay(code_generator_t *cg);
void cg_cancel_interpreter_load_delay(code_generator_t *cg, cpu_reg_t reg);
void cg_check_and_update_icache(code_generator_t *cg);
/* Adds delayed_cycles_add too. */
void cg_stall_until_gte_complete(code_generator_t *cg);

#ifdef WITH_MMAP_FASTMEM
/* address is one in RAM. */
void cg_load_ram(code_generator_t *cg, uint32_t to_reg, reg_size_t size, bool sign_extend, uint32_t address);
#endif
/* Expect the access to be to RAM, or to the scratchpad, and call the core if not. The address and the result are in
 * registers. */
void cg_load_memory_fast(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address, reg_size_t size,
      bool sign_extend, jit_value_t *result, bool scratchpad);
void cg_store_memory_fast(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      reg_size_t size, jit_value_t value, bool scratchpad);
/* Call it. What was loaded is not extended. in_far_code if that is what is being written. */
void cg_load_memory_slow(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address, reg_size_t size,
      jit_value_t *result, bool in_far_code);
void cg_store_memory_slow(code_generator_t *cg, const cpu_block_instruction_t *cbi, jit_value_t address,
      reg_size_t size, jit_value_t value, bool in_far_code);
/* After the cache was isolated or RAM moved. */
void cg_update_fastmem_base(code_generator_t *cg);

/* To an address, which is not to be patched later unless it is within reach of a jump. */
void cg_jump(code_generator_t *cg, const uint8_t *address);
void cg_branch(code_generator_t *cg, jit_label_t *label);
/* By the flags, or if invert is set, unless they say so. */
void cg_branch_if(code_generator_t *cg, jit_cond_t condition, bool invert, jit_label_t *label);
/* Compares first. rhs does not matter to a condition of one value. */
void cg_compare_and_branch_if(code_generator_t *cg, jit_cond_t condition, bool invert, uint32_t lhs, jit_value_t rhs,
      jit_label_t *label);
/* one of the lower 32 */
void cg_branch_if_bit_clear(code_generator_t *cg, uint32_t reg, uint32_t bit, jit_label_t *label);
void cg_bind_label(code_generator_t *cg, jit_label_t *label);

/* The alignment padding, if any, that calls need is what restoring the stack takes. */
uint32_t cg_prepare_stack_for_call(code_generator_t *cg);
void cg_restore_stack_after_call(code_generator_t *cg, uint32_t adjust_size);
void cg_call_function(code_generator_t *cg, uintptr_t function);

/* position is how many were pushed before */
void cg_push_host_reg(code_generator_t *cg, uint32_t reg, uint32_t position);
void cg_push_host_reg_pair(code_generator_t *cg, uint32_t reg, uint32_t reg2, uint32_t position);
void cg_pop_host_reg(code_generator_t *cg, uint32_t reg, uint32_t position);
void cg_pop_host_reg_pair(code_generator_t *cg, uint32_t reg, uint32_t reg2, uint32_t position);

RETRO_END_DECLS

#endif

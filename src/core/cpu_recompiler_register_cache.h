#ifndef SWANSTATION_CORE_CPU_RECOMPILER_REGISTER_CACHE_H
#define SWANSTATION_CORE_CPU_RECOMPILER_REGISTER_CACHE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "cpu_recompiler_types.h"
#include "cpu_types.h"

struct code_generator;

/* A constant, or something in a register of the host. A value that is VALUE_SCRATCH owns its register
 * and has to be given to value_release() or to the cache; there must not be two copies of it in use.
 * Any other does not have to be. */
enum
{
   VALUE_VALID       = (1 << 0),
   VALUE_CONSTANT    = (1 << 1),
   VALUE_IN_HOST_REG = (1 << 2),
   VALUE_SCRATCH     = (1 << 3),
   VALUE_DIRTY       = (1 << 4) /* in the cache: the CPU's state does not have it yet */
};

typedef struct jit_value
{
   uint64_t   constant_value; /* the upper bits are clear if size is less */
   uint8_t    host_reg;
   reg_size_t size;
   uint8_t    flags;
} jit_value_t;

#define VALUE_IS_VALID(v)        (((v).flags & VALUE_VALID) != 0)
#define VALUE_IS_CONSTANT(v)     (((v).flags & VALUE_CONSTANT) != 0)
#define VALUE_IS_IN_HOST_REG(v)  (((v).flags & VALUE_IN_HOST_REG) != 0)
#define VALUE_IS_SCRATCH(v)      (((v).flags & VALUE_SCRATCH) != 0)
#define VALUE_IS_DIRTY(v)        (((v).flags & VALUE_DIRTY) != 0)
#define VALUE_IS(v, constant)    (VALUE_IS_CONSTANT(v) && (v).constant_value == (constant))

enum
{
   HOST_REG_USABLE                 = (1 << 1), /* can be allocated */
   HOST_REG_CALLER_SAVED           = (1 << 2), /* has to be saved around a call */
   HOST_REG_CALLEE_SAVED           = (1 << 3), /* has to be as it was when the code returns */
   HOST_REG_IN_USE                 = (1 << 4),
   HOST_REG_CALLEE_SAVED_ALLOCATED = (1 << 5), /* has been saved for that */
   HOST_REG_DISCARDED              = (1 << 6)  /* in use, but what is in it is not needed */
};

typedef struct register_state
{
   uint8_t     host_reg_state[HOST_REG_COUNT];
   uint8_t     callee_saved_order[HOST_REG_COUNT];
   uint32_t    callee_saved_order_count;

   jit_value_t guest_reg_state[CPU_REG_COUNT];
   /* those in host registers, the last used first */
   cpu_reg_t   guest_reg_order[HOST_REG_COUNT];
   uint32_t    guest_reg_order_count;

   /* A load arrives after the next instruction. CPU_REG_COUNT if there is none. */
   cpu_reg_t   load_delay_register;
   cpu_reg_t   next_load_delay_register;
   jit_value_t load_delay_value;
   jit_value_t next_load_delay_value;
} register_state_t;

#define REGISTER_STATE_STACK_SIZE 4

typedef struct register_cache
{
   register_state_t state;
   uint8_t          allocation_order[HOST_REG_COUNT];
   uint32_t         allocation_count;
   uint32_t         stack_count;
   register_state_t stack[REGISTER_STATE_STACK_SIZE];
} register_cache_t;

RETRO_BEGIN_DECLS

/* The upper bits of a constant are dropped if it is smaller. */
jit_value_t value_constant(uint64_t constant, reg_size_t size);
#define value_constant8(constant)  value_constant((uint8_t)(constant), REG_SIZE_8)
#define value_constant32(constant) value_constant((uint32_t)(constant), REG_SIZE_32)
#define value_constant_ptr(ptr)    value_constant((uintptr_t)(ptr), HOST_POINTER_SIZE)
/* Somebody else owns the register. */
jit_value_t value_host_reg(uint32_t reg, reg_size_t size);
jit_value_t value_none(void);
/* The low bits of it. */
jit_value_t value_view(jit_value_t value, reg_size_t size);
/* Constants are signed for instructions that extend them. */
int64_t value_signed_constant(jit_value_t value);
/* Gives the register back if it has one of its own. It is nothing after that. */
void value_release(struct code_generator *cg, jit_value_t *value);

void regcache_initialize(struct code_generator *cg, const uint8_t *allocation_order, uint32_t allocation_count,
      uint32_t caller_saved_mask, uint32_t callee_saved_mask);

bool regcache_is_in_use(const struct code_generator *cg, uint32_t reg);
/* Any register, throwing out what was used the longest time ago if there is none. */
uint32_t regcache_allocate(struct code_generator *cg);
/* That one, which nothing uses. */
void regcache_allocate_reg(struct code_generator *cg, uint32_t reg);
void regcache_free_reg(struct code_generator *cg, uint32_t reg);
/* Between these the register is not saved around calls. */
void regcache_discard_reg(struct code_generator *cg, uint32_t reg);
void regcache_undiscard_reg(struct code_generator *cg, uint32_t reg);
jit_value_t regcache_allocate_scratch(struct code_generator *cg, reg_size_t size);

/* The number of registers that it is. */
uint32_t regcache_push_caller_saved(struct code_generator *cg);
void regcache_pop_caller_saved(struct code_generator *cg);
/* The code goes on without them having been popped unless commit is set. */
void regcache_pop_callee_saved(struct code_generator *cg, bool commit);
/* Saves all of them, which is what blocks rely on. */
void regcache_reserve_callee_saved(struct code_generator *cg);
void regcache_assume_callee_saved(struct code_generator *cg);

/* Around code for a branch that does not come back. */
void regcache_push_state(struct code_generator *cg);
void regcache_pop_state(struct code_generator *cg);

/* What the register has, which the cache owns. The next instruction may move it. */
jit_value_t regcache_read(struct code_generator *cg, cpu_reg_t reg);
/* The same, but not as a constant. Register zero gives a scratch value. */
jit_value_t regcache_read_host(struct code_generator *cg, cpu_reg_t reg);
/* A copy for the caller. */
jit_value_t regcache_read_scratch(struct code_generator *cg, cpu_reg_t reg);
/* Takes the value. */
void regcache_write(struct code_generator *cg, cpu_reg_t reg, jit_value_t value);
/* The same after the next instruction. */
void regcache_write_delayed(struct code_generator *cg, cpu_reg_t reg, jit_value_t value);

/* At the end of an instruction. */
void regcache_update_load_delay(struct code_generator *cg);
/* The register was written by something else. */
void regcache_cancel_load_delay(struct code_generator *cg, cpu_reg_t reg);
/* Leaves the load to the interpreter, or the next block. */
void regcache_write_load_delay_to_cpu(struct code_generator *cg);
/* Writes what was loaded to the register in the CPU's state. */
void regcache_flush_load_delay(struct code_generator *cg, bool clear);

void regcache_flush(struct code_generator *cg, cpu_reg_t reg, bool invalidate, bool clear_dirty);
void regcache_flush_all(struct code_generator *cg, bool invalidate, bool clear_dirty);
/* Those that a call would have to save, which are not in the cache after that. */
void regcache_flush_caller_saved(struct code_generator *cg);
void regcache_invalidate(struct code_generator *cg, cpu_reg_t reg);
/* For code that does not always run and has written one of the registers that a load can go to. */
void regcache_reload_not_dirty(struct code_generator *cg);

RETRO_END_DECLS

#endif

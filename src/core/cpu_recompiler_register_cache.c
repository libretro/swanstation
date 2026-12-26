#include <string.h>

#include "cpu_core.h"
#include "cpu_recompiler_code_generator.h"
#include "cpu_recompiler_register_cache.h"

#define HOST_REG_IS(state, mask, value) (((state) & (mask)) == (value))
#define HOST_REG_IS_FREE(state) HOST_REG_IS(state, HOST_REG_USABLE | HOST_REG_IN_USE, HOST_REG_USABLE)
#define HOST_REG_IS_UNSAVED(state) \
   HOST_REG_IS(state, HOST_REG_CALLEE_SAVED | HOST_REG_CALLEE_SAVED_ALLOCATED, HOST_REG_CALLEE_SAVED)

jit_value_t value_none(void)
{
   jit_value_t value;
   value.constant_value = 0;
   value.host_reg       = 0;
   value.size           = REG_SIZE_8;
   value.flags          = 0;
   return value;
}

jit_value_t value_constant(uint64_t constant, reg_size_t size)
{
   jit_value_t value;
   value.constant_value = (size < REG_SIZE_64) ? (constant & ((((uint64_t)1) << (8u << size)) - 1u)) : constant;
   value.host_reg       = 0;
   value.size           = size;
   value.flags          = VALUE_VALID | VALUE_CONSTANT;
   return value;
}

jit_value_t value_host_reg(uint32_t reg, reg_size_t size)
{
   jit_value_t value;
   value.constant_value = 0;
   value.host_reg       = (uint8_t)reg;
   value.size           = size;
   value.flags          = VALUE_VALID | VALUE_IN_HOST_REG;
   return value;
}

jit_value_t value_view(jit_value_t value, reg_size_t size)
{
   if (VALUE_IS_CONSTANT(value))
      return value_constant(value.constant_value, size);
   return value_host_reg(value.host_reg, size);
}

int64_t value_signed_constant(jit_value_t value)
{
   switch (value.size)
   {
      case REG_SIZE_8:
         return (int8_t)value.constant_value;
      case REG_SIZE_16:
         return (int16_t)value.constant_value;
      case REG_SIZE_32:
         return (int32_t)value.constant_value;
      default:
         return (int64_t)value.constant_value;
   }
}

void value_release(code_generator_t *cg, jit_value_t *value)
{
   if (VALUE_IS_SCRATCH(*value))
      regcache_free_reg(cg, value->host_reg);
   *value = value_none();
}

void regcache_initialize(code_generator_t *cg, const uint8_t *allocation_order, uint32_t allocation_count,
      uint32_t caller_saved_mask, uint32_t callee_saved_mask)
{
   uint32_t i;
   register_state_t *state = &cg->regcache.state;

   memset(state, 0, sizeof(*state));
   state->load_delay_register      = CPU_REG_COUNT;
   state->next_load_delay_register = CPU_REG_COUNT;

   memcpy(cg->regcache.allocation_order, allocation_order, allocation_count);
   cg->regcache.allocation_count = allocation_count;
   cg->regcache.stack_count      = 0;

   for (i = 0; i < allocation_count; i++)
      state->host_reg_state[allocation_order[i]] = HOST_REG_USABLE;
   for (i = 0; i < HOST_REG_COUNT; i++)
   {
      if (caller_saved_mask & (1u << i))
         state->host_reg_state[i] |= HOST_REG_CALLER_SAVED;
      if (callee_saved_mask & (1u << i))
         state->host_reg_state[i] |= HOST_REG_CALLEE_SAVED;
   }
}

bool regcache_is_in_use(const code_generator_t *cg, uint32_t reg)
{
   return (cg->regcache.state.host_reg_state[reg] & HOST_REG_IN_USE) != 0;
}

static void regcache_save_callee_saved(code_generator_t *cg, uint32_t reg)
{
   register_state_t *state = &cg->regcache.state;
   state->callee_saved_order[state->callee_saved_order_count++] = (uint8_t)reg;
   state->host_reg_state[reg] |= HOST_REG_CALLEE_SAVED_ALLOCATED;
}

void regcache_allocate_reg(code_generator_t *cg, uint32_t reg)
{
   register_state_t *state = &cg->regcache.state;

   state->host_reg_state[reg] |= HOST_REG_IN_USE;
   if (HOST_REG_IS_UNSAVED(state->host_reg_state[reg]))
   {
      cg_push_host_reg(cg, reg, state->callee_saved_order_count);
      regcache_save_callee_saved(cg, reg);
   }
}

uint32_t regcache_allocate(code_generator_t *cg)
{
   const register_state_t *state = &cg->regcache.state;

   for (;;)
   {
      uint32_t i;
      for (i = 0; i < cg->regcache.allocation_count; i++)
      {
         const uint32_t reg = cg->regcache.allocation_order[i];
         if (HOST_REG_IS_FREE(state->host_reg_state[reg]))
         {
            regcache_allocate_reg(cg, reg);
            return reg;
         }
      }

      /* Everything belongs to somebody: the block cannot be compiled. */
      if (state->guest_reg_order_count == 0)
      {
         cg->failed = true;
         return cg->regcache.allocation_order[0];
      }

      regcache_flush(cg, state->guest_reg_order[state->guest_reg_order_count - 1], true, true);
   }
}

void regcache_free_reg(code_generator_t *cg, uint32_t reg)
{
   cg->regcache.state.host_reg_state[reg] &= (uint8_t)~HOST_REG_IN_USE;
}

void regcache_discard_reg(code_generator_t *cg, uint32_t reg)
{
   cg->regcache.state.host_reg_state[reg] |= HOST_REG_DISCARDED;
}

void regcache_undiscard_reg(code_generator_t *cg, uint32_t reg)
{
   cg->regcache.state.host_reg_state[reg] &= (uint8_t)~HOST_REG_DISCARDED;
}

jit_value_t regcache_allocate_scratch(code_generator_t *cg, reg_size_t size)
{
   jit_value_t value = value_host_reg(regcache_allocate(cg), size);
   value.flags |= VALUE_SCRATCH;
   return value;
}

static uint32_t regcache_list_caller_saved(const code_generator_t *cg, uint8_t *regs)
{
   uint32_t i;
   uint32_t count = 0;
   for (i = 0; i < HOST_REG_COUNT; i++)
   {
      if (HOST_REG_IS(cg->regcache.state.host_reg_state[i],
               HOST_REG_CALLER_SAVED | HOST_REG_IN_USE | HOST_REG_DISCARDED, HOST_REG_CALLER_SAVED | HOST_REG_IN_USE))
         regs[count++] = (uint8_t)i;
   }
   return count;
}

uint32_t regcache_push_caller_saved(code_generator_t *cg)
{
   uint8_t regs[HOST_REG_COUNT];
   uint32_t i;
   const uint32_t count = regcache_list_caller_saved(cg, regs);
   for (i = 0; i < count; i++)
      cg_push_host_reg(cg, regs[i], cg->regcache.state.callee_saved_order_count + i);
   return count;
}

/* Two at a time, from the last one on. */
static void regcache_pop(code_generator_t *cg, const uint8_t *regs, uint32_t count, uint32_t position)
{
   while (count > 1)
   {
      cg_pop_host_reg_pair(cg, regs[count - 2], regs[count - 1], position + count - 1);
      count -= 2;
   }
   if (count)
      cg_pop_host_reg(cg, regs[0], position);
}

void regcache_pop_caller_saved(code_generator_t *cg)
{
   uint8_t regs[HOST_REG_COUNT];
   const uint32_t count = regcache_list_caller_saved(cg, regs);
   regcache_pop(cg, regs, count, cg->regcache.state.callee_saved_order_count);
}

void regcache_pop_callee_saved(code_generator_t *cg, bool commit)
{
   register_state_t *state = &cg->regcache.state;
   regcache_pop(cg, state->callee_saved_order, state->callee_saved_order_count, 0);
   if (commit)
   {
      uint32_t i;
      for (i = 0; i < state->callee_saved_order_count; i++)
         state->host_reg_state[state->callee_saved_order[i]] &= (uint8_t)~HOST_REG_CALLEE_SAVED_ALLOCATED;
      state->callee_saved_order_count = 0;
   }
}

void regcache_reserve_callee_saved(code_generator_t *cg)
{
   uint32_t i;
   uint32_t first = HOST_REG_COUNT;
   register_state_t *state = &cg->regcache.state;

   for (i = 0; i < HOST_REG_COUNT; i++)
   {
      if (!HOST_REG_IS_UNSAVED(state->host_reg_state[i]))
         continue;
      if (first == HOST_REG_COUNT)
      {
         first = i;
         continue;
      }
      cg_push_host_reg_pair(cg, first, i, state->callee_saved_order_count);
      regcache_save_callee_saved(cg, first);
      regcache_save_callee_saved(cg, i);
      first = HOST_REG_COUNT;
   }
   if (first != HOST_REG_COUNT)
   {
      cg_push_host_reg(cg, first, state->callee_saved_order_count);
      regcache_save_callee_saved(cg, first);
   }
}

void regcache_assume_callee_saved(code_generator_t *cg)
{
   uint32_t i;
   register_state_t *state = &cg->regcache.state;
   for (i = 0; i < HOST_REG_COUNT; i++)
   {
      if (HOST_REG_IS_UNSAVED(state->host_reg_state[i]))
         state->host_reg_state[i] &= (uint8_t)~HOST_REG_CALLEE_SAVED;
   }
}

void regcache_push_state(code_generator_t *cg)
{
   if (cg->regcache.stack_count < REGISTER_STATE_STACK_SIZE)
      cg->regcache.stack[cg->regcache.stack_count] = cg->regcache.state;
   else
      cg->failed = true;
   cg->regcache.stack_count++;
}

void regcache_pop_state(code_generator_t *cg)
{
   cg->regcache.stack_count--;
   if (cg->regcache.stack_count < REGISTER_STATE_STACK_SIZE)
      cg->regcache.state = cg->regcache.stack[cg->regcache.stack_count];
}

/* Where it is among the registers in use, or their number. */
static uint32_t regcache_find_in_order(const register_state_t *state, cpu_reg_t reg)
{
   uint32_t i;
   for (i = 0; i < state->guest_reg_order_count; i++)
   {
      if (state->guest_reg_order[i] == reg)
         break;
   }
   return i;
}

/* It is the last one that was used. */
static void regcache_touch(code_generator_t *cg, cpu_reg_t reg)
{
   register_state_t *state = &cg->regcache.state;
   const uint32_t index = regcache_find_in_order(state, reg);
   if (index == state->guest_reg_order_count)
      state->guest_reg_order_count++;
   memmove(&state->guest_reg_order[1], &state->guest_reg_order[0], index * sizeof(state->guest_reg_order[0]));
   state->guest_reg_order[0] = reg;
}

static void regcache_remove_from_order(code_generator_t *cg, cpu_reg_t reg)
{
   register_state_t *state = &cg->regcache.state;
   const uint32_t index = regcache_find_in_order(state, reg);
   if (index == state->guest_reg_order_count)
      return;
   state->guest_reg_order_count--;
   memmove(&state->guest_reg_order[index], &state->guest_reg_order[index + 1],
         (state->guest_reg_order_count - index) * sizeof(state->guest_reg_order[0]));
}

static jit_value_t regcache_load(code_generator_t *cg, cpu_reg_t reg)
{
   jit_value_t *cache = &cg->regcache.state.guest_reg_state[reg];
   const uint32_t host_reg = regcache_allocate(cg);

   cg_load_field(cg, host_reg, REG_SIZE_32, CPU_STATE_GPR_OFFSET(reg));
   *cache = value_host_reg(host_reg, REG_SIZE_32);
   regcache_touch(cg, reg);
   return *cache;
}

jit_value_t regcache_read(code_generator_t *cg, cpu_reg_t reg)
{
   const jit_value_t *cache = &cg->regcache.state.guest_reg_state[reg];

   if (reg == CPU_REG_ZERO)
      return value_constant32(0);
   if (!VALUE_IS_VALID(*cache))
      return regcache_load(cg, reg);
   if (VALUE_IS_IN_HOST_REG(*cache))
      regcache_touch(cg, reg);
   return *cache;
}

jit_value_t regcache_read_host(code_generator_t *cg, cpu_reg_t reg)
{
   jit_value_t *cache = &cg->regcache.state.guest_reg_state[reg];

   if (reg == CPU_REG_ZERO)
   {
      jit_value_t value = regcache_allocate_scratch(cg, REG_SIZE_32);
      cg_copy(cg, value.host_reg, value_constant32(0));
      return value;
   }

   if (VALUE_IS_CONSTANT(*cache))
   {
      const uint32_t host_reg = regcache_allocate(cg);
      const uint8_t dirty = cache->flags & VALUE_DIRTY;
      cg_copy(cg, host_reg, *cache);
      *cache = value_host_reg(host_reg, REG_SIZE_32);
      cache->flags |= dirty;
      regcache_touch(cg, reg);
      return *cache;
   }

   return regcache_read(cg, reg);
}

jit_value_t regcache_read_scratch(code_generator_t *cg, cpu_reg_t reg)
{
   const jit_value_t value = regcache_allocate_scratch(cg, REG_SIZE_32);
   const jit_value_t *cache = &cg->regcache.state.guest_reg_state[reg];

   if (VALUE_IS_VALID(*cache))
      cg_copy(cg, value.host_reg, *cache);
   else
      cg_load_field(cg, value.host_reg, REG_SIZE_32, CPU_STATE_GPR_OFFSET(reg));
   return value;
}

void regcache_write(code_generator_t *cg, cpu_reg_t reg, jit_value_t value)
{
   jit_value_t *cache = &cg->regcache.state.guest_reg_state[reg];

   if (reg == CPU_REG_ZERO)
   {
      value_release(cg, &value);
      return;
   }

   regcache_cancel_load_delay(cg, reg);

   if (VALUE_IS_IN_HOST_REG(*cache) && VALUE_IS_IN_HOST_REG(value) && cache->host_reg == value.host_reg)
   {
      cache->flags |= VALUE_DIRTY;
      return;
   }

   regcache_invalidate(cg, reg);

   if (!VALUE_IS_CONSTANT(value))
   {
      if (!VALUE_IS_SCRATCH(value))
      {
         const uint32_t host_reg = regcache_allocate(cg);
         cg_copy(cg, host_reg, value);
         value = value_host_reg(host_reg, REG_SIZE_32);
      }
      value.flags &= (uint8_t)~VALUE_SCRATCH;
      regcache_touch(cg, reg);
   }

   *cache = value;
   cache->flags |= VALUE_DIRTY;
}

void regcache_write_delayed(code_generator_t *cg, cpu_reg_t reg, jit_value_t value)
{
   if (reg == CPU_REG_ZERO)
   {
      value_release(cg, &value);
      return;
   }

   /* Of two loads in a row only the second one arrives. */
   regcache_cancel_load_delay(cg, reg);
   cg_cancel_interpreter_load_delay(cg, reg);

   if (!VALUE_IS_SCRATCH(value))
   {
      const jit_value_t copy = regcache_allocate_scratch(cg, REG_SIZE_32);
      cg_copy(cg, copy.host_reg, value);
      value = copy;
   }

   cg->regcache.state.next_load_delay_register = reg;
   cg->regcache.state.next_load_delay_value    = value;
}

void regcache_cancel_load_delay(code_generator_t *cg, cpu_reg_t reg)
{
   register_state_t *state = &cg->regcache.state;
   if (state->load_delay_register == reg)
   {
      state->load_delay_register = CPU_REG_COUNT;
      value_release(cg, &state->load_delay_value);
   }
}

void regcache_update_load_delay(code_generator_t *cg)
{
   register_state_t *state = &cg->regcache.state;

   if (state->load_delay_register != CPU_REG_COUNT)
   {
      /* Writing the register cancels a load to it. */
      const cpu_reg_t reg = state->load_delay_register;
      state->load_delay_register = CPU_REG_COUNT;
      regcache_write(cg, reg, state->load_delay_value);
   }

   state->load_delay_register      = state->next_load_delay_register;
   state->load_delay_value         = state->next_load_delay_value;
   state->next_load_delay_register = CPU_REG_COUNT;
}

void regcache_write_load_delay_to_cpu(code_generator_t *cg)
{
   register_state_t *state = &cg->regcache.state;
   if (state->load_delay_register == CPU_REG_COUNT)
      return;

   cg_store_field(cg, offsetof(cpu_state_t, load_delay_reg), value_constant8(state->load_delay_register));
   cg_store_field(cg, offsetof(cpu_state_t, load_delay_value), state->load_delay_value);
   cg->load_delay_dirty = true;

   state->load_delay_register = CPU_REG_COUNT;
   value_release(cg, &state->load_delay_value);
}

void regcache_flush_load_delay(code_generator_t *cg, bool clear)
{
   register_state_t *state = &cg->regcache.state;
   if (state->load_delay_register == CPU_REG_COUNT)
      return;

   cg_store_field(cg, CPU_STATE_GPR_OFFSET(state->load_delay_register), state->load_delay_value);
   if (clear)
   {
      state->load_delay_register = CPU_REG_COUNT;
      value_release(cg, &state->load_delay_value);
   }
}

void regcache_flush(code_generator_t *cg, cpu_reg_t reg, bool invalidate, bool clear_dirty)
{
   jit_value_t *cache = &cg->regcache.state.guest_reg_state[reg];
   if (VALUE_IS_DIRTY(*cache))
   {
      cg_store_field(cg, CPU_STATE_GPR_OFFSET(reg), *cache);
      if (clear_dirty)
         cache->flags &= (uint8_t)~VALUE_DIRTY;
   }
   if (invalidate)
      regcache_invalidate(cg, reg);
}

void regcache_flush_all(code_generator_t *cg, bool invalidate, bool clear_dirty)
{
   uint32_t reg;
   for (reg = 0; reg < CPU_REG_COUNT; reg++)
      regcache_flush(cg, (cpu_reg_t)reg, invalidate, clear_dirty);
}

void regcache_flush_caller_saved(code_generator_t *cg)
{
   uint32_t reg;
   const register_state_t *state = &cg->regcache.state;
   for (reg = 0; reg < CPU_REG_COUNT; reg++)
   {
      const jit_value_t *cache = &state->guest_reg_state[reg];
      if (VALUE_IS_IN_HOST_REG(*cache) && (state->host_reg_state[cache->host_reg] & HOST_REG_CALLER_SAVED))
         regcache_flush(cg, (cpu_reg_t)reg, true, true);
   }
}

void regcache_invalidate(code_generator_t *cg, cpu_reg_t reg)
{
   jit_value_t *cache = &cg->regcache.state.guest_reg_state[reg];
   if (VALUE_IS_IN_HOST_REG(*cache))
   {
      regcache_free_reg(cg, cache->host_reg);
      regcache_remove_from_order(cg, reg);
   }
   *cache = value_none();
}

void regcache_reload_not_dirty(code_generator_t *cg)
{
   uint32_t reg;
   for (reg = CPU_REG_ZERO + 1; reg < CPU_REG_HI; reg++)
   {
      const jit_value_t *cache = &cg->regcache.state.guest_reg_state[reg];
      if (!VALUE_IS_VALID(*cache) || VALUE_IS_DIRTY(*cache))
         continue;
      if (VALUE_IS_IN_HOST_REG(*cache))
         cg_load_field(cg, cache->host_reg, REG_SIZE_32, CPU_STATE_GPR_OFFSET(reg));
      else
         regcache_invalidate(cg, (cpu_reg_t)reg);
   }
}

/* bitlayout: every register field declared as a bit-field has to sit at the
 * bits of its word that the hardware gives it, whatever order the compiler
 * allocates bit-fields in. Each field is set alone and read back alone. */

#include <stdio.h>
#include <string.h>

#include "../../src/core/cpu_core.h"
#include "../../src/core/timers.h"

static unsigned s_checks;
static unsigned s_failures;

static void report(const char *type, const char *field, unsigned long got, unsigned long want)
{
   s_failures++;
   printf("FAILED: %s.%s covers %08lX, expected %08lX\n", type, field, got, want);
}

/* A field of count bits starting at bit index of the union's bits member. */
#define CHECK(type, field, index, count) \
   do \
   { \
      type           v; \
      const unsigned long ones = (((unsigned long)1 << ((count) - 1)) << 1) - 1; \
      const unsigned long mask = ones << (index); \
      s_checks++; \
      memset(&v, 0, sizeof(v)); \
      v.field = ones; \
      if ((unsigned long)v.bits != mask) \
         report(#type, #field, (unsigned long)v.bits, mask); \
      else \
      { \
         v.bits = 0; \
         v.bits = ~v.bits; \
         v.field = 0; \
         if ((unsigned long)(v.bits ^ mask) != (unsigned long)(type##_ALL_BITS)) \
            report(#type, #field " (cleared)", (unsigned long)v.bits, ~mask); \
         memset(&v, 0, sizeof(v)); \
         v.bits |= (mask & ((unsigned long)1 << (index))); \
         if ((unsigned long)v.field != 1) \
            report(#type, #field " (read)", (unsigned long)v.field, 1); \
      } \
   } while (0)

#define gte_flags_t_ALL_BITS       0xFFFFFFFFul
#define gte_instruction_t_ALL_BITS 0xFFFFFFFFul
#define cpu_instruction_t_ALL_BITS   0xFFFFFFFFul
#define cpu_cop0_sr_t_ALL_BITS       0xFFFFFFFFul
#define cpu_cop0_cause_t_ALL_BITS    0xFFFFFFFFul
#define cpu_cop0_dcic_t_ALL_BITS     0xFFFFFFFFul
#define cpu_cache_control_t_ALL_BITS 0xFFFFFFFFul
#define timer_counter_mode_t_ALL_BITS 0xFFFFFFFFul

int main(void)
{
   CHECK(gte_flags_t, error, 31, 1);
   CHECK(gte_flags_t, mac1_overflow, 30, 1);
   CHECK(gte_flags_t, mac2_overflow, 29, 1);
   CHECK(gte_flags_t, mac3_overflow, 28, 1);
   CHECK(gte_flags_t, mac1_underflow, 27, 1);
   CHECK(gte_flags_t, mac2_underflow, 26, 1);
   CHECK(gte_flags_t, mac3_underflow, 25, 1);
   CHECK(gte_flags_t, ir1_saturated, 24, 1);
   CHECK(gte_flags_t, ir2_saturated, 23, 1);
   CHECK(gte_flags_t, ir3_saturated, 22, 1);
   CHECK(gte_flags_t, color_r_saturated, 21, 1);
   CHECK(gte_flags_t, color_g_saturated, 20, 1);
   CHECK(gte_flags_t, color_b_saturated, 19, 1);
   CHECK(gte_flags_t, sz1_otz_saturated, 18, 1);
   CHECK(gte_flags_t, divide_overflow, 17, 1);
   CHECK(gte_flags_t, mac0_overflow, 16, 1);
   CHECK(gte_flags_t, mac0_underflow, 15, 1);
   CHECK(gte_flags_t, sx2_saturated, 14, 1);
   CHECK(gte_flags_t, sy2_saturated, 13, 1);
   CHECK(gte_flags_t, ir0_saturated, 12, 1);

   CHECK(gte_instruction_t, fake_command, 20, 5);
   CHECK(gte_instruction_t, sf, 19, 1);
   CHECK(gte_instruction_t, mvmva_multiply_matrix, 17, 2);
   CHECK(gte_instruction_t, mvmva_multiply_vector, 15, 2);
   CHECK(gte_instruction_t, mvmva_translation_vector, 13, 2);
   CHECK(gte_instruction_t, lm, 10, 1);
   CHECK(gte_instruction_t, command, 0, 6);

   CHECK(cpu_instruction_t, op, 26, 6);

   CHECK(cpu_instruction_t, i.rs, 21, 5);
   CHECK(cpu_instruction_t, i.rt, 16, 5);
   CHECK(cpu_instruction_t, i.imm, 0, 16);

   CHECK(cpu_instruction_t, j.target, 0, 26);

   CHECK(cpu_instruction_t, r.rs, 21, 5);
   CHECK(cpu_instruction_t, r.rt, 16, 5);
   CHECK(cpu_instruction_t, r.rd, 11, 5);
   CHECK(cpu_instruction_t, r.shamt, 6, 5);
   CHECK(cpu_instruction_t, r.funct, 0, 6);

   CHECK(cpu_instruction_t, cop.cop_n, 26, 2);
   CHECK(cpu_instruction_t, cop.imm16, 0, 16);

   CHECK(cpu_instruction_t, cop.imm25, 0, 25);

   CHECK(cpu_cop0_sr_t, IEc, 0, 1);
   CHECK(cpu_cop0_sr_t, KUc, 1, 1);
   CHECK(cpu_cop0_sr_t, IEp, 2, 1);
   CHECK(cpu_cop0_sr_t, KUp, 3, 1);
   CHECK(cpu_cop0_sr_t, IEo, 4, 1);
   CHECK(cpu_cop0_sr_t, KUo, 5, 1);
   CHECK(cpu_cop0_sr_t, Im, 8, 8);
   CHECK(cpu_cop0_sr_t, Isc, 16, 1);
   CHECK(cpu_cop0_sr_t, Swc, 17, 1);
   CHECK(cpu_cop0_sr_t, PZ, 18, 1);
   CHECK(cpu_cop0_sr_t, CM, 19, 1);
   CHECK(cpu_cop0_sr_t, PE, 20, 1);
   CHECK(cpu_cop0_sr_t, TS, 21, 1);
   CHECK(cpu_cop0_sr_t, BEV, 22, 1);
   CHECK(cpu_cop0_sr_t, RE, 25, 1);
   CHECK(cpu_cop0_sr_t, CU0, 28, 1);
   CHECK(cpu_cop0_sr_t, CE1, 29, 1);
   CHECK(cpu_cop0_sr_t, CE2, 30, 1);
   CHECK(cpu_cop0_sr_t, CE3, 31, 1);

   CHECK(cpu_cop0_sr_t, mode_bits, 0, 6);
   CHECK(cpu_cop0_sr_t, coprocessor_enable_mask, 28, 2);

   CHECK(cpu_cop0_cause_t, Excode, 2, 5);
   CHECK(cpu_cop0_cause_t, Ip, 8, 8);
   CHECK(cpu_cop0_cause_t, CE, 28, 2);
   CHECK(cpu_cop0_cause_t, BT, 30, 1);
   CHECK(cpu_cop0_cause_t, BD, 31, 1);

   CHECK(cpu_cop0_dcic_t, status_any_break, 0, 1);
   CHECK(cpu_cop0_dcic_t, status_bpc_code_break, 1, 1);
   CHECK(cpu_cop0_dcic_t, status_bda_data_break, 2, 1);
   CHECK(cpu_cop0_dcic_t, status_bda_data_read_break, 3, 1);
   CHECK(cpu_cop0_dcic_t, status_bda_data_write_break, 4, 1);
   CHECK(cpu_cop0_dcic_t, status_any_jump_break, 5, 1);
   CHECK(cpu_cop0_dcic_t, jump_redirection, 12, 2);
   CHECK(cpu_cop0_dcic_t, super_master_enable_1, 23, 1);
   CHECK(cpu_cop0_dcic_t, execution_breakpoint_enable, 24, 1);
   CHECK(cpu_cop0_dcic_t, data_access_breakpoint, 25, 1);
   CHECK(cpu_cop0_dcic_t, break_on_data_read, 26, 1);
   CHECK(cpu_cop0_dcic_t, break_on_data_write, 27, 1);
   CHECK(cpu_cop0_dcic_t, break_on_any_jump, 28, 1);
   CHECK(cpu_cop0_dcic_t, master_enable_any_jump, 29, 1);
   CHECK(cpu_cop0_dcic_t, master_enable_break, 30, 1);
   CHECK(cpu_cop0_dcic_t, super_master_enable_2, 31, 1);

   CHECK(cpu_cache_control_t, lock_mode, 0, 1);
   CHECK(cpu_cache_control_t, invalidate_mode, 1, 1);
   CHECK(cpu_cache_control_t, tag_test_mode, 2, 1);
   CHECK(cpu_cache_control_t, dcache_scratchpad, 3, 1);
   CHECK(cpu_cache_control_t, dcache_enable, 7, 1);
   CHECK(cpu_cache_control_t, icache_fill_size, 8, 2);
   CHECK(cpu_cache_control_t, icache_enable, 11, 1);

   CHECK(timer_counter_mode_t, sync_enable, 0, 1);
   CHECK(timer_counter_mode_t, sync_mode, 1, 2);
   CHECK(timer_counter_mode_t, reset_at_target, 3, 1);
   CHECK(timer_counter_mode_t, irq_at_target, 4, 1);
   CHECK(timer_counter_mode_t, irq_on_overflow, 5, 1);
   CHECK(timer_counter_mode_t, irq_repeat, 6, 1);
   CHECK(timer_counter_mode_t, irq_pulse_n, 7, 1);
   CHECK(timer_counter_mode_t, clock_source, 8, 2);
   CHECK(timer_counter_mode_t, interrupt_request_n, 10, 1);
   CHECK(timer_counter_mode_t, reached_target, 11, 1);
   CHECK(timer_counter_mode_t, reached_overflow, 12, 1);

   /* The registers are addressed as words and by name. */
   s_checks++;
   if (sizeof(gte_flags_t) != 4 || sizeof(gte_instruction_t) != 4 || sizeof(gte_regs_t) != GTE_NUM_REGS * 4
         || sizeof(cpu_instruction_t) != 4 || sizeof(cpu_cop0_sr_t) != 4 || sizeof(cpu_cop0_cause_t) != 4
         || sizeof(cpu_cop0_dcic_t) != 4 || sizeof(cpu_cache_control_t) != 4
         || sizeof(cpu_registers_t) != CPU_REG_COUNT * 4 || sizeof(cpu_cop0_registers_t) != 11 * 4)
   {
      s_failures++;
      printf("FAILED: a register is not the size of its words\n");
   }

   /* Generated code and save states count on where these are. */
   s_checks++;
   if (offsetof(cpu_state_t, downcount) != 0 || offsetof(cpu_state_t, pending_ticks) != 4
         || offsetof(cpu_state_t, regs) != 12 || offsetof(cpu_state_t, cop0_regs) != 12 + CPU_REG_COUNT * 4)
   {
      s_failures++;
      printf("FAILED: the CPU state does not start with its tick counters and registers\n");
   }

   if (s_failures)
   {
      printf("bitlayout: %u of %u checks failed\n", s_failures, s_checks);
      return 1;
   }
   printf("bitlayout: all %u checks passed\n", s_checks);
   return 0;
}

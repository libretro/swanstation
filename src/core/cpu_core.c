#include "cpu_core.h"

#include <string.h>

#include "bus.h"
#include "common/force_inline.h"
#include "cpu_code_cache.h"
#include "gte.h"
#include "pgxp.h"
#include "settings.h"
#include "timing_event.h"

#define RESET_VECTOR 0xBFC00000u

/* Vectors of exceptions and of the breakpoints in coprocessor 0 */
#define EXCEPTION_VECTOR()  ((g_state.cop0_regs.sr.BEV ? 0xBFC00100u : 0x80000000u) | 0x80u)
#define BREAKPOINT_VECTOR() ((g_state.cop0_regs.sr.BEV ? 0xBFC00100u : 0x80000000u) | 0x40u)

/* For an exception of the instruction being executed */
#define CURRENT_CAUSE(excode) \
   CPU_COP0_CAUSE_FOR_EXCEPTION(excode, g_state.current_instruction_in_branch_delay_slot, \
         g_state.current_instruction_was_branch_taken, g_state.current_instruction.cop.cop_n)

#define REG(index) g_state.regs.r[index]

#define ADD_OVERFLOWS(a, b, sum)         ((((sum) ^ (a)) & ((sum) ^ (b))) & 0x80000000u)
#define SUB_OVERFLOWS(a, b, difference)  ((((difference) ^ (a)) & ((a) ^ (b))) & 0x80000000u)

cpu_state_t g_state;
bool        g_using_interpreter = false;

/*
 * Setup
 */

void cpu_update_fastmem_base(void)
{
   g_state.fastmem_base = bus_fastmem_base(g_state.cop0_regs.sr.Isc);
}

/* Only the interpreter looks for the breakpoints of coprocessor 0. */
static bool needs_debug_dispatcher(void)
{
   return CPU_COP0_DCIC_EXECUTION_BREAKPOINTS_ENABLED(g_state.cop0_regs.dcic);
}

/* Loads that are still delayed are done; the instruction at npc is the next one. */
FORCE_INLINE void flush_pipeline(void)
{
   g_state.next_load_delay_reg = CPU_REG_COUNT;
   if (g_state.load_delay_reg != CPU_REG_COUNT)
   {
      REG(g_state.load_delay_reg) = g_state.load_delay_value;
      g_state.load_delay_reg      = CPU_REG_COUNT;
   }

   g_state.branch_was_taken                         = false;
   g_state.next_instruction_is_branch_delay_slot    = false;
   g_state.current_instruction_pc                   = g_state.regs.pc;

   cpu_fetch_instruction();

   g_state.current_instruction.bits                 = g_state.next_instruction.bits;
   g_state.current_instruction_in_branch_delay_slot = false;
   g_state.current_instruction_was_branch_taken     = false;
}

void cpu_initialize(void)
{
   g_state.cop0_regs.PRID       = 2;
   g_state.cop0_regs.dcic.bits  = 0;
   g_state.use_debug_dispatcher = false;

   cpu_update_fastmem_base();
   gte_initialize();
}

void cpu_reset(void)
{
   const uint32_t prid = g_state.cop0_regs.PRID;

   g_state.pending_ticks = 0;
   g_state.downcount     = 0;

   memset(&g_state.regs, 0, sizeof(g_state.regs));
   memset(&g_state.cop0_regs, 0, sizeof(g_state.cop0_regs));
   g_state.cop0_regs.PRID       = prid;
   g_state.use_debug_dispatcher = false;

   /* Flushing the pipeline would do them. */
   g_state.load_delay_reg      = CPU_REG_COUNT;
   g_state.next_load_delay_reg = CPU_REG_COUNT;

   cpu_clear_icache();
   cpu_update_fastmem_base();
   gte_reset();

   g_state.regs.npc = RESET_VECTOR;
   flush_pipeline();
}

bool cpu_do_state(state_wrapper_t *sw)
{
   STATE_DO(sw, g_state.pending_ticks);
   STATE_DO(sw, g_state.downcount);
   STATE_DO(sw, g_state.regs.r);
   STATE_DO(sw, g_state.cop0_regs.BPC);
   STATE_DO(sw, g_state.cop0_regs.BDA);
   STATE_DO(sw, g_state.cop0_regs.TAR);
   STATE_DO(sw, g_state.cop0_regs.BadVaddr);
   STATE_DO(sw, g_state.cop0_regs.BDAM);
   STATE_DO(sw, g_state.cop0_regs.BPCM);
   STATE_DO(sw, g_state.cop0_regs.EPC);
   STATE_DO(sw, g_state.cop0_regs.PRID);
   STATE_DO(sw, g_state.cop0_regs.sr.bits);
   STATE_DO(sw, g_state.cop0_regs.cause.bits);
   STATE_DO(sw, g_state.cop0_regs.dcic.bits);
   STATE_DO(sw, g_state.next_instruction.bits);
   STATE_DO(sw, g_state.current_instruction.bits);
   STATE_DO(sw, g_state.current_instruction_pc);
   state_do_bool(sw, &g_state.current_instruction_in_branch_delay_slot);
   state_do_bool(sw, &g_state.current_instruction_was_branch_taken);
   state_do_bool(sw, &g_state.next_instruction_is_branch_delay_slot);
   state_do_bool(sw, &g_state.branch_was_taken);
   state_do_bool(sw, &g_state.exception_raised);
   state_do_bool(sw, &g_state.interrupt_delay);
   STATE_DO(sw, g_state.load_delay_reg);
   STATE_DO(sw, g_state.load_delay_value);
   STATE_DO(sw, g_state.next_load_delay_reg);
   STATE_DO(sw, g_state.next_load_delay_value);
   STATE_DO(sw, g_state.cache_control.bits);
   STATE_DO(sw, g_state.dcache);

   if (!gte_do_state(sw))
      return false;

   if (sw->version < 48)
      cpu_clear_icache();
   else
   {
      STATE_DO(sw, g_state.icache_tags);
      STATE_DO(sw, g_state.icache_data);
   }

   if (sw->reading)
   {
      /* Execution never leaves the PC unaligned (a jump there raises an address error first); the recompiler's block
       * lookup relies on it. Pending ticks are consumed at every event, so they never go negative or reach a second
       * of cycles; the run loop would otherwise spin to catch up. */
      if (g_state.load_delay_reg > CPU_REG_COUNT || g_state.next_load_delay_reg > CPU_REG_COUNT
            || (g_state.regs.pc & 3u) != 0 || (g_state.regs.npc & 3u) != 0 || g_state.pending_ticks < 0
            || g_state.pending_ticks > PSX_MASTER_CLOCK)
         return false;

      cpu_update_fastmem_base();
      g_state.gte_completion_tick  = 0;
      g_state.use_debug_dispatcher = needs_debug_dispatcher();
   }

   return !sw->error;
}

/*
 * Exceptions
 */

static void raise_exception(uint32_t cause, uint32_t epc, uint32_t vector)
{
   g_state.cop0_regs.EPC        = epc;
   g_state.cop0_regs.cause.bits = (g_state.cop0_regs.cause.bits & ~CPU_COP0_CAUSE_EXCEPTION_WRITE_MASK)
         | (cause & CPU_COP0_CAUSE_EXCEPTION_WRITE_MASK);

   if (g_state.cop0_regs.cause.BD)
   {
      /* Execution goes on from the branch. TAR is the address being fetched, or the next instruction without it. */
      g_state.cop0_regs.EPC -= 4;
      g_state.cop0_regs.TAR  = g_state.regs.pc;
   }

   /* The mode and interrupt enable move over by one; the kernel starts without interrupts. */
   g_state.cop0_regs.sr.mode_bits <<= 2;

   /* What was fetched is not executed. */
   g_state.regs.npc         = vector;
   g_state.exception_raised = true;
   flush_pipeline();
}

void cpu_raise_exception_at(uint32_t cause, uint32_t epc)
{
   raise_exception(cause, epc, EXCEPTION_VECTOR());
}

void cpu_raise_exception(uint32_t excode)
{
   raise_exception(CURRENT_CAUSE(excode), g_state.current_instruction_pc, EXCEPTION_VECTOR());
}

void cpu_set_external_interrupt(uint8_t bit)
{
   g_state.cop0_regs.cause.Ip |= (uint8_t)(1u << bit);

   if (g_settings.cpu_execution_mode == CPU_EXECUTION_MODE_INTERPRETER)
      g_state.interrupt_delay = true;
   else
   {
      g_state.interrupt_delay = false;
      CPU_CHECK_FOR_PENDING_INTERRUPT();
   }
}

void cpu_dispatch_interrupt(void)
{
   /* A GTE command goes before the interrupt. Otherwise polygons come out sorted wrong, and flicker. */
   cpu_safe_read_instruction(g_state.regs.pc, &g_state.next_instruction.bits);
   if (g_state.next_instruction.op == CPU_OP_COP2 && !CPU_INSTRUCTION_IS_COP_COMMON(g_state.next_instruction))
   {
      CPU_STALL_UNTIL_GTE_COMPLETE();
      gte_execute_instruction(g_state.next_instruction.bits);
   }

   /* It is raised before the instruction starts. */
   cpu_raise_exception_at(CPU_COP0_CAUSE_FOR_EXCEPTION(CPU_EXCEPTION_INT,
            g_state.next_instruction_is_branch_delay_slot, g_state.branch_was_taken,
            g_state.next_instruction.cop.cop_n), g_state.regs.pc);
}

/*
 * Breakpoints of coprocessor 0
 */

void cpu_update_debug_dispatcher(void)
{
   const bool needed = needs_debug_dispatcher();

   if (needed == g_state.use_debug_dispatcher)
      return;

   /* Leave the loop there is now, for the frame to go on in the other. */
   g_state.use_debug_dispatcher = needed;
   g_state.downcount            = 0;
   g_state.frame_done           = true;
}

/* Like an exception of the BREAK instruction, but with a vector of its own. */
static void raise_breakpoint(void)
{
   g_state.cop0_regs.dcic.status_any_break = 1;
   raise_exception(CURRENT_CAUSE(CPU_EXCEPTION_BP), g_state.current_instruction_pc, BREAKPOINT_VECTOR());
}

FORCE_INLINE void check_execution_breakpoint(void)
{
   if (!CPU_COP0_DCIC_EXECUTION_BREAKPOINTS_ENABLED(g_state.cop0_regs.dcic) || g_state.cop0_regs.BPCM == 0
         || ((g_state.current_instruction_pc ^ g_state.cop0_regs.BPC) & g_state.cop0_regs.BPCM) != 0)
      return;

   g_state.cop0_regs.dcic.status_bpc_code_break = 1;
   raise_breakpoint();
}

static void check_data_breakpoint(VirtualMemoryAddress address, bool write)
{
   if (!(write ? CPU_COP0_DCIC_DATA_WRITE_BREAKPOINTS_ENABLED(g_state.cop0_regs.dcic)
               : CPU_COP0_DCIC_DATA_READ_BREAKPOINTS_ENABLED(g_state.cop0_regs.dcic))
         || g_state.cop0_regs.BDAM == 0
         || ((address ^ g_state.cop0_regs.BDA) & g_state.cop0_regs.BDAM) != 0)
      return;

   g_state.cop0_regs.dcic.status_bda_data_break = 1;
   if (write)
      g_state.cop0_regs.dcic.status_bda_data_write_break = 1;
   else
      g_state.cop0_regs.dcic.status_bda_data_read_break = 1;
   raise_breakpoint();
}

/*
 * What the instructions are made of
 */

FORCE_INLINE void update_load_delay(void)
{
   if (g_state.load_delay_reg != CPU_REG_COUNT)
      REG(g_state.load_delay_reg) = g_state.load_delay_value;

   g_state.load_delay_reg      = g_state.next_load_delay_reg;
   g_state.load_delay_value    = g_state.next_load_delay_value;
   g_state.next_load_delay_reg = CPU_REG_COUNT;
}

/* A write takes the place of a load that is still delayed. */
FORCE_INLINE void write_reg(uint32_t rd, uint32_t value)
{
   REG(rd)                = value;
   g_state.load_delay_reg = (rd == g_state.load_delay_reg) ? CPU_REG_COUNT : g_state.load_delay_reg;
   /* cheaper than to look whether rd is zero */
   g_state.regs.zero      = 0;
}

/* Of two delayed loads in a row to one register, the first is lost. */
FORCE_INLINE void write_reg_delayed(uint32_t rd, uint32_t value)
{
   if (rd == CPU_REG_ZERO)
      return;

   if (g_state.load_delay_reg == rd)
      g_state.load_delay_reg = CPU_REG_COUNT;
   g_state.next_load_delay_reg   = (cpu_reg_t)rd;
   g_state.next_load_delay_value = value;
}

FORCE_INLINE void branch_to(uint32_t target)
{
   if (target & 3u)
   {
      /* The exception is one of fetching from there, not of the branch. */
      g_state.cop0_regs.BadVaddr = target;
      cpu_raise_exception_at(CPU_COP0_CAUSE_FOR_EXCEPTION(CPU_EXCEPTION_ADEL, false, false, 0), target);
      return;
   }

   g_state.regs.npc         = target;
   g_state.branch_was_taken = true;
}

/* The next instruction is in the delay slot whether or not the branch is taken. */
FORCE_INLINE void branch_if(bool condition, uint32_t offset)
{
   g_state.next_instruction_is_branch_delay_slot = true;
   if (condition)
   {
      /* pc and the offset are both aligned */
      g_state.regs.npc         = g_state.regs.pc + (offset << 2);
      g_state.branch_was_taken = true;
   }
}

static uint32_t read_cop0_reg(uint32_t reg)
{
   switch (reg)
   {
      case CPU_COP0_REG_BPC:
         return g_state.cop0_regs.BPC;
      case CPU_COP0_REG_BPCM:
         return g_state.cop0_regs.BPCM;
      case CPU_COP0_REG_BDA:
         return g_state.cop0_regs.BDA;
      case CPU_COP0_REG_BDAM:
         return g_state.cop0_regs.BDAM;
      case CPU_COP0_REG_DCIC:
         return g_state.cop0_regs.dcic.bits;
      case CPU_COP0_REG_JUMPDEST:
         return g_state.cop0_regs.TAR;
      case CPU_COP0_REG_BADVADDR:
         return g_state.cop0_regs.BadVaddr;
      case CPU_COP0_REG_SR:
         return g_state.cop0_regs.sr.bits;
      case CPU_COP0_REG_CAUSE:
         return g_state.cop0_regs.cause.bits;
      case CPU_COP0_REG_EPC:
         return g_state.cop0_regs.EPC;
      case CPU_COP0_REG_PRID:
         return g_state.cop0_regs.PRID;
      default:
         return 0;
   }
}

#define REPLACE_BITS(dest, value, mask) ((dest) = ((dest) & ~(mask)) | ((value) & (mask)))

static void write_cop0_reg(uint32_t reg, uint32_t value)
{
   switch (reg)
   {
      case CPU_COP0_REG_BPC:
         g_state.cop0_regs.BPC = value;
         break;
      case CPU_COP0_REG_BPCM:
         g_state.cop0_regs.BPCM = value;
         break;
      case CPU_COP0_REG_BDA:
         g_state.cop0_regs.BDA = value;
         break;
      case CPU_COP0_REG_BDAM:
         g_state.cop0_regs.BDAM = value;
         break;
      case CPU_COP0_REG_DCIC:
         REPLACE_BITS(g_state.cop0_regs.dcic.bits, value, CPU_COP0_DCIC_WRITE_MASK);
         cpu_update_debug_dispatcher();
         break;
      case CPU_COP0_REG_SR:
         REPLACE_BITS(g_state.cop0_regs.sr.bits, value, CPU_COP0_SR_WRITE_MASK);
         cpu_update_fastmem_base();
         CPU_CHECK_FOR_PENDING_INTERRUPT();
         break;
      case CPU_COP0_REG_CAUSE:
         REPLACE_BITS(g_state.cop0_regs.cause.bits, value, CPU_COP0_CAUSE_WRITE_MASK);
         CPU_CHECK_FOR_PENDING_INTERRUPT();
         break;
      default:
         break;
   }
}

/*
 * The interpreter. pgxp_mode and debug are constants, so that what they turn off costs nothing.
 */

FORCE_INLINE void add(const cpu_instruction_t inst, uint32_t dest, uint32_t src, uint32_t a, uint32_t b,
      const bool immediate, const bool check_overflow, const PGXPMode pgxp_mode)
{
   const uint32_t sum = a + b;

   if (check_overflow && ADD_OVERFLOWS(a, b, sum))
   {
      cpu_raise_exception(CPU_EXCEPTION_OV);
      return;
   }

   if (pgxp_mode >= PGXP_MODE_CPU)
   {
      if (immediate)
         pgxp_cpu_addi(inst.bits, a);
      else
         pgxp_cpu_add(inst.bits, a, b);
   }
   else if (pgxp_mode >= PGXP_MODE_MEMORY && b == 0)
   {
      /* This is how registers are copied. */
      pgxp_cpu_move((dest << 8) | src, a);
   }

   write_reg(dest, sum);
}

FORCE_INLINE void execute_funct(const cpu_instruction_t inst, const PGXPMode pgxp_mode)
{
   /* What the registers hold now, even if one of them is written. */
   const uint32_t rs = REG(inst.r.rs);
   const uint32_t rt = REG(inst.r.rt);

/* The result is computed and PGXP told before rd is written. */
#define WRITE_RD(result, pgxp_call) \
   do \
   { \
      const uint32_t new_value = (result); \
      if (pgxp_mode >= PGXP_MODE_CPU) \
         pgxp_call; \
      write_reg(inst.r.rd, new_value); \
   } while (0)

   switch (inst.r.funct)
   {
      case CPU_FUNCT_SLL:
         WRITE_RD(rt << inst.r.shamt, pgxp_cpu_sll(inst.bits, rt));
         break;

      case CPU_FUNCT_SRL:
         WRITE_RD(rt >> inst.r.shamt, pgxp_cpu_srl(inst.bits, rt));
         break;

      case CPU_FUNCT_SRA:
         WRITE_RD((uint32_t)((int32_t)rt >> inst.r.shamt), pgxp_cpu_sra(inst.bits, rt));
         break;

      case CPU_FUNCT_SLLV:
         WRITE_RD(rt << (rs & 0x1Fu), pgxp_cpu_sllv(inst.bits, rt, rs));
         break;

      case CPU_FUNCT_SRLV:
         WRITE_RD(rt >> (rs & 0x1Fu), pgxp_cpu_srlv(inst.bits, rt, rs));
         break;

      case CPU_FUNCT_SRAV:
         WRITE_RD((uint32_t)((int32_t)rt >> (rs & 0x1Fu)), pgxp_cpu_srav(inst.bits, rt, rs));
         break;

      case CPU_FUNCT_AND:
         WRITE_RD(rs & rt, pgxp_cpu_and(inst.bits, rs, rt));
         break;

      case CPU_FUNCT_OR:
         WRITE_RD(rs | rt, pgxp_cpu_or(inst.bits, rs, rt));
         break;

      case CPU_FUNCT_XOR:
         WRITE_RD(rs ^ rt, pgxp_cpu_xor(inst.bits, rs, rt));
         break;

      case CPU_FUNCT_NOR:
         WRITE_RD(~(rs | rt), pgxp_cpu_nor(inst.bits, rs, rt));
         break;

      case CPU_FUNCT_ADD:
         add(inst, inst.r.rd, inst.r.rs, rs, rt, false, true, pgxp_mode);
         break;

      case CPU_FUNCT_ADDU:
         add(inst, inst.r.rd, inst.r.rs, rs, rt, false, false, pgxp_mode);
         break;

      case CPU_FUNCT_SUB:
         if (SUB_OVERFLOWS(rs, rt, rs - rt))
         {
            cpu_raise_exception(CPU_EXCEPTION_OV);
            return;
         }
         WRITE_RD(rs - rt, pgxp_cpu_sub(inst.bits, rs, rt));
         break;

      case CPU_FUNCT_SUBU:
         WRITE_RD(rs - rt, pgxp_cpu_sub(inst.bits, rs, rt));
         break;

      case CPU_FUNCT_SLT:
         WRITE_RD((uint32_t)((int32_t)rs < (int32_t)rt), pgxp_cpu_slt(inst.bits, rs, rt));
         break;

      case CPU_FUNCT_SLTU:
         WRITE_RD((uint32_t)(rs < rt), pgxp_cpu_sltu(inst.bits, rs, rt));
         break;

      case CPU_FUNCT_MFHI:
         WRITE_RD(g_state.regs.hi, pgxp_cpu_mfhi(inst.bits, new_value));
         break;

      case CPU_FUNCT_MFLO:
         WRITE_RD(g_state.regs.lo, pgxp_cpu_mflo(inst.bits, new_value));
         break;

      case CPU_FUNCT_MTHI:
         if (pgxp_mode >= PGXP_MODE_CPU)
            pgxp_cpu_mthi(inst.bits, rs);
         g_state.regs.hi = rs;
         break;

      case CPU_FUNCT_MTLO:
         if (pgxp_mode >= PGXP_MODE_CPU)
            pgxp_cpu_mtlo(inst.bits, rs);
         g_state.regs.lo = rs;
         break;

      case CPU_FUNCT_MULT:
      {
         const uint64_t result = (uint64_t)((int64_t)(int32_t)rs * (int64_t)(int32_t)rt);

         if (pgxp_mode >= PGXP_MODE_CPU)
            pgxp_cpu_mult(inst.bits, rs, rt);
         g_state.regs.hi = (uint32_t)(result >> 32);
         g_state.regs.lo = (uint32_t)result;
         break;
      }

      case CPU_FUNCT_MULTU:
      {
         const uint64_t result = (uint64_t)rs * (uint64_t)rt;

         if (pgxp_mode >= PGXP_MODE_CPU)
            pgxp_cpu_multu(inst.bits, rs, rt);
         g_state.regs.hi = (uint32_t)(result >> 32);
         g_state.regs.lo = (uint32_t)result;
         break;
      }

      case CPU_FUNCT_DIV:
         if (pgxp_mode >= PGXP_MODE_CPU)
            pgxp_cpu_div(inst.bits, rs, rt);

         if (rt == 0)
         {
            g_state.regs.lo = ((int32_t)rs >= 0) ? 0xFFFFFFFFu : 1u;
            g_state.regs.hi = rs;
         }
         else if (rs == 0x80000000u && rt == 0xFFFFFFFFu)
         {
            /* does not fit */
            g_state.regs.lo = 0x80000000u;
            g_state.regs.hi = 0;
         }
         else
         {
            g_state.regs.lo = (uint32_t)((int32_t)rs / (int32_t)rt);
            g_state.regs.hi = (uint32_t)((int32_t)rs % (int32_t)rt);
         }
         break;

      case CPU_FUNCT_DIVU:
         if (pgxp_mode >= PGXP_MODE_CPU)
            pgxp_cpu_divu(inst.bits, rs, rt);

         if (rt == 0)
         {
            g_state.regs.lo = 0xFFFFFFFFu;
            g_state.regs.hi = rs;
         }
         else
         {
            g_state.regs.lo = rs / rt;
            g_state.regs.hi = rs % rt;
         }
         break;

      case CPU_FUNCT_JR:
         g_state.next_instruction_is_branch_delay_slot = true;
         branch_to(rs);
         break;

      case CPU_FUNCT_JALR:
         g_state.next_instruction_is_branch_delay_slot = true;
         write_reg(inst.r.rd, g_state.regs.npc);
         branch_to(rs);
         break;

      case CPU_FUNCT_SYSCALL:
         cpu_raise_exception(CPU_EXCEPTION_SYSCALL);
         break;

      case CPU_FUNCT_BREAK:
         cpu_raise_exception(CPU_EXCEPTION_BP);
         break;

      default:
         cpu_raise_exception(CPU_EXCEPTION_RI);
         break;
   }
#undef WRITE_RD
}

FORCE_INLINE void execute_cop0(const cpu_instruction_t inst, const PGXPMode pgxp_mode)
{
   if (g_state.cop0_regs.sr.KUc && !g_state.cop0_regs.sr.CU0)
   {
      cpu_raise_exception(CPU_EXCEPTION_CPU);
      return;
   }

   if (CPU_INSTRUCTION_IS_COP_COMMON(inst))
   {
      if (CPU_INSTRUCTION_COP_COMMON_OP(inst) == CPU_COP_MFCN)
      {
         const uint32_t value = read_cop0_reg(inst.r.rd);

         if (pgxp_mode >= PGXP_MODE_CPU)
            pgxp_cpu_mfc0(inst.bits, value);
         write_reg_delayed(inst.r.rt, value);
      }
      else if (CPU_INSTRUCTION_COP_COMMON_OP(inst) == CPU_COP_MTCN)
      {
         write_cop0_reg(inst.r.rd, REG(inst.r.rt));
         if (pgxp_mode >= PGXP_MODE_CPU)
            pgxp_cpu_mtc0(inst.bits, read_cop0_reg(inst.r.rd), REG(inst.r.rt));
      }
      return;
   }

   switch (CPU_INSTRUCTION_COP0_OP(inst))
   {
      case CPU_COP0_RFE:
         /* the mode and interrupt enable from before the exception */
         g_state.cop0_regs.sr.mode_bits = (g_state.cop0_regs.sr.mode_bits & 0x30u)
               | (g_state.cop0_regs.sr.mode_bits >> 2);
         CPU_CHECK_FOR_PENDING_INTERRUPT();
         break;

      case CPU_COP0_TLBR:
      case CPU_COP0_TLBWI:
      case CPU_COP0_TLBWR:
      case CPU_COP0_TLBP:
         cpu_raise_exception(CPU_EXCEPTION_RI);
         break;

      default:
         break;
   }
}

FORCE_INLINE void execute_cop2(const cpu_instruction_t inst, const PGXPMode pgxp_mode)
{
   uint32_t value;

   if (!g_state.cop0_regs.sr.CE2)
   {
      cpu_raise_exception(CPU_EXCEPTION_CPU);
      return;
   }

   CPU_STALL_UNTIL_GTE_COMPLETE();

   if (!CPU_INSTRUCTION_IS_COP_COMMON(inst))
   {
      gte_execute_instruction(inst.bits);
      return;
   }

   switch (CPU_INSTRUCTION_COP_COMMON_OP(inst))
   {
      case CPU_COP_MFCN:
         value = gte_read_register(inst.r.rd);
         write_reg_delayed(inst.r.rt, value);
         if (pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_mfc2(inst.bits, value);
         break;

      case CPU_COP_CFCN:
         value = gte_read_register(inst.r.rd + GTE_NUM_DATA_REGS);
         write_reg_delayed(inst.r.rt, value);
         if (pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_cfc2(inst.bits, value);
         break;

      case CPU_COP_MTCN:
         value = REG(inst.r.rt);
         gte_write_register(inst.r.rd, value);
         if (pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_mtc2(inst.bits, value);
         break;

      case CPU_COP_CTCN:
         value = REG(inst.r.rt);
         gte_write_register(inst.r.rd + GTE_NUM_DATA_REGS, value);
         if (pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_ctc2(inst.bits, value);
         break;

      default:
         break;
   }
}

/* Loads and stores, with the op as a constant: a failed one has raised an exception. */
FORCE_INLINE void execute_load(const cpu_instruction_t inst, const uint32_t op, const PGXPMode pgxp_mode,
      const bool debug)
{
   const VirtualMemoryAddress address = REG(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
   uint32_t                   value;
   uint16_t                   halfword;
   uint8_t                    byte;

   if (debug)
      check_data_breakpoint(address, false);

   switch (op)
   {
      case CPU_OP_LB:
      case CPU_OP_LBU:
         if (!cpu_read_memory_byte(address, &byte))
            return;
         value = (op == CPU_OP_LB) ? (uint32_t)(int32_t)(int8_t)byte : byte;
         write_reg_delayed(inst.i.rt, value);
         if (pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_lb(inst.bits, value, address);
         break;

      case CPU_OP_LH:
      case CPU_OP_LHU:
         if (!cpu_read_memory_halfword(address, &halfword))
            return;
         value = (op == CPU_OP_LH) ? (uint32_t)(int32_t)(int16_t)halfword : halfword;
         write_reg_delayed(inst.i.rt, value);
         if (pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_lh(inst.bits, value, address);
         break;

      default:
         if (!cpu_read_memory_word(address, &value))
            return;
         write_reg_delayed(inst.i.rt, value);
         if (pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_lw(inst.bits, value, address);
         break;
   }
}

FORCE_INLINE void execute_load_left_right(const cpu_instruction_t inst, const uint32_t op, const PGXPMode pgxp_mode,
      const bool debug)
{
   const VirtualMemoryAddress address = REG(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
   const uint32_t             shift   = (address & 3u) * 8;
   uint32_t                   word, value;

   if (debug)
      check_data_breakpoint(address, false);

   if (!cpu_read_memory_word(address & ~(uint32_t)3, &word))
      return;

   /* The other bytes come from a load that is still delayed, if there is one. */
   value = (inst.i.rt == g_state.load_delay_reg) ? g_state.load_delay_value : REG(inst.i.rt);
   if (op == CPU_OP_LWL)
      value = (value & (0x00FFFFFFu >> shift)) | (word << (24 - shift));
   else
      value = (value & (0xFFFFFF00u << (24 - shift))) | (word >> shift);

   write_reg_delayed(inst.i.rt, value);
   if (pgxp_mode >= PGXP_MODE_MEMORY)
      pgxp_cpu_lw(inst.bits, value, address);
}

FORCE_INLINE void execute_store(const cpu_instruction_t inst, const uint32_t op, const PGXPMode pgxp_mode,
      const bool debug)
{
   const VirtualMemoryAddress address = REG(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
   const uint32_t             value   = REG(inst.i.rt);

   if (debug)
      check_data_breakpoint(address, true);

   switch (op)
   {
      case CPU_OP_SB:
         if (cpu_write_memory_byte(address, value) && pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_sb(inst.bits, value, address);
         break;

      case CPU_OP_SH:
         if (cpu_write_memory_halfword(address, value) && pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_sh(inst.bits, value, address);
         break;

      default:
         if (cpu_write_memory_word(address, value) && pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_sw(inst.bits, value, address);
         break;
   }
}

FORCE_INLINE void execute_store_left_right(const cpu_instruction_t inst, const uint32_t op, const PGXPMode pgxp_mode,
      const bool debug)
{
   const VirtualMemoryAddress address = REG(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
   const VirtualMemoryAddress aligned = address & ~(uint32_t)3;
   const uint32_t             shift   = (address & 3u) * 8;
   const uint32_t             value   = REG(inst.i.rt);
   uint32_t                   word;

   if (debug)
      check_data_breakpoint(aligned, true);

   if (!cpu_read_memory_word(aligned, &word))
      return;

   if (op == CPU_OP_SWL)
      word = (word & (0xFFFFFF00u << shift)) | (value >> (24 - shift));
   else
      word = (word & (0x00FFFFFFu >> (24 - shift))) | (value << shift);

   if (cpu_write_memory_word(aligned, word) && pgxp_mode >= PGXP_MODE_MEMORY)
      pgxp_cpu_sw(inst.bits, word, address);
}

FORCE_INLINE void execute_instruction(const PGXPMode pgxp_mode, const bool debug)
{
   cpu_instruction_t inst;

/* The result is computed and PGXP told before rt is written. */
#define WRITE_RT(result, pgxp_call) \
   do \
   { \
      const uint32_t rs        = REG(inst.i.rs); \
      const uint32_t new_value = (result); \
      if (pgxp_mode >= PGXP_MODE_CPU) \
         pgxp_call; \
      write_reg(inst.i.rt, new_value); \
   } while (0)

start_again:
   inst = g_state.current_instruction;

   /* Nothing at all is the most common instruction. */
   if (inst.bits == 0)
      return;

   switch (inst.op)
   {
      case CPU_OP_FUNCT:
         execute_funct(inst, pgxp_mode);
         break;

      case CPU_OP_LUI:
         if (pgxp_mode >= PGXP_MODE_CPU)
            pgxp_cpu_lui(inst.bits);
         write_reg(inst.i.rt, CPU_INSTRUCTION_IMM_ZEXT32(inst) << 16);
         break;

      case CPU_OP_ANDI:
         WRITE_RT(rs & CPU_INSTRUCTION_IMM_ZEXT32(inst), pgxp_cpu_andi(inst.bits, rs));
         break;

      case CPU_OP_ORI:
         WRITE_RT(rs | CPU_INSTRUCTION_IMM_ZEXT32(inst), pgxp_cpu_ori(inst.bits, rs));
         break;

      case CPU_OP_XORI:
         WRITE_RT(rs ^ CPU_INSTRUCTION_IMM_ZEXT32(inst), pgxp_cpu_xori(inst.bits, rs));
         break;

      case CPU_OP_ADDI:
         add(inst, inst.i.rt, inst.i.rs, REG(inst.i.rs), CPU_INSTRUCTION_IMM_SEXT32(inst), true, true, pgxp_mode);
         break;

      case CPU_OP_ADDIU:
         add(inst, inst.i.rt, inst.i.rs, REG(inst.i.rs), CPU_INSTRUCTION_IMM_SEXT32(inst), true, false, pgxp_mode);
         break;

      case CPU_OP_SLTI:
         WRITE_RT((uint32_t)((int32_t)rs < (int32_t)CPU_INSTRUCTION_IMM_SEXT32(inst)), pgxp_cpu_slti(inst.bits, rs));
         break;

      case CPU_OP_SLTIU:
         WRITE_RT((uint32_t)(rs < CPU_INSTRUCTION_IMM_SEXT32(inst)), pgxp_cpu_sltiu(inst.bits, rs));
         break;

      case CPU_OP_LB:
         execute_load(inst, CPU_OP_LB, pgxp_mode, debug);
         break;

      case CPU_OP_LH:
         execute_load(inst, CPU_OP_LH, pgxp_mode, debug);
         break;

      case CPU_OP_LW:
         execute_load(inst, CPU_OP_LW, pgxp_mode, debug);
         break;

      case CPU_OP_LBU:
         execute_load(inst, CPU_OP_LBU, pgxp_mode, debug);
         break;

      case CPU_OP_LHU:
         execute_load(inst, CPU_OP_LHU, pgxp_mode, debug);
         break;

      case CPU_OP_LWL:
         execute_load_left_right(inst, CPU_OP_LWL, pgxp_mode, debug);
         break;

      case CPU_OP_LWR:
         execute_load_left_right(inst, CPU_OP_LWR, pgxp_mode, debug);
         break;

      case CPU_OP_SB:
         execute_store(inst, CPU_OP_SB, pgxp_mode, debug);
         break;

      case CPU_OP_SH:
         execute_store(inst, CPU_OP_SH, pgxp_mode, debug);
         break;

      case CPU_OP_SW:
         execute_store(inst, CPU_OP_SW, pgxp_mode, debug);
         break;

      case CPU_OP_SWL:
         execute_store_left_right(inst, CPU_OP_SWL, pgxp_mode, debug);
         break;

      case CPU_OP_SWR:
         execute_store_left_right(inst, CPU_OP_SWR, pgxp_mode, debug);
         break;

      case CPU_OP_JAL:
         write_reg(CPU_REG_RA, g_state.regs.npc);
         /* fall through */
      case CPU_OP_J:
         g_state.next_instruction_is_branch_delay_slot = true;
         g_state.regs.npc         = (g_state.regs.pc & 0xF0000000u) | ((uint32_t)inst.j.target << 2);
         g_state.branch_was_taken = true;
         break;

      case CPU_OP_BEQ:
         branch_if(REG(inst.i.rs) == REG(inst.i.rt), CPU_INSTRUCTION_IMM_SEXT32(inst));
         break;

      case CPU_OP_BNE:
         branch_if(REG(inst.i.rs) != REG(inst.i.rt), CPU_INSTRUCTION_IMM_SEXT32(inst));
         break;

      case CPU_OP_BGTZ:
         branch_if((int32_t)REG(inst.i.rs) > 0, CPU_INSTRUCTION_IMM_SEXT32(inst));
         break;

      case CPU_OP_BLEZ:
         branch_if((int32_t)REG(inst.i.rs) <= 0, CPU_INSTRUCTION_IMM_SEXT32(inst));
         break;

      case CPU_OP_B:
      {
         /* bgez is bltz the other way around; with a link, that is made even if the branch is not taken. */
         const bool taken = (REG(inst.i.rs) >> 31) != (inst.i.rt & 1u);

         if ((inst.i.rt & 0x1Eu) == 0x10u)
            write_reg(CPU_REG_RA, g_state.regs.npc);
         branch_if(taken, CPU_INSTRUCTION_IMM_SEXT32(inst));
         break;
      }

      case CPU_OP_COP0:
         execute_cop0(inst, pgxp_mode);
         break;

      case CPU_OP_COP2:
         execute_cop2(inst, pgxp_mode);
         break;

      case CPU_OP_LWC2:
      {
         const VirtualMemoryAddress address = REG(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
         uint32_t                   value;

         if (!g_state.cop0_regs.sr.CE2)
         {
            cpu_raise_exception(CPU_EXCEPTION_CPU);
            break;
         }
         if (!cpu_read_memory_word(address, &value))
            break;

         CPU_STALL_UNTIL_GTE_COMPLETE();
         gte_write_register(inst.i.rt, value);
         if (pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_lwc2(inst.bits, value, address);
         break;
      }

      case CPU_OP_SWC2:
      {
         const VirtualMemoryAddress address = REG(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
         uint32_t                   value;

         if (!g_state.cop0_regs.sr.CE2)
         {
            cpu_raise_exception(CPU_EXCEPTION_CPU);
            break;
         }

         CPU_STALL_UNTIL_GTE_COMPLETE();
         value = gte_read_register(inst.i.rt);
         if (cpu_write_memory_word(address, value) && pgxp_mode >= PGXP_MODE_MEMORY)
            pgxp_cpu_swc2(inst.bits, value, address);
         break;
      }

      /* Loads and stores of the other coprocessors do next to nothing. */
      case CPU_OP_COP1:
      case CPU_OP_COP3:
      case CPU_OP_LWC0:
      case CPU_OP_LWC1:
      case CPU_OP_LWC3:
      case CPU_OP_SWC0:
      case CPU_OP_SWC1:
      case CPU_OP_SWC3:
         break;

      default:
      {
         /* What was fetched can be older than what is in memory. */
         uint32_t bits;

         if (cpu_safe_read_instruction(g_state.current_instruction_pc, &bits) && bits != inst.bits)
         {
            g_state.current_instruction.bits = bits;
            goto start_again;
         }
         cpu_raise_exception(CPU_EXCEPTION_RI);
         break;
      }
   }
#undef WRITE_RT
}

/* One instruction, and fetching the one after the next. */
FORCE_INLINE void step(const PGXPMode pgxp_mode, const bool debug)
{
   g_state.interrupt_delay = false;
   g_state.pending_ticks++;

   /* Execute what was fetched last. */
   g_state.current_instruction.bits                 = g_state.next_instruction.bits;
   g_state.current_instruction_pc                   = g_state.regs.pc;
   g_state.current_instruction_in_branch_delay_slot = g_state.next_instruction_is_branch_delay_slot;
   g_state.current_instruction_was_branch_taken     = g_state.branch_was_taken;
   g_state.next_instruction_is_branch_delay_slot    = false;
   g_state.branch_was_taken                         = false;
   g_state.exception_raised                         = false;

   if (debug)
   {
      check_execution_breakpoint();
      if (g_state.exception_raised)
         return;
   }

   /* If this fails, raising the exception has fetched another. */
   if (!cpu_fetch_instruction())
      return;

   execute_instruction(pgxp_mode, debug);
   update_load_delay();
}

FORCE_INLINE void execute(const PGXPMode pgxp_mode, const bool debug)
{
   g_using_interpreter = true;
   g_state.frame_done  = false;
   while (!g_state.frame_done)
   {
      timing_events_update_cpu_downcount();

      while (g_state.pending_ticks < g_state.downcount)
      {
         if (CPU_HAS_PENDING_INTERRUPT() && !g_state.interrupt_delay)
            cpu_dispatch_interrupt();

         step(pgxp_mode, debug);
      }

      timing_events_run();
   }
}

FORCE_INLINE void interpret_cached_block(const PGXPMode pgxp_mode, const cpu_block_instruction_t *instructions,
      const cpu_block_instruction_t *end)
{
   /* As if the instruction had been fetched already */
   g_state.regs.npc = instructions->pc + CPU_INSTRUCTION_SIZE;

   for (; instructions != end; instructions++)
   {
      g_state.pending_ticks++;

      g_state.current_instruction.bits                 = instructions->instruction.bits;
      g_state.current_instruction_pc                   = instructions->pc;
      g_state.current_instruction_in_branch_delay_slot = instructions->is_branch_delay_slot;
      g_state.current_instruction_was_branch_taken     = g_state.branch_was_taken;
      g_state.branch_was_taken                         = false;
      g_state.exception_raised                         = false;

      g_state.regs.pc   = g_state.regs.npc;
      g_state.regs.npc += CPU_INSTRUCTION_SIZE;

      execute_instruction(pgxp_mode, false);
      update_load_delay();

      if (g_state.exception_raised)
         break;
   }

   /* for the interpreter, if it goes on from here */
   g_state.next_instruction_is_branch_delay_slot = false;
}

FORCE_INLINE void interpret_uncached_block(const PGXPMode pgxp_mode)
{
   bool in_branch_delay_slot = false;

   /* pc is where the last block left off, and nothing was fetched from there yet. It stays there until something is, so
    * that an exception of that is one in the delay slot. */
   g_state.regs.npc = g_state.regs.pc;
   if (!cpu_fetch_instruction_uncached())
      return;

   for (;;)
   {
      uint32_t flags;
      bool     branch;

      g_state.pending_ticks++;

      /* Execute what was fetched last. */
      g_state.current_instruction.bits                 = g_state.next_instruction.bits;
      g_state.current_instruction_pc                   = g_state.regs.pc;
      g_state.current_instruction_in_branch_delay_slot = g_state.next_instruction_is_branch_delay_slot;
      g_state.current_instruction_was_branch_taken     = g_state.branch_was_taken;
      g_state.next_instruction_is_branch_delay_slot    = false;
      g_state.branch_was_taken                         = false;
      g_state.exception_raised                         = false;

      /* The block ends with a delay slot, and what comes after is for the next one to fetch. */
      flags  = cpu_instruction_flags(g_state.current_instruction);
      branch = (flags & CPU_INSTRUCTION_BRANCH) != 0;
      if (!g_state.current_instruction_in_branch_delay_slot || branch)
      {
         if (!cpu_fetch_instruction_uncached())
            break;
      }
      else
         g_state.regs.pc = g_state.regs.npc;

      execute_instruction(pgxp_mode, false);
      update_load_delay();

      if (g_state.exception_raised || (!branch && in_branch_delay_slot) || (flags & CPU_INSTRUCTION_EXIT_BLOCK))
         break;

      in_branch_delay_slot = branch;
   }
}

/* All of it for each of PGXP's modes */
#define INTERPRETER(name, pgxp_mode) \
static void execute_##name(void) \
{ \
   execute(pgxp_mode, false); \
} \
\
static void interpret_cached_block_##name(const cpu_block_instruction_t *instructions, \
      const cpu_block_instruction_t *end) \
{ \
   interpret_cached_block(pgxp_mode, instructions, end); \
} \
\
static void interpret_uncached_block_##name(void) \
{ \
   interpret_uncached_block(pgxp_mode); \
}

INTERPRETER(plain, PGXP_MODE_DISABLED)
INTERPRETER(pgxp_memory, PGXP_MODE_MEMORY)
INTERPRETER(pgxp_cpu, PGXP_MODE_CPU)

static void (*const s_execute[3])(void) = {execute_plain, execute_pgxp_memory, execute_pgxp_cpu};

const cpu_interpret_cached_block_t g_cpu_interpret_cached_block[3] = {
   interpret_cached_block_plain, interpret_cached_block_pgxp_memory, interpret_cached_block_pgxp_cpu
};

const cpu_interpret_uncached_block_t g_cpu_interpret_uncached_block[3] = {
   interpret_uncached_block_plain, interpret_uncached_block_pgxp_memory, interpret_uncached_block_pgxp_cpu
};

/* Breakpoints are rare enough for this to look at the mode every time. */
static void execute_debug(void)
{
   execute(SETTINGS_PGXP_MODE(), true);
}

void cpu_execute(void)
{
   if (g_state.use_debug_dispatcher)
   {
      execute_debug();
      return;
   }
   if (g_settings.cpu_execution_mode == CPU_EXECUTION_MODE_INTERPRETER)
   {
      s_execute[SETTINGS_PGXP_MODE()]();
      return;
   }

   /* Blocks do not start in a delay slot, but the interpreter can have stopped before one. */
   if (g_state.next_instruction_is_branch_delay_slot)
      step(SETTINGS_PGXP_MODE(), false);

#ifdef WITH_RECOMPILER
   if (g_settings.cpu_execution_mode == CPU_EXECUTION_MODE_RECOMPILER)
      cpu_code_cache_execute_recompiler();
   else
#endif
      cpu_code_cache_execute();

   /* In case the interpreter goes on: it starts with the instruction that was fetched last, and none was. */
   g_state.regs.npc              = g_state.regs.pc;
   g_state.next_instruction.bits = 0;
}

bool cpu_interpret_instruction(void)
{
   g_state.exception_raised = false;
   execute_instruction(PGXP_MODE_DISABLED, false);
   return g_state.exception_raised;
}

bool cpu_interpret_instruction_pgxp(void)
{
   g_state.exception_raised = false;
   execute_instruction(PGXP_MODE_MEMORY, false);
   return g_state.exception_raised;
}

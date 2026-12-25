#include "cpu_core.h"
#include "bus.h"
#include "common/align.h"
#include "common/state_wrapper.h"
#include "cpu_core_private.h"
#include "cpu_recompiler_thunks.h"
#include "gte.h"
#include "host_interface.h"
#include "pgxp.h"
#include "settings.h"
#include "system.h"
#include "timing_event.h"

namespace CPU {

static void SetPC(uint32_t new_pc);
static void UpdateLoadDelay();
static void Branch(uint32_t target);
static void FlushPipeline();

} // namespace CPU

cpu_state_t g_state;
bool g_using_interpreter = false;

namespace CPU {

static constexpr uint32_t INVALID_BREAKPOINT_PC = UINT32_C(0xFFFFFFFF);
static uint32_t s_last_breakpoint_check_pc = INVALID_BREAKPOINT_PC;

void Initialize(void)
{
  // From nocash spec.
  g_state.cop0_regs.PRID = UINT32_C(0x00000002);

  g_state.use_debug_dispatcher = false;
  s_last_breakpoint_check_pc = INVALID_BREAKPOINT_PC;

  UpdateFastmemBase();

  GTE::Initialize();
}

void Shutdown()
{
  ClearBreakpoints();
}

void Reset()
{
  g_state.pending_ticks = 0;
  g_state.downcount = 0;

  g_state.regs = {};

  g_state.cop0_regs.BPC = 0;
  g_state.cop0_regs.BDA = 0;
  g_state.cop0_regs.TAR = 0;
  g_state.cop0_regs.BadVaddr = 0;
  g_state.cop0_regs.BDAM = 0;
  g_state.cop0_regs.BPCM = 0;
  g_state.cop0_regs.EPC = 0;
  g_state.cop0_regs.sr.bits = 0;
  g_state.cop0_regs.cause.bits = 0;

  // SetPC() flushes delayed loads; discard any stale or partially loaded register indices first.
  g_state.load_delay_reg = CPU_REG_COUNT;
  g_state.next_load_delay_reg = CPU_REG_COUNT;

  cpu_clear_icache();
  UpdateFastmemBase();

  GTE::Reset();

  SetPC(RESET_VECTOR);
}

bool DoState(state_wrapper_t* sw)
{
  STATE_DO(sw, g_state.pending_ticks);
  STATE_DO(sw, g_state.downcount);
  STATE_DO_ARRAY(sw, g_state.regs.r, countof(g_state.regs.r));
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

  if (!GTE::DoState(sw))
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
    /* Execution never leaves the PC unaligned (a jump there raises an address error first); the
     * recompiler's block lookup relies on it. Pending ticks are consumed at every event, so they
     * never go negative or reach a second of cycles; the run loop would otherwise spin to catch up. */
    if (g_state.load_delay_reg > CPU_REG_COUNT || g_state.next_load_delay_reg > CPU_REG_COUNT ||
        (g_state.regs.pc & 3u) != 0 || (g_state.regs.npc & 3u) != 0 || g_state.pending_ticks < 0 ||
        g_state.pending_ticks > System::MASTER_CLOCK)
    {
      return false;
    }

    UpdateFastmemBase();
    g_state.gte_completion_tick = 0;
  }

  return !sw->error;
}

void UpdateFastmemBase()
{
  if (g_state.cop0_regs.sr.Isc)
    g_state.fastmem_base = nullptr;
  else
    g_state.fastmem_base = bus_fastmem_base();
}

ALWAYS_INLINE_RELEASE void SetPC(uint32_t new_pc)
{
  g_state.regs.npc = new_pc;
  FlushPipeline();
}

ALWAYS_INLINE_RELEASE void Branch(uint32_t target)
{
  if (!Common::IsAlignedPow2(target, 4))
  {
    // The BadVaddr and EPC must be set to the fetching address, not the instruction about to execute.
    g_state.cop0_regs.BadVaddr = target;
    RaiseException(CPU_COP0_CAUSE_FOR_EXCEPTION(CPU_EXCEPTION_ADEL, false, false, 0), target);
    return;
  }

  g_state.regs.npc = target;
  g_state.branch_was_taken = true;
}

ALWAYS_INLINE static uint32_t GetExceptionVector(bool debug_exception = false)
{
  const uint32_t base = g_state.cop0_regs.sr.BEV ? UINT32_C(0xbfc00100) : UINT32_C(0x80000000);
  return base | (debug_exception ? UINT32_C(0x00000040) : UINT32_C(0x00000080));
}

ALWAYS_INLINE_RELEASE static void RaiseException(uint32_t CAUSE_bits, uint32_t EPC, uint32_t vector)
{
  g_state.cop0_regs.EPC = EPC;
  g_state.cop0_regs.cause.bits = (g_state.cop0_regs.cause.bits & ~CPU_COP0_CAUSE_EXCEPTION_WRITE_MASK) |
                                 (CAUSE_bits & CPU_COP0_CAUSE_EXCEPTION_WRITE_MASK);

  if (g_state.cop0_regs.cause.BD)
  {
    // TAR is set to the address which was being fetched in this instruction, or the next instruction to execute if the
    // exception hadn't occurred in the delay slot.
    g_state.cop0_regs.EPC -= UINT32_C(4);
    g_state.cop0_regs.TAR = g_state.regs.pc;
  }

  // current -> previous, switch to kernel mode and disable interrupts
  g_state.cop0_regs.sr.mode_bits <<= 2;

  // flush the pipeline - we don't want to execute the previously fetched instruction
  g_state.regs.npc = vector;
  g_state.exception_raised = true;
  FlushPipeline();
}

ALWAYS_INLINE_RELEASE static void DispatchCop0Breakpoint()
{
  // When a breakpoint address match occurs the PSX jumps to 80000040h (ie. unlike normal exceptions, not to 80000080h).
  // The Excode value in the CAUSE register is set to 09h (same as BREAK opcode), and EPC contains the return address,
  // as usually. One of the first things to be done in the exception handler is to disable breakpoints (eg. if the
  // any-jump break is enabled, then it must be disabled BEFORE jumping from 80000040h to the actual exception handler).
  RaiseException(CPU_COP0_CAUSE_FOR_EXCEPTION(
                   CPU_EXCEPTION_BP, g_state.current_instruction_in_branch_delay_slot,
                   g_state.current_instruction_was_branch_taken, g_state.current_instruction.cop.cop_n),
                 g_state.current_instruction_pc, GetExceptionVector(true));
}

void RaiseException(uint32_t CAUSE_bits, uint32_t EPC)
{
  RaiseException(CAUSE_bits, EPC, GetExceptionVector());
}

void RaiseException(Exception excode)
{
  RaiseException(CPU_COP0_CAUSE_FOR_EXCEPTION(excode, g_state.current_instruction_in_branch_delay_slot,
                                                             g_state.current_instruction_was_branch_taken,
                                                             g_state.current_instruction.cop.cop_n),
                 g_state.current_instruction_pc, GetExceptionVector());
}

} // namespace CPU

void cpu_set_external_interrupt(uint8_t bit)
{
  g_state.cop0_regs.cause.Ip |= static_cast<uint8_t>(1u << bit);

  if (g_settings.cpu_execution_mode == CPU_EXECUTION_MODE_INTERPRETER)
  {
    g_state.interrupt_delay = 1;
  }
  else
  {
    g_state.interrupt_delay = 0;
    CPU::CheckForPendingInterrupt();
  }
}

namespace CPU {

ALWAYS_INLINE_RELEASE static void UpdateLoadDelay()
{
  // the old value is needed in case the delay slot instruction overwrites the same register
  if (g_state.load_delay_reg != CPU_REG_COUNT)
    g_state.regs.r[static_cast<uint8_t>(g_state.load_delay_reg)] = g_state.load_delay_value;

  g_state.load_delay_reg = g_state.next_load_delay_reg;
  g_state.load_delay_value = g_state.next_load_delay_value;
  g_state.next_load_delay_reg = CPU_REG_COUNT;
}

ALWAYS_INLINE_RELEASE static void FlushPipeline()
{
  // loads are flushed
  g_state.next_load_delay_reg = CPU_REG_COUNT;
  if (g_state.load_delay_reg != CPU_REG_COUNT)
  {
    g_state.regs.r[static_cast<uint8_t>(g_state.load_delay_reg)] = g_state.load_delay_value;
    g_state.load_delay_reg = CPU_REG_COUNT;
  }

  // not in a branch delay slot
  g_state.branch_was_taken = false;
  g_state.next_instruction_is_branch_delay_slot = false;
  g_state.current_instruction_pc = g_state.regs.pc;

  // prefetch the next instruction
  cpu_fetch_instruction();

  // and set it as the next one to execute
  g_state.current_instruction.bits = g_state.next_instruction.bits;
  g_state.current_instruction_in_branch_delay_slot = false;
  g_state.current_instruction_was_branch_taken = false;
}

ALWAYS_INLINE static uint32_t ReadReg(Reg rs)
{
  return g_state.regs.r[static_cast<uint8_t>(rs)];
}

ALWAYS_INLINE static void WriteReg(Reg rd, uint32_t value)
{
  g_state.regs.r[static_cast<uint8_t>(rd)] = value;
  g_state.load_delay_reg = (rd == g_state.load_delay_reg) ? CPU_REG_COUNT : g_state.load_delay_reg;

  // prevent writes to $zero from going through - better than branching/cmov
  g_state.regs.zero = 0;
}

ALWAYS_INLINE_RELEASE static void WriteRegDelayed(Reg rd, uint32_t value)
{
  if (rd == CPU_REG_ZERO)
    return;

  // double load delays ignore the first value
  if (g_state.load_delay_reg == rd)
    g_state.load_delay_reg = CPU_REG_COUNT;

  // save the old value, if something else overwrites this reg we want to preserve it
  g_state.next_load_delay_reg = rd;
  g_state.next_load_delay_value = value;
}

ALWAYS_INLINE_RELEASE static uint32_t ReadCop0Reg(Cop0Reg reg)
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

ALWAYS_INLINE_RELEASE static void WriteCop0Reg(Cop0Reg reg, uint32_t value)
{
  switch (reg)
  {
    case CPU_COP0_REG_BPC:
    {
      g_state.cop0_regs.BPC = value;
    }
    break;

    case CPU_COP0_REG_BPCM:
    {
      g_state.cop0_regs.BPCM = value;
    }
    break;

    case CPU_COP0_REG_BDA:
    {
      g_state.cop0_regs.BDA = value;
    }
    break;

    case CPU_COP0_REG_BDAM:
    {
      g_state.cop0_regs.BDAM = value;
    }
    break;

    case CPU_COP0_REG_JUMPDEST:
    {
    }
    break;

    case CPU_COP0_REG_DCIC:
    {
      g_state.cop0_regs.dcic.bits =
        (g_state.cop0_regs.dcic.bits & ~CPU_COP0_DCIC_WRITE_MASK) | (value & CPU_COP0_DCIC_WRITE_MASK);
      UpdateDebugDispatcherFlag();
    }
    break;

    case CPU_COP0_REG_SR:
    {
      g_state.cop0_regs.sr.bits =
        (g_state.cop0_regs.sr.bits & ~CPU_COP0_SR_WRITE_MASK) | (value & CPU_COP0_SR_WRITE_MASK);
      CheckForPendingInterrupt();
    }
    break;

    case CPU_COP0_REG_CAUSE:
    {
      g_state.cop0_regs.cause.bits =
        (g_state.cop0_regs.cause.bits & ~CPU_COP0_CAUSE_WRITE_MASK) | (value & CPU_COP0_CAUSE_WRITE_MASK);
      CheckForPendingInterrupt();
    }
    break;

    default:
      break;
  }
}

ALWAYS_INLINE_RELEASE void Cop0ExecutionBreakpointCheck()
{
  if (!CPU_COP0_DCIC_EXECUTION_BREAKPOINTS_ENABLED(g_state.cop0_regs.dcic))
    return;

  const uint32_t pc = g_state.current_instruction_pc;
  const uint32_t bpc = g_state.cop0_regs.BPC;
  const uint32_t bpcm = g_state.cop0_regs.BPCM;

  // Break condition is "((PC XOR BPC) AND BPCM)=0".
  if (bpcm == 0 || ((pc ^ bpc) & bpcm) != 0u)
    return;

  g_state.cop0_regs.dcic.status_any_break = true;
  g_state.cop0_regs.dcic.status_bpc_code_break = true;
  DispatchCop0Breakpoint();
}

template<MemoryAccessType type>
ALWAYS_INLINE_RELEASE void Cop0DataBreakpointCheck(VirtualMemoryAddress address)
{
  if constexpr (type == MEMORY_ACCESS_TYPE_READ)
  {
    if (!CPU_COP0_DCIC_DATA_READ_BREAKPOINTS_ENABLED(g_state.cop0_regs.dcic))
      return;
  }
  else
  {
    if (!CPU_COP0_DCIC_DATA_WRITE_BREAKPOINTS_ENABLED(g_state.cop0_regs.dcic))
      return;
  }

  // Break condition is "((addr XOR BDA) AND BDAM)=0".
  const uint32_t bda = g_state.cop0_regs.BDA;
  const uint32_t bdam = g_state.cop0_regs.BDAM;
  if (bdam == 0 || ((address ^ bda) & bdam) != 0u)
    return;

  g_state.cop0_regs.dcic.status_any_break = true;
  g_state.cop0_regs.dcic.status_bda_data_break = true;
  if constexpr (type == MEMORY_ACCESS_TYPE_READ)
    g_state.cop0_regs.dcic.status_bda_data_read_break = true;
  else
    g_state.cop0_regs.dcic.status_bda_data_write_break = true;

  DispatchCop0Breakpoint();
}

ALWAYS_INLINE static constexpr bool AddOverflow(uint32_t old_value, uint32_t add_value, uint32_t new_value)
{
  return (((new_value ^ old_value) & (new_value ^ add_value)) & UINT32_C(0x80000000)) != 0;
}

ALWAYS_INLINE static constexpr bool SubOverflow(uint32_t old_value, uint32_t sub_value, uint32_t new_value)
{
  return (((new_value ^ old_value) & (old_value ^ sub_value)) & UINT32_C(0x80000000)) != 0;
}

template<PGXPMode pgxp_mode, bool debug>
ALWAYS_INLINE_RELEASE static void ExecuteInstruction()
{
restart_instruction:
  const Instruction inst = g_state.current_instruction;

  // Skip nops. Makes PGXP-CPU quicker, but also the regular interpreter.
  if (inst.bits == 0)
    return;

  switch (inst.op)
  {
    case CPU_OP_FUNCT:
    {
      switch (inst.r.funct)
      {
        case CPU_FUNCT_SLL:
        {
          const uint32_t new_value = ReadReg(inst.r.rt) << inst.r.shamt;
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SLL(inst.bits, ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_SRL:
        {
          const uint32_t new_value = ReadReg(inst.r.rt) >> inst.r.shamt;
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SRL(inst.bits, ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_SRA:
        {
          const uint32_t new_value = static_cast<uint32_t>(static_cast<int32_t>(ReadReg(inst.r.rt)) >> inst.r.shamt);
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SRA(inst.bits, ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_SLLV:
        {
          const uint32_t shift_amount = ReadReg(inst.r.rs) & UINT32_C(0x1F);
          const uint32_t new_value = ReadReg(inst.r.rt) << shift_amount;
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SLLV(inst.bits, ReadReg(inst.r.rt), shift_amount);

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_SRLV:
        {
          const uint32_t shift_amount = ReadReg(inst.r.rs) & UINT32_C(0x1F);
          const uint32_t new_value = ReadReg(inst.r.rt) >> shift_amount;
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SRLV(inst.bits, ReadReg(inst.r.rt), shift_amount);

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_SRAV:
        {
          const uint32_t shift_amount = ReadReg(inst.r.rs) & UINT32_C(0x1F);
          const uint32_t new_value = static_cast<uint32_t>(static_cast<int32_t>(ReadReg(inst.r.rt)) >> shift_amount);
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SRAV(inst.bits, ReadReg(inst.r.rt), shift_amount);

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_AND:
        {
          const uint32_t new_value = ReadReg(inst.r.rs) & ReadReg(inst.r.rt);
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_AND_(inst.bits, ReadReg(inst.r.rs), ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_OR:
        {
          const uint32_t new_value = ReadReg(inst.r.rs) | ReadReg(inst.r.rt);
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_OR_(inst.bits, ReadReg(inst.r.rs), ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_XOR:
        {
          const uint32_t new_value = ReadReg(inst.r.rs) ^ ReadReg(inst.r.rt);
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_XOR_(inst.bits, ReadReg(inst.r.rs), ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_NOR:
        {
          const uint32_t new_value = ~(ReadReg(inst.r.rs) | ReadReg(inst.r.rt));
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_NOR(inst.bits, ReadReg(inst.r.rs), ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_ADD:
        {
          const uint32_t old_value = ReadReg(inst.r.rs);
          const uint32_t add_value = ReadReg(inst.r.rt);
          const uint32_t new_value = old_value + add_value;
          if (AddOverflow(old_value, add_value, new_value))
          {
            RaiseException(CPU_EXCEPTION_OV);
            return;
          }

          if constexpr (pgxp_mode == PGXP_MODE_CPU)
            PGXP::CPU_ADD(inst.bits, ReadReg(inst.r.rs), ReadReg(inst.r.rt));
          else if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
          {
            if (add_value == 0)
            {
              PGXP::CPU_MOVE((static_cast<uint32_t>(inst.r.rd) << 8) | static_cast<uint32_t>(inst.r.rs),
                             old_value);
            }
          }

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_ADDU:
        {
          const uint32_t old_value = ReadReg(inst.r.rs);
          const uint32_t add_value = ReadReg(inst.r.rt);
          const uint32_t new_value = old_value + add_value;
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_ADD(inst.bits, old_value, add_value);
          else if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
          {
            if (add_value == 0)
            {
              PGXP::CPU_MOVE((static_cast<uint32_t>(inst.r.rd) << 8) | static_cast<uint32_t>(inst.r.rs),
                             old_value);
            }
          }

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_SUB:
        {
          const uint32_t old_value = ReadReg(inst.r.rs);
          const uint32_t sub_value = ReadReg(inst.r.rt);
          const uint32_t new_value = old_value - sub_value;
          if (SubOverflow(old_value, sub_value, new_value))
          {
            RaiseException(CPU_EXCEPTION_OV);
            return;
          }

          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SUB(inst.bits, ReadReg(inst.r.rs), ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_SUBU:
        {
          const uint32_t new_value = ReadReg(inst.r.rs) - ReadReg(inst.r.rt);
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SUB(inst.bits, ReadReg(inst.r.rs), ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, new_value);
        }
        break;

        case CPU_FUNCT_SLT:
        {
          const uint32_t result = static_cast<uint32_t>(static_cast<int32_t>(ReadReg(inst.r.rs)) < static_cast<int32_t>(ReadReg(inst.r.rt)));
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SLT(inst.bits, ReadReg(inst.r.rs), ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, result);
        }
        break;

        case CPU_FUNCT_SLTU:
        {
          const uint32_t result = static_cast<uint32_t>(ReadReg(inst.r.rs) < ReadReg(inst.r.rt));
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_SLTU(inst.bits, ReadReg(inst.r.rs), ReadReg(inst.r.rt));

          WriteReg(inst.r.rd, result);
        }
        break;

        case CPU_FUNCT_MFHI:
        {
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_MFHI(inst.bits, g_state.regs.hi);

          WriteReg(inst.r.rd, g_state.regs.hi);
        }
        break;

        case CPU_FUNCT_MTHI:
        {
          const uint32_t value = ReadReg(inst.r.rs);
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_MTHI(inst.bits, value);

          g_state.regs.hi = value;
        }
        break;

        case CPU_FUNCT_MFLO:
        {
          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_MFLO(inst.bits, g_state.regs.lo);

          WriteReg(inst.r.rd, g_state.regs.lo);
        }
        break;

        case CPU_FUNCT_MTLO:
        {
          const uint32_t value = ReadReg(inst.r.rs);
          if constexpr (pgxp_mode == PGXP_MODE_CPU)
            PGXP::CPU_MTLO(inst.bits, value);

          g_state.regs.lo = value;
        }
        break;

        case CPU_FUNCT_MULT:
        {
          const uint32_t lhs = ReadReg(inst.r.rs);
          const uint32_t rhs = ReadReg(inst.r.rt);
          const uint64_t result =
            static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(lhs)) * static_cast<int64_t>(static_cast<int32_t>(rhs)));

          g_state.regs.hi = static_cast<uint32_t>(result >> 32);
          g_state.regs.lo = static_cast<uint32_t>(result);

          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_MULT(inst.bits, lhs, rhs);
        }
        break;

        case CPU_FUNCT_MULTU:
        {
          const uint32_t lhs = ReadReg(inst.r.rs);
          const uint32_t rhs = ReadReg(inst.r.rt);
          const uint64_t result = static_cast<uint64_t>(lhs) * static_cast<uint64_t>(rhs);

          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_MULTU(inst.bits, lhs, rhs);

          g_state.regs.hi = static_cast<uint32_t>(result >> 32);
          g_state.regs.lo = static_cast<uint32_t>(result);
        }
        break;

        case CPU_FUNCT_DIV:
        {
          const int32_t num = static_cast<int32_t>(ReadReg(inst.r.rs));
          const int32_t denom = static_cast<int32_t>(ReadReg(inst.r.rt));

          if (denom == 0)
          {
            // divide by zero
            g_state.regs.lo = (num >= 0) ? UINT32_C(0xFFFFFFFF) : UINT32_C(1);
            g_state.regs.hi = static_cast<uint32_t>(num);
          }
          else if (static_cast<uint32_t>(num) == UINT32_C(0x80000000) && denom == -1)
          {
            // unrepresentable
            g_state.regs.lo = UINT32_C(0x80000000);
            g_state.regs.hi = 0;
          }
          else
          {
            g_state.regs.lo = static_cast<uint32_t>(num / denom);
            g_state.regs.hi = static_cast<uint32_t>(num % denom);
          }

          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_DIV(inst.bits, num, denom);
        }
        break;

        case CPU_FUNCT_DIVU:
        {
          const uint32_t num = ReadReg(inst.r.rs);
          const uint32_t denom = ReadReg(inst.r.rt);

          if (denom == 0)
          {
            // divide by zero
            g_state.regs.lo = UINT32_C(0xFFFFFFFF);
            g_state.regs.hi = static_cast<uint32_t>(num);
          }
          else
          {
            g_state.regs.lo = num / denom;
            g_state.regs.hi = num % denom;
          }

          if constexpr (pgxp_mode >= PGXP_MODE_CPU)
            PGXP::CPU_DIVU(inst.bits, num, denom);
        }
        break;

        case CPU_FUNCT_JR:
        {
          g_state.next_instruction_is_branch_delay_slot = true;
          const uint32_t target = ReadReg(inst.r.rs);
          Branch(target);
        }
        break;

        case CPU_FUNCT_JALR:
        {
          g_state.next_instruction_is_branch_delay_slot = true;
          const uint32_t target = ReadReg(inst.r.rs);
          WriteReg(inst.r.rd, g_state.regs.npc);
          Branch(target);
        }
        break;

        case CPU_FUNCT_SYSCALL:
        {
          RaiseException(CPU_EXCEPTION_SYSCALL);
        }
        break;

        case CPU_FUNCT_BREAK:
        {
          RaiseException(CPU_EXCEPTION_BP);
        }
        break;

        default:
        {
          RaiseException(CPU_EXCEPTION_RI);
          break;
        }
      }
    }
    break;

    case CPU_OP_LUI:
    {
      const uint32_t value = CPU_INSTRUCTION_IMM_ZEXT32(inst) << 16;
      WriteReg(inst.i.rt, value);

      if constexpr (pgxp_mode >= PGXP_MODE_CPU)
        PGXP::CPU_LUI(inst.bits);
    }
    break;

    case CPU_OP_ANDI:
    {
      const uint32_t new_value = ReadReg(inst.i.rs) & CPU_INSTRUCTION_IMM_ZEXT32(inst);

      if constexpr (pgxp_mode >= PGXP_MODE_CPU)
        PGXP::CPU_ANDI(inst.bits, ReadReg(inst.i.rs));

      WriteReg(inst.i.rt, new_value);
    }
    break;

    case CPU_OP_ORI:
    {
      const uint32_t new_value = ReadReg(inst.i.rs) | CPU_INSTRUCTION_IMM_ZEXT32(inst);

      if constexpr (pgxp_mode >= PGXP_MODE_CPU)
        PGXP::CPU_ORI(inst.bits, ReadReg(inst.i.rs));

      WriteReg(inst.i.rt, new_value);
    }
    break;

    case CPU_OP_XORI:
    {
      const uint32_t new_value = ReadReg(inst.i.rs) ^ CPU_INSTRUCTION_IMM_ZEXT32(inst);

      if constexpr (pgxp_mode >= PGXP_MODE_CPU)
        PGXP::CPU_XORI(inst.bits, ReadReg(inst.i.rs));

      WriteReg(inst.i.rt, new_value);
    }
    break;

    case CPU_OP_ADDI:
    {
      const uint32_t old_value = ReadReg(inst.i.rs);
      const uint32_t add_value = CPU_INSTRUCTION_IMM_SEXT32(inst);
      const uint32_t new_value = old_value + add_value;
      if (AddOverflow(old_value, add_value, new_value))
      {
        RaiseException(CPU_EXCEPTION_OV);
        return;
      }

      if constexpr (pgxp_mode >= PGXP_MODE_CPU)
        PGXP::CPU_ADDI(inst.bits, ReadReg(inst.i.rs));
      else if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
      {
        if (add_value == 0)
        {
          PGXP::CPU_MOVE((static_cast<uint32_t>(inst.i.rt) << 8) | static_cast<uint32_t>(inst.i.rs),
                         old_value);
        }
      }

      WriteReg(inst.i.rt, new_value);
    }
    break;

    case CPU_OP_ADDIU:
    {
      const uint32_t old_value = ReadReg(inst.i.rs);
      const uint32_t add_value = CPU_INSTRUCTION_IMM_SEXT32(inst);
      const uint32_t new_value = old_value + add_value;

      if constexpr (pgxp_mode >= PGXP_MODE_CPU)
        PGXP::CPU_ADDI(inst.bits, ReadReg(inst.i.rs));
      else if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
      {
        if (add_value == 0)
        {
          PGXP::CPU_MOVE((static_cast<uint32_t>(inst.i.rt) << 8) | static_cast<uint32_t>(inst.i.rs),
                         old_value);
        }
      }

      WriteReg(inst.i.rt, new_value);
    }
    break;

    case CPU_OP_SLTI:
    {
      const uint32_t result = static_cast<uint32_t>(static_cast<int32_t>(ReadReg(inst.i.rs)) < static_cast<int32_t>(CPU_INSTRUCTION_IMM_SEXT32(inst)));

      if constexpr (pgxp_mode >= PGXP_MODE_CPU)
        PGXP::CPU_SLTI(inst.bits, ReadReg(inst.i.rs));

      WriteReg(inst.i.rt, result);
    }
    break;

    case CPU_OP_SLTIU:
    {
      const uint32_t result = static_cast<uint32_t>(ReadReg(inst.i.rs) < CPU_INSTRUCTION_IMM_SEXT32(inst));

      if constexpr (pgxp_mode >= PGXP_MODE_CPU)
        PGXP::CPU_SLTIU(inst.bits, ReadReg(inst.i.rs));

      WriteReg(inst.i.rt, result);
    }
    break;

    case CPU_OP_LB:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_READ>(addr);

      uint8_t value;
      if (!cpu_read_memory_byte(addr, &value))
        return;

      const uint32_t sxvalue = static_cast<uint32_t>(static_cast<int8_t>(value));

      WriteRegDelayed(inst.i.rt, sxvalue);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_LBx(inst.bits, sxvalue, addr);
    }
    break;

    case CPU_OP_LH:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_READ>(addr);

      uint16_t value;
      if (!cpu_read_memory_halfword(addr, &value))
        return;

      const uint32_t sxvalue = static_cast<uint32_t>(static_cast<int16_t>(value));
      WriteRegDelayed(inst.i.rt, sxvalue);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_LHx(inst.bits, sxvalue, addr);
    }
    break;

    case CPU_OP_LW:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_READ>(addr);

      uint32_t value;
      if (!cpu_read_memory_word(addr, &value))
        return;

      WriteRegDelayed(inst.i.rt, value);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_LW(inst.bits, value, addr);
    }
    break;

    case CPU_OP_LBU:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_READ>(addr);

      uint8_t value;
      if (!cpu_read_memory_byte(addr, &value))
        return;

      const uint32_t zxvalue = static_cast<uint32_t>(value);
      WriteRegDelayed(inst.i.rt, zxvalue);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_LBx(inst.bits, zxvalue, addr);
    }
    break;

    case CPU_OP_LHU:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_READ>(addr);

      uint16_t value;
      if (!cpu_read_memory_halfword(addr, &value))
        return;

      const uint32_t zxvalue = static_cast<uint32_t>(value);
      WriteRegDelayed(inst.i.rt, zxvalue);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_LHx(inst.bits, zxvalue, addr);
    }
    break;

    case CPU_OP_LWL:
    case CPU_OP_LWR:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      const VirtualMemoryAddress aligned_addr = addr & ~UINT32_C(3);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_READ>(addr);

      uint32_t aligned_value;
      if (!cpu_read_memory_word(aligned_addr, &aligned_value))
        return;

      // Bypasses load delay. No need to check the old value since this is the delay slot or it's not relevant.
      const uint32_t existing_value = (inst.i.rt == g_state.load_delay_reg) ? g_state.load_delay_value : ReadReg(inst.i.rt);
      const uint8_t shift = (static_cast<uint8_t>(addr) & uint8_t(3)) * uint8_t(8);
      uint32_t new_value;
      if (inst.op == CPU_OP_LWL)
      {
        const uint32_t mask = UINT32_C(0x00FFFFFF) >> shift;
        new_value = (existing_value & mask) | (aligned_value << (24 - shift));
      }
      else
      {
        const uint32_t mask = UINT32_C(0xFFFFFF00) << (24 - shift);
        new_value = (existing_value & mask) | (aligned_value >> shift);
      }

      WriteRegDelayed(inst.i.rt, new_value);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_LW(inst.bits, new_value, addr);
    }
    break;

    case CPU_OP_SB:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_WRITE>(addr);

      const uint32_t value = ReadReg(inst.i.rt);
      cpu_write_memory_byte(addr, value);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_SB(inst.bits, static_cast<uint8_t>(value), addr);
    }
    break;

    case CPU_OP_SH:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_WRITE>(addr);

      const uint32_t value = ReadReg(inst.i.rt);
      cpu_write_memory_halfword(addr, value);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_SH(inst.bits, static_cast<uint16_t>(value), addr);
    }
    break;

    case CPU_OP_SW:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_WRITE>(addr);

      const uint32_t value = ReadReg(inst.i.rt);
      cpu_write_memory_word(addr, value);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_SW(inst.bits, value, addr);
    }
    break;

    case CPU_OP_SWL:
    case CPU_OP_SWR:
    {
      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      const VirtualMemoryAddress aligned_addr = addr & ~UINT32_C(3);
      if constexpr (debug)
        Cop0DataBreakpointCheck<MEMORY_ACCESS_TYPE_WRITE>(aligned_addr);

      const uint32_t reg_value = ReadReg(inst.i.rt);
      const uint8_t shift = (static_cast<uint8_t>(addr) & uint8_t(3)) * uint8_t(8);
      uint32_t mem_value;
      if (!cpu_read_memory_word(aligned_addr, &mem_value))
        return;

      uint32_t new_value;
      if (inst.op == CPU_OP_SWL)
      {
        const uint32_t mem_mask = UINT32_C(0xFFFFFF00) << shift;
        new_value = (mem_value & mem_mask) | (reg_value >> (24 - shift));
      }
      else
      {
        const uint32_t mem_mask = UINT32_C(0x00FFFFFF) >> (24 - shift);
        new_value = (mem_value & mem_mask) | (reg_value << shift);
      }

      cpu_write_memory_word(aligned_addr, new_value);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_SW(inst.bits, new_value, addr);
    }
    break;

    case CPU_OP_J:
    {
      g_state.next_instruction_is_branch_delay_slot = true;
      Branch((g_state.regs.pc & UINT32_C(0xF0000000)) | (inst.j.target << 2));
    }
    break;

    case CPU_OP_JAL:
    {
      WriteReg(CPU_REG_RA, g_state.regs.npc);
      g_state.next_instruction_is_branch_delay_slot = true;
      Branch((g_state.regs.pc & UINT32_C(0xF0000000)) | (inst.j.target << 2));
    }
    break;

    case CPU_OP_BEQ:
    {
      // We're still flagged as a branch delay slot even if the branch isn't taken.
      g_state.next_instruction_is_branch_delay_slot = true;
      const bool branch = (ReadReg(inst.i.rs) == ReadReg(inst.i.rt));
      if (branch)
        Branch(g_state.regs.pc + (CPU_INSTRUCTION_IMM_SEXT32(inst) << 2));
    }
    break;

    case CPU_OP_BNE:
    {
      g_state.next_instruction_is_branch_delay_slot = true;
      const bool branch = (ReadReg(inst.i.rs) != ReadReg(inst.i.rt));
      if (branch)
        Branch(g_state.regs.pc + (CPU_INSTRUCTION_IMM_SEXT32(inst) << 2));
    }
    break;

    case CPU_OP_BGTZ:
    {
      g_state.next_instruction_is_branch_delay_slot = true;
      const bool branch = (static_cast<int32_t>(ReadReg(inst.i.rs)) > 0);
      if (branch)
        Branch(g_state.regs.pc + (CPU_INSTRUCTION_IMM_SEXT32(inst) << 2));
    }
    break;

    case CPU_OP_BLEZ:
    {
      g_state.next_instruction_is_branch_delay_slot = true;
      const bool branch = (static_cast<int32_t>(ReadReg(inst.i.rs)) <= 0);
      if (branch)
        Branch(g_state.regs.pc + (CPU_INSTRUCTION_IMM_SEXT32(inst) << 2));
    }
    break;

    case CPU_OP_B:
    {
      g_state.next_instruction_is_branch_delay_slot = true;
      const uint8_t rt = static_cast<uint8_t>(inst.i.rt);

      // bgez is the inverse of bltz, so simply do ltz and xor the result
      const bool bgez = static_cast<bool>(rt & uint8_t(1));
      const bool branch = (static_cast<int32_t>(ReadReg(inst.i.rs)) < 0) ^ bgez;

      // register is still linked even if the branch isn't taken
      const bool link = (rt & uint8_t(0x1E)) == uint8_t(0x10);
      if (link)
        WriteReg(CPU_REG_RA, g_state.regs.npc);

      if (branch)
        Branch(g_state.regs.pc + (CPU_INSTRUCTION_IMM_SEXT32(inst) << 2));
    }
    break;

    case CPU_OP_COP0:
    {
      if (InUserMode() && !g_state.cop0_regs.sr.CU0)
      {
        RaiseException(CPU_EXCEPTION_CPU);
        return;
      }

      if (CPU_INSTRUCTION_IS_COP_COMMON(inst))
      {
        switch (CPU_INSTRUCTION_COP_COMMON_OP(inst))
        {
          case CPU_COP_MFCN:
          {
            const uint32_t value = ReadCop0Reg(static_cast<Cop0Reg>(inst.r.rd));

            if constexpr (pgxp_mode == PGXP_MODE_CPU)
              PGXP::CPU_MFC0(inst.bits, value);

            WriteRegDelayed(inst.r.rt, value);
          }
          break;

          case CPU_COP_MTCN:
          {
            WriteCop0Reg(static_cast<Cop0Reg>(inst.r.rd), ReadReg(inst.r.rt));

            if constexpr (pgxp_mode == PGXP_MODE_CPU)
              PGXP::CPU_MTC0(inst.bits, ReadCop0Reg(static_cast<Cop0Reg>(inst.r.rd)), ReadReg(inst.i.rt));
          }
          break;

          default:
            break;
        }
      }
      else
      {
        switch (CPU_INSTRUCTION_COP0_OP(inst))
        {
          case CPU_COP0_RFE:
          {
            // restore mode
            g_state.cop0_regs.sr.mode_bits =
              (g_state.cop0_regs.sr.mode_bits & UINT32_C(0b110000)) | (g_state.cop0_regs.sr.mode_bits >> 2);
            CheckForPendingInterrupt();
          }
          break;

          case CPU_COP0_TLBR:
          case CPU_COP0_TLBWI:
          case CPU_COP0_TLBWR:
          case CPU_COP0_TLBP:
            RaiseException(CPU_EXCEPTION_RI);
            break;

          default:
            break;
        }
      }
    }
    break;

    case CPU_OP_COP2:
    {
      if (!g_state.cop0_regs.sr.CE2)
      {
        RaiseException(CPU_EXCEPTION_CPU);
        return;
      }

      StallUntilGTEComplete();

      if (CPU_INSTRUCTION_IS_COP_COMMON(inst))
      {
        // TODO: Combine with cop0.
        switch (CPU_INSTRUCTION_COP_COMMON_OP(inst))
        {
          case CPU_COP_CFCN:
          {
            const uint32_t value = GTE::ReadRegister(static_cast<uint32_t>(inst.r.rd) + 32);
            WriteRegDelayed(inst.r.rt, value);

            if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
              PGXP::CPU_CFC2(inst.bits, value, value);
          }
          break;

          case CPU_COP_CTCN:
          {
            const uint32_t value = ReadReg(inst.r.rt);
            GTE::WriteRegister(static_cast<uint32_t>(inst.r.rd) + 32, value);

            if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
              PGXP::CPU_CTC2(inst.bits, value, value);
          }
          break;

          case CPU_COP_MFCN:
          {
            const uint32_t value = GTE::ReadRegister(static_cast<uint32_t>(inst.r.rd));
            WriteRegDelayed(inst.r.rt, value);

            if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
              PGXP::CPU_MFC2(inst.bits, value, value);
          }
          break;

          case CPU_COP_MTCN:
          {
            const uint32_t value = ReadReg(inst.r.rt);
            GTE::WriteRegister(static_cast<uint32_t>(inst.r.rd), value);

            if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
              PGXP::CPU_MTC2(inst.bits, value, value);
          }
          break;

          default:
            break;
        }
      }
      else
      {
        GTE::ExecuteInstruction(inst.bits);
      }
    }
    break;

    case CPU_OP_LWC2:
    {
      if (!g_state.cop0_regs.sr.CE2)
      {
        RaiseException(CPU_EXCEPTION_CPU);
        return;
      }

      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      uint32_t value;
      if (!cpu_read_memory_word(addr, &value))
        return;

      StallUntilGTEComplete();
      GTE::WriteRegister(static_cast<uint32_t>(static_cast<uint8_t>(inst.i.rt)), value);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_LWC2(inst.bits, value, addr);
    }
    break;

    case CPU_OP_SWC2:
    {
      if (!g_state.cop0_regs.sr.CE2)
      {
        RaiseException(CPU_EXCEPTION_CPU);
        return;
      }

      StallUntilGTEComplete();

      const VirtualMemoryAddress addr = ReadReg(inst.i.rs) + CPU_INSTRUCTION_IMM_SEXT32(inst);
      const uint32_t value = GTE::ReadRegister(static_cast<uint32_t>(static_cast<uint8_t>(inst.i.rt)));
      cpu_write_memory_word(addr, value);

      if constexpr (pgxp_mode >= PGXP_MODE_MEMORY)
        PGXP::CPU_SWC2(inst.bits, value, addr);
    }
    break;

      // swc0/lwc0/cop1/cop3 are essentially no-ops
    case CPU_OP_COP1:
    case CPU_OP_COP3:
    case CPU_OP_LWC0:
    case CPU_OP_LWC1:
    case CPU_OP_LWC3:
    case CPU_OP_SWC0:
    case CPU_OP_SWC1:
    case CPU_OP_SWC3:
    {
    }
    break;

      // everything else is reserved/invalid
    default:
    {
      uint32_t ram_value;
      if (cpu_safe_read_instruction(g_state.current_instruction_pc, &ram_value) &&
          ram_value != g_state.current_instruction.bits)
      {
        g_state.current_instruction.bits = ram_value;
        goto restart_instruction;
      }

      RaiseException(CPU_EXCEPTION_RI);
    }
    break;
  }
}

void DispatchInterrupt()
{
  // If the instruction we're about to execute is a GTE instruction, delay dispatching the interrupt until the next
  // instruction. For some reason, if we don't do this, we end up with incorrectly sorted polygons and flickering..
  cpu_safe_read_instruction(g_state.regs.pc, &g_state.next_instruction.bits);
  if (g_state.next_instruction.op == CPU_OP_COP2 && !CPU_INSTRUCTION_IS_COP_COMMON(g_state.next_instruction))
  {
    StallUntilGTEComplete();
    GTE::ExecuteInstruction(g_state.next_instruction.bits);
  }

  // Interrupt raising occurs before the start of the instruction.
  RaiseException(
    CPU_COP0_CAUSE_FOR_EXCEPTION(CPU_EXCEPTION_INT, g_state.next_instruction_is_branch_delay_slot,
                                                g_state.branch_was_taken, g_state.next_instruction.cop.cop_n),
    g_state.regs.pc);
}

void UpdateDebugDispatcherFlag()
{
  // TODO: cop0 breakpoints
  const auto& dcic = g_state.cop0_regs.dcic;
  const bool has_cop0_breakpoints =
    dcic.super_master_enable_1 && dcic.super_master_enable_2 && dcic.execution_breakpoint_enable;
  const bool use_debug_dispatcher = has_cop0_breakpoints;
  if (use_debug_dispatcher == g_state.use_debug_dispatcher)
    return;

  g_state.use_debug_dispatcher = use_debug_dispatcher;
  ForceDispatcherExit();
}

void ForceDispatcherExit()
{
  // zero the downcount so we break out and switch
  g_state.downcount = 0;
  g_state.frame_done = true;
}

void ClearBreakpoints()
{
  s_last_breakpoint_check_pc = INVALID_BREAKPOINT_PC;
  UpdateDebugDispatcherFlag();
}

ALWAYS_INLINE_RELEASE static bool BreakpointCheck()
{
  const uint32_t pc = g_state.regs.pc;
  // we don't want to trigger the same breakpoint which just paused us repeatedly.
  if (pc == s_last_breakpoint_check_pc)
    return false;
  s_last_breakpoint_check_pc = pc;
  return false;
}

template<PGXPMode pgxp_mode, bool debug>
static void ExecuteImpl()
{
  g_using_interpreter = true;
  g_state.frame_done = false;
  while (!g_state.frame_done)
  {
    timing_events_update_cpu_downcount();

    while (g_state.pending_ticks < g_state.downcount)
    {
      if (HasPendingInterrupt() && !g_state.interrupt_delay)
        DispatchInterrupt();

      if constexpr (debug)
      {
        Cop0ExecutionBreakpointCheck();

	// continue is measurably faster than break on msvc for some reason
        if (BreakpointCheck())
          continue;
      }

      g_state.interrupt_delay = false;
      g_state.pending_ticks++;

      // now executing the instruction we previously fetched
      g_state.current_instruction.bits = g_state.next_instruction.bits;
      g_state.current_instruction_pc = g_state.regs.pc;
      g_state.current_instruction_in_branch_delay_slot = g_state.next_instruction_is_branch_delay_slot;
      g_state.current_instruction_was_branch_taken = g_state.branch_was_taken;
      g_state.next_instruction_is_branch_delay_slot = false;
      g_state.branch_was_taken = false;
      g_state.exception_raised = false;

      // fetch the next instruction - even if this fails, it'll still refetch on the flush so we can continue
      if (!cpu_fetch_instruction())
        continue;

      // execute the instruction we previously fetched
      ExecuteInstruction<pgxp_mode, debug>();

      // next load delay
      UpdateLoadDelay();
    }

    timing_events_run();
  }
}

void Execute()
{
  if (g_settings.gpu_pgxp_enable)
  {
    if (g_settings.gpu_pgxp_cpu)
      ExecuteImpl<PGXP_MODE_CPU, false>();
    else
      ExecuteImpl<PGXP_MODE_MEMORY, false>();
  }
  else
  {
    ExecuteImpl<PGXP_MODE_DISABLED, false>();
  }
}

void ExecuteDebug()
{
  if (g_settings.gpu_pgxp_enable)
  {
    if (g_settings.gpu_pgxp_cpu)
      ExecuteImpl<PGXP_MODE_CPU, true>();
    else
      ExecuteImpl<PGXP_MODE_MEMORY, true>();
  }
  else
  {
    ExecuteImpl<PGXP_MODE_DISABLED, true>();
  }
}

namespace CodeCache {

template<PGXPMode pgxp_mode>
void InterpretCachedBlock(const CodeBlock& block)
{
  // set up the state so we've already fetched the instruction
  g_state.regs.npc = block.GetPC() + 4;

  for (const CodeBlockInstruction& cbi : block.instructions)
  {
    g_state.pending_ticks++;

    // now executing the instruction we previously fetched
    g_state.current_instruction.bits = cbi.instruction.bits;
    g_state.current_instruction_pc = cbi.pc;
    g_state.current_instruction_in_branch_delay_slot = cbi.is_branch_delay_slot;
    g_state.current_instruction_was_branch_taken = g_state.branch_was_taken;
    g_state.branch_was_taken = false;
    g_state.exception_raised = false;

    // update pc
    g_state.regs.pc = g_state.regs.npc;
    g_state.regs.npc += 4;

    // execute the instruction we previously fetched
    ExecuteInstruction<pgxp_mode, false>();

    // next load delay
    UpdateLoadDelay();

    if (g_state.exception_raised)
      break;
  }

  // cleanup so the interpreter can kick in if needed
  g_state.next_instruction_is_branch_delay_slot = false;
}

template void InterpretCachedBlock<PGXP_MODE_DISABLED>(const CodeBlock& block);
template void InterpretCachedBlock<PGXP_MODE_MEMORY>(const CodeBlock& block);
template void InterpretCachedBlock<PGXP_MODE_CPU>(const CodeBlock& block);

template<PGXPMode pgxp_mode>
void InterpretUncachedBlock()
{
  g_state.regs.npc = g_state.regs.pc;
  if (!cpu_fetch_instruction_uncached())
    return;

  // At this point, pc contains the last address executed (in the previous block). The instruction has not been fetched
  // yet. pc shouldn't be updated until the fetch occurs, that way the exception occurs in the delay slot.
  bool in_branch_delay_slot = false;
  for (;;)
  {
    g_state.pending_ticks++;

    // now executing the instruction we previously fetched
    g_state.current_instruction.bits = g_state.next_instruction.bits;
    g_state.current_instruction_pc = g_state.regs.pc;
    g_state.current_instruction_in_branch_delay_slot = g_state.next_instruction_is_branch_delay_slot;
    g_state.current_instruction_was_branch_taken = g_state.branch_was_taken;
    g_state.next_instruction_is_branch_delay_slot = false;
    g_state.branch_was_taken = false;
    g_state.exception_raised = false;

    // Fetch the next instruction, except if we're in a branch delay slot. The "fetch" is done in the next block.
    const bool branch = IsBranchInstruction(g_state.current_instruction);
    if (!g_state.current_instruction_in_branch_delay_slot || branch)
    {
      if (!cpu_fetch_instruction_uncached())
        break;
    }
    else
    {
      g_state.regs.pc = g_state.regs.npc;
    }

    // execute the instruction we previously fetched
    ExecuteInstruction<pgxp_mode, false>();

    // next load delay
    UpdateLoadDelay();

    if (g_state.exception_raised || (!branch && in_branch_delay_slot) ||
        IsExitBlockInstruction(g_state.current_instruction))
    {
      break;
    }

    in_branch_delay_slot = branch;
  }
}

template void InterpretUncachedBlock<PGXP_MODE_DISABLED>();
template void InterpretUncachedBlock<PGXP_MODE_MEMORY>();
template void InterpretUncachedBlock<PGXP_MODE_CPU>();

} // namespace CodeCache

namespace Recompiler::Thunks {

bool InterpretInstruction()
{
  ExecuteInstruction<PGXP_MODE_DISABLED, false>();
  return g_state.exception_raised;
}

bool InterpretInstructionPGXP()
{
  ExecuteInstruction<PGXP_MODE_MEMORY, false>();
  return g_state.exception_raised;
}

} // namespace Recompiler::Thunks

} // namespace CPU

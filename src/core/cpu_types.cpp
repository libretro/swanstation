#include "cpu_types.h"
#include <array>

namespace CPU {
bool IsNopInstruction(const Instruction& instruction)
{
  // TODO: Handle other types of nop.
  return (instruction.bits == 0);
}

bool IsBranchInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case CPU_OP_J:
    case CPU_OP_JAL:
    case CPU_OP_B:
    case CPU_OP_BEQ:
    case CPU_OP_BGTZ:
    case CPU_OP_BLEZ:
    case CPU_OP_BNE:
      return true;

    case CPU_OP_FUNCT:
    {
      switch (instruction.r.funct)
      {
        case CPU_FUNCT_JR:
        case CPU_FUNCT_JALR:
          return true;

        default:
          return false;
      }
    }

    default:
      return false;
  }
}

bool IsUnconditionalBranchInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case CPU_OP_J:
    case CPU_OP_JAL:
    case CPU_OP_B:
      return true;

    case CPU_OP_BEQ:
    {
      if (instruction.i.rs == CPU_REG_ZERO && instruction.i.rt == CPU_REG_ZERO)
        return true;
      else
        return false;
    }
    break;

    case CPU_OP_FUNCT:
    {
      switch (instruction.r.funct)
      {
        case CPU_FUNCT_JR:
        case CPU_FUNCT_JALR:
          return true;

        default:
          return false;
      }
    }

    default:
      return false;
  }
}

bool IsDirectBranchInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case CPU_OP_J:
    case CPU_OP_JAL:
    case CPU_OP_B:
    case CPU_OP_BEQ:
    case CPU_OP_BGTZ:
    case CPU_OP_BLEZ:
    case CPU_OP_BNE:
      return true;

    default:
      return false;
  }
}

VirtualMemoryAddress GetDirectBranchTarget(const Instruction& instruction, VirtualMemoryAddress instruction_pc)
{
  const VirtualMemoryAddress pc = instruction_pc + 4;

  switch (instruction.op)
  {
    case CPU_OP_J:
    case CPU_OP_JAL:
      return (pc & UINT32_C(0xF0000000)) | (instruction.j.target << 2);

    case CPU_OP_B:
    case CPU_OP_BEQ:
    case CPU_OP_BGTZ:
    case CPU_OP_BLEZ:
    case CPU_OP_BNE:
      return (pc + (CPU_INSTRUCTION_IMM_SEXT32(instruction) << 2));

    default:
      return pc;
  }
}

bool IsCallInstruction(const Instruction& instruction)
{
  return (instruction.op == CPU_OP_FUNCT && instruction.r.funct == CPU_FUNCT_JALR) ||
         (instruction.op == CPU_OP_JAL);
}

bool IsReturnInstruction(const Instruction& instruction)
{
  if (instruction.op != CPU_OP_FUNCT)
    return false;

  // j(al)r ra
  if (instruction.r.funct == CPU_FUNCT_JR || instruction.r.funct == CPU_FUNCT_JALR)
    return (instruction.r.rs == CPU_REG_RA);

  return false;
}

bool IsMemoryLoadInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case CPU_OP_LB:
    case CPU_OP_LH:
    case CPU_OP_LW:
    case CPU_OP_LBU:
    case CPU_OP_LHU:
    case CPU_OP_LWL:
    case CPU_OP_LWR:
      return true;

    case CPU_OP_LWC2:
      return true;

    default:
      return false;
  }
}

bool IsMemoryStoreInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case CPU_OP_SB:
    case CPU_OP_SH:
    case CPU_OP_SW:
    case CPU_OP_SWL:
    case CPU_OP_SWR:
      return true;

    case CPU_OP_SWC2:
      return true;

    default:
      return false;
  }
}

std::optional<VirtualMemoryAddress> GetLoadStoreEffectiveAddress(const Instruction& instruction, const Registers* regs)
{
  switch (instruction.op)
  {
    case CPU_OP_LB:
    case CPU_OP_LH:
    case CPU_OP_LW:
    case CPU_OP_LBU:
    case CPU_OP_LHU:
    case CPU_OP_LWC2:
    case CPU_OP_SB:
    case CPU_OP_SH:
    case CPU_OP_SW:
    case CPU_OP_SWC2:
      return (regs->r[static_cast<uint32_t>(instruction.i.rs)] + CPU_INSTRUCTION_IMM_SEXT32(instruction));

    case CPU_OP_LWL:
    case CPU_OP_LWR:
    case CPU_OP_SWL:
    case CPU_OP_SWR:
      return (regs->r[static_cast<uint32_t>(instruction.i.rs)] + CPU_INSTRUCTION_IMM_SEXT32(instruction)) & ~UINT32_C(3);

    default:
      return std::nullopt;
  }
}

bool InstructionHasLoadDelay(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case CPU_OP_LB:
    case CPU_OP_LH:
    case CPU_OP_LW:
    case CPU_OP_LBU:
    case CPU_OP_LHU:
    case CPU_OP_LWL:
    case CPU_OP_LWR:
      return true;

    case CPU_OP_COP0:
    case CPU_OP_COP2:
    {
      if (CPU_INSTRUCTION_IS_COP_COMMON(instruction))
      {
        const CopCommonInstruction common_op = CPU_INSTRUCTION_COP_COMMON_OP(instruction);
        return (common_op == CPU_COP_CFCN || common_op == CPU_COP_MFCN);
      }

      return false;
    }

    default:
      return false;
  }
}

bool IsExitBlockInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case CPU_OP_FUNCT:
    {
      switch (instruction.r.funct)
      {
        case CPU_FUNCT_SYSCALL:
        case CPU_FUNCT_BREAK:
          return true;

        default:
          return false;
      }
    }

    default:
      return false;
  }
}

bool CanInstructionTrap(const Instruction& instruction, bool in_user_mode)
{
  switch (instruction.op)
  {
    case CPU_OP_LUI:
    case CPU_OP_ANDI:
    case CPU_OP_ORI:
    case CPU_OP_XORI:
    case CPU_OP_ADDIU:
    case CPU_OP_SLTI:
    case CPU_OP_SLTIU:
      return false;

    case CPU_OP_COP0:
    case CPU_OP_COP2:
    case CPU_OP_LWC2:
    case CPU_OP_SWC2:
      return in_user_mode;

      // swc0/lwc0/cop1/cop3 are essentially no-ops
    case CPU_OP_COP1:
    case CPU_OP_COP3:
    case CPU_OP_LWC0:
    case CPU_OP_LWC1:
    case CPU_OP_LWC3:
    case CPU_OP_SWC0:
    case CPU_OP_SWC1:
    case CPU_OP_SWC3:
      return false;

    case CPU_OP_ADDI:
    case CPU_OP_LB:
    case CPU_OP_LH:
    case CPU_OP_LW:
    case CPU_OP_LBU:
    case CPU_OP_LHU:
    case CPU_OP_LWL:
    case CPU_OP_LWR:
    case CPU_OP_SB:
    case CPU_OP_SH:
    case CPU_OP_SW:
    case CPU_OP_SWL:
    case CPU_OP_SWR:
      return true;

      // These can fault on the branch address. Perhaps we should move this to the next instruction?
    case CPU_OP_J:
    case CPU_OP_JAL:
    case CPU_OP_B:
    case CPU_OP_BEQ:
    case CPU_OP_BGTZ:
    case CPU_OP_BLEZ:
    case CPU_OP_BNE:
      return false;

    case CPU_OP_FUNCT:
    {
      switch (instruction.r.funct)
      {
        case CPU_FUNCT_SLL:
        case CPU_FUNCT_SRL:
        case CPU_FUNCT_SRA:
        case CPU_FUNCT_SLLV:
        case CPU_FUNCT_SRLV:
        case CPU_FUNCT_SRAV:
        case CPU_FUNCT_AND:
        case CPU_FUNCT_OR:
        case CPU_FUNCT_XOR:
        case CPU_FUNCT_NOR:
        case CPU_FUNCT_ADDU:
        case CPU_FUNCT_SUBU:
        case CPU_FUNCT_SLT:
        case CPU_FUNCT_SLTU:
        case CPU_FUNCT_MFHI:
        case CPU_FUNCT_MTHI:
        case CPU_FUNCT_MFLO:
        case CPU_FUNCT_MTLO:
        case CPU_FUNCT_MULT:
        case CPU_FUNCT_MULTU:
        case CPU_FUNCT_DIV:
        case CPU_FUNCT_DIVU:
          return false;

        case CPU_FUNCT_JR:
        case CPU_FUNCT_JALR:
          return true;

        case CPU_FUNCT_ADD:
        case CPU_FUNCT_SUB:
        case CPU_FUNCT_SYSCALL:
        case CPU_FUNCT_BREAK:
        default:
          return true;
      }
    }

    default:
      return true;
  }
}

bool IsInvalidInstruction(const Instruction& instruction)
{
  // TODO
  return true;
}

} // namespace CPU

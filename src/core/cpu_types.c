#include "cpu_types.h"

uint32_t cpu_instruction_flags(cpu_instruction_t inst)
{
   switch (inst.op)
   {
      case CPU_OP_J:
      case CPU_OP_JAL:
      case CPU_OP_B:
      case CPU_OP_BEQ:
      case CPU_OP_BNE:
      case CPU_OP_BLEZ:
      case CPU_OP_BGTZ:
         return CPU_INSTRUCTION_BRANCH | CPU_INSTRUCTION_DIRECT_BRANCH;

      case CPU_OP_FUNCT:
         switch (inst.r.funct)
         {
            case CPU_FUNCT_JR:
            case CPU_FUNCT_JALR:
               return CPU_INSTRUCTION_BRANCH;

            case CPU_FUNCT_SYSCALL:
            case CPU_FUNCT_BREAK:
               return CPU_INSTRUCTION_EXIT_BLOCK;

            default:
               return 0;
         }

      case CPU_OP_LB:
      case CPU_OP_LH:
      case CPU_OP_LW:
      case CPU_OP_LBU:
      case CPU_OP_LHU:
      case CPU_OP_LWL:
      case CPU_OP_LWR:
         return CPU_INSTRUCTION_LOAD | CPU_INSTRUCTION_LOAD_DELAY;

      case CPU_OP_LWC2:
         return CPU_INSTRUCTION_LOAD;

      case CPU_OP_SB:
      case CPU_OP_SH:
      case CPU_OP_SW:
      case CPU_OP_SWL:
      case CPU_OP_SWR:
      case CPU_OP_SWC2:
         return CPU_INSTRUCTION_STORE;

      case CPU_OP_COP0:
      case CPU_OP_COP2:
         if (CPU_INSTRUCTION_IS_COP_COMMON(inst)
               && (CPU_INSTRUCTION_COP_COMMON_OP(inst) == CPU_COP_CFCN
                     || CPU_INSTRUCTION_COP_COMMON_OP(inst) == CPU_COP_MFCN))
            return CPU_INSTRUCTION_LOAD_DELAY;
         return 0;

      default:
         return 0;
   }
}

bool cpu_instruction_can_trap(cpu_instruction_t inst, bool in_user_mode)
{
   switch (inst.op)
   {
      case CPU_OP_LUI:
      case CPU_OP_ANDI:
      case CPU_OP_ORI:
      case CPU_OP_XORI:
      case CPU_OP_ADDIU:
      case CPU_OP_SLTI:
      case CPU_OP_SLTIU:
      /* These can only fault at the address they branch to. */
      case CPU_OP_J:
      case CPU_OP_JAL:
      case CPU_OP_B:
      case CPU_OP_BEQ:
      case CPU_OP_BGTZ:
      case CPU_OP_BLEZ:
      case CPU_OP_BNE:
      /* These do next to nothing. */
      case CPU_OP_COP1:
      case CPU_OP_COP3:
      case CPU_OP_LWC0:
      case CPU_OP_LWC1:
      case CPU_OP_LWC3:
      case CPU_OP_SWC0:
      case CPU_OP_SWC1:
      case CPU_OP_SWC3:
         return false;

      case CPU_OP_COP0:
      case CPU_OP_COP2:
      case CPU_OP_LWC2:
      case CPU_OP_SWC2:
         return in_user_mode;

      case CPU_OP_FUNCT:
         switch (inst.r.funct)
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

            default:
               return true;
         }

      default:
         return true;
   }
}

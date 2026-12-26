#ifndef SWANSTATION_CORE_CPU_TYPES_H
#define SWANSTATION_CORE_CPU_TYPES_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"

/* Takes the cached/uncached and user/kernel bits off an address. */
#define CPU_PHYSICAL_MEMORY_ADDRESS_MASK 0x1FFFFFFFu
#define CPU_INSTRUCTION_SIZE             4u
#define CPU_VIRTUAL_TO_PHYSICAL(address) ((address) & CPU_PHYSICAL_MEMORY_ADDRESS_MASK)

enum cpu_segment
{
   CPU_SEGMENT_KUSEG = 0, /* virtual memory */
   CPU_SEGMENT_KSEG0,     /* physical memory cached */
   CPU_SEGMENT_KSEG1,     /* physical memory uncached */
   CPU_SEGMENT_KSEG2
};
#define CPU_SEGMENT_FOR_ADDRESS(address) \
   (((address) < 0x80000000u) ? CPU_SEGMENT_KUSEG : ((address) < 0xA0000000u) ? CPU_SEGMENT_KSEG0 \
    : ((address) < 0xC0000000u) ? CPU_SEGMENT_KSEG1 : CPU_SEGMENT_KSEG2)

/* The enumerations below are stored in fields narrower than an int: each
 * has an integer type of the width it is stored in. */

typedef uint8_t cpu_reg_t;
enum
{
   CPU_REG_ZERO,
   CPU_REG_AT,
   CPU_REG_V0,
   CPU_REG_V1,
   CPU_REG_A0,
   CPU_REG_A1,
   CPU_REG_A2,
   CPU_REG_A3,
   CPU_REG_T0,
   CPU_REG_T1,
   CPU_REG_T2,
   CPU_REG_T3,
   CPU_REG_T4,
   CPU_REG_T5,
   CPU_REG_T6,
   CPU_REG_T7,
   CPU_REG_S0,
   CPU_REG_S1,
   CPU_REG_S2,
   CPU_REG_S3,
   CPU_REG_S4,
   CPU_REG_S5,
   CPU_REG_S6,
   CPU_REG_S7,
   CPU_REG_T8,
   CPU_REG_T9,
   CPU_REG_K0,
   CPU_REG_K1,
   CPU_REG_GP,
   CPU_REG_SP,
   CPU_REG_FP,
   CPU_REG_RA,
   /* not accessible to instructions */
   CPU_REG_HI,
   CPU_REG_LO,
   CPU_REG_PC,
   CPU_REG_NPC,
   CPU_REG_COUNT
};

typedef uint8_t cpu_instruction_op_t;
enum
{
   CPU_OP_FUNCT = 0,
   CPU_OP_B = 1, /* i.rt 0 - bltz, 1 - bgez, 16 - bltzal, 17 - bgezal */
   CPU_OP_J = 2,
   CPU_OP_JAL = 3,
   CPU_OP_BEQ = 4,
   CPU_OP_BNE = 5,
   CPU_OP_BLEZ = 6,
   CPU_OP_BGTZ = 7,
   CPU_OP_ADDI = 8,
   CPU_OP_ADDIU = 9,
   CPU_OP_SLTI = 10,
   CPU_OP_SLTIU = 11,
   CPU_OP_ANDI = 12,
   CPU_OP_ORI = 13,
   CPU_OP_XORI = 14,
   CPU_OP_LUI = 15,
   CPU_OP_COP0 = 16,
   CPU_OP_COP1 = 17,
   CPU_OP_COP2 = 18,
   CPU_OP_COP3 = 19,
   CPU_OP_LB = 32,
   CPU_OP_LH = 33,
   CPU_OP_LWL = 34,
   CPU_OP_LW = 35,
   CPU_OP_LBU = 36,
   CPU_OP_LHU = 37,
   CPU_OP_LWR = 38,
   CPU_OP_SB = 40,
   CPU_OP_SH = 41,
   CPU_OP_SWL = 42,
   CPU_OP_SW = 43,
   CPU_OP_SWR = 46,
   CPU_OP_LWC0 = 48,
   CPU_OP_LWC1 = 49,
   CPU_OP_LWC2 = 50,
   CPU_OP_LWC3 = 51,
   CPU_OP_SWC0 = 56,
   CPU_OP_SWC1 = 57,
   CPU_OP_SWC2 = 58,
   CPU_OP_SWC3 = 59
};

typedef uint8_t cpu_instruction_funct_t;
enum
{
   CPU_FUNCT_SLL = 0,
   CPU_FUNCT_SRL = 2,
   CPU_FUNCT_SRA = 3,
   CPU_FUNCT_SLLV = 4,
   CPU_FUNCT_SRLV = 6,
   CPU_FUNCT_SRAV = 7,
   CPU_FUNCT_JR = 8,
   CPU_FUNCT_JALR = 9,
   CPU_FUNCT_SYSCALL = 12,
   CPU_FUNCT_BREAK = 13,
   CPU_FUNCT_MFHI = 16,
   CPU_FUNCT_MTHI = 17,
   CPU_FUNCT_MFLO = 18,
   CPU_FUNCT_MTLO = 19,
   CPU_FUNCT_MULT = 24,
   CPU_FUNCT_MULTU = 25,
   CPU_FUNCT_DIV = 26,
   CPU_FUNCT_DIVU = 27,
   CPU_FUNCT_ADD = 32,
   CPU_FUNCT_ADDU = 33,
   CPU_FUNCT_SUB = 34,
   CPU_FUNCT_SUBU = 35,
   CPU_FUNCT_AND = 36,
   CPU_FUNCT_OR = 37,
   CPU_FUNCT_XOR = 38,
   CPU_FUNCT_NOR = 39,
   CPU_FUNCT_SLT = 42,
   CPU_FUNCT_SLTU = 43
};

typedef uint32_t cpu_cop_common_instruction_t;
enum
{
   CPU_COP_MFCN = 0x0,
   CPU_COP_CFCN = 0x2,
   CPU_COP_MTCN = 0x4,
   CPU_COP_CTCN = 0x6
};

typedef uint32_t cpu_cop0_instruction_t;
enum
{
   CPU_COP0_TLBR = 0x01,
   CPU_COP0_TLBWI = 0x02,
   CPU_COP0_TLBWR = 0x04,
   CPU_COP0_TLBP = 0x08,
   CPU_COP0_RFE = 0x10
};

typedef uint8_t cpu_cop0_reg_t;
enum
{
   CPU_COP0_REG_BPC = 3,
   CPU_COP0_REG_BDA = 5,
   CPU_COP0_REG_JUMPDEST = 6,
   CPU_COP0_REG_DCIC = 7,
   CPU_COP0_REG_BADVADDR = 8,
   CPU_COP0_REG_BDAM = 9,
   CPU_COP0_REG_BPCM = 11,
   CPU_COP0_REG_SR = 12,
   CPU_COP0_REG_CAUSE = 13,
   CPU_COP0_REG_EPC = 14,
   CPU_COP0_REG_PRID = 15
};

typedef uint8_t cpu_exception_t;
enum
{
   CPU_EXCEPTION_INT = 0x00, /* interrupt */
   CPU_EXCEPTION_MOD = 0x01, /* tlb modification */
   CPU_EXCEPTION_TLBL = 0x02, /* tlb load */
   CPU_EXCEPTION_TLBS = 0x03, /* tlb store */
   CPU_EXCEPTION_ADEL = 0x04, /* address error, data load/instruction fetch */
   CPU_EXCEPTION_ADES = 0x05, /* address error, data store */
   CPU_EXCEPTION_IBE = 0x06, /* bus error on instruction fetch */
   CPU_EXCEPTION_DBE = 0x07, /* bus error on data load/store */
   CPU_EXCEPTION_SYSCALL = 0x08, /* system call instruction */
   CPU_EXCEPTION_BP = 0x09, /* break instruction */
   CPU_EXCEPTION_RI = 0x0A, /* reserved instruction */
   CPU_EXCEPTION_CPU = 0x0B, /* coprocessor unusable */
   CPU_EXCEPTION_OV = 0x0C /* arithmetic overflow */
};

/* One instruction word, by the fields of each of its encodings. */
typedef union cpu_instruction
{
   uint32_t bits;
   struct
   {
#ifdef MSB_FIRST
      uint32_t op : 6;
      uint32_t    : 26;
#else
      uint32_t    : 26;
      uint32_t op : 6;
#endif
   };
   struct
   {
#ifdef MSB_FIRST
      uint32_t     : 6;
      uint32_t rs  : 5;
      uint32_t rt  : 5;
      uint32_t imm : 16;
#else
      uint32_t imm : 16;
      uint32_t rt  : 5;
      uint32_t rs  : 5;
      uint32_t     : 6;
#endif
   } i;
   struct
   {
#ifdef MSB_FIRST
      uint32_t        : 6;
      uint32_t target : 26;
#else
      uint32_t target : 26;
      uint32_t        : 6;
#endif
   } j;
   struct
   {
#ifdef MSB_FIRST
      uint32_t       : 6;
      uint32_t rs    : 5;
      uint32_t rt    : 5;
      uint32_t rd    : 5;
      uint32_t shamt : 5;
      uint32_t funct : 6;
#else
      uint32_t funct : 6;
      uint32_t shamt : 5;
      uint32_t rd    : 5;
      uint32_t rt    : 5;
      uint32_t rs    : 5;
      uint32_t       : 6;
#endif
   } r;
   union
   {
      uint32_t bits;
      struct
      {
#ifdef MSB_FIRST
         uint32_t       : 4;
         uint32_t cop_n : 2;
         uint32_t       : 10;
         uint32_t imm16 : 16;
#else
         uint32_t imm16 : 16;
         uint32_t       : 10;
         uint32_t cop_n : 2;
         uint32_t       : 4;
#endif
      };
      struct
      {
#ifdef MSB_FIRST
         uint32_t       : 7;
         uint32_t imm25 : 25;
#else
         uint32_t imm25 : 25;
         uint32_t       : 7;
#endif
      };
   } cop;
} cpu_instruction_t;

#define CPU_INSTRUCTION_IMM_SEXT32(inst)  ((uint32_t)(int32_t)(int16_t)(inst).i.imm)
#define CPU_INSTRUCTION_IMM_ZEXT32(inst)  ((uint32_t)(inst).i.imm)
#define CPU_INSTRUCTION_IS_COP_COMMON(inst) (((inst).bits & ((uint32_t)1 << 25)) == 0)
#define CPU_INSTRUCTION_COP_COMMON_OP(inst) ((cpu_cop_common_instruction_t)(((inst).bits >> 21) & 0xFu))
#define CPU_INSTRUCTION_COP0_OP(inst)     ((cpu_cop0_instruction_t)((inst).bits & 0x3Fu))
#define CPU_INSTRUCTION_IS_COP2(inst) \
   ((inst).op == CPU_OP_COP2 || (inst).op == CPU_OP_LWC2 || (inst).op == CPU_OP_SWC2)

typedef struct cpu_registers
{
   union
   {
      uint32_t r[CPU_REG_COUNT];
      struct
      {
         uint32_t zero; /* r0 */
         uint32_t at;   /* r1 */
         uint32_t v0;   /* r2 */
         uint32_t v1;   /* r3 */
         uint32_t a0;   /* r4 */
         uint32_t a1;   /* r5 */
         uint32_t a2;   /* r6 */
         uint32_t a3;   /* r7 */
         uint32_t t0;   /* r8 */
         uint32_t t1;   /* r9 */
         uint32_t t2;   /* r10 */
         uint32_t t3;   /* r11 */
         uint32_t t4;   /* r12 */
         uint32_t t5;   /* r13 */
         uint32_t t6;   /* r14 */
         uint32_t t7;   /* r15 */
         uint32_t s0;   /* r16 */
         uint32_t s1;   /* r17 */
         uint32_t s2;   /* r18 */
         uint32_t s3;   /* r19 */
         uint32_t s4;   /* r20 */
         uint32_t s5;   /* r21 */
         uint32_t s6;   /* r22 */
         uint32_t s7;   /* r23 */
         uint32_t t8;   /* r24 */
         uint32_t t9;   /* r25 */
         uint32_t k0;   /* r26 */
         uint32_t k1;   /* r27 */
         uint32_t gp;   /* r28 */
         uint32_t sp;   /* r29 */
         uint32_t fp;   /* r30 */
         uint32_t ra;   /* r31 */
         /* not accessible to instructions */
         uint32_t hi;
         uint32_t lo;
         uint32_t pc;   /* while executing: the next instruction to execute, already fetched */
         uint32_t npc;  /* while executing: the next instruction to fetch */
      };
   };
} cpu_registers_t;

#define CPU_COP0_SR_WRITE_MASK              0xF27FFF3Fu
#define CPU_COP0_CAUSE_WRITE_MASK           0x00000300u
#define CPU_COP0_CAUSE_EXCEPTION_WRITE_MASK 0xF000007Cu
#define CPU_COP0_DCIC_WRITE_MASK            0xFF80F03Fu
#define CPU_COP0_DCIC_ANY_BREAKPOINTS_ENABLED_BITS \
   (((uint32_t)1 << 24) | ((uint32_t)1 << 26) | ((uint32_t)1 << 27) | ((uint32_t)1 << 28))
#define CPU_COP0_DCIC_MASTER_ENABLE_BITS    (((uint32_t)1 << 23) | ((uint32_t)1 << 31))

/* The cause register after an exception: its code, whether it was in a branch delay slot (BD) of a
 * branch that was taken (BT), and the coprocessor it came from. */
#define CPU_COP0_CAUSE_FOR_EXCEPTION(excode, BD, BT, CE) \
   ((((uint32_t)(excode) & 0x1Fu) << 2) | (((uint32_t)(CE) & 0x3u) << 28) | ((BT) ? ((uint32_t)1 << 30) : 0) \
    | ((BD) ? ((uint32_t)1 << 31) : 0))

#define CPU_COP0_DCIC_BITS_SET(dcic, mask) (((dcic).bits & (mask)) == (mask))
#define CPU_COP0_DCIC_EXECUTION_BREAKPOINTS_ENABLED(dcic) \
   CPU_COP0_DCIC_BITS_SET(dcic, ((uint32_t)1 << 23) | ((uint32_t)1 << 24) | ((uint32_t)1 << 31))
#define CPU_COP0_DCIC_DATA_READ_BREAKPOINTS_ENABLED(dcic) \
   CPU_COP0_DCIC_BITS_SET(dcic, ((uint32_t)1 << 23) | ((uint32_t)1 << 25) | ((uint32_t)1 << 26) | ((uint32_t)1 << 31))
#define CPU_COP0_DCIC_DATA_WRITE_BREAKPOINTS_ENABLED(dcic) \
   CPU_COP0_DCIC_BITS_SET(dcic, ((uint32_t)1 << 23) | ((uint32_t)1 << 25) | ((uint32_t)1 << 27) | ((uint32_t)1 << 31))

typedef union cpu_cop0_sr
{
   uint32_t bits;
   struct
   {
#ifdef MSB_FIRST
      uint32_t CE3 : 1;
      uint32_t CE2 : 1;
      uint32_t CE1 : 1;
      uint32_t CU0 : 1;
      uint32_t     : 2;
      uint32_t RE  : 1;
      uint32_t     : 2;
      uint32_t BEV : 1;
      uint32_t TS  : 1;
      uint32_t PE  : 1;
      uint32_t CM  : 1;
      uint32_t PZ  : 1;
      uint32_t Swc : 1;
      uint32_t Isc : 1;
      uint32_t Im  : 8;
      uint32_t     : 2;
      uint32_t KUo : 1;
      uint32_t IEo : 1;
      uint32_t KUp : 1;
      uint32_t IEp : 1;
      uint32_t KUc : 1;
      uint32_t IEc : 1;
#else
      uint32_t IEc : 1;
      uint32_t KUc : 1;
      uint32_t IEp : 1;
      uint32_t KUp : 1;
      uint32_t IEo : 1;
      uint32_t KUo : 1;
      uint32_t     : 2;
      uint32_t Im  : 8;
      uint32_t Isc : 1;
      uint32_t Swc : 1;
      uint32_t PZ  : 1;
      uint32_t CM  : 1;
      uint32_t PE  : 1;
      uint32_t TS  : 1;
      uint32_t BEV : 1;
      uint32_t     : 2;
      uint32_t RE  : 1;
      uint32_t     : 2;
      uint32_t CU0 : 1;
      uint32_t CE1 : 1;
      uint32_t CE2 : 1;
      uint32_t CE3 : 1;
#endif
   };
   /* The three interrupt enable and mode pairs together, and the coprocessor enables. */
   struct
   {
#ifdef MSB_FIRST
      uint32_t                         : 2;
      uint32_t coprocessor_enable_mask : 2;
      uint32_t                         : 22;
      uint32_t mode_bits               : 6;
#else
      uint32_t mode_bits               : 6;
      uint32_t                         : 22;
      uint32_t coprocessor_enable_mask : 2;
      uint32_t                         : 2;
#endif
   };
} cpu_cop0_sr_t;

typedef union cpu_cop0_cause
{
   uint32_t bits;
   struct
   {
#ifdef MSB_FIRST
      uint32_t BD     : 1;
      uint32_t BT     : 1;
      uint32_t CE     : 2;
      uint32_t        : 12;
      uint32_t Ip     : 8;
      uint32_t        : 1;
      uint32_t Excode : 5;
      uint32_t        : 2;
#else
      uint32_t        : 2;
      uint32_t Excode : 5;
      uint32_t        : 1;
      uint32_t Ip     : 8;
      uint32_t        : 12;
      uint32_t CE     : 2;
      uint32_t BT     : 1;
      uint32_t BD     : 1;
#endif
   };
} cpu_cop0_cause_t;

typedef union cpu_cop0_dcic
{
   uint32_t bits;
   struct
   {
#ifdef MSB_FIRST
      uint32_t super_master_enable_2       : 1;
      uint32_t master_enable_break         : 1;
      uint32_t master_enable_any_jump      : 1;
      uint32_t break_on_any_jump           : 1;
      uint32_t break_on_data_write         : 1;
      uint32_t break_on_data_read          : 1;
      uint32_t data_access_breakpoint      : 1;
      uint32_t execution_breakpoint_enable : 1;
      uint32_t super_master_enable_1       : 1;
      uint32_t                             : 9;
      uint32_t jump_redirection            : 2;
      uint32_t                             : 6;
      uint32_t status_any_jump_break       : 1;
      uint32_t status_bda_data_write_break : 1;
      uint32_t status_bda_data_read_break  : 1;
      uint32_t status_bda_data_break       : 1;
      uint32_t status_bpc_code_break       : 1;
      uint32_t status_any_break            : 1;
#else
      uint32_t status_any_break            : 1;
      uint32_t status_bpc_code_break       : 1;
      uint32_t status_bda_data_break       : 1;
      uint32_t status_bda_data_read_break  : 1;
      uint32_t status_bda_data_write_break : 1;
      uint32_t status_any_jump_break       : 1;
      uint32_t                             : 6;
      uint32_t jump_redirection            : 2;
      uint32_t                             : 9;
      uint32_t super_master_enable_1       : 1;
      uint32_t execution_breakpoint_enable : 1;
      uint32_t data_access_breakpoint      : 1;
      uint32_t break_on_data_read          : 1;
      uint32_t break_on_data_write         : 1;
      uint32_t break_on_any_jump           : 1;
      uint32_t master_enable_any_jump      : 1;
      uint32_t master_enable_break         : 1;
      uint32_t super_master_enable_2       : 1;
#endif
   };
} cpu_cop0_dcic_t;

typedef struct cpu_cop0_registers
{
   uint32_t         BPC;      /* breakpoint on execute */
   uint32_t         BDA;      /* breakpoint on data access */
   uint32_t         TAR;      /* randomly memorized jump address */
   uint32_t         BadVaddr; /* bad virtual address value */
   uint32_t         BDAM;     /* data breakpoint mask */
   uint32_t         BPCM;     /* execute breakpoint mask */
   uint32_t         EPC;      /* return address from trap */
   uint32_t         PRID;     /* processor ID */
   cpu_cop0_sr_t    sr;
   cpu_cop0_cause_t cause;
   cpu_cop0_dcic_t  dcic;
} cpu_cop0_registers_t;

/* What kind of instruction it is, for the code that makes blocks of them. */
#define CPU_INSTRUCTION_BRANCH        0x01u
#define CPU_INSTRUCTION_DIRECT_BRANCH 0x02u /* to an address in the instruction */
#define CPU_INSTRUCTION_LOAD          0x04u
#define CPU_INSTRUCTION_STORE         0x08u
#define CPU_INSTRUCTION_LOAD_DELAY    0x10u /* writes its register an instruction late */
#define CPU_INSTRUCTION_EXIT_BLOCK    0x20u /* always raises an exception */

/* An instruction of a block of code, decoded as far as every use of it needs. */
typedef struct cpu_block_instruction
{
   cpu_instruction_t instruction;
   uint32_t          pc;
   uint32_t          is_branch_instruction : 1;
   uint32_t          is_direct_branch_instruction : 1;
   uint32_t          is_branch_delay_slot : 1;
   uint32_t          is_load_instruction : 1;
   uint32_t          is_store_instruction : 1;
   uint32_t          has_load_delay : 1;
} cpu_block_instruction_t;

RETRO_BEGIN_DECLS

/* Of CPU_INSTRUCTION_BRANCH and the others. */
uint32_t cpu_instruction_flags(cpu_instruction_t inst);
/* Whether interpreting it can raise an exception. */
bool cpu_instruction_can_trap(cpu_instruction_t inst, bool in_user_mode);

RETRO_END_DECLS

#ifdef __cplusplus
/* The names the C++ that is left knows these by. */
namespace CPU {
typedef ::cpu_reg_t Reg;
typedef ::cpu_instruction_op_t InstructionOp;
typedef ::cpu_instruction_funct_t InstructionFunct;
typedef ::cpu_cop0_reg_t Cop0Reg;
typedef ::cpu_exception_t Exception;
typedef ::cpu_instruction_t Instruction;
typedef ::cpu_block_instruction_t CodeBlockInstruction;
} // namespace CPU
#endif

#endif

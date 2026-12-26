#ifndef SWANSTATION_CORE_CPU_RECOMPILER_EMITTER_X64_H
#define SWANSTATION_CORE_CPU_RECOMPILER_EMITTER_X64_H

#include <stdint.h>

#include <boolean.h>

#include "cpu_recompiler_types.h"

/* The instructions of x64 that the recompiler uses. Operands come in the order of Intel's manuals: the one that is
 * written is first. */

enum
{
   X64_RAX = 0,
   X64_RCX,
   X64_RDX,
   X64_RBX,
   X64_RSP,
   X64_RBP,
   X64_RSI,
   X64_RDI,
   X64_R8,
   X64_R9,
   X64_R10,
   X64_R11,
   X64_R12,
   X64_R13,
   X64_R14,
   X64_R15,
   X64_NO_REG
};

/* numbered as in the instructions */
typedef enum
{
   X64_ADD = 0,
   X64_OR  = 1,
   X64_AND = 4,
   X64_SUB = 5,
   X64_XOR = 6,
   X64_CMP = 7
} x64_alu_op_t;

typedef enum
{
   X64_SHL = 4,
   X64_SHR = 5,
   X64_SAR = 7
} x64_shift_op_t;

/* of the accumulator and its upper half */
typedef enum
{
   X64_NOT  = 2,
   X64_NEG  = 3,
   X64_MUL  = 4,
   X64_IMUL = 5,
   X64_DIV  = 6,
   X64_IDIV = 7
} x64_unary_op_t;

typedef enum
{
   X64_CC_O = 0,
   X64_CC_NO,
   X64_CC_B,
   X64_CC_AE,
   X64_CC_E,
   X64_CC_NE,
   X64_CC_BE,
   X64_CC_A,
   X64_CC_S,
   X64_CC_NS,
   X64_CC_P,
   X64_CC_NP,
   X64_CC_L,
   X64_CC_GE,
   X64_CC_LE,
   X64_CC_G
} x64_cc_t;

/* base + (index << scale) + disp, or with X64_NO_REG for a base, an address within reach of the code. */
typedef struct x64_mem
{
   uint8_t        base;
   uint8_t        index;
   uint8_t        scale;
   int32_t        disp;
   const uint8_t *address;
} x64_mem_t;

static x64_mem_t x64_mem_index(uint32_t base, uint32_t index, uint32_t scale, int32_t disp)
{
   x64_mem_t mem;
   mem.base    = (uint8_t)base;
   mem.index   = (uint8_t)index;
   mem.scale   = (uint8_t)scale;
   mem.disp    = disp;
   mem.address = NULL;
   return mem;
}

#define x64_mem_base(base, disp) x64_mem_index(base, X64_NO_REG, 0, disp)

static x64_mem_t x64_mem_address(const void *address)
{
   x64_mem_t mem = x64_mem_index(X64_NO_REG, X64_NO_REG, 0, 0);
   mem.address   = (const uint8_t*)address;
   return mem;
}

static void x64_byte(jit_emitter_t *e, uint32_t value)
{
   if (e->pos < e->size)
      e->write[e->pos++] = (uint8_t)value;
   else
      e->failed = true;
}

static void x64_bytes(jit_emitter_t *e, uint64_t value, uint32_t count)
{
   for (; count > 0; count--, value >>= 8)
      x64_byte(e, (uint32_t)(value & 0xFFu));
}

#define X64_FITS_INT8(value)  ((int64_t)(value) == (int8_t)(value))
#define X64_FITS_INT32(value) ((int64_t)(value) == (int32_t)(value))

/* Whether instructions here can use the address. A few bytes to spare are for the length of the instruction. */
static bool x64_is_in_reach(const jit_emitter_t *e, const void *address)
{
   const int64_t distance = (int64_t)((uintptr_t)address - (uintptr_t)(e->code + e->pos));
   return distance > -0x7FFFFF00 && distance < 0x7FFFFF00;
}

/* The operand size and which half of the registers it is. byte_reg is one that only has its low byte with a REX prefix,
 * or X64_RAX. */
static void x64_prefix(jit_emitter_t *e, reg_size_t size, uint32_t reg, uint32_t index, uint32_t base, uint32_t byte_reg)
{
   const uint32_t rex = ((size == REG_SIZE_64) ? 8u : 0u) | (((reg >> 3) & 1u) << 2) | (((index >> 3) & 1u) << 1)
      | ((base >> 3) & 1u);
   if (size == REG_SIZE_16)
      x64_byte(e, 0x66);
   if (rex || byte_reg >= X64_RSP)
      x64_byte(e, 0x40u | rex);
}

/* The opcode with 0x0F in front of it if it is above 0xFF. */
static void x64_opcode(jit_emitter_t *e, uint32_t opcode)
{
   if (opcode > 0xFFu)
      x64_byte(e, 0x0F);
   x64_byte(e, opcode & 0xFFu);
}

/* byte_reg as above, for instructions whose operands differ in size */
static void x64_op_rr_ex(jit_emitter_t *e, reg_size_t size, uint32_t opcode, uint32_t reg, uint32_t rm, uint32_t byte_reg)
{
   x64_prefix(e, size, reg, 0, rm, byte_reg);
   x64_opcode(e, opcode);
   x64_byte(e, 0xC0u | ((reg & 7u) << 3) | (rm & 7u));
}

/* Bit 0 of the opcode says that it is not for bytes. */
static void x64_op_rr(jit_emitter_t *e, reg_size_t size, uint32_t opcode, uint32_t reg, uint32_t rm)
{
   x64_op_rr_ex(e, size, opcode | (size != REG_SIZE_8), reg, rm, (size == REG_SIZE_8) ? (reg | rm) : 0);
}

/* reg is not one but a part of the opcode. */
static void x64_op_r(jit_emitter_t *e, reg_size_t size, uint32_t opcode, uint32_t extension, uint32_t rm)
{
   x64_op_rr_ex(e, size, opcode | (size != REG_SIZE_8), extension, rm, (size == REG_SIZE_8) ? rm : 0);
}

/* imm_size is how many bytes follow. */
static void x64_op_rm_ex(jit_emitter_t *e, reg_size_t size, uint32_t opcode, uint32_t reg, x64_mem_t mem, uint32_t byte_reg,
      uint32_t imm_size)
{
   uint32_t mod;
   const uint32_t base  = mem.base & 7u;
   const uint32_t index = (mem.index == X64_NO_REG) ? 0 : mem.index;

   x64_prefix(e, size, reg, index, (mem.base == X64_NO_REG) ? 0 : mem.base, byte_reg);
   x64_opcode(e, opcode);

   if (mem.base == X64_NO_REG)
   {
      const int64_t distance = (int64_t)((uintptr_t)mem.address - (uintptr_t)(e->code + e->pos + 5 + imm_size));
      if (!X64_FITS_INT32(distance))
         e->failed = true;
      x64_byte(e, ((reg & 7u) << 3) | 5u);
      x64_bytes(e, (uint64_t)distance, 4);
      return;
   }

   mod = (mem.disp == 0 && base != X64_RBP) ? 0x00u : (X64_FITS_INT8(mem.disp) ? 0x40u : 0x80u);
   if (mem.index != X64_NO_REG || base == X64_RSP)
   {
      x64_byte(e, mod | ((reg & 7u) << 3) | 4u);
      x64_byte(e, ((uint32_t)mem.scale << 6) | ((mem.index == X64_NO_REG) ? (4u << 3) : ((index & 7u) << 3)) | base);
   }
   else
      x64_byte(e, mod | ((reg & 7u) << 3) | base);

   if (mod != 0)
      x64_bytes(e, (uint32_t)mem.disp, (mod == 0x40u) ? 1 : 4);
}

static void x64_op_rm(jit_emitter_t *e, reg_size_t size, uint32_t opcode, uint32_t reg, x64_mem_t mem)
{
   x64_op_rm_ex(e, size, opcode | (size != REG_SIZE_8), reg, mem, (size == REG_SIZE_8) ? reg : 0, 0);
}

/* --- moves --- */

static void x64_mov_rr(jit_emitter_t *e, reg_size_t size, uint32_t to, uint32_t from)
{
   x64_op_rr(e, size, 0x88, from, to);
}

static void x64_mov_ri(jit_emitter_t *e, reg_size_t size, uint32_t to, uint64_t imm)
{
   if (size == REG_SIZE_64 && (imm >> 32) == 0)
      size = REG_SIZE_32;
   if (size == REG_SIZE_64 && X64_FITS_INT32((int64_t)imm))
   {
      x64_op_r(e, size, 0xC6, 0, to);
      x64_bytes(e, imm, 4);
      return;
   }
   x64_prefix(e, size, 0, 0, to, (size == REG_SIZE_8) ? to : 0);
   x64_byte(e, ((size == REG_SIZE_8) ? 0xB0u : 0xB8u) | (to & 7u));
   x64_bytes(e, imm, 1u << size);
}

static void x64_mov_rm(jit_emitter_t *e, reg_size_t size, uint32_t to, x64_mem_t from)
{
   x64_op_rm(e, size, 0x8A, to, from);
}

static void x64_mov_mr(jit_emitter_t *e, reg_size_t size, x64_mem_t to, uint32_t from)
{
   x64_op_rm(e, size, 0x88, from, to);
}

/* Not for 64 bits, where the constant would be one of 32 that is extended. */
static void x64_mov_mi(jit_emitter_t *e, reg_size_t size, x64_mem_t to, uint32_t imm)
{
   x64_op_rm_ex(e, size, 0xC6u | (size != REG_SIZE_8), 0, to, 0, 1u << size);
   x64_bytes(e, imm, 1u << size);
}

/* From 8 or 16 bits to 32. */
static void x64_movx_rr(jit_emitter_t *e, uint32_t to, uint32_t from, reg_size_t from_size, bool sign_extend)
{
   x64_op_rr_ex(e, REG_SIZE_32, (sign_extend ? 0x1BEu : 0x1B6u) | (from_size == REG_SIZE_16), to, from,
         (from_size == REG_SIZE_8) ? from : 0);
}

static void x64_movx_rm(jit_emitter_t *e, uint32_t to, x64_mem_t from, reg_size_t from_size, bool sign_extend)
{
   x64_op_rm_ex(e, REG_SIZE_32, (sign_extend ? 0x1BEu : 0x1B6u) | (from_size == REG_SIZE_16), to, from, 0, 0);
}

static void x64_lea(jit_emitter_t *e, reg_size_t size, uint32_t to, x64_mem_t from)
{
   x64_op_rm_ex(e, size, 0x8D, to, from, 0, 0);
}

static void x64_push(jit_emitter_t *e, uint32_t reg)
{
   x64_prefix(e, REG_SIZE_32, 0, 0, reg, 0);
   x64_byte(e, 0x50u | (reg & 7u));
}

static void x64_pop(jit_emitter_t *e, uint32_t reg)
{
   x64_prefix(e, REG_SIZE_32, 0, 0, reg, 0);
   x64_byte(e, 0x58u | (reg & 7u));
}

/* --- arithmetic --- */

static void x64_alu_rr(jit_emitter_t *e, x64_alu_op_t op, reg_size_t size, uint32_t to, uint32_t from)
{
   x64_op_rr(e, size, (uint32_t)op << 3, from, to);
}

static void x64_alu_rm(jit_emitter_t *e, x64_alu_op_t op, reg_size_t size, uint32_t to, x64_mem_t from)
{
   x64_op_rm(e, size, ((uint32_t)op << 3) | 2u, to, from);
}

/* The constant of a 64-bit one is of 32 bits and extended. */
static void x64_alu_ri(jit_emitter_t *e, x64_alu_op_t op, reg_size_t size, uint32_t to, int32_t imm)
{
   const uint32_t imm_size = (size == REG_SIZE_8) ? 1 : ((size == REG_SIZE_16) ? 2 : 4);
   if (size != REG_SIZE_8 && X64_FITS_INT8(imm))
   {
      x64_op_r(e, size, 0x83, (uint32_t)op, to);
      x64_byte(e, (uint32_t)imm);
      return;
   }
   if (to == X64_RAX)
   {
      x64_prefix(e, size, 0, 0, 0, 0);
      x64_byte(e, ((uint32_t)op << 3) | 4u | (size != REG_SIZE_8));
   }
   else
      x64_op_r(e, size, 0x80, (uint32_t)op, to);
   x64_bytes(e, (uint32_t)imm, imm_size);
}

static void x64_alu_mi(jit_emitter_t *e, x64_alu_op_t op, reg_size_t size, x64_mem_t to, int32_t imm)
{
   const bool is_byte      = (size == REG_SIZE_8 || X64_FITS_INT8(imm));
   const uint32_t imm_size = is_byte ? 1 : ((size == REG_SIZE_16) ? 2 : 4);
   x64_op_rm_ex(e, size, (size == REG_SIZE_8) ? 0x80u : (is_byte ? 0x83u : 0x81u), (uint32_t)op, to, 0, imm_size);
   x64_bytes(e, (uint32_t)imm, imm_size);
}

static void x64_inc_m(jit_emitter_t *e, reg_size_t size, x64_mem_t to)
{
   x64_op_rm(e, size, 0xFE, 0, to);
}

static void x64_test_rr(jit_emitter_t *e, reg_size_t size, uint32_t lhs, uint32_t rhs)
{
   x64_op_rr(e, size, 0x84, rhs, lhs);
}

static void x64_test_ri(jit_emitter_t *e, reg_size_t size, uint32_t reg, uint32_t imm)
{
   if (reg == X64_RAX)
   {
      x64_prefix(e, size, 0, 0, 0, 0);
      x64_byte(e, 0xA8u | (size != REG_SIZE_8));
   }
   else
      x64_op_r(e, size, 0xF6, 0, reg);
   x64_bytes(e, imm, (size == REG_SIZE_8) ? 1 : ((size == REG_SIZE_16) ? 2 : 4));
}

static void x64_test_mi(jit_emitter_t *e, reg_size_t size, x64_mem_t mem, uint32_t imm)
{
   const uint32_t imm_size = (size == REG_SIZE_8) ? 1 : ((size == REG_SIZE_16) ? 2 : 4);
   x64_op_rm_ex(e, size, 0xF6u | (size != REG_SIZE_8), 0, mem, 0, imm_size);
   x64_bytes(e, imm, imm_size);
}

static void x64_bt_ri(jit_emitter_t *e, reg_size_t size, uint32_t reg, uint32_t bit)
{
   x64_op_rr_ex(e, size, 0x1BA, 4, reg, 0);
   x64_byte(e, bit);
}

static void x64_unary(jit_emitter_t *e, x64_unary_op_t op, reg_size_t size, uint32_t reg)
{
   x64_op_r(e, size, 0xF6, (uint32_t)op, reg);
}

/* edx:eax <- eax */
static void x64_cdq(jit_emitter_t *e)
{
   x64_byte(e, 0x99);
}

static void x64_shift_ri(jit_emitter_t *e, x64_shift_op_t op, reg_size_t size, uint32_t reg, uint32_t amount)
{
   x64_op_r(e, size, (amount == 1) ? 0xD0 : 0xC0, (uint32_t)op, reg);
   if (amount != 1)
      x64_byte(e, amount);
}

static void x64_shift_cl(jit_emitter_t *e, x64_shift_op_t op, reg_size_t size, uint32_t reg)
{
   x64_op_r(e, size, 0xD2, (uint32_t)op, reg);
}

/* a byte */
static void x64_setcc(jit_emitter_t *e, x64_cc_t cc, uint32_t reg)
{
   x64_op_rr_ex(e, REG_SIZE_32, 0x190u | (uint32_t)cc, 0, reg, reg);
}

static void x64_cmov_rr(jit_emitter_t *e, x64_cc_t cc, reg_size_t size, uint32_t to, uint32_t from)
{
   x64_op_rr_ex(e, size, 0x140u | (uint32_t)cc, to, from, 0);
}

/* --- jumps --- */

/* opcode as x64_opcode() takes it */
static void x64_jump_address(jit_emitter_t *e, uint32_t opcode, const uint8_t *address)
{
   int64_t distance;
   x64_opcode(e, opcode);
   distance = (int64_t)((uintptr_t)address - (uintptr_t)(e->code + e->pos + 4));
   if (!X64_FITS_INT32(distance))
      e->failed = true;
   x64_bytes(e, (uint64_t)distance, 4);
}

#define x64_jmp(e, address)     x64_jump_address(e, 0xE9, address)
#define x64_call(e, address)    x64_jump_address(e, 0xE8, address)
#define x64_jcc(e, cc, address) x64_jump_address(e, 0x180u | (uint32_t)(cc), address)

static void x64_call_r(jit_emitter_t *e, uint32_t reg)
{
   x64_op_rr_ex(e, REG_SIZE_32, 0xFF, 2, reg, 0);
}

static void x64_call_m(jit_emitter_t *e, x64_mem_t mem)
{
   x64_op_rm_ex(e, REG_SIZE_32, 0xFF, 2, mem, 0, 0);
}

static void x64_ret(jit_emitter_t *e)
{
   x64_byte(e, 0xC3);
}

static void x64_nops(jit_emitter_t *e, uint32_t count)
{
   while (count-- > 0)
      x64_byte(e, 0x90);
}

static void x64_align(jit_emitter_t *e, uint32_t alignment)
{
   x64_nops(e, (uint32_t)(0u - (uintptr_t)(e->code + e->pos)) & (alignment - 1u));
}

/* Bit 31 of what a label refers to is for a distance of 32 bits rather than 8. */
#define X64_LABEL_REF_NEAR 0x80000000u

static void x64_jump_label_ex(jit_emitter_t *e, uint32_t short_opcode, uint32_t near_opcode, jit_label_t *label, bool is_near)
{
   if (label->pos >= 0)
   {
      const int32_t distance = label->pos - (int32_t)(e->pos + 2);
      if (!is_near && X64_FITS_INT8(distance))
      {
         x64_byte(e, short_opcode);
         x64_byte(e, (uint32_t)distance);
      }
      else
         x64_jump_address(e, near_opcode, e->code + label->pos);
      return;
   }

   if (label->num_refs == JIT_LABEL_MAX_REFS)
   {
      e->failed = true;
      return;
   }
   if (is_near)
   {
      x64_opcode(e, near_opcode);
      label->refs[label->num_refs++] = e->pos | X64_LABEL_REF_NEAR;
      x64_bytes(e, 0, 4);
   }
   else
   {
      x64_byte(e, short_opcode);
      label->refs[label->num_refs++] = e->pos;
      x64_byte(e, 0);
   }
}

/* Jumps to a label that is not bound yet cannot be of more than 127 bytes unless they are near ones. */
#define x64_jmp_label(e, label)          x64_jump_label_ex(e, 0xEB, 0xE9, label, false)
#define x64_jcc_label(e, cc, label)      x64_jump_label_ex(e, 0x70u | (uint32_t)(cc), 0x180u | (uint32_t)(cc), label, false)
#define x64_jcc_label_near(e, cc, label) x64_jump_label_ex(e, 0x70u | (uint32_t)(cc), 0x180u | (uint32_t)(cc), label, true)

static void x64_bind(jit_emitter_t *e, jit_label_t *label)
{
   uint32_t i;
   label->pos = (int32_t)e->pos;
   if (e->failed)
      return;
   for (i = 0; i < label->num_refs; i++)
   {
      const uint32_t ref = label->refs[i] & ~X64_LABEL_REF_NEAR;
      if (label->refs[i] & X64_LABEL_REF_NEAR)
      {
         const uint32_t distance = e->pos - (ref + 4);
         e->write[ref]     = (uint8_t)distance;
         e->write[ref + 1] = (uint8_t)(distance >> 8);
         e->write[ref + 2] = (uint8_t)(distance >> 16);
         e->write[ref + 3] = (uint8_t)(distance >> 24);
      }
      else
      {
         const uint32_t distance = e->pos - (ref + 1);
         if (distance > 127u)
            e->failed = true;
         e->write[ref] = (uint8_t)distance;
      }
   }
}

#endif

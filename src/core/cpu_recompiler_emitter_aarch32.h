#ifndef SWANSTATION_CORE_CPU_RECOMPILER_EMITTER_AARCH32_H
#define SWANSTATION_CORE_CPU_RECOMPILER_EMITTER_AARCH32_H

#include <stdint.h>

#include <boolean.h>

#include "cpu_recompiler_types.h"

/* The instructions of 32-bit ARM that the recompiler uses, in the encoding of 32 bits each. Operands come in the order
 * of ARM's manuals. */

#define A32_SP 13
#define A32_LR 14
#define A32_PC 15

typedef enum
{
   A32_CC_EQ = 0,
   A32_CC_NE,
   A32_CC_CS,
   A32_CC_CC,
   A32_CC_MI,
   A32_CC_PL,
   A32_CC_VS,
   A32_CC_VC,
   A32_CC_HI,
   A32_CC_LS,
   A32_CC_GE,
   A32_CC_LT,
   A32_CC_GT,
   A32_CC_LE,
   A32_CC_AL
} a32_cc_t;

/* numbered as in the instructions; those from TST to CMN only set the flags */
typedef enum
{
   A32_AND = 0,
   A32_EOR = 1,
   A32_SUB = 2,
   A32_RSB = 3,
   A32_ADD = 4,
   A32_TST = 8,
   A32_CMP = 10,
   A32_CMN = 11,
   A32_ORR = 12,
   A32_MOV = 13,
   A32_BIC = 14,
   A32_MVN = 15
} a32_op_t;

typedef enum
{
   A32_LSL = 0,
   A32_LSR,
   A32_ASR
} a32_shift_op_t;

static void a32_word_if(jit_emitter_t *e, a32_cc_t cc, uint32_t word)
{
   word |= (uint32_t)cc << 28;
   if (e->pos + 4 <= e->size)
   {
      e->write[e->pos]     = (uint8_t)word;
      e->write[e->pos + 1] = (uint8_t)(word >> 8);
      e->write[e->pos + 2] = (uint8_t)(word >> 16);
      e->write[e->pos + 3] = (uint8_t)(word >> 24);
      e->pos += 4;
   }
   else
      e->failed = true;
}

#define a32_word(e, word) a32_word_if(e, A32_CC_AL, word)

/* The field for a constant of eight bits that is rotated by an even number. Nothing else can be a constant of most
 * instructions. */
static bool a32_encode_imm(uint32_t imm, uint32_t *encoding)
{
   uint32_t rotation;
   for (rotation = 0; rotation < 16; rotation++)
   {
      if (imm <= 0xFFu)
      {
         *encoding = (rotation << 8) | imm;
         return true;
      }
      imm = (imm << 2) | (imm >> 30);
   }
   return false;
}

/* What only sets the flags says so. */
#define A32_OP_BITS(op, set_flags) \
   (((uint32_t)(op) << 21) | (((set_flags) || ((op) >= A32_TST && (op) <= A32_CMN)) ? 0x00100000u : 0u))

/* rn is 0 for MOV and MVN, and rd for what only sets the flags. */
static void a32_op_reg_if(jit_emitter_t *e, a32_cc_t cc, a32_op_t op, bool set_flags, uint32_t rd, uint32_t rn, uint32_t rm)
{
   a32_word_if(e, cc, A32_OP_BITS(op, set_flags) | (rn << 16) | (rd << 12) | rm);
}

#define a32_op_reg(e, op, set_flags, rd, rn, rm) a32_op_reg_if(e, A32_CC_AL, op, set_flags, rd, rn, rm)

static void a32_op_imm_if(jit_emitter_t *e, a32_cc_t cc, a32_op_t op, bool set_flags, uint32_t rd, uint32_t rn, uint32_t imm)
{
   uint32_t encoding = 0;
   if (!a32_encode_imm(imm, &encoding))
      e->failed = true;
   a32_word_if(e, cc, 0x02000000u | A32_OP_BITS(op, set_flags) | (rn << 16) | (rd << 12) | encoding);
}

#define a32_op_imm(e, op, set_flags, rd, rn, imm) a32_op_imm_if(e, A32_CC_AL, op, set_flags, rd, rn, imm)

/* In as few instructions as there are for it. */
static void a32_mov_imm(jit_emitter_t *e, uint32_t rd, uint32_t imm)
{
   uint32_t encoding;
   if (a32_encode_imm(imm, &encoding))
      a32_op_imm(e, A32_MOV, false, rd, 0, imm);
   else if (imm > 0xFFFFu && a32_encode_imm(~imm, &encoding))
      a32_op_imm(e, A32_MVN, false, rd, 0, ~imm);
   else
   {
      a32_word(e, 0x03000000u | ((imm & 0xF000u) << 4) | (rd << 12) | (imm & 0xFFFu));
      if (imm > 0xFFFFu)
         a32_word(e, 0x03400000u | ((imm >> 12) & 0xF0000u) | (rd << 12) | ((imm >> 16) & 0xFFFu));
   }
}

/* By less than 32, and more than nothing if it is to the right. */
static void a32_shift_imm(jit_emitter_t *e, a32_shift_op_t op, uint32_t rd, uint32_t rm, uint32_t amount)
{
   a32_word(e, 0x01A00000u | (rd << 12) | (amount << 7) | ((uint32_t)op << 5) | rm);
}

/* By the low eight bits of rs. */
static void a32_shift_reg(jit_emitter_t *e, a32_shift_op_t op, uint32_t rd, uint32_t rm, uint32_t rs)
{
   a32_word(e, 0x01A00010u | (rd << 12) | (rs << 8) | ((uint32_t)op << 5) | rm);
}

/* From 8 or 16 bits. */
static void a32_extend(jit_emitter_t *e, bool sign_extend, reg_size_t from_size, uint32_t rd, uint32_t rm)
{
   a32_word(e, (sign_extend ? 0x06AF0070u : 0x06EF0070u) | ((from_size == REG_SIZE_16) ? 0x00100000u : 0u) | (rd << 12) | rm);
}

/* Bits of rn from the one at lsb on into the low ones of rd. */
static void a32_ubfx(jit_emitter_t *e, uint32_t rd, uint32_t rn, uint32_t lsb, uint32_t width)
{
   a32_word(e, 0x07E00050u | ((width - 1u) << 16) | (rd << 12) | (lsb << 7) | rn);
}

/* RdHi:RdLo <- Rn * Rm */
static void a32_mull(jit_emitter_t *e, bool is_signed, uint32_t rd_lo, uint32_t rd_hi, uint32_t rn, uint32_t rm)
{
   a32_word(e, (is_signed ? 0x00C00090u : 0x00800090u) | (rd_hi << 16) | (rd_lo << 12) | (rm << 8) | rn);
}

/* Rd <- Ra - Rn * Rm */
static void a32_mls(jit_emitter_t *e, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra)
{
   a32_word(e, 0x00600090u | (rd << 16) | (ra << 12) | (rm << 8) | rn);
}

static void a32_div(jit_emitter_t *e, bool is_signed, uint32_t rd, uint32_t rn, uint32_t rm)
{
   a32_word(e, (is_signed ? 0x0710F010u : 0x0730F010u) | (rd << 16) | (rm << 8) | rn);
}

/* --- memory --- */

/* Loads of less than 32 bits clear the rest. The offset is less than 4096, or 256 for 16 bits. */
static void a32_load_store(jit_emitter_t *e, bool load, reg_size_t size, uint32_t rt, uint32_t rn, uint32_t offset)
{
   const uint32_t bits = (load ? 0x00100000u : 0u) | (rn << 16) | (rt << 12);
   if (offset >= ((size == REG_SIZE_16) ? 0x100u : 0x1000u))
      e->failed = true;
   if (size == REG_SIZE_16)
      a32_word(e, 0x01C000B0u | bits | ((offset & 0xF0u) << 4) | (offset & 0x0Fu));
   else
      a32_word(e, 0x05800000u | bits | ((size == REG_SIZE_8) ? 0x00400000u : 0u) | (offset & 0xFFFu));
}

/* At rn + rm, or for 32 bits, rn + (rm << shift) */
static void a32_load_store_index(jit_emitter_t *e, bool load, reg_size_t size, uint32_t rt, uint32_t rn, uint32_t rm,
      uint32_t shift)
{
   const uint32_t bits = (load ? 0x00100000u : 0u) | (rn << 16) | (rt << 12) | rm;
   if (size == REG_SIZE_16)
      a32_word(e, 0x018000B0u | bits);
   else
      a32_word(e, 0x07800000u | bits | ((size == REG_SIZE_8) ? 0x00400000u : 0u) | (shift << 7));
}

static void a32_load_sign_extended(jit_emitter_t *e, reg_size_t size, uint32_t rt, uint32_t rn, uint32_t rm)
{
   a32_word(e, 0x019000D0u | ((size == REG_SIZE_16) ? 0x20u : 0u) | (rn << 16) | (rt << 12) | rm);
}

/* --- jumps --- */

#define A32_B  0x0A000000u
#define A32_BL 0x0B000000u

/* The PC is two instructions ahead. */
static uint32_t a32_distance(jit_emitter_t *e, int32_t distance)
{
   distance -= 8;
   if ((distance & 3) || distance < -0x02000000 || distance >= 0x02000000)
      e->failed = true;
   return ((uint32_t)distance >> 2) & 0x00FFFFFFu;
}

static bool a32_is_in_reach(const jit_emitter_t *e, uintptr_t address)
{
   const int32_t distance = (int32_t)(address - (uintptr_t)(e->code + e->pos));
   return !(distance & 3) && distance >= -0x01FFFFF8 && distance < 0x02000000;
}

static void a32_branch_address(jit_emitter_t *e, uint32_t opcode, uintptr_t address)
{
   a32_word(e, opcode | a32_distance(e, (int32_t)(address - (uintptr_t)(e->code + e->pos))));
}

#define a32_bx(e, rm)  a32_word(e, 0x012FFF10u | (uint32_t)(rm))
#define a32_blx(e, rm) a32_word(e, 0x012FFF30u | (uint32_t)(rm))

static void a32_nops(jit_emitter_t *e, uint32_t count)
{
   while (count-- > 0)
      a32_word(e, 0x0320F000u);
}

static void a32_b_cond_label(jit_emitter_t *e, a32_cc_t cc, jit_label_t *label)
{
   uint32_t distance = 0;
   if (label->pos >= 0)
      distance = a32_distance(e, label->pos - (int32_t)e->pos);
   else if (label->num_refs < JIT_LABEL_MAX_REFS)
      label->refs[label->num_refs++] = e->pos;
   else
      e->failed = true;
   a32_word_if(e, cc, A32_B | distance);
}

#define a32_b_label(e, label) a32_b_cond_label(e, A32_CC_AL, label)

static void a32_bind(jit_emitter_t *e, jit_label_t *label)
{
   uint32_t i;
   label->pos = (int32_t)e->pos;
   if (e->failed)
      return;
   for (i = 0; i < label->num_refs; i++)
   {
      uint8_t *write          = e->write + label->refs[i];
      const uint32_t distance = a32_distance(e, label->pos - (int32_t)label->refs[i]);
      write[0] = (uint8_t)distance;
      write[1] = (uint8_t)(distance >> 8);
      write[2] = (uint8_t)(distance >> 16);
   }
}

#endif

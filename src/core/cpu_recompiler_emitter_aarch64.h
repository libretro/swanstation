#ifndef SWANSTATION_CORE_CPU_RECOMPILER_EMITTER_AARCH64_H
#define SWANSTATION_CORE_CPU_RECOMPILER_EMITTER_AARCH64_H

#include <stdint.h>

#include <boolean.h>

#include "cpu_recompiler_types.h"

/* The instructions of 64-bit ARM that the recompiler uses. Operands come in the order of ARM's manuals. is_64 picks X
 * registers over W ones. */

#define A64_LR 30
#define A64_ZR 31
#define A64_SP 31 /* depending on the instruction */

typedef enum
{
   A64_CC_EQ = 0,
   A64_CC_NE,
   A64_CC_CS,
   A64_CC_CC,
   A64_CC_MI,
   A64_CC_PL,
   A64_CC_VS,
   A64_CC_VC,
   A64_CC_HI,
   A64_CC_LS,
   A64_CC_GE,
   A64_CC_LT,
   A64_CC_GT,
   A64_CC_LE
} a64_cc_t;

/* numbered as in the instructions */
typedef enum
{
   A64_AND = 0,
   A64_ORR,
   A64_EOR,
   A64_ANDS
} a64_logical_op_t;

typedef enum
{
   A64_LSL = 0,
   A64_LSR,
   A64_ASR
} a64_shift_op_t;

static void a64_word(jit_emitter_t *e, uint32_t word)
{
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

/* A field that something does not fit in fails the code. */
static uint32_t a64_field(jit_emitter_t *e, uint32_t value, uint32_t bits)
{
   if (value >> bits)
      e->failed = true;
   return value & ((1u << bits) - 1u);
}

/* A distance, which is signed, in instructions. */
static uint32_t a64_distance(jit_emitter_t *e, int64_t distance, uint32_t bits)
{
   const int64_t limit = (int64_t)1 << (bits - 1);
   if ((distance & 3) || (distance / 4) < -limit || (distance / 4) >= limit)
      e->failed = true;
   return (uint32_t)(distance / 4) & ((1u << bits) - 1u);
}

/* --- constants --- */

/* 12 bits, which can be shifted by 12. */
#define A64_IS_ADD_SUB_IMM(imm) (((imm) & ~0xFFFu) == 0 || ((imm) & ~0xFFF000u) == 0)

/* The fields for a constant that is a pattern of ones, repeated and rotated. Nothing else can be a constant of a
 * logical instruction. */
static bool a64_encode_logical_imm(uint64_t imm, bool is_64, uint32_t *encoding)
{
   uint32_t size, ones, rotation;
   uint64_t mask, pattern;

   if (!is_64)
      imm = (imm & 0xFFFFFFFFu) | (imm << 32);
   if (imm == 0 || imm == ~(uint64_t)0)
      return false;

   /* the smallest part that all of it is made of */
   for (size = 64; size > 2; size /= 2)
   {
      const uint32_t half = size / 2;
      mask = ((uint64_t)1 << half) - 1u;
      if ((imm & mask) != ((imm >> half) & mask))
         break;
   }
   mask    = (size == 64) ? ~(uint64_t)0 : (((uint64_t)1 << size) - 1u);
   pattern = imm & mask;

   /* the rotation to the right that brings the ones to the bottom */
   for (rotation = 0; !((pattern & 1u) && !(pattern >> (size - 1))); rotation++)
      pattern = ((pattern >> 1) | (pattern << (size - 1))) & mask;
   for (ones = 0; pattern & 1u; ones++)
      pattern >>= 1;
   if (pattern != 0)
      return false;

   *encoding = ((size == 64) ? (1u << 22) : 0u) | (((size - rotation) & (size - 1)) << 16)
      | ((((0u - (size * 2)) & 0x3Fu) | (ones - 1u)) << 10);
   return true;
}

static void a64_logical_imm_encoded(jit_emitter_t *e, a64_logical_op_t op, bool is_64, uint32_t rd, uint32_t rn,
      uint32_t encoding)
{
   a64_word(e, (is_64 ? 0x92000000u : 0x12000000u) | ((uint32_t)op << 29) | encoding | (rn << 5) | rd);
}

/* In as few instructions as there are for it. */
static void a64_mov_imm(jit_emitter_t *e, bool is_64, uint32_t rd, uint64_t imm)
{
   const uint32_t sf    = is_64 ? 0x80000000u : 0u;
   const uint32_t count = is_64 ? 4 : 2;
   uint32_t zeros = 0, ones = 0;
   uint32_t i, encoding, fill;
   bool first = true;

   if (!is_64)
      imm &= 0xFFFFFFFFu;
   for (i = 0; i < count; i++)
   {
      const uint32_t part = (uint32_t)(imm >> (i * 16)) & 0xFFFFu;
      zeros += (part == 0);
      ones  += (part == 0xFFFFu);
   }

   if (zeros < count - 1 && ones < count - 1 && a64_encode_logical_imm(imm, is_64, &encoding))
   {
      a64_logical_imm_encoded(e, A64_ORR, is_64, rd, A64_ZR, encoding);
      return;
   }

   /* Everything that the first one does not set is what most of it is. */
   fill = (ones > zeros) ? 0xFFFFu : 0u;
   for (i = 0; i < count; i++)
   {
      const uint32_t part = (uint32_t)(imm >> (i * 16)) & 0xFFFFu;
      if (part == fill)
         continue;
      if (!first)
         a64_word(e, sf | 0x72800000u | (i << 21) | (part << 5) | rd);
      else if (fill)
         a64_word(e, sf | 0x12800000u | (i << 21) | ((part ^ 0xFFFFu) << 5) | rd);
      else
         a64_word(e, sf | 0x52800000u | (i << 21) | (part << 5) | rd);
      first = false;
   }
   if (first)
      a64_word(e, sf | (fill ? 0x12800000u : 0x52800000u) | rd);
}

/* --- arithmetic --- */

static void a64_add_sub_reg(jit_emitter_t *e, bool subtract, bool set_flags, bool is_64, uint32_t rd, uint32_t rn, uint32_t rm)
{
   a64_word(e, 0x0B000000u | (is_64 ? 0x80000000u : 0u) | (subtract ? 0x40000000u : 0u) | (set_flags ? 0x20000000u : 0u)
         | (rm << 16) | (rn << 5) | rd);
}

/* One that is A64_IS_ADD_SUB_IMM. Register 31 is SP, but for rd when the flags are set. */
static void a64_add_sub_imm(jit_emitter_t *e, bool subtract, bool set_flags, bool is_64, uint32_t rd, uint32_t rn, uint32_t imm)
{
   uint32_t shift = 0;
   if (imm > 0xFFFu && (imm & 0xFFFu) == 0)
   {
      shift = 1u << 22;
      imm >>= 12;
   }
   a64_word(e, 0x11000000u | (is_64 ? 0x80000000u : 0u) | (subtract ? 0x40000000u : 0u) | (set_flags ? 0x20000000u : 0u)
         | shift | (a64_field(e, imm, 12) << 10) | (rn << 5) | rd);
}

/* With invert for the complement of rm. */
static void a64_logical_reg(jit_emitter_t *e, a64_logical_op_t op, bool invert, bool is_64, uint32_t rd, uint32_t rn, uint32_t rm)
{
   a64_word(e, 0x0A000000u | (is_64 ? 0x80000000u : 0u) | ((uint32_t)op << 29) | (invert ? 0x00200000u : 0u) | (rm << 16)
         | (rn << 5) | rd);
}

#define a64_mov(e, is_64, rd, rm) a64_logical_reg(e, A64_ORR, false, is_64, rd, A64_ZR, rm)
#define a64_mvn(e, is_64, rd, rm) a64_logical_reg(e, A64_ORR, true, is_64, rd, A64_ZR, rm)

/* Bits of rn from the one at lsb on, of a W register, into the low ones of rd. */
static void a64_bitfield_extract(jit_emitter_t *e, bool sign_extend, uint32_t rd, uint32_t rn, uint32_t lsb, uint32_t width)
{
   a64_word(e, (sign_extend ? 0x13000000u : 0x53000000u) | (lsb << 16) | ((lsb + width - 1u) << 10) | (rn << 5) | rd);
}

/* amount is less than the size of the register. */
static void a64_shift_imm(jit_emitter_t *e, a64_shift_op_t op, bool is_64, uint32_t rd, uint32_t rn, uint32_t amount)
{
   const uint32_t size = is_64 ? 64 : 32;
   uint32_t immr = amount;
   uint32_t imms = size - 1;
   if (op == A64_LSL)
   {
      immr = (size - amount) & (size - 1);
      imms = size - 1 - amount;
   }
   a64_word(e, ((op == A64_ASR) ? 0x13000000u : 0x53000000u) | (is_64 ? 0x80400000u : 0u) | (immr << 16) | (imms << 10)
         | (rn << 5) | rd);
}

/* By the low five bits of rm, for W registers. */
static void a64_shift_reg(jit_emitter_t *e, a64_shift_op_t op, uint32_t rd, uint32_t rn, uint32_t rm)
{
   a64_word(e, 0x1AC02000u | (rm << 16) | ((uint32_t)op << 10) | (rn << 5) | rd);
}

/* Xd <- Wn * Wm */
static void a64_mull(jit_emitter_t *e, bool is_signed, uint32_t rd, uint32_t rn, uint32_t rm)
{
   a64_word(e, (is_signed ? 0x9B207C00u : 0x9BA07C00u) | (rm << 16) | (rn << 5) | rd);
}

/* of W registers */
static void a64_div(jit_emitter_t *e, bool is_signed, uint32_t rd, uint32_t rn, uint32_t rm)
{
   a64_word(e, 0x1AC00800u | (is_signed ? 0x400u : 0u) | (rm << 16) | (rn << 5) | rd);
}

/* Wd <- Wa - Wn * Wm */
static void a64_msub(jit_emitter_t *e, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra)
{
   a64_word(e, 0x1B008000u | (rm << 16) | (ra << 10) | (rn << 5) | rd);
}

static void a64_csel(jit_emitter_t *e, uint32_t rd, uint32_t rn, uint32_t rm, a64_cc_t cc)
{
   a64_word(e, 0x1A800000u | (rm << 16) | ((uint32_t)cc << 12) | (rn << 5) | rd);
}

/* 1 if the condition is met, or 0 */
static void a64_cset(jit_emitter_t *e, uint32_t rd, a64_cc_t cc)
{
   a64_word(e, 0x1A9F07E0u | (((uint32_t)cc ^ 1u) << 12) | rd);
}

/* --- memory --- */

/* Loads of less than 32 bits clear the rest. The offset is not negative and a multiple of the size. */
static void a64_load_store(jit_emitter_t *e, bool load, reg_size_t size, uint32_t rt, uint32_t rn, uint32_t offset)
{
   if (offset & ((1u << size) - 1u))
      e->failed = true;
   a64_word(e, 0x39000000u | ((uint32_t)size << 30) | (load ? 0x00400000u : 0u) | (a64_field(e, offset >> size, 12) << 10)
         | (rn << 5) | rt);
}

#define A64_LOAD_STORE_REACHES(size, offset) (((offset) & ((1u << (size)) - 1u)) == 0 && ((offset) >> (size)) < 0x1000u)

/* At Xn + Wm, which is in units of the size if scale is set. */
static void a64_load_store_index(jit_emitter_t *e, bool load, reg_size_t size, uint32_t rt, uint32_t rn, uint32_t rm, bool scale)
{
   a64_word(e, 0x38204800u | ((uint32_t)size << 30) | (load ? 0x00400000u : 0u) | (rm << 16) | (scale ? 0x1000u : 0u)
         | (rn << 5) | rt);
}

/* The same for loads that may extend the sign to 32 bits. */
static void a64_load_extend(jit_emitter_t *e, reg_size_t size, bool sign_extend, uint32_t rt, uint32_t rn, uint32_t offset)
{
   if (!sign_extend || size >= REG_SIZE_32)
   {
      a64_load_store(e, true, size, rt, rn, offset);
      return;
   }
   if (offset & ((1u << size) - 1u))
      e->failed = true;
   a64_word(e, 0x39C00000u | ((uint32_t)size << 30) | (a64_field(e, offset >> size, 12) << 10) | (rn << 5) | rt);
}

static void a64_load_extend_index(jit_emitter_t *e, reg_size_t size, bool sign_extend, uint32_t rt, uint32_t rn, uint32_t rm)
{
   if (!sign_extend || size >= REG_SIZE_32)
      a64_load_store_index(e, true, size, rt, rn, rm, false);
   else
      a64_word(e, 0x38E04800u | ((uint32_t)size << 30) | (rm << 16) | (rn << 5) | rt);
}

static void a64_load_store_pair(jit_emitter_t *e, bool load, bool is_64, uint32_t rt, uint32_t rt2, uint32_t rn, uint32_t offset)
{
   const uint32_t scale = is_64 ? 3 : 2;
   if (offset & ((1u << scale) - 1u))
      e->failed = true;
   a64_word(e, (is_64 ? 0xA9000000u : 0x29000000u) | (load ? 0x00400000u : 0u) | (a64_field(e, offset >> scale, 6) << 15)
         | (rt2 << 10) | (rn << 5) | rt);
}

/* --- jumps --- */

#define A64_B  0x14000000u
#define A64_BL 0x94000000u

static bool a64_is_in_reach(const jit_emitter_t *e, uintptr_t address)
{
   const int64_t distance = (int64_t)(address - (uintptr_t)(e->code + e->pos));
   return distance >= -0x08000000 && distance < 0x08000000;
}

static void a64_branch_address(jit_emitter_t *e, uint32_t opcode, uintptr_t address)
{
   a64_word(e, opcode | a64_distance(e, (int64_t)(address - (uintptr_t)(e->code + e->pos)), 26));
}

#define a64_br(e, rn)  a64_word(e, 0xD61F0000u | ((uint32_t)(rn) << 5))
#define a64_blr(e, rn) a64_word(e, 0xD63F0000u | ((uint32_t)(rn) << 5))
#define a64_ret(e)     a64_word(e, 0xD65F0000u | (A64_LR << 5))

static void a64_nops(jit_emitter_t *e, uint32_t count)
{
   while (count-- > 0)
      a64_word(e, 0xD503201Fu);
}

/* Any address within 4 GB, and otherwise as a constant. */
static void a64_load_address_page(jit_emitter_t *e, uint32_t rd, uintptr_t address, uint32_t *offset)
{
   const int64_t pages = ((int64_t)(address & ~(uintptr_t)0xFFFu)
         - (int64_t)((uintptr_t)(e->code + e->pos) & ~(uintptr_t)0xFFFu)) / 4096;
   if (pages >= -0x100000 && pages < 0x100000)
   {
      a64_word(e, 0x90000000u | (((uint32_t)pages & 3u) << 29) | ((((uint32_t)pages >> 2) & 0x7FFFFu) << 5) | rd);
      *offset = (uint32_t)(address & 0xFFFu);
      return;
   }
   a64_mov_imm(e, true, rd, address);
   *offset = 0;
}

/* The distance goes where the kind of jump has it. */
static uint32_t a64_encode_jump(jit_emitter_t *e, uint32_t word, int64_t distance)
{
   if ((word & 0x7C000000u) == 0x14000000u)
      return word | a64_distance(e, distance, 26);
   if ((word & 0x7E000000u) == 0x36000000u)
      return word | (a64_distance(e, distance, 14) << 5);
   return word | (a64_distance(e, distance, 19) << 5);
}

/* word is the jump with a distance of nothing. */
static void a64_jump_label(jit_emitter_t *e, uint32_t word, jit_label_t *label)
{
   if (label->pos >= 0)
      word = a64_encode_jump(e, word, label->pos - (int32_t)e->pos);
   else if (label->num_refs < JIT_LABEL_MAX_REFS)
      label->refs[label->num_refs++] = e->pos;
   else
      e->failed = true;
   a64_word(e, word);
}

#define a64_b_label(e, label)          a64_jump_label(e, A64_B, label)
#define a64_b_cond_label(e, cc, label) a64_jump_label(e, 0x54000000u | (uint32_t)(cc), label)
/* if the register is zero, or not */
#define a64_cbz_label(e, is_64, rt, label) \
   a64_jump_label(e, 0x34000000u | ((is_64) ? 0x80000000u : 0u) | (uint32_t)(rt), label)
#define a64_cbnz_label(e, is_64, rt, label) \
   a64_jump_label(e, 0x35000000u | ((is_64) ? 0x80000000u : 0u) | (uint32_t)(rt), label)
/* if a bit of it is clear, or set */
#define a64_tbz_label(e, rt, bit, label) \
   a64_jump_label(e, 0x36000000u | (((uint32_t)(bit) >> 5) << 31) | (((uint32_t)(bit) & 31u) << 19) | (uint32_t)(rt), label)
#define a64_tbnz_label(e, rt, bit, label) \
   a64_jump_label(e, 0x37000000u | (((uint32_t)(bit) >> 5) << 31) | (((uint32_t)(bit) & 31u) << 19) | (uint32_t)(rt), label)

static void a64_bind(jit_emitter_t *e, jit_label_t *label)
{
   uint32_t i;
   label->pos = (int32_t)e->pos;
   if (e->failed)
      return;
   for (i = 0; i < label->num_refs; i++)
   {
      uint8_t *write      = e->write + label->refs[i];
      const uint32_t word = a64_encode_jump(e, (uint32_t)write[0] | ((uint32_t)write[1] << 8) | ((uint32_t)write[2] << 16)
            | ((uint32_t)write[3] << 24), label->pos - (int32_t)label->refs[i]);
      write[0] = (uint8_t)word;
      write[1] = (uint8_t)(word >> 8);
      write[2] = (uint8_t)(word >> 16);
      write[3] = (uint8_t)(word >> 24);
   }
}

#endif

/***************************************************************************
 *   Original copyright notice from PGXP code from Beetle PSX.             *
 *   Copyright (C) 2016 by iCatButler                                      *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.           *
 ***************************************************************************/

#include "pgxp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bus.h"
#include "common/force_inline.h"
#include "common/log.h"
#include "cpu_core.h"
#include "gpu.h"
#include "settings.h"

static const char s_channel[] = "PGXP";

/* x is the low half of the word and y the high half, both as signed numbers; z came with them from the GTE. */
#define VALID_X   1u
#define VALID_Y   2u
#define VALID_Z   4u
#define VALID_XY  (VALID_X | VALID_Y)
#define VALID_XYZ (VALID_X | VALID_Y | VALID_Z)

typedef struct pgxp_value
{
   float    x;
   float    y;
   float    z;
   uint32_t flags; /* which of them are known */
   uint32_t value; /* the word they are known for */
} pgxp_value_t;

/* A word of memory for every one of RAM and the scratchpad. */
#define MEMORY_SCRATCHPAD (RAM_8MB_SIZE / 4)
#define MEMORY_SIZE       (MEMORY_SCRATCHPAD + CPU_DCACHE_SIZE / 4)

/* The last vertex that was projected to each position, for games that make up their own values from it. */
#define VERTEX_CACHE_LIMIT 0x800
#define VERTEX_CACHE_WIDTH (VERTEX_CACHE_LIMIT * 2)
#define VERTEX_CACHE_SIZE  (VERTEX_CACHE_WIDTH * VERTEX_CACHE_WIDTH)
#define IN_VERTEX_CACHE(x, y) \
   ((x) >= -VERTEX_CACHE_LIMIT && (x) < VERTEX_CACHE_LIMIT && (y) >= -VERTEX_CACHE_LIMIT && (y) < VERTEX_CACHE_LIMIT)
#define VERTEX_CACHE_ENTRY(x, y) \
   (&s_vertex_cache[((y) + VERTEX_CACHE_LIMIT) * VERTEX_CACHE_WIDTH + ((x) + VERTEX_CACHE_LIMIT)])

/* Not known at all. */
static const pgxp_value_t s_unknown = {0.0f, 0.0f, 0.0f, 0, 0};

static pgxp_value_t  s_cpu[34];
static pgxp_value_t  s_cp0[32];
static pgxp_value_t  s_gte_data[32];
static pgxp_value_t  s_gte_control[32];
static pgxp_value_t *s_memory       = NULL;
static pgxp_value_t *s_vertex_cache = NULL;

#define HI (&s_cpu[32])
#define LO (&s_cpu[33])

#define SXY0 (&s_gte_data[12])
#define SXY1 (&s_gte_data[13])
#define SXY2 (&s_gte_data[14])

/* The fields of an instruction */
#define INST_OP(inst) ((inst) >> 26)
#define INST_RS(inst) (((inst) >> 21) & 0x1Fu)
#define INST_RT(inst) (((inst) >> 16) & 0x1Fu)
#define INST_RD(inst) (((inst) >> 11) & 0x1Fu)
#define INST_SA(inst) (((inst) >> 6) & 0x1Fu)
#define INST_IMM(inst) ((inst) & 0xFFFFu)
#define INST_IMM_SEXT(inst) ((uint32_t)(int32_t)(int16_t)(inst))

/* The halves of a word, as signed numbers */
#define LOW_HALF(value)  ((int16_t)(uint16_t)(value))
#define HIGH_HALF(value) ((int16_t)(uint16_t)((value) >> 16))

/*
 * Setup
 */

static void clear_registers(void)
{
   memset(s_cpu, 0, sizeof(s_cpu));
   memset(s_cp0, 0, sizeof(s_cp0));
   memset(s_gte_data, 0, sizeof(s_gte_data));
   memset(s_gte_control, 0, sizeof(s_gte_control));
}

/* These are large and mostly never touched, and new memory takes none until it is. */
static void clear_table(pgxp_value_t **table, size_t count)
{
   pgxp_value_t *cleared;

   if (!*table)
      return;

   cleared = (pgxp_value_t*)calloc(count, sizeof(*cleared));
   if (cleared)
   {
      free(*table);
      *table = cleared;
   }
   else
      memset(*table, 0, count * sizeof(**table));
}

static void free_table(pgxp_value_t **table)
{
   free(*table);
   *table = NULL;
}

void pgxp_initialize(void)
{
   clear_registers();

   if (!s_memory && !(s_memory = (pgxp_value_t*)calloc(MEMORY_SIZE, sizeof(*s_memory))))
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "No memory to follow what is in RAM");

   if (!g_settings.gpu_pgxp_vertex_cache)
      free_table(&s_vertex_cache);
   else if (s_vertex_cache)
      clear_table(&s_vertex_cache, VERTEX_CACHE_SIZE);
   else
   {
      s_vertex_cache = (pgxp_value_t*)calloc(VERTEX_CACHE_SIZE, sizeof(*s_vertex_cache));
      if (!s_vertex_cache)
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "No memory for the vertex cache");
   }
}

void pgxp_reset(void)
{
   clear_registers();
   clear_table(&s_memory, MEMORY_SIZE);
   clear_table(&s_vertex_cache, VERTEX_CACHE_SIZE);
}

void pgxp_shutdown(void)
{
   clear_registers();
   free_table(&s_memory);
   free_table(&s_vertex_cache);
}

/*
 * Values
 */

/* What was known for another value is not known. */
FORCE_INLINE void validate(pgxp_value_t *v, uint32_t value)
{
   v->flags &= 0u - (uint32_t)(v->value == value);
}

/* Without the fractions, both halves of a value are always known. */
FORCE_INLINE void make_valid(pgxp_value_t *v, uint32_t value)
{
   if ((v->flags & VALID_XY) != VALID_XY)
   {
      v->x      = (float)LOW_HALF(value);
      v->y      = (float)HIGH_HALF(value);
      v->z      = 0.0f;
      v->flags |= VALID_XY;
      v->value  = value;
   }
}

/* The operands of an instruction with two. If only one of them is known, that is enough. */
FORCE_INLINE void validate_operands(pgxp_value_t *rs, uint32_t rs_value, pgxp_value_t *rt, uint32_t rt_value)
{
   validate(rs, rs_value);
   validate(rt, rt_value);
   if (((rs->flags & VALID_XY) == VALID_XY) != ((rt->flags & VALID_XY) == VALID_XY))
   {
      make_valid(rs, rs_value);
      make_valid(rt, rt_value);
   }
}

/* A half as the 16 bits it is made of: wraps to -0x8000 to 0x7FFF, and back to 0 to 0xFFFF. */
FORCE_INLINE double wrap_signed(double value)
{
   /* In 16.16, of which the low 32 bits stay. By way of 64 bits that is defined for every sum and product here. */
   const int64_t scaled = (int64_t)(value * 65536.0);
   return (double)(int32_t)(uint32_t)(uint64_t)scaled / 65536.0;
}

FORCE_INLINE double unwrap(double value)
{
   return (value >= 0) ? value : (value + 65536.0);
}

/* What goes over to the next half */
FORCE_INLINE double carry(double value)
{
   return (double)((int64_t)value >> 16);
}

/* A sum of two high halves, and the carry, is out of range once at most. */
FORCE_INLINE float wrap_sum(float value)
{
   return value + ((value > 32767) ? -65536.0f : (value < -32768) ? 65536.0f : 0.0f);
}

FORCE_INLINE float carry_of_sum(float value)
{
   return (value > 65535) ? 1.0f : (value < 0) ? -1.0f : 0.0f;
}

/*
 * Memory
 */

/* NULL if it is not RAM or the scratchpad. */
FORCE_INLINE pgxp_value_t *memory_value(uint32_t address)
{
   uint32_t index;

   if ((address & 0x7FFFFFFFu & CPU_DCACHE_LOCATION_MASK) == CPU_DCACHE_LOCATION)
      index = MEMORY_SCRATCHPAD + ((address & CPU_DCACHE_OFFSET_MASK) >> 2);
   else if (CPU_VIRTUAL_TO_PHYSICAL(address) < RAM_MIRROR_END)
      index = (address & g_ram_mask) >> 2;
   else
      return NULL;
   return s_memory ? &s_memory[index] : NULL;
}

FORCE_INLINE void load_word(pgxp_value_t *dest, uint32_t address, uint32_t value)
{
   pgxp_value_t *src = memory_value(address);

   if (!src)
   {
      *dest = s_unknown;
      return;
   }
   validate(src, value);
   *dest = *src;
}

FORCE_INLINE void store_word(const pgxp_value_t *src, uint32_t address)
{
   pgxp_value_t *dest = memory_value(address);

   if (dest)
      *dest = *src;
}

/*
 * GTE
 */

void pgxp_gte_push_vertex(float x, float y, float z, uint32_t sxy2)
{
   const int32_t cache_x = LOW_HALF(sxy2);
   const int32_t cache_y = HIGH_HALF(sxy2);

   *SXY0       = *SXY1;
   *SXY1       = *SXY2;
   SXY2->x     = x;
   SXY2->y     = y;
   SXY2->z     = z;
   SXY2->flags = VALID_XYZ;
   SXY2->value = sxy2;

   if (s_vertex_cache && IN_VERTEX_CACHE(cache_x, cache_y))
      *VERTEX_CACHE_ENTRY(cache_x, cache_y) = *SXY2;
}

bool pgxp_gte_nclip(uint32_t sxy0, uint32_t sxy1, uint32_t sxy2, float *nclip)
{
   float result, size;

   validate(SXY0, sxy0);
   validate(SXY1, sxy1);
   validate(SXY2, sxy2);
   if ((SXY0->flags & SXY1->flags & SXY2->flags & VALID_XY) != VALID_XY)
      return false;

   result = (SXY0->x * SXY1->y) + (SXY1->x * SXY2->y) + (SXY2->x * SXY0->y) - (SXY0->x * SXY2->y)
         - (SXY1->x * SXY0->y) - (SXY2->x * SXY1->y);

   /* Fractions must not be rounded to zero, which is no triangle at all. */
   size = (float)fabs(result);
   if (0.1f < size && size < 1.0f)
      result += (result < 0.0f) ? -1.0f : 1.0f;
   *nclip = result;
   return true;
}

/* SXYP mirrors SXY2, and writing to it pushes to the FIFO. */
#define GTE_READ_INDEX(reg) (((reg) == 15) ? 14 : (reg))

FORCE_INLINE void write_gte_data(uint32_t reg, const pgxp_value_t *src, uint32_t value)
{
   pgxp_value_t *dest = &s_gte_data[GTE_READ_INDEX(reg)];

   if (reg == 15)
   {
      *SXY0 = *SXY1;
      *SXY1 = *SXY2;
   }
   *dest       = *src;
   dest->value = value;
}

void pgxp_cpu_mfc2(uint32_t inst, uint32_t value)
{
   pgxp_value_t *src = &s_gte_data[GTE_READ_INDEX(INST_RD(inst))];

   validate(src, value);
   s_cpu[INST_RT(inst)]       = *src;
   s_cpu[INST_RT(inst)].value = value;
}

void pgxp_cpu_mtc2(uint32_t inst, uint32_t value)
{
   pgxp_value_t *src = &s_cpu[INST_RT(inst)];

   validate(src, value);
   write_gte_data(INST_RD(inst), src, value);
}

void pgxp_cpu_cfc2(uint32_t inst, uint32_t value)
{
   pgxp_value_t *src = &s_gte_control[INST_RD(inst)];

   validate(src, value);
   s_cpu[INST_RT(inst)]       = *src;
   s_cpu[INST_RT(inst)].value = value;
}

void pgxp_cpu_ctc2(uint32_t inst, uint32_t value)
{
   pgxp_value_t *src = &s_cpu[INST_RT(inst)];

   validate(src, value);
   s_gte_control[INST_RD(inst)]       = *src;
   s_gte_control[INST_RD(inst)].value = value;
}

void pgxp_cpu_lwc2(uint32_t inst, uint32_t value, uint32_t address)
{
   pgxp_value_t *src = memory_value(address);

   if (src)
      validate(src, value);
   write_gte_data(INST_RT(inst), src ? src : &s_unknown, value);
}

void pgxp_cpu_swc2(uint32_t inst, uint32_t value, uint32_t address)
{
   pgxp_value_t *src = &s_gte_data[GTE_READ_INDEX(INST_RT(inst))];

   validate(src, value);
   store_word(src, address);
}

/*
 * Vertices for the GPU
 */

/* The GPU only takes 11 bits, with their sign. */
FORCE_INLINE float truncate_position(float position)
{
   const int32_t whole = (int32_t)position;
   return (float)(int16_t)((int16_t)(uint16_t)((uint32_t)whole << 5) >> 5) + (position - (float)whole);
}

/* The position with the drawing offset, if it is near enough to where the console draws it. */
FORCE_INLINE bool use_vertex(const pgxp_value_t *vertex, int32_t x, int32_t y, float *precise_x, float *precise_y,
      float *w)
{
   const float tolerance = g_settings.gpu_pgxp_tolerance;

   *precise_x = truncate_position(vertex->x) + (float)g_gpu.drawing_offset_x;
   *precise_y = truncate_position(vertex->y) + (float)g_gpu.drawing_offset_y;
   *w         = vertex->z / 32768.0f;
   return tolerance < 0.0f
         || (fabs(*precise_x - (float)x) <= tolerance && fabs(*precise_y - (float)y) <= tolerance);
}

bool pgxp_get_precise_vertex(uint32_t address, uint32_t value, int32_t x, int32_t y, float *precise_x,
      float *precise_y, float *w)
{
   const pgxp_value_t *vertex = memory_value(address);

   if (vertex && (vertex->flags & VALID_XY) == VALID_XY && vertex->value == value
         && use_vertex(vertex, x, y, precise_x, precise_y, w))
      return (vertex->flags & VALID_Z) != 0;

   if (s_vertex_cache)
   {
      const int32_t cache_x = LOW_HALF(value);
      const int32_t cache_y = HIGH_HALF(value);

      if (IN_VERTEX_CACHE(cache_x, cache_y))
      {
         vertex = VERTEX_CACHE_ENTRY(cache_x, cache_y);
         if ((vertex->flags & VALID_XY) == VALID_XY && use_vertex(vertex, x, y, precise_x, precise_y, w))
            return false;
      }
   }

   *precise_x = (float)x;
   *precise_y = (float)y;
   *w         = 1.0f;
   return false;
}

/*
 * Loads and stores
 */

void pgxp_cpu_lw(uint32_t inst, uint32_t value, uint32_t address)
{
   load_word(&s_cpu[INST_RT(inst)], address, value);
}

void pgxp_cpu_lb(uint32_t inst, uint32_t value, uint32_t address)
{
   (void)value;
   (void)address;
   s_cpu[INST_RT(inst)] = s_unknown;
}

void pgxp_cpu_lh(uint32_t inst, uint32_t value, uint32_t address)
{
   pgxp_value_t *dest = &s_cpu[INST_RT(inst)];
   pgxp_value_t *src  = memory_value(address);

   if (!src)
   {
      *dest = s_unknown;
      return;
   }

   if (address & 2u)
   {
      if ((src->value >> 16) != (value & 0xFFFFu))
         src->flags &= ~VALID_Y;
      dest->x     = src->y;
      dest->flags = (src->flags & VALID_Z) | ((src->flags & VALID_Y) ? VALID_X : 0);
   }
   else
   {
      if ((src->value ^ value) & 0xFFFFu)
         src->flags &= ~VALID_X;
      dest->x     = src->x;
      dest->flags = src->flags & (VALID_Z | VALID_X);
   }

   /* The high half is the sign, if it has one. */
   dest->y      = (dest->x < 0.0f && INST_OP(inst) == CPU_OP_LH) ? -1.0f : 0.0f;
   dest->z      = src->z;
   dest->flags |= VALID_Y;
   dest->value  = value;
}

void pgxp_cpu_sb(uint32_t inst, uint32_t value, uint32_t address)
{
   (void)inst;
   (void)value;
   store_word(&s_unknown, address);
}

void pgxp_cpu_sh(uint32_t inst, uint32_t value, uint32_t address)
{
   pgxp_value_t *src  = &s_cpu[INST_RT(inst)];
   pgxp_value_t *dest = memory_value(address);

   if ((src->value ^ value) & 0xFFFFu)
      src->flags &= ~VALID_X;
   if (!dest)
      return;

   if (address & 2u)
   {
      dest->y     = src->x;
      dest->flags = (dest->flags & ~VALID_Y) | ((src->flags & VALID_X) ? VALID_Y : 0);
      dest->value = (dest->value & 0x0000FFFFu) | (value << 16);
   }
   else
   {
      dest->x     = src->x;
      dest->flags = (dest->flags & ~VALID_X) | (src->flags & VALID_X);
      dest->value = (dest->value & 0xFFFF0000u) | (value & 0x0000FFFFu);
   }
   if (src->flags & VALID_Z)
   {
      dest->z      = src->z;
      dest->flags |= VALID_Z;
   }
   else if (!(src->flags & VALID_X))
      dest->flags &= ~VALID_Z;
}

void pgxp_cpu_sw(uint32_t inst, uint32_t value, uint32_t address)
{
   pgxp_value_t *src = &s_cpu[INST_RT(inst)];

   validate(src, value);
   store_word(src, address);
}

void pgxp_cpu_move(uint32_t rd_and_rs, uint32_t rs)
{
   pgxp_value_t *src = &s_cpu[rd_and_rs & 0xFFu];

   validate(src, rs);
   s_cpu[rd_and_rs >> 8] = *src;
}

/*
 * Arithmetic with an immediate value
 */

void pgxp_cpu_addi(uint32_t inst, uint32_t rs)
{
   const uint32_t imm  = INST_IMM_SEXT(inst);
   pgxp_value_t  *src  = &s_cpu[INST_RS(inst)];
   pgxp_value_t  *dest = &s_cpu[INST_RT(inst)];

   validate(src, rs);
   *dest = *src;
   if (imm != 0)
   {
      const float x = (float)unwrap(dest->x) + (float)(imm & 0xFFFFu);

      dest->x = (float)wrap_signed(x);
      dest->y = wrap_sum(dest->y + ((float)HIGH_HALF(imm) + carry_of_sum(x)));
   }
   dest->value = rs + imm;
}

void pgxp_cpu_andi(uint32_t inst, uint32_t rs)
{
   const uint32_t imm   = INST_IMM(inst);
   const uint32_t value = rs & imm;
   pgxp_value_t  *src   = &s_cpu[INST_RS(inst)];
   pgxp_value_t  *dest  = &s_cpu[INST_RT(inst)];

   validate(src, rs);
   *dest = *src;
   if (imm != 0xFFFFu)
   {
      dest->x      = (float)LOW_HALF(value);
      dest->flags |= VALID_X;
   }
   dest->y      = 0.0f;
   dest->flags |= VALID_Y;
   dest->value  = value;
}

/* Or and exclusive or leave the high half alone. */
FORCE_INLINE void change_low_half(uint32_t inst, uint32_t rs, uint32_t value)
{
   pgxp_value_t *src  = &s_cpu[INST_RS(inst)];
   pgxp_value_t *dest = &s_cpu[INST_RT(inst)];

   validate(src, rs);
   *dest = *src;
   if (INST_IMM(inst) != 0)
   {
      dest->x      = (float)LOW_HALF(value);
      dest->flags |= VALID_X;
   }
   dest->value = value;
}

void pgxp_cpu_ori(uint32_t inst, uint32_t rs)
{
   change_low_half(inst, rs, rs | INST_IMM(inst));
}

void pgxp_cpu_xori(uint32_t inst, uint32_t rs)
{
   change_low_half(inst, rs, rs ^ INST_IMM(inst));
}

/* What a comparison gives has no fractions. */
FORCE_INLINE void set_comparison(pgxp_value_t *dest, bool result)
{
   dest->x     = result ? 1.0f : 0.0f;
   dest->y     = 0.0f;
   dest->z     = 0.0f;
   dest->flags = VALID_XY;
   dest->value = result;
}

void pgxp_cpu_slti(uint32_t inst, uint32_t rs)
{
   set_comparison(&s_cpu[INST_RT(inst)], (int32_t)rs < (int32_t)INST_IMM_SEXT(inst));
}

void pgxp_cpu_sltiu(uint32_t inst, uint32_t rs)
{
   set_comparison(&s_cpu[INST_RT(inst)], rs < INST_IMM_SEXT(inst));
}

void pgxp_cpu_lui(uint32_t inst)
{
   pgxp_value_t *dest = &s_cpu[INST_RT(inst)];

   dest->x     = 0.0f;
   dest->y     = (float)LOW_HALF(inst);
   dest->z     = 0.0f;
   dest->flags = VALID_XY;
   dest->value = INST_IMM(inst) << 16;
}

/*
 * Arithmetic with registers
 */

void pgxp_cpu_add(uint32_t inst, uint32_t rs, uint32_t rt)
{
   pgxp_value_t *s = &s_cpu[INST_RS(inst)];
   pgxp_value_t *t = &s_cpu[INST_RT(inst)];
   pgxp_value_t  result;

   if (rt == 0)
   {
      validate(s, rs);
      result = *s;
   }
   else
   {
      float x;

      validate_operands(s, rs, t, rt);
      result        = *s;
      x             = (float)unwrap(s->x) + (float)unwrap(t->x);
      result.x      = (float)wrap_signed(x);
      result.y      = wrap_sum(s->y + (t->y + carry_of_sum(x)));
      result.flags &= t->flags | VALID_Z;
   }
   result.value = rs + rt;
   s_cpu[INST_RD(inst)] = result;
}

void pgxp_cpu_sub(uint32_t inst, uint32_t rs, uint32_t rt)
{
   pgxp_value_t *s = &s_cpu[INST_RS(inst)];
   pgxp_value_t *t = &s_cpu[INST_RT(inst)];
   pgxp_value_t  result;
   float         x;

   validate_operands(s, rs, t, rt);
   result        = *s;
   x             = (float)unwrap(s->x) - (float)unwrap(t->x);
   result.x      = (float)wrap_signed(x);
   result.y      = wrap_sum(s->y - (t->y - carry_of_sum(x)));
   result.flags &= t->flags | VALID_Z;
   result.value  = rs - rt;
   s_cpu[INST_RD(inst)] = result;
}

/* Each half is one of the operands' if it came out the same, and has no fractions otherwise. */
static void bitwise(uint32_t inst, uint32_t value, uint32_t rs, uint32_t rt)
{
   pgxp_value_t *s = &s_cpu[INST_RS(inst)];
   pgxp_value_t *t = &s_cpu[INST_RT(inst)];
   pgxp_value_t  result;

   validate_operands(s, rs, t, rt);

   if ((value & 0xFFFFu) != 0 && ((value ^ rs) & 0xFFFFu) == 0)
   {
      result.x     = s->x;
      result.flags = s->flags & VALID_X;
   }
   else if ((value & 0xFFFFu) != 0 && ((value ^ rt) & 0xFFFFu) == 0)
   {
      result.x     = t->x;
      result.flags = t->flags & VALID_X;
   }
   else
   {
      result.x     = (float)LOW_HALF(value);
      result.flags = VALID_X;
   }

   if ((value >> 16) != 0 && ((value ^ rs) >> 16) == 0)
   {
      result.y      = s->y;
      result.flags |= s->flags & VALID_Y;
   }
   else if ((value >> 16) != 0 && ((value ^ rt) >> 16) == 0)
   {
      result.y      = t->y;
      result.flags |= t->flags & VALID_Y;
   }
   else
   {
      result.y      = (float)HIGH_HALF(value);
      result.flags |= VALID_Y;
   }

   result.z = 0.0f;
   if (s->flags & VALID_Z)
   {
      result.z      = s->z;
      result.flags |= VALID_Z;
   }
   else if (t->flags & VALID_Z)
   {
      result.z      = t->z;
      result.flags |= VALID_Z;
   }

   result.value = value;
   s_cpu[INST_RD(inst)] = result;
}

void pgxp_cpu_and(uint32_t inst, uint32_t rs, uint32_t rt)
{
   bitwise(inst, rs & rt, rs, rt);
}

void pgxp_cpu_or(uint32_t inst, uint32_t rs, uint32_t rt)
{
   bitwise(inst, rs | rt, rs, rt);
}

void pgxp_cpu_xor(uint32_t inst, uint32_t rs, uint32_t rt)
{
   bitwise(inst, rs ^ rt, rs, rt);
}

void pgxp_cpu_nor(uint32_t inst, uint32_t rs, uint32_t rt)
{
   bitwise(inst, ~(rs | rt), rs, rt);
}

void pgxp_cpu_slt(uint32_t inst, uint32_t rs, uint32_t rt)
{
   set_comparison(&s_cpu[INST_RD(inst)], (int32_t)rs < (int32_t)rt);
}

void pgxp_cpu_sltu(uint32_t inst, uint32_t rs, uint32_t rt)
{
   set_comparison(&s_cpu[INST_RD(inst)], rs < rt);
}

/*
 * Multiplication and division
 */

FORCE_INLINE void set_hi_lo_flags(const pgxp_value_t *s, const pgxp_value_t *t)
{
   HI->z     = LO->z     = s->z;
   HI->flags = LO->flags = s->flags & (t->flags | VALID_Z);
}

FORCE_INLINE void multiply(uint32_t inst, uint32_t rs, uint32_t rt, const bool is_signed)
{
   pgxp_value_t  *s = &s_cpu[INST_RS(inst)];
   pgxp_value_t  *t = &s_cpu[INST_RT(inst)];
   const uint64_t result = is_signed ? (uint64_t)((int64_t)(int32_t)rs * (int64_t)(int32_t)rt)
                                     : ((uint64_t)rs * (uint64_t)rt);
   double         sx, sy, tx, ty, low, middle, high;

   validate_operands(s, rs, t, rt);
   set_hi_lo_flags(s, t);

   sx     = unwrap(s->x);
   tx     = unwrap(t->x);
   sy     = is_signed ? s->y : unwrap(s->y);
   ty     = is_signed ? t->y : unwrap(t->y);
   low    = sx * tx;
   middle = carry(low) + (sx * ty + sy * tx);
   high   = carry(middle) + sy * ty;

   LO->x     = (float)wrap_signed(low);
   LO->y     = (float)wrap_signed(middle);
   HI->x     = (float)wrap_signed(high);
   HI->y     = (float)wrap_signed(carry(high));
   LO->value = (uint32_t)result;
   HI->value = (uint32_t)(result >> 32);
}

void pgxp_cpu_mult(uint32_t inst, uint32_t rs, uint32_t rt)
{
   multiply(inst, rs, rt, true);
}

void pgxp_cpu_multu(uint32_t inst, uint32_t rs, uint32_t rt)
{
   multiply(inst, rs, rt, false);
}

FORCE_INLINE void divide(uint32_t inst, uint32_t rs, uint32_t rt, const bool is_signed)
{
   pgxp_value_t *s = &s_cpu[INST_RS(inst)];
   pgxp_value_t *t = &s_cpu[INST_RT(inst)];
   double        dividend, divisor;

   if (rt == 0)
   {
      LO->value = (is_signed && (int32_t)rs < 0) ? 1u : 0xFFFFFFFFu;
      HI->value = rs;
   }
   else if (!is_signed)
   {
      LO->value = rs / rt;
      HI->value = rs % rt;
   }
   else if (rs == 0x80000000u && rt == 0xFFFFFFFFu)
   {
      LO->value = 0x80000000u;
      HI->value = 0;
   }
   else
   {
      LO->value = (uint32_t)((int32_t)rs / (int32_t)rt);
      HI->value = (uint32_t)((int32_t)rs % (int32_t)rt);
   }

   validate_operands(s, rs, t, rt);
   set_hi_lo_flags(s, t);

   dividend = unwrap(s->x) + (is_signed ? s->y : unwrap(s->y)) * 65536.0;
   divisor  = unwrap(t->x) + (is_signed ? t->y : unwrap(t->y)) * 65536.0;
   if (divisor == 0.0)
   {
      /* There is no quotient, and the console's is as good as it gets. */
      LO->x = (float)LOW_HALF(LO->value);
      LO->y = (float)HIGH_HALF(LO->value);
      HI->x = (float)LOW_HALF(HI->value);
      HI->y = (float)HIGH_HALF(HI->value);
   }
   else
   {
      const double quotient  = dividend / divisor;
      const double remainder = fmod(dividend, divisor);

      LO->x = (float)wrap_signed(quotient);
      LO->y = (float)wrap_signed(carry(quotient));
      HI->x = (float)wrap_signed(remainder);
      HI->y = (float)wrap_signed(carry(remainder));
   }
}

void pgxp_cpu_div(uint32_t inst, uint32_t rs, uint32_t rt)
{
   divide(inst, rs, rt, true);
}

void pgxp_cpu_divu(uint32_t inst, uint32_t rs, uint32_t rt)
{
   divide(inst, rs, rt, false);
}

/*
 * Shifts
 */

static void shift_left(uint32_t inst, uint32_t rt, uint32_t amount)
{
   pgxp_value_t *t    = &s_cpu[INST_RT(inst)];
   pgxp_value_t *dest = &s_cpu[INST_RD(inst)];
   double        x, y;

   validate(t, rt);
   x = unwrap(t->x);
   y = unwrap(t->y);
   if (amount >= 16)
   {
      y = wrap_signed(x * (double)(1 << (amount - 16)));
      x = 0.0;
   }
   else
   {
      const double scale = (double)(1 << amount);

      x *= scale;
      y  = wrap_signed(y * scale + carry(x));
      x  = wrap_signed(x);
   }

   dest->x     = (float)x;
   dest->y     = (float)y;
   dest->z     = t->z;
   dest->flags = t->flags;
   dest->value = rt << amount;
}

static void shift_right(uint32_t inst, uint32_t rt, uint32_t amount, bool arithmetic)
{
   pgxp_value_t  *t    = &s_cpu[INST_RT(inst)];
   pgxp_value_t  *dest = &s_cpu[INST_RD(inst)];
   /* The halves by themselves, to see whether more than signs is left of them: the high one with the sign of the
    * low one below it. */
   const int32_t  low       = LOW_HALF(rt);
   const int32_t  sign      = (low < 0) ? -1 : 0;
   const int32_t  low_left  = (int16_t)(low >> amount);
   const uint32_t high      = (rt & 0xFFFF0000u) | ((uint32_t)sign & 0xFFFFu);
   const uint32_t high_left = arithmetic ? (uint32_t)((int32_t)high >> amount) : (high >> amount);
   const double   scale     = (double)((uint32_t)1 << amount);
   double         x, y;

   validate(t, rt);
   x = t->x;
   y = arithmetic ? t->y : unwrap(t->y);

   if (low_left != sign)
      x /= scale;
   else
      x = low_left;

   if (LOW_HALF(high_left) != sign)
   {
      if (amount == 16)
         x = y;
      else if (amount < 16)
      {
         const double into_low = (double)(1 << (16 - amount));

         x += y * into_low;
         if (t->x < 0)
            x += into_low;
      }
      else
         x += y / (double)(1 << (amount - 16));
   }

   if (HIGH_HALF(high_left) == 0 || HIGH_HALF(high_left) == -1)
      y = HIGH_HALF(high_left);
   else
      y /= scale;

   dest->x     = (float)wrap_signed(x);
   dest->y     = (float)wrap_signed(y);
   dest->z     = t->z;
   dest->flags = t->flags;
   dest->value = arithmetic ? (uint32_t)((int32_t)rt >> amount) : (rt >> amount);
}

void pgxp_cpu_sll(uint32_t inst, uint32_t rt)
{
   shift_left(inst, rt, INST_SA(inst));
}

void pgxp_cpu_srl(uint32_t inst, uint32_t rt)
{
   shift_right(inst, rt, INST_SA(inst), false);
}

void pgxp_cpu_sra(uint32_t inst, uint32_t rt)
{
   shift_right(inst, rt, INST_SA(inst), true);
}

void pgxp_cpu_sllv(uint32_t inst, uint32_t rt, uint32_t rs)
{
   shift_left(inst, rt, rs & 0x1Fu);
}

void pgxp_cpu_srlv(uint32_t inst, uint32_t rt, uint32_t rs)
{
   shift_right(inst, rt, rs & 0x1Fu, false);
}

void pgxp_cpu_srav(uint32_t inst, uint32_t rt, uint32_t rs)
{
   shift_right(inst, rt, rs & 0x1Fu, true);
}

/*
 * Moves
 */

FORCE_INLINE void move(pgxp_value_t *dest, pgxp_value_t *src, uint32_t value)
{
   validate(src, value);
   *dest = *src;
}

void pgxp_cpu_mfhi(uint32_t inst, uint32_t hi)
{
   move(&s_cpu[INST_RD(inst)], HI, hi);
}

void pgxp_cpu_mthi(uint32_t inst, uint32_t rs)
{
   move(HI, &s_cpu[INST_RS(inst)], rs);
}

void pgxp_cpu_mflo(uint32_t inst, uint32_t lo)
{
   move(&s_cpu[INST_RD(inst)], LO, lo);
}

void pgxp_cpu_mtlo(uint32_t inst, uint32_t rs)
{
   move(LO, &s_cpu[INST_RS(inst)], rs);
}

void pgxp_cpu_mfc0(uint32_t inst, uint32_t value)
{
   pgxp_value_t *dest = &s_cpu[INST_RT(inst)];

   move(dest, &s_cp0[INST_RD(inst)], value);
   dest->value = value;
}

void pgxp_cpu_mtc0(uint32_t inst, uint32_t value, uint32_t rt)
{
   pgxp_value_t *dest = &s_cp0[INST_RD(inst)];

   move(dest, &s_cpu[INST_RT(inst)], rt);
   dest->value = value;
}

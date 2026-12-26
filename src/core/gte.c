#include "gte.h"

#include <string.h>

#include <compat/intrinsics.h>

#include "common/force_inline.h"
#include "cpu_core.h"
#include "host_display.h"
#include "pgxp.h"
#include "settings.h"

#define REGS g_state.gte_regs

#define IR_MIN (-0x8000)
#define IR_MAX 0x7FFF

/* The bits of the flags register, of MAC and IR with number i from 1 to 3 and color channel c from 0. */
#define FLAG_MAC_OVERFLOW(i)    ((uint32_t)1 << (31 - (i)))
#define FLAG_MAC_UNDERFLOW(i)   ((uint32_t)1 << (28 - (i)))
#define FLAG_IR_SATURATED(i)    ((uint32_t)1 << (25 - (i)))
#define FLAG_COLOR_SATURATED(c) ((uint32_t)1 << (21 - (c)))
#define FLAG_SZ1_OTZ_SATURATED  ((uint32_t)1 << 18)
#define FLAG_DIVIDE_OVERFLOW    ((uint32_t)1 << 17)
#define FLAG_MAC0_OVERFLOW      ((uint32_t)1 << 16)
#define FLAG_MAC0_UNDERFLOW     ((uint32_t)1 << 15)
#define FLAG_SX2_SATURATED      ((uint32_t)1 << 14)
#define FLAG_SY2_SATURATED      ((uint32_t)1 << 13)
#define FLAG_IR0_SATURATED      ((uint32_t)1 << 12)

/* The registers as they are read and written, where an index is easier than a name. */
#define DR_OTZ  7
#define DR_IR   8
#define DR_SXY0 12
#define DR_SXY1 13
#define DR_SXY2 14
#define DR_SXYP 15
#define DR_SZ0  16
#define DR_RGB0 20
#define DR_MAC  24

static DisplayAspectRatio s_aspect_ratio = DISPLAY_ASPECT_RATIO_R4_3;
/* What to scale X by for DISPLAY_ASPECT_RATIO_CUSTOM and DISPLAY_ASPECT_RATIO_MATCH_WINDOW. */
static uint32_t s_custom_numerator   = 1;
static uint32_t s_custom_denominator = 1;
static float    s_custom_scale       = 1.0f;

static const uint8_t s_unr_table[257] = {
   0xFF, 0xFD, 0xFB, 0xF9, 0xF7, 0xF5, 0xF3, 0xF1, 0xEF, 0xEE, 0xEC, 0xEA, 0xE8, 0xE6, 0xE4, 0xE3,
   0xE1, 0xDF, 0xDD, 0xDC, 0xDA, 0xD8, 0xD6, 0xD5, 0xD3, 0xD1, 0xD0, 0xCE, 0xCD, 0xCB, 0xC9, 0xC8,
   0xC6, 0xC5, 0xC3, 0xC1, 0xC0, 0xBE, 0xBD, 0xBB, 0xBA, 0xB8, 0xB7, 0xB5, 0xB4, 0xB2, 0xB1, 0xB0,
   0xAE, 0xAD, 0xAB, 0xAA, 0xA9, 0xA7, 0xA6, 0xA4, 0xA3, 0xA2, 0xA0, 0x9F, 0x9E, 0x9C, 0x9B, 0x9A,
   0x99, 0x97, 0x96, 0x95, 0x94, 0x92, 0x91, 0x90, 0x8F, 0x8D, 0x8C, 0x8B, 0x8A, 0x89, 0x87, 0x86,
   0x85, 0x84, 0x83, 0x82, 0x81, 0x7F, 0x7E, 0x7D, 0x7C, 0x7B, 0x7A, 0x79, 0x78, 0x77, 0x75, 0x74,
   0x73, 0x72, 0x71, 0x70, 0x6F, 0x6E, 0x6D, 0x6C, 0x6B, 0x6A, 0x69, 0x68, 0x67, 0x66, 0x65, 0x64,
   0x63, 0x62, 0x61, 0x60, 0x5F, 0x5E, 0x5D, 0x5D, 0x5C, 0x5B, 0x5A, 0x59, 0x58, 0x57, 0x56, 0x55,
   0x54, 0x53, 0x53, 0x52, 0x51, 0x50, 0x4F, 0x4E, 0x4D, 0x4D, 0x4C, 0x4B, 0x4A, 0x49, 0x48, 0x48,
   0x47, 0x46, 0x45, 0x44, 0x43, 0x43, 0x42, 0x41, 0x40, 0x3F, 0x3F, 0x3E, 0x3D, 0x3C, 0x3C, 0x3B,
   0x3A, 0x39, 0x39, 0x38, 0x37, 0x36, 0x36, 0x35, 0x34, 0x33, 0x33, 0x32, 0x31, 0x31, 0x30, 0x2F,
   0x2E, 0x2E, 0x2D, 0x2C, 0x2C, 0x2B, 0x2A, 0x2A, 0x29, 0x28, 0x28, 0x27, 0x26, 0x26, 0x25, 0x24,
   0x24, 0x23, 0x22, 0x22, 0x21, 0x20, 0x20, 0x1F, 0x1E, 0x1E, 0x1D, 0x1D, 0x1C, 0x1B, 0x1B, 0x1A,
   0x19, 0x19, 0x18, 0x18, 0x17, 0x16, 0x16, 0x15, 0x15, 0x14, 0x14, 0x13, 0x12, 0x12, 0x11, 0x11,
   0x10, 0x0F, 0x0F, 0x0E, 0x0E, 0x0D, 0x0D, 0x0C, 0x0C, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08,
   0x07, 0x07, 0x06, 0x06, 0x05, 0x05, 0x04, 0x04, 0x03, 0x03, 0x02, 0x02, 0x01, 0x01, 0x00, 0x00,
   0x00 /* for (divisor - 0x7FC0) / 0x80 = 0x100 */
};

/*
 * Registers
 */

static uint32_t greatest_common_divisor(uint32_t a, uint32_t b)
{
   while (b != 0)
   {
      const uint32_t rest = a % b;
      a = b;
      b = rest;
   }
   return a;
}

void gte_update_aspect_ratio(void)
{
   uint32_t num, denom, x, y, divisor;

   s_aspect_ratio = g_settings.gpu_widescreen_hack ? g_settings.display_aspect_ratio : DISPLAY_ASPECT_RATIO_R4_3;
   if (s_aspect_ratio == DISPLAY_ASPECT_RATIO_MATCH_WINDOW)
   {
      const uint32_t window = host_display_window_size();

      num   = HOST_SIZE_WIDTH(window);
      denom = HOST_SIZE_HEIGHT(window);
   }
   else if (s_aspect_ratio == DISPLAY_ASPECT_RATIO_CUSTOM)
   {
      num   = g_settings.display_aspect_ratio_custom_numerator;
      denom = g_settings.display_aspect_ratio_custom_denominator;
   }
   else
      return;

   if (num == 0 || denom == 0)
   {
      s_aspect_ratio = DISPLAY_ASPECT_RATIO_R4_3;
      return;
   }

   /* (4 / 3) / (num / denom) */
   x                    = 4 * denom;
   y                    = 3 * num;
   divisor              = greatest_common_divisor(x, y);
   s_custom_numerator   = x / divisor;
   s_custom_denominator = y / divisor;
   s_custom_scale       = (float)((4.0 / 3.0) / ((double)num / (double)denom));
}

void gte_initialize(void)
{
   gte_update_aspect_ratio();
   gte_reset();
}

void gte_reset(void)
{
   memset(&REGS, 0, sizeof(REGS));
}

bool gte_do_state(state_wrapper_t *sw)
{
   STATE_DO(sw, REGS.r32);
   return !sw->error;
}

/* IR as one of the 5-bit channels of IRGB */
FORCE_INLINE uint32_t ir_to_5bit(int32_t ir)
{
   return (ir < 0) ? 0 : (ir >= 0x1F * 0x80) ? 0x1F : ((uint32_t)ir >> 7);
}

uint32_t gte_read_register(uint32_t index)
{
   switch (index)
   {
      case 15: /* SXYP, a mirror of SXY2 */
         return REGS.r32[DR_SXY2];

      case 28: /* IRGB */
      case 29: /* ORGB */
         return ir_to_5bit(REGS.IR1) | (ir_to_5bit(REGS.IR2) << 5) | (ir_to_5bit(REGS.IR3) << 10);

      default:
         return REGS.r32[index];
   }
}

void gte_write_register(uint32_t index, uint32_t value)
{
   switch (index)
   {
      case 1:  /* VZ0 */
      case 3:  /* VZ1 */
      case 5:  /* VZ2 */
      case 8:  /* IR0 */
      case 9:  /* IR1 */
      case 10: /* IR2 */
      case 11: /* IR3 */
      case 36: /* RT33 */
      case 44: /* L33 */
      case 52: /* LB3 */
      case 58: /* H: read with its sign, used without */
      case 59: /* DQA */
      case 61: /* ZSF3 */
      case 62: /* ZSF4 */
         REGS.r32[index] = (uint32_t)(int32_t)(int16_t)value;
         break;

      case 7:  /* OTZ */
      case 16: /* SZ0 */
      case 17: /* SZ1 */
      case 18: /* SZ2 */
      case 19: /* SZ3 */
         REGS.r32[index] = value & 0xFFFFu;
         break;

      case 15: /* SXYP: pushes to the FIFO */
         REGS.r32[DR_SXY0] = REGS.r32[DR_SXY1];
         REGS.r32[DR_SXY1] = REGS.r32[DR_SXY2];
         REGS.r32[DR_SXY2] = value;
         break;

      case 28: /* IRGB: 5 bits to each of IR1 to IR3 */
         REGS.IRGB            = value & 0x7FFFu;
         REGS.r32[DR_IR + 1] = (value & 0x1Fu) << 7;
         REGS.r32[DR_IR + 2] = ((value >> 5) & 0x1Fu) << 7;
         REGS.r32[DR_IR + 3] = ((value >> 10) & 0x1Fu) << 7;
         break;

      case 30: /* LZCS: LZCR counts the bits at the top that are like the first */
         REGS.LZCS = (int32_t)value;
         REGS.LZCR = compat_clz_u32((value & 0x80000000u) ? ~value : value);
         break;

      case 29: /* ORGB, read only */
      case 31: /* LZCR, read only */
         break;

      case 63: /* FLAG */
         REGS.FLAG.bits = value & 0x7FFFF000u;
         GTE_FLAGS_UPDATE_ERROR(REGS.FLAG);
         break;

      default:
         REGS.r32[index] = value;
         break;
   }
}

/*
 * What the commands are made of. i is a constant, the number of the MAC and IR it is for.
 */

FORCE_INLINE void check_mac_overflow(const uint32_t i, int64_t value)
{
   const int64_t limit = (int64_t)1 << (i == 0 ? 31 : 43);

   /* below zero and above the range at once */
   if ((uint64_t)value + (uint64_t)limit >= (uint64_t)limit * 2)
   {
      if (value < 0)
         REGS.FLAG.bits |= (i == 0) ? FLAG_MAC0_UNDERFLOW : FLAG_MAC_UNDERFLOW(i);
      else
         REGS.FLAG.bits |= (i == 0) ? FLAG_MAC0_OVERFLOW : FLAG_MAC_OVERFLOW(i);
   }
}

/* A sum goes on with the 44 bits there are. */
FORCE_INLINE int64_t extend_mac(const uint32_t i, int64_t value)
{
   check_mac_overflow(i, value);
   return (int64_t)((uint64_t)value << 20) >> 20;
}

FORCE_INLINE void set_mac(const uint32_t i, int64_t value, uint32_t shift)
{
   check_mac_overflow(i, value);
   REGS.dr32[DR_MAC + i] = (uint32_t)(value >> shift);
}

FORCE_INLINE void set_ir(const uint32_t i, int32_t value, bool lm)
{
   const int32_t minimum = lm ? 0 : IR_MIN;

   if (value < minimum)
   {
      value = minimum;
      REGS.FLAG.bits |= FLAG_IR_SATURATED(i);
   }
   else if (value > IR_MAX)
   {
      value = IR_MAX;
      REGS.FLAG.bits |= FLAG_IR_SATURATED(i);
   }
   REGS.dr32[DR_IR + i] = (uint32_t)value;
}

FORCE_INLINE void set_ir0(int32_t value)
{
   if (value < 0)
   {
      value = 0;
      REGS.FLAG.bits |= FLAG_IR0_SATURATED;
   }
   else if (value > 0x1000)
   {
      value = 0x1000;
      REGS.FLAG.bits |= FLAG_IR0_SATURATED;
   }
   REGS.dr32[DR_IR] = (uint32_t)value;
}

FORCE_INLINE void set_mac_and_ir(const uint32_t i, int64_t value, uint32_t shift, bool lm)
{
   int32_t shifted;

   check_mac_overflow(i, value);
   shifted               = (int32_t)(value >> shift);
   REGS.dr32[DR_MAC + i] = (uint32_t)shifted;
   set_ir(i, shifted, lm);
}

FORCE_INLINE uint32_t saturate_u16(int32_t value)
{
   if ((uint32_t)value > 0xFFFFu)
   {
      REGS.FLAG.bits |= FLAG_SZ1_OTZ_SATURATED;
      return (value < 0) ? 0 : 0xFFFFu;
   }
   return (uint32_t)value;
}

FORCE_INLINE uint32_t saturate_color(const uint32_t channel, int32_t value)
{
   if ((uint32_t)value > 0xFFu)
   {
      REGS.FLAG.bits |= FLAG_COLOR_SATURATED(channel);
      return (value < 0) ? 0 : 0xFFu;
   }
   return (uint32_t)value;
}

FORCE_INLINE int32_t saturate_sxy(int32_t value, const uint32_t flag)
{
   if (value < -1024)
   {
      REGS.FLAG.bits |= flag;
      return -1024;
   }
   if (value > 1023)
   {
      REGS.FLAG.bits |= flag;
      return 1023;
   }
   return value;
}

FORCE_INLINE void push_sxy(int32_t x, int32_t y)
{
   x = saturate_sxy(x, FLAG_SX2_SATURATED);
   y = saturate_sxy(y, FLAG_SY2_SATURATED);

   REGS.dr32[DR_SXY0] = REGS.dr32[DR_SXY1];
   REGS.dr32[DR_SXY1] = REGS.dr32[DR_SXY2];
   REGS.dr32[DR_SXY2] = ((uint32_t)x & 0xFFFFu) | ((uint32_t)y << 16);
}

FORCE_INLINE void push_sz(int32_t value)
{
   const uint32_t sz = saturate_u16(value);

   REGS.dr32[DR_SZ0]     = REGS.dr32[DR_SZ0 + 1];
   REGS.dr32[DR_SZ0 + 1] = REGS.dr32[DR_SZ0 + 2];
   REGS.dr32[DR_SZ0 + 2] = REGS.dr32[DR_SZ0 + 3];
   REGS.dr32[DR_SZ0 + 3] = sz;
}

/* Color FIFO = [MAC1 / 16, MAC2 / 16, MAC3 / 16, CODE] */
static void push_rgb_from_mac(void)
{
   const uint32_t r = saturate_color(0, REGS.MAC1 >> 4);
   const uint32_t g = saturate_color(1, REGS.MAC2 >> 4);
   const uint32_t b = saturate_color(2, REGS.MAC3 >> 4);

   REGS.dr32[DR_RGB0]     = REGS.dr32[DR_RGB0 + 1];
   REGS.dr32[DR_RGB0 + 1] = REGS.dr32[DR_RGB0 + 2];
   REGS.dr32[DR_RGB0 + 2] = r | (g << 8) | (b << 16) | ((uint32_t)REGS.RGBC[3] << 24);
}

/* ((lhs * 0x20000 / rhs) + 1) / 2 the way the console does it, with a table and Newton-Raphson */
FORCE_INLINE uint32_t unr_divide(uint32_t lhs, uint32_t rhs)
{
   uint32_t shift, divisor, reciprocal, result;
   int32_t  x, d;

   if (rhs * 2 <= lhs)
   {
      REGS.FLAG.bits |= FLAG_DIVIDE_OVERFLOW;
      return 0x1FFFF;
   }

   /* rhs has 16 bits, and is not zero */
   shift      = compat_clz_u32(rhs) - 16;
   lhs      <<= shift;
   rhs      <<= shift;
   divisor    = rhs | 0x8000u;
   x          = 0x101 + (int32_t)s_unr_table[((divisor & 0x7FFFu) + 0x40u) >> 7];
   d          = (((int32_t)divisor * -x) + 0x80) >> 8;
   reciprocal = (uint32_t)(((x * (0x20000 + d)) + 0x80) >> 8);
   result     = (uint32_t)(((uint64_t)lhs * reciprocal + 0x8000u) >> 16);

   /* FE3Fh / 7F20h and F015h / 780Bh give 20000h, which is saturated without a flag. */
   return (result > 0x1FFFF) ? 0x1FFFF : result;
}

#define MUL64(a, b) ((int64_t)(a) * (int64_t)(b))

/* [IR1, IR2, IR3] = [MAC1, MAC2, MAC3] = (M * V) SAR (sf * 12) */
static void mul_mat_vec(const int16_t M[3][3], int16_t vx, int16_t vy, int16_t vz, uint32_t shift, bool lm)
{
#define ROW(i) \
   set_mac_and_ir((i) + 1, extend_mac((i) + 1, MUL64(M[i][0], vx) + MUL64(M[i][1], vy)) + MUL64(M[i][2], vz), \
         shift, lm)
   ROW(0);
   ROW(1);
   ROW(2);
#undef ROW
}

/* [IR1, IR2, IR3] = [MAC1, MAC2, MAC3] = (T * 1000h + M * V) SAR (sf * 12) */
static void mul_mat_vec_add(const int16_t M[3][3], const int32_t T[3], int16_t vx, int16_t vy, int16_t vz,
      uint32_t shift, bool lm)
{
#define ROW(i) \
   set_mac_and_ir((i) + 1, \
         extend_mac((i) + 1, \
               extend_mac((i) + 1, MUL64(T[i], 0x1000) + MUL64(M[i][0], vx)) + MUL64(M[i][1], vy)) \
               + MUL64(M[i][2], vz), \
         shift, lm)
   ROW(0);
   ROW(1);
   ROW(2);
#undef ROW
}

/* With the far color the first two terms only end up in the flags. */
static void mul_mat_vec_add_buggy(const int16_t M[3][3], const int32_t T[3], int16_t vx, int16_t vy, int16_t vz,
      uint32_t shift, bool lm)
{
#define ROW(i) \
   do \
   { \
      set_ir((i) + 1, \
            (int32_t)(extend_mac((i) + 1, extend_mac((i) + 1, MUL64(T[i], 0x1000) + MUL64(M[i][0], vx))) >> shift), \
            false); \
      set_mac_and_ir((i) + 1, extend_mac((i) + 1, MUL64(M[i][1], vy)) + MUL64(M[i][2], vz), shift, lm); \
   } while (0)
   ROW(0);
   ROW(1);
   ROW(2);
#undef ROW
}

/* [IR1, IR2, IR3] = [MAC1, MAC2, MAC3] = MAC + (FC - MAC) * IR0 */
FORCE_INLINE void interpolate_color(int64_t mac1, int64_t mac2, int64_t mac3, uint32_t shift, bool lm)
{
   set_mac_and_ir(1, MUL64(REGS.FC[0], 0x1000) - mac1, shift, false);
   set_mac_and_ir(2, MUL64(REGS.FC[1], 0x1000) - mac2, shift, false);
   set_mac_and_ir(3, MUL64(REGS.FC[2], 0x1000) - mac3, shift, false);

   set_mac_and_ir(1, (int32_t)REGS.IR1 * REGS.IR0 + mac1, shift, lm);
   set_mac_and_ir(2, (int32_t)REGS.IR2 * REGS.IR0 + mac2, shift, lm);
   set_mac_and_ir(3, (int32_t)REGS.IR3 * REGS.IR0 + mac3, shift, lm);
}

/* [R * IR1, G * IR2, B * IR3] SHL 4; this cannot overflow */
#define COLOR_MUL_IR(channel, ir) ((int32_t)REGS.RGBC[channel] * (ir) * 16)

FORCE_INLINE void set_mac_and_ir_to_color(uint32_t shift, bool lm)
{
   set_mac_and_ir(1, COLOR_MUL_IR(0, REGS.IR1), shift, lm);
   set_mac_and_ir(2, COLOR_MUL_IR(1, REGS.IR2), shift, lm);
   set_mac_and_ir(3, COLOR_MUL_IR(2, REGS.IR3), shift, lm);
}

FORCE_INLINE void interpolate_ir_color(uint32_t shift, bool lm)
{
   const int32_t mac1 = COLOR_MUL_IR(0, REGS.IR1);
   const int32_t mac2 = COLOR_MUL_IR(1, REGS.IR2);
   const int32_t mac3 = COLOR_MUL_IR(2, REGS.IR3);

   interpolate_color(mac1, mac2, mac3, shift, lm);
}

/*
 * Commands
 */

#define COMMAND_BEGIN() (REGS.FLAG.bits = 0)
#define COMMAND_END()   GTE_FLAGS_UPDATE_ERROR(REGS.FLAG)

static void command_mvmva(gte_instruction_t inst)
{
   static const int32_t zero[3] = {0, 0, 0};
   const uint32_t       shift   = GTE_INSTRUCTION_SHIFT(inst);
   const bool           lm      = inst.lm;
   const int16_t      (*M)[3];
   int16_t              garbage[3][3];
   int16_t              vx, vy, vz;

   COMMAND_BEGIN();

   switch (inst.mvmva_multiply_matrix)
   {
      case 0:
         M = (const int16_t (*)[3])REGS.RT;
         break;
      case 1:
         M = (const int16_t (*)[3])REGS.LLM;
         break;
      case 2:
         M = (const int16_t (*)[3])REGS.LCM;
         break;
      default:
         garbage[0][0] = (int16_t)-((int32_t)REGS.RGBC[0] << 4);
         garbage[0][1] = (int16_t)(REGS.RGBC[0] << 4);
         garbage[0][2] = REGS.IR0;
         garbage[1][0] = garbage[1][1] = garbage[1][2] = REGS.RT[0][2];
         garbage[2][0] = garbage[2][1] = garbage[2][2] = REGS.RT[1][1];
         M = (const int16_t (*)[3])garbage;
         break;
   }

   switch (inst.mvmva_multiply_vector)
   {
      case 0:
         vx = REGS.V0[0];
         vy = REGS.V0[1];
         vz = REGS.V0[2];
         break;
      case 1:
         vx = REGS.V1[0];
         vy = REGS.V1[1];
         vz = REGS.V1[2];
         break;
      case 2:
         vx = REGS.V2[0];
         vy = REGS.V2[1];
         vz = REGS.V2[2];
         break;
      default:
         vx = REGS.IR1;
         vy = REGS.IR2;
         vz = REGS.IR3;
         break;
   }

   switch (inst.mvmva_translation_vector)
   {
      case 0:
         mul_mat_vec_add(M, REGS.TR, vx, vy, vz, shift, lm);
         break;
      case 1:
         mul_mat_vec_add(M, REGS.BK, vx, vy, vz, shift, lm);
         break;
      case 2:
         mul_mat_vec_add_buggy(M, REGS.FC, vx, vy, vz, shift, lm);
         break;
      default:
         mul_mat_vec_add(M, zero, vx, vy, vz, shift, lm);
         break;
   }

   COMMAND_END();
}

static void command_sqr(gte_instruction_t inst)
{
   const uint32_t shift = GTE_INSTRUCTION_SHIFT(inst);
   const bool     lm    = inst.lm;

   COMMAND_BEGIN();

   /* 32 bits are enough. */
   REGS.MAC1 = ((int32_t)REGS.IR1 * REGS.IR1) >> shift;
   REGS.MAC2 = ((int32_t)REGS.IR2 * REGS.IR2) >> shift;
   REGS.MAC3 = ((int32_t)REGS.IR3 * REGS.IR3) >> shift;
   set_ir(1, REGS.MAC1, lm);
   set_ir(2, REGS.MAC2, lm);
   set_ir(3, REGS.MAC3, lm);

   COMMAND_END();
}

static void command_op(gte_instruction_t inst)
{
   const uint32_t shift = GTE_INSTRUCTION_SHIFT(inst);
   const bool     lm    = inst.lm;
   const int32_t  d1    = REGS.RT[0][0];
   const int32_t  d2    = REGS.RT[1][1];
   const int32_t  d3    = REGS.RT[2][2];
   /* Every step overwrites one. */
   const int32_t  ir1   = REGS.IR1;
   const int32_t  ir2   = REGS.IR2;
   const int32_t  ir3   = REGS.IR3;

   COMMAND_BEGIN();

   /* [MAC1, MAC2, MAC3] = [IR3 * D2 - IR2 * D3, IR1 * D3 - IR3 * D1, IR2 * D1 - IR1 * D2] SAR (sf * 12) */
   set_mac_and_ir(1, (int64_t)(ir3 * d2) - (ir2 * d3), shift, lm);
   set_mac_and_ir(2, (int64_t)(ir1 * d3) - (ir3 * d1), shift, lm);
   set_mac_and_ir(3, (int64_t)(ir2 * d1) - (ir1 * d2), shift, lm);

   COMMAND_END();
}

/* The vertex again, without rounding what the console rounds, for PGXP. */
static void push_precise_vertex(int64_t x, int64_t y, int64_t z, uint32_t shift, bool lm)
{
   const float h = (float)REGS.H;
   float       ir1, ir2, sz, h_div_sz, px, py;

   if (g_settings.gpu_pgxp_preserve_proj_fp)
   {
      const float scale = (float)(1 << shift);

      sz  = (float)z / 4096.0f;
      ir1 = (float)x / scale;
      ir2 = (float)y / scale;
      if (ir1 > (float)IR_MAX)
         ir1 = (float)IR_MAX;
      if (ir2 > (float)IR_MAX)
         ir2 = (float)IR_MAX;
      if (lm && ir1 < (float)IR_MIN)
         ir1 = (float)IR_MIN;
      if (lm && ir2 < (float)IR_MIN)
         ir2 = (float)IR_MIN;
   }
   else
   {
      sz  = (float)REGS.SZ3;
      ir1 = (float)REGS.IR1;
      ir2 = (float)REGS.IR2;
   }

   if (sz < h / 2.0f)
      sz = h / 2.0f;
   /* Both are zero without a projection plane, and the console gives the screen offset or thereabouts. */
   h_div_sz = (sz > 0.0f) ? (h / sz) : 0.0f;

   px = ir1 * h_div_sz;
   switch (s_aspect_ratio)
   {
      case DISPLAY_ASPECT_RATIO_MATCH_WINDOW:
      case DISPLAY_ASPECT_RATIO_CUSTOM:
         px = px * s_custom_scale;
         break;
      case DISPLAY_ASPECT_RATIO_R16_9:
         px = (px * 3.0f) / 4.0f;
         break;
      case DISPLAY_ASPECT_RATIO_R19_9:
         px = (px * 12.0f) / 19.0f;
         break;
      case DISPLAY_ASPECT_RATIO_R20_9:
         px = (px * 3.0f) / 5.0f;
         break;
      default:
         break;
   }
   px += (float)REGS.OFX / 65536.0f;
   py  = (float)REGS.OFY / 65536.0f + (ir2 * h_div_sz);

   px = (px < -1024.0f) ? -1024.0f : (px > 1023.0f) ? 1023.0f : px;
   py = (py < -1024.0f) ? -1024.0f : (py > 1023.0f) ? 1023.0f : py;
   pgxp_gte_push_vertex(px, py, sz, REGS.dr32[DR_SXY2]);
}

static void rtps(const int16_t V[3], uint32_t shift, bool lm, bool last)
{
#define ROW(i) \
   (extend_mac((i) + 1, \
         extend_mac((i) + 1, MUL64(REGS.TR[i], 0x1000) + MUL64(REGS.RT[i][0], V[0])) + MUL64(REGS.RT[i][1], V[1])) \
         + MUL64(REGS.RT[i][2], V[2]))
   /* [IR1, IR2, IR3] = [MAC1, MAC2, MAC3] = (TR * 1000h + RT * V) SAR (sf * 12) */
   const int64_t x = ROW(0);
   const int64_t y = ROW(1);
   const int64_t z = ROW(2);
   int64_t       h_div_sz, sx, sy;
#undef ROW

   set_mac(1, x, shift);
   set_mac(2, y, shift);
   set_mac(3, z, shift);
   set_ir(1, REGS.MAC1, lm);
   set_ir(2, REGS.MAC2, lm);

   /* The flag of IR3 is for MAC3 SAR 12 without lm even with sf = 0; its value is saturated as usual. */
   set_ir(3, (int32_t)(z >> 12), false);
   REGS.dr32[DR_IR + 3] = (uint32_t)((REGS.MAC3 > IR_MAX) ? IR_MAX
         : (REGS.MAC3 < (lm ? 0 : IR_MIN)) ? (lm ? 0 : IR_MIN) : REGS.MAC3);

   /* SZ3 = MAC3 SAR ((1 - sf) * 12) */
   push_sz((int32_t)(z >> 12));

   /* SX2 = (((H * 20000h / SZ3) + 1) / 2 * IR1 + OFX) / 10000h, SY2 with IR2 and OFY */
   h_div_sz = unr_divide(REGS.H, REGS.SZ3);
   sx       = h_div_sz * REGS.IR1;
   switch (s_aspect_ratio)
   {
      case DISPLAY_ASPECT_RATIO_R16_9:
         sx = (sx * 3) / 4;
         break;
      case DISPLAY_ASPECT_RATIO_R19_9:
         sx = (sx * 12) / 19;
         break;
      case DISPLAY_ASPECT_RATIO_R20_9:
         sx = (sx * 3) / 5;
         break;
      case DISPLAY_ASPECT_RATIO_CUSTOM:
      case DISPLAY_ASPECT_RATIO_MATCH_WINDOW:
         sx = (sx * (int64_t)s_custom_numerator) / (int64_t)s_custom_denominator;
         break;
      default:
         break;
   }
   sx += REGS.OFX;
   sy  = h_div_sz * REGS.IR2 + REGS.OFY;
   check_mac_overflow(0, sx);
   check_mac_overflow(0, sy);
   push_sxy((int32_t)(sx >> 16), (int32_t)(sy >> 16));

   if (g_settings.gpu_pgxp_enable)
      push_precise_vertex(x, y, z, shift, lm);

   if (last)
   {
      /* Depth cueing: MAC0 = ((H * 20000h / SZ3) + 1) / 2 * DQA + DQB, IR0 = MAC0 / 1000h */
      const int64_t sz = h_div_sz * REGS.DQA + REGS.DQB;

      set_mac(0, sz, 0);
      set_ir0((int32_t)(sz >> 12));
   }
}

static void command_rtps(gte_instruction_t inst)
{
   COMMAND_BEGIN();
   rtps(REGS.V0, GTE_INSTRUCTION_SHIFT(inst), inst.lm, true);
   COMMAND_END();
}

static void command_rtpt(gte_instruction_t inst)
{
   const uint32_t shift = GTE_INSTRUCTION_SHIFT(inst);
   const bool     lm    = inst.lm;

   COMMAND_BEGIN();
   rtps(REGS.V0, shift, lm, false);
   rtps(REGS.V1, shift, lm, false);
   rtps(REGS.V2, shift, lm, true);
   COMMAND_END();
}

static void command_nclip(gte_instruction_t inst)
{
   (void)inst;

   if (g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_culling)
   {
      float nclip;

      if (pgxp_gte_nclip(REGS.dr32[DR_SXY0], REGS.dr32[DR_SXY1], REGS.dr32[DR_SXY2], &nclip))
      {
         REGS.FLAG.bits = 0;
         REGS.MAC0      = (int32_t)nclip;
         return;
      }
   }

   COMMAND_BEGIN();
   /* MAC0 = SX0 * SY1 + SX1 * SY2 + SX2 * SY0 - SX0 * SY2 - SX1 * SY0 - SX2 * SY1 */
   set_mac(0, MUL64(REGS.SXY0[0], REGS.SXY1[1]) + MUL64(REGS.SXY1[0], REGS.SXY2[1])
         + MUL64(REGS.SXY2[0], REGS.SXY0[1]) - MUL64(REGS.SXY0[0], REGS.SXY2[1])
         - MUL64(REGS.SXY1[0], REGS.SXY0[1]) - MUL64(REGS.SXY2[0], REGS.SXY1[1]), 0);
   COMMAND_END();
}

/* MAC0 = scale * the sum of the Z values, OTZ = MAC0 / 1000h */
FORCE_INLINE void average_z(int16_t scale, uint32_t sum)
{
   const int64_t result = MUL64(scale, sum);

   COMMAND_BEGIN();
   set_mac(0, result, 0);
   REGS.dr32[DR_OTZ] = saturate_u16((int32_t)(result >> 12));
   COMMAND_END();
}

static void command_avsz3(gte_instruction_t inst)
{
   (void)inst;
   average_z(REGS.ZSF3, (uint32_t)REGS.SZ1 + REGS.SZ2 + REGS.SZ3);
}

static void command_avsz4(gte_instruction_t inst)
{
   (void)inst;
   average_z(REGS.ZSF4, (uint32_t)REGS.SZ0 + REGS.SZ1 + REGS.SZ2 + REGS.SZ3);
}

/* What the commands with a light source start with: IR = LLM * V, then IR = BK * 1000h + LCM * IR. */
FORCE_INLINE void light_color(uint32_t shift, bool lm)
{
   mul_mat_vec_add((const int16_t (*)[3])REGS.LCM, REGS.BK, REGS.IR1, REGS.IR2, REGS.IR3, shift, lm);
}

FORCE_INLINE void light_vertex(const int16_t V[3], uint32_t shift, bool lm)
{
   mul_mat_vec((const int16_t (*)[3])REGS.LLM, V[0], V[1], V[2], shift, lm);
   light_color(shift, lm);
}

static void ncs(const int16_t V[3], uint32_t shift, bool lm)
{
   light_vertex(V, shift, lm);
   push_rgb_from_mac();
}

static void nccs(const int16_t V[3], uint32_t shift, bool lm)
{
   light_vertex(V, shift, lm);
   set_mac_and_ir_to_color(shift, lm);
   push_rgb_from_mac();
}

static void ncds(const int16_t V[3], uint32_t shift, bool lm)
{
   light_vertex(V, shift, lm);
   interpolate_ir_color(shift, lm);
   push_rgb_from_mac();
}

/* For one vertex, and for three. */
#define VERTEX_COMMANDS(function) \
static void command_##function(gte_instruction_t inst) \
{ \
   COMMAND_BEGIN(); \
   function(REGS.V0, GTE_INSTRUCTION_SHIFT(inst), inst.lm); \
   COMMAND_END(); \
} \
\
static void command_##function##_triple(gte_instruction_t inst) \
{ \
   const uint32_t shift = GTE_INSTRUCTION_SHIFT(inst); \
   const bool     lm    = inst.lm; \
\
   COMMAND_BEGIN(); \
   function(REGS.V0, shift, lm); \
   function(REGS.V1, shift, lm); \
   function(REGS.V2, shift, lm); \
   COMMAND_END(); \
}

VERTEX_COMMANDS(ncs)
VERTEX_COMMANDS(nccs)
VERTEX_COMMANDS(ncds)

static void command_cc(gte_instruction_t inst)
{
   const uint32_t shift = GTE_INSTRUCTION_SHIFT(inst);
   const bool     lm    = inst.lm;

   COMMAND_BEGIN();
   light_color(shift, lm);
   set_mac_and_ir_to_color(shift, lm);
   push_rgb_from_mac();
   COMMAND_END();
}

static void command_cdp(gte_instruction_t inst)
{
   const uint32_t shift = GTE_INSTRUCTION_SHIFT(inst);
   const bool     lm    = inst.lm;

   COMMAND_BEGIN();
   light_color(shift, lm);
   interpolate_ir_color(shift, lm);
   push_rgb_from_mac();
   COMMAND_END();
}

/* From [R, G, B] SHL 16 towards the far color */
static void dpcs(const uint8_t color[3], uint32_t shift, bool lm)
{
   interpolate_color((int32_t)color[0] << 16, (int32_t)color[1] << 16, (int32_t)color[2] << 16, shift, lm);
   push_rgb_from_mac();
}

static void command_dpcs(gte_instruction_t inst)
{
   COMMAND_BEGIN();
   dpcs(REGS.RGBC, GTE_INSTRUCTION_SHIFT(inst), inst.lm);
   COMMAND_END();
}

static void command_dpct(gte_instruction_t inst)
{
   const uint32_t shift = GTE_INSTRUCTION_SHIFT(inst);
   const bool     lm    = inst.lm;

   /* Each pushes a color, so that the next is first. */
   COMMAND_BEGIN();
   dpcs(REGS.RGB0, shift, lm);
   dpcs(REGS.RGB0, shift, lm);
   dpcs(REGS.RGB0, shift, lm);
   COMMAND_END();
}

static void command_dcpl(gte_instruction_t inst)
{
   COMMAND_BEGIN();
   interpolate_ir_color(GTE_INSTRUCTION_SHIFT(inst), inst.lm);
   push_rgb_from_mac();
   COMMAND_END();
}

static void command_intpl(gte_instruction_t inst)
{
   COMMAND_BEGIN();
   interpolate_color((int32_t)REGS.IR1 * 0x1000, (int32_t)REGS.IR2 * 0x1000, (int32_t)REGS.IR3 * 0x1000,
         GTE_INSTRUCTION_SHIFT(inst), inst.lm);
   push_rgb_from_mac();
   COMMAND_END();
}

/* [IR1, IR2, IR3] = [MAC1, MAC2, MAC3] = ([MAC1, MAC2, MAC3] SHL (sf * 12) + [IR1, IR2, IR3] * IR0) SAR (sf * 12) */
static void command_gpl(gte_instruction_t inst)
{
   const uint32_t shift = GTE_INSTRUCTION_SHIFT(inst);
   const bool     lm    = inst.lm;
   const int32_t  scale = 1 << shift;

   COMMAND_BEGIN();
   set_mac_and_ir(1, (int32_t)REGS.IR1 * REGS.IR0 + MUL64(REGS.MAC1, scale), shift, lm);
   set_mac_and_ir(2, (int32_t)REGS.IR2 * REGS.IR0 + MUL64(REGS.MAC2, scale), shift, lm);
   set_mac_and_ir(3, (int32_t)REGS.IR3 * REGS.IR0 + MUL64(REGS.MAC3, scale), shift, lm);
   push_rgb_from_mac();
   COMMAND_END();
}

static void command_gpf(gte_instruction_t inst)
{
   const uint32_t shift = GTE_INSTRUCTION_SHIFT(inst);
   const bool     lm    = inst.lm;

   COMMAND_BEGIN();
   set_mac_and_ir(1, (int32_t)REGS.IR1 * REGS.IR0, shift, lm);
   set_mac_and_ir(2, (int32_t)REGS.IR2 * REGS.IR0, shift, lm);
   set_mac_and_ir(3, (int32_t)REGS.IR3 * REGS.IR0, shift, lm);
   push_rgb_from_mac();
   COMMAND_END();
}

/* By the low 6 bits of the instruction, with the ticks it takes. */
static const struct
{
   gte_command_t function;
   TickCount     ticks;
} s_commands[64] = {
   /* 00 */ {NULL, 0}, {command_rtps, 15}, {NULL, 0}, {NULL, 0},
   /* 04 */ {NULL, 0}, {NULL, 0}, {command_nclip, 8}, {NULL, 0},
   /* 08 */ {NULL, 0}, {NULL, 0}, {NULL, 0}, {NULL, 0},
   /* 0C */ {command_op, 6}, {NULL, 0}, {NULL, 0}, {NULL, 0},
   /* 10 */ {command_dpcs, 8}, {command_intpl, 8}, {command_mvmva, 8}, {command_ncds, 19},
   /* 14 */ {command_cdp, 13}, {NULL, 0}, {command_ncds_triple, 44}, {NULL, 0},
   /* 18 */ {NULL, 0}, {NULL, 0}, {NULL, 0}, {command_nccs, 17},
   /* 1C */ {command_cc, 11}, {NULL, 0}, {command_ncs, 14}, {NULL, 0},
   /* 20 */ {command_ncs_triple, 30}, {NULL, 0}, {NULL, 0}, {NULL, 0},
   /* 24 */ {NULL, 0}, {NULL, 0}, {NULL, 0}, {NULL, 0},
   /* 28 */ {command_sqr, 5}, {command_dcpl, 8}, {command_dpct, 17}, {NULL, 0},
   /* 2C */ {NULL, 0}, {command_avsz3, 5}, {command_avsz4, 6}, {NULL, 0},
   /* 30 */ {command_rtpt, 23}, {NULL, 0}, {NULL, 0}, {NULL, 0},
   /* 34 */ {NULL, 0}, {NULL, 0}, {NULL, 0}, {NULL, 0},
   /* 38 */ {NULL, 0}, {NULL, 0}, {NULL, 0}, {NULL, 0},
   /* 3C */ {NULL, 0}, {command_gpf, 5}, {command_gpl, 5}, {command_nccs_triple, 39}
};

gte_command_t gte_get_command(uint32_t inst_bits, TickCount *ticks)
{
   *ticks = s_commands[inst_bits & 0x3Fu].ticks;
   return s_commands[inst_bits & 0x3Fu].function;
}

void gte_execute_instruction(uint32_t inst_bits)
{
   const gte_command_t function = s_commands[inst_bits & 0x3Fu].function;
   gte_instruction_t   inst;

   if (!function)
      return;

   g_state.gte_completion_tick = g_state.pending_ticks + s_commands[inst_bits & 0x3Fu].ticks + 1;
   inst.bits                   = inst_bits;
   function(inst);
}

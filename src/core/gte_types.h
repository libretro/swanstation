#ifndef SWANSTATION_CORE_GTE_TYPES_H
#define SWANSTATION_CORE_GTE_TYPES_H

#include <stdint.h>

#define GTE_NUM_DATA_REGS    32
#define GTE_NUM_CONTROL_REGS 32
#define GTE_NUM_REGS         (GTE_NUM_DATA_REGS + GTE_NUM_CONTROL_REGS)

#define GTE_FLAGS_WRITE_MASK 0xFFFFF000u

/* The error flag is the OR of bits 30..23 and 18..13. */
#define GTE_FLAGS_UPDATE_ERROR(flags) ((flags).error = (((flags).bits & 0x7F87E000u) != 0))

typedef union gte_flags
{
   uint32_t bits;
   struct
   {
#ifdef MSB_FIRST
      uint32_t error             : 1;
      uint32_t mac1_overflow     : 1;
      uint32_t mac2_overflow     : 1;
      uint32_t mac3_overflow     : 1;
      uint32_t mac1_underflow    : 1;
      uint32_t mac2_underflow    : 1;
      uint32_t mac3_underflow    : 1;
      uint32_t ir1_saturated     : 1;
      uint32_t ir2_saturated     : 1;
      uint32_t ir3_saturated     : 1;
      uint32_t color_r_saturated : 1;
      uint32_t color_g_saturated : 1;
      uint32_t color_b_saturated : 1;
      uint32_t sz1_otz_saturated : 1;
      uint32_t divide_overflow   : 1;
      uint32_t mac0_overflow     : 1;
      uint32_t mac0_underflow    : 1;
      uint32_t sx2_saturated     : 1;
      uint32_t sy2_saturated     : 1;
      uint32_t ir0_saturated     : 1;
      uint32_t                   : 12;
#else
      uint32_t                   : 12;
      uint32_t ir0_saturated     : 1;
      uint32_t sy2_saturated     : 1;
      uint32_t sx2_saturated     : 1;
      uint32_t mac0_underflow    : 1;
      uint32_t mac0_overflow     : 1;
      uint32_t divide_overflow   : 1;
      uint32_t sz1_otz_saturated : 1;
      uint32_t color_b_saturated : 1;
      uint32_t color_g_saturated : 1;
      uint32_t color_r_saturated : 1;
      uint32_t ir3_saturated     : 1;
      uint32_t ir2_saturated     : 1;
      uint32_t ir1_saturated     : 1;
      uint32_t mac3_underflow    : 1;
      uint32_t mac2_underflow    : 1;
      uint32_t mac1_underflow    : 1;
      uint32_t mac3_overflow     : 1;
      uint32_t mac2_overflow     : 1;
      uint32_t mac1_overflow     : 1;
      uint32_t error             : 1;
#endif
   };
} gte_flags_t;

typedef union gte_regs
{
   struct
   {
      uint32_t dr32[GTE_NUM_DATA_REGS];
      uint32_t cr32[GTE_NUM_CONTROL_REGS];
   };
   uint32_t r32[GTE_NUM_REGS];

#pragma pack(push, 1)
   struct
   {
      int16_t     V0[3];     /* 0-1 */
      uint16_t    pad1;      /* 1 */
      int16_t     V1[3];     /* 2-3 */
      uint16_t    pad2;      /* 3 */
      int16_t     V2[3];     /* 4-5 */
      uint16_t    pad3;      /* 5 */
      uint8_t     RGBC[4];   /* 6 */
      uint16_t    OTZ;       /* 7 */
      uint16_t    pad4;      /* 7 */
      int16_t     IR0;       /* 8 */
      uint16_t    pad5;      /* 8 */
      int16_t     IR1;       /* 9 */
      uint16_t    pad6;      /* 9 */
      int16_t     IR2;       /* 10 */
      uint16_t    pad7;      /* 10 */
      int16_t     IR3;       /* 11 */
      uint16_t    pad8;      /* 11 */
      int16_t     SXY0[2];   /* 12 */
      int16_t     SXY1[2];   /* 13 */
      int16_t     SXY2[2];   /* 14 */
      int16_t     SXYP[2];   /* 15 */
      uint16_t    SZ0;       /* 16 */
      uint16_t    pad13;     /* 16 */
      uint16_t    SZ1;       /* 17 */
      uint16_t    pad14;     /* 17 */
      uint16_t    SZ2;       /* 18 */
      uint16_t    pad15;     /* 18 */
      uint16_t    SZ3;       /* 19 */
      uint16_t    pad16;     /* 19 */
      uint8_t     RGB0[4];   /* 20 */
      uint8_t     RGB1[4];   /* 21 */
      uint8_t     RGB2[4];   /* 22 */
      uint32_t    RES1;      /* 23 */
      int32_t     MAC0;      /* 24 */
      int32_t     MAC1;      /* 25 */
      int32_t     MAC2;      /* 26 */
      int32_t     MAC3;      /* 27 */
      uint32_t    IRGB;      /* 28 */
      uint32_t    ORGB;      /* 29 */
      int32_t     LZCS;      /* 30 */
      uint32_t    LZCR;      /* 31 */
      int16_t     RT[3][3];  /* 32-36 */
      uint16_t    pad17;     /* 36 */
      int32_t     TR[3];     /* 37-39 */
      int16_t     LLM[3][3]; /* 40-44 */
      uint16_t    pad18;     /* 44 */
      int32_t     BK[3];     /* 45-47 */
      int16_t     LCM[3][3]; /* 48-52 */
      uint16_t    pad19;     /* 52 */
      int32_t     FC[3];     /* 53-55 */
      int32_t     OFX;       /* 56 */
      int32_t     OFY;       /* 57 */
      uint16_t    H;         /* 58 */
      uint16_t    pad20;     /* 58 */
      int16_t     DQA;       /* 59 */
      uint16_t    pad21;     /* 59 */
      int32_t     DQB;       /* 60 */
      int16_t     ZSF3;      /* 61 */
      uint16_t    pad22;     /* 61 */
      int16_t     ZSF4;      /* 62 */
      uint16_t    pad23;     /* 62 */
      gte_flags_t FLAG;      /* 63 */
   };
#pragma pack(pop)
} gte_regs_t;

/* Only the low 20 bits of a command are needed to execute it. */
#define GTE_INSTRUCTION_REQUIRED_BITS_MASK ((1u << 20) - 1)

/* sf: the IR registers hold a 12-bit fraction. */
#define GTE_INSTRUCTION_SHIFT(inst) ((inst).sf ? 12 : 0)

typedef union gte_instruction
{
   uint32_t bits;
   struct
   {
#ifdef MSB_FIRST
      uint32_t                          : 7;
      uint32_t fake_command             : 5;
      uint32_t sf                       : 1;
      uint32_t mvmva_multiply_matrix    : 2;
      uint32_t mvmva_multiply_vector    : 2;
      uint32_t mvmva_translation_vector : 2;
      uint32_t                          : 2;
      uint32_t lm                       : 1;
      uint32_t                          : 4;
      uint32_t command                  : 6;
#else
      uint32_t command                  : 6;
      uint32_t                          : 4;
      uint32_t lm                       : 1;
      uint32_t                          : 2;
      uint32_t mvmva_translation_vector : 2;
      uint32_t mvmva_multiply_vector    : 2;
      uint32_t mvmva_multiply_matrix    : 2;
      uint32_t sf                       : 1;
      uint32_t fake_command             : 5;
      uint32_t                          : 7;
#endif
   };
} gte_instruction_t;

#ifdef __cplusplus
/* The names the C++ that is left knows these by. */
namespace GTE {
typedef ::gte_flags_t FLAGS;
typedef ::gte_regs_t Regs;
typedef ::gte_instruction_t Instruction;
} // namespace GTE
#endif

#endif

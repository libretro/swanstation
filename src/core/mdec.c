#include "mdec.h"

#include <string.h>

#include "c_bridge.h"
#include "common/fifo.h"
#include "cpu_core.h"
#include "dma.h"
#include "settings.h"
#include "timing_event.h"

#define DATA_IN_FIFO_SIZE  1024
#define DATA_OUT_FIFO_SIZE 768
#define NUM_BLOCKS         6
#define TICKS_PER_BLOCK    448

#define DATA_OUTPUT_DEPTH_4BIT  0
#define DATA_OUTPUT_DEPTH_8BIT  1
#define DATA_OUTPUT_DEPTH_24BIT 2
#define DATA_OUTPUT_DEPTH_15BIT 3

#define COMMAND_DECODE_MACROBLOCK 1
#define COMMAND_SET_IQ_TABLE      2
#define COMMAND_SET_SCALE_TABLE   3

/* Save states hold these as a byte. */
#define STATE_IDLE                0
#define STATE_DECODING_MACROBLOCK 1
#define STATE_WRITING_MACROBLOCK  2
#define STATE_SET_IQ_TABLE        3
#define STATE_SET_SCALE_TABLE     4
#define STATE_NO_COMMAND          5

/* Control register */
#define CONTROL_RESET          (1u << 31)
#define CONTROL_ENABLE_DMA_IN  (1u << 30)
#define CONTROL_ENABLE_DMA_OUT (1u << 29)

/* Command word */
#define COMMAND_WORD_COMMAND(bits)              ((bits) >> 29)
#define COMMAND_WORD_DATA_OUTPUT_DEPTH(bits)    (((bits) >> 27) & 3u)
#define COMMAND_WORD_DATA_OUTPUT_SIGNED(bits)   (((bits) >> 26) & 1u)
#define COMMAND_WORD_DATA_OUTPUT_BIT15(bits)    (((bits) >> 25) & 1u)
#define COMMAND_WORD_PARAMETER_WORD_COUNT(bits) ((bits) & 0xFFFFu)

#define SIGN_EXTEND_10(value) ((int32_t)((uint32_t)(value) << 22) >> 22)
#define SIGN_EXTEND_9(value)  ((int32_t)((uint32_t)(value) << 23) >> 23)
#define CLAMP(value, low, high) (((value) < (low)) ? (low) : (((value) > (high)) ? (high) : (value)))

typedef union mdec_status
{
   uint32_t bits;
   struct
   {
#ifdef MSB_FIRST
      uint32_t data_out_fifo_empty       : 1;
      uint32_t data_in_fifo_full         : 1;
      uint32_t command_busy              : 1;
      uint32_t data_in_request           : 1;
      uint32_t data_out_request          : 1;
      uint32_t data_output_depth         : 2;
      uint32_t data_output_signed        : 1;
      uint32_t data_output_bit15         : 1;
      uint32_t                           : 4;
      uint32_t current_block             : 3;
      uint32_t parameter_words_remaining : 16;
#else
      uint32_t parameter_words_remaining : 16;
      uint32_t current_block             : 3;
      uint32_t                           : 4;
      uint32_t data_output_bit15         : 1;
      uint32_t data_output_signed        : 1;
      uint32_t data_output_depth         : 2;
      uint32_t data_out_request          : 1;
      uint32_t data_in_request           : 1;
      uint32_t command_busy              : 1;
      uint32_t data_in_fifo_full         : 1;
      uint32_t data_out_fifo_empty       : 1;
#endif
   };
} mdec_status_t;

static timing_event_t s_block_copy_out_event;

/* DMA moves words, but the decoder takes its input a halfword at a time. */
static FIFO_DECLARE(uint16_t, DATA_IN_FIFO_SIZE / sizeof(uint16_t)) s_data_in_fifo;
static FIFO_DECLARE(uint32_t, DATA_OUT_FIFO_SIZE / sizeof(uint32_t)) s_data_out_fifo;

static uint32_t s_block_rgb[256];
static mdec_status_t s_status;
static uint32_t s_remaining_halfwords;
static uint32_t s_current_block;             /* 0 to 5 */
static uint32_t s_current_coefficient = 64;  /* within the block */
static uint32_t s_total_blocks_decoded;

/* In colour: Cr, Cb, then the four Y blocks. */
static int16_t s_blocks[NUM_BLOCKS][64];
static int16_t s_scale_table[64];
static uint16_t s_current_q_scale;

static uint8_t s_iq_uv[64];
static uint8_t s_iq_y[64];
static uint8_t s_state;
static bool s_enable_dma_in;
static bool s_enable_dma_out;

static void execute(void);

static void reset_decoder(void)
{
   s_current_block       = 0;
   s_current_coefficient = 64;
   s_current_q_scale     = 0;
}

static void update_status(void)
{
   /* Data is always wanted in when that is enabled. */
   const bool data_in_request = s_enable_dma_in && FIFO_SPACE(s_data_in_fifo) >= (32 * 2);
   bool data_out_request;

   s_status.data_out_fifo_empty       = FIFO_IS_EMPTY(s_data_out_fifo);
   s_status.data_in_fifo_full         = FIFO_IS_FULL(s_data_in_fifo);
   s_status.command_busy              = (s_state != STATE_IDLE);
   s_status.parameter_words_remaining = (uint16_t)((s_remaining_halfwords / 2) - 1);
   s_status.current_block             = (s_current_block + 4) % NUM_BLOCKS;

   s_status.data_in_request = data_in_request;
   dma_set_request(DMA_CHANNEL_MDEC_IN, data_in_request);

   /* It goes out only when there is some, which the transfer that the
    * request above may have run can have changed. */
   data_out_request          = s_enable_dma_out && !FIFO_IS_EMPTY(s_data_out_fifo);
   s_status.data_out_request = data_out_request;
   dma_set_request(DMA_CHANNEL_MDEC_OUT, data_out_request);
}

static void soft_reset(void)
{
   s_status.bits    = 0;
   s_enable_dma_in  = false;
   s_enable_dma_out = false;
   FIFO_CLEAR(s_data_in_fifo);
   FIFO_CLEAR(s_data_out_fifo);
   s_state               = STATE_IDLE;
   s_remaining_halfwords = 0;
   reset_decoder();
   timing_event_deactivate(&s_block_copy_out_event);
   update_status();
}

static bool decode_rle_old(int16_t *blk, const uint8_t *qt)
{
   static const uint8_t zagzig[64] = {
      0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
      12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
      35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
      58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

   if (s_current_coefficient == 64)
   {
      uint16_t n;
      int32_t val;

      memset(blk, 0, 64 * sizeof(int16_t));

      /* Padding comes first. */
      for (;;)
      {
         if (FIFO_IS_EMPTY(s_data_in_fifo) || s_remaining_halfwords == 0)
            return false;

         n = FIFO_POP(s_data_in_fifo);
         s_remaining_halfwords--;

         if (n != 0xFE00)
            break;
      }

      s_current_coefficient = 0;
      s_current_q_scale     = (n >> 10) & 0x3F;

      if (s_current_q_scale == 0)
         val = SIGN_EXTEND_10(n & 0x3FF) * 2;
      else
         val = SIGN_EXTEND_10(n & 0x3FF) * (int32_t)qt[0];

      val = CLAMP(val, -0x400, 0x3FF);
      if (s_current_q_scale > 0)
         blk[zagzig[0]] = (int16_t)val;
      else
         blk[0] = (int16_t)val;
   }

   while (!FIFO_IS_EMPTY(s_data_in_fifo) && s_remaining_halfwords > 0)
   {
      const uint16_t n = FIFO_POP(s_data_in_fifo);
      s_remaining_halfwords--;

      s_current_coefficient += ((n >> 10) & 0x3F) + 1;
      if (s_current_coefficient < 64)
      {
         int32_t val;

         if (s_current_q_scale == 0)
            val = SIGN_EXTEND_10(n & 0x3FF) * 2;
         else
            val = (SIGN_EXTEND_10(n & 0x3FF) * (int32_t)qt[s_current_coefficient] * (int32_t)s_current_q_scale + 4)
                  / 8;

         val = CLAMP(val, -0x400, 0x3FF);
         if (s_current_q_scale > 0)
            blk[zagzig[s_current_coefficient]] = (int16_t)val;
         else
            blk[s_current_coefficient] = (int16_t)val;
      }

      if (s_current_coefficient >= 63)
      {
         s_current_coefficient = 64;
         return true;
      }
   }

   return false;
}

static void idct_old(int16_t *blk)
{
   int64_t temp_buffer[64];
   uint32_t x, y, u;

   for (x = 0; x < 8; x++)
   {
      for (y = 0; y < 8; y++)
      {
         int64_t sum = 0;
         for (u = 0; u < 8; u++)
            sum += (int32_t)blk[u * 8 + x] * (int32_t)s_scale_table[u * 8 + y];
         temp_buffer[x + y * 8] = sum;
      }
   }
   for (x = 0; x < 8; x++)
   {
      for (y = 0; y < 8; y++)
      {
         int64_t sum = 0;
         int32_t val;
         for (u = 0; u < 8; u++)
            sum += temp_buffer[u + y * 8] * (int32_t)s_scale_table[u * 8 + x];

         val            = SIGN_EXTEND_9((sum >> 32) + ((sum >> 31) & 1));
         blk[x + y * 8] = (int16_t)CLAMP(val, -128, 127);
      }
   }
}

/* The console's decoder is fixed-point hardware, so this is too: the BT.601
 * matrix in Q14, dividing (which truncates towards zero) rather than shifting
 * (which floors, and is far off on negative chroma). */
static void yuv_to_rgb_old(uint32_t xx, uint32_t yy, const int16_t *Crblk, const int16_t *Cbblk,
      const int16_t *Yblk)
{
   const int32_t coef_cr_to_r = 22970;  /*  1.402  */
   const int32_t coef_cb_to_b = 29032;  /*  1.772  */
   const int32_t coef_cb_to_g = -5631;  /* -0.3437 */
   const int32_t coef_cr_to_g = -11703; /* -0.7143 */
   const int32_t coef_one     = 16384;
   const int16_t addval       = s_status.data_output_signed ? 0 : 0x80;
   uint32_t x, y;

   for (y = 0; y < 8; y++)
   {
      for (x = 0; x < 8; x++)
      {
         const int32_t Cr = Crblk[((x + xx) / 2) + ((y + yy) / 2) * 8];
         const int32_t Cb = Cbblk[((x + xx) / 2) + ((y + yy) / 2) * 8];

         const int32_t Rc = (coef_cr_to_r * Cr) / coef_one;
         const int32_t Bc = (coef_cb_to_b * Cb) / coef_one;
         const int32_t Gc = ((coef_cb_to_g * Cb) + (coef_cr_to_g * Cr)) / coef_one;

         const int32_t Y = Yblk[x + y * 8];
         const int16_t R = (int16_t)((int16_t)CLAMP(Y + Rc, -128, 127) + addval);
         const int16_t G = (int16_t)((int16_t)CLAMP(Y + Gc, -128, 127) + addval);
         const int16_t B = (int16_t)((int16_t)CLAMP(Y + Bc, -128, 127) + addval);

         s_block_rgb[(x + xx) + ((y + yy) * 16)] =
            (uint32_t)(uint16_t)R | ((uint32_t)(uint16_t)G << 8) | ((uint32_t)(uint16_t)B << 16);
      }
   }
}

static bool decode_rle_new(int16_t *blk, const uint8_t *qt)
{
   /* Row-major, so that the IDCT can be vectorized. */
   static const uint8_t zigzag[64] = {
      0,  8,  1,  2,  9,  16, 24, 17, 10, 3,  4,  11, 18, 25, 32, 40,
      33, 26, 19, 12, 5,  6,  13, 20, 27, 34, 41, 48, 56, 49, 42, 35,
      28, 21, 14, 7,  15, 22, 29, 36, 43, 50, 57, 58, 51, 44, 37, 30,
      23, 31, 38, 45, 52, 59, 60, 53, 46, 39, 47, 54, 61, 62, 55, 63};

   if (s_current_coefficient == 64)
   {
      uint16_t n;
      int32_t val, coeff;

      memset(blk, 0, 64 * sizeof(int16_t));

      /* Padding comes first. */
      for (;;)
      {
         if (FIFO_IS_EMPTY(s_data_in_fifo) || s_remaining_halfwords == 0)
            return false;

         n = FIFO_POP(s_data_in_fifo);
         s_remaining_halfwords--;

         if (n != 0xFE00)
            break;
      }

      s_current_coefficient = 0;
      s_current_q_scale     = n >> 10;

      /* The blocks hold 4 more bits of precision. val can be negative, so
       * the shifts are done unsigned. */
      val = SIGN_EXTEND_10(n);
      if (s_current_q_scale == 0)
         coeff = (int32_t)((uint32_t)val << 5);
      else
         coeff = (int32_t)((uint32_t)(val * qt[0]) << 4) + (val ? ((val < 0) ? 8 : -8) : 0);
      blk[zigzag[0]] = (int16_t)CLAMP(coeff, -0x4000, 0x3FFF);
   }

   while (!FIFO_IS_EMPTY(s_data_in_fifo) && s_remaining_halfwords > 0)
   {
      const uint16_t n = FIFO_POP(s_data_in_fifo);
      s_remaining_halfwords--;

      s_current_coefficient += (n >> 10) + 1;
      if (s_current_coefficient < 64)
      {
         const int32_t val = SIGN_EXTEND_10(n);
         const int32_t scq = (int32_t)(s_current_q_scale * qt[s_current_coefficient]);
         int32_t coeff;

         if (scq == 0)
            coeff = (int32_t)((uint32_t)val << 5);
         else
            coeff = (int32_t)((uint32_t)((val * scq) >> 3) << 4) + (val ? ((val < 0) ? 8 : -8) : 0);
         /* Without a quantiser scale they come row by row, not in zigzag. */
         blk[s_current_q_scale == 0 ? ((s_current_coefficient & 7u) << 3) | (s_current_coefficient >> 3)
                                    : zigzag[s_current_coefficient]] = (int16_t)CLAMP(coeff, -0x4000, 0x3FFF);
      }

      if (s_current_coefficient >= 63)
      {
         s_current_coefficient = 64;
         return true;
      }
   }

   return false;
}

static void idct_new(int16_t *blk)
{
   int32_t temp[64];
   uint32_t x, y, z;

   for (x = 0; x < 8; x++)
   {
      for (y = 0; y < 8; y++)
      {
         int32_t sum = 0;
         for (z = 0; z < 8; z++)
            sum += ((int32_t)blk[x * 8 + z] * (int32_t)s_scale_table[z * 8 + y]) / 8;
         temp[y * 8 + x] = (sum + 0x4000) >> 15;
      }
   }
   for (x = 0; x < 8; x++)
   {
      for (y = 0; y < 8; y++)
      {
         int32_t sum = 0;
         int32_t val;
         for (z = 0; z < 8; z++)
            sum += (temp[x * 8 + z] * (int32_t)s_scale_table[z * 8 + y]) / 8;
         val            = SIGN_EXTEND_9((sum + 0x4000) >> 15);
         blk[x * 8 + y] = (int16_t)CLAMP(val, -128, 127);
      }
   }
}

/* BT.601, rounded as Mednafen does. */
static void yuv_to_rgb_new(uint32_t xx, uint32_t yy, const int16_t *Crblk, const int16_t *Cbblk,
      const int16_t *Yblk)
{
   const int32_t addval = s_status.data_output_signed ? 0 : 0x80;
   uint32_t x, y;

   for (y = 0; y < 8; y++)
   {
      for (x = 0; x < 8; x++)
      {
         const int32_t Cr = Crblk[((x + xx) / 2) + ((y + yy) / 2) * 8];
         const int32_t Cb = Cbblk[((x + xx) / 2) + ((y + yy) / 2) * 8];
         const int32_t Y  = Yblk[x + y * 8];

         const int32_t rv = SIGN_EXTEND_9(Y + (((359 * Cr) + 0x80) >> 8));
         const int32_t gv = SIGN_EXTEND_9(Y + ((((-88 * Cb) & ~0x1F) + ((-183 * Cr) & ~0x07) + 0x80) >> 8));
         const int32_t bv = SIGN_EXTEND_9(Y + (((454 * Cb) + 0x80) >> 8));
         const int32_t r  = CLAMP(rv, -128, 127) + addval;
         const int32_t g  = CLAMP(gv, -128, 127) + addval;
         const int32_t b  = CLAMP(bv, -128, 127) + addval;

         s_block_rgb[(x + xx) + ((y + yy) * 16)] = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16);
      }
   }
}

static void yuv_to_mono(const int16_t *Yblk)
{
   const int32_t addval = s_status.data_output_signed ? 0 : 0x80;
   uint32_t i;

   for (i = 0; i < 64; i++)
   {
      const int32_t val = SIGN_EXTEND_9(Yblk[i]);
      s_block_rgb[i]    = (uint32_t)(CLAMP(val, -128, 127) + addval);
   }
}

static bool decode_mono_macroblock(void)
{
   if (!FIFO_IS_EMPTY(s_data_out_fifo))
      return false;

   if (g_settings.use_old_mdec_routines)
   {
      if (!decode_rle_old(s_blocks[0], s_iq_y))
         return false;
      idct_old(s_blocks[0]);
   }
   else
   {
      if (!decode_rle_new(s_blocks[0], s_iq_y))
         return false;
      idct_new(s_blocks[0]);
   }

   reset_decoder();
   s_state = STATE_WRITING_MACROBLOCK;

   yuv_to_mono(s_blocks[0]);

   timing_event_set_interval_and_schedule(&s_block_copy_out_event, TICKS_PER_BLOCK * 6);

   s_total_blocks_decoded++;
   return true;
}

static bool decode_colored_macroblock(void)
{
   const bool old_routines = g_settings.use_old_mdec_routines;

   for (; s_current_block < NUM_BLOCKS; s_current_block++)
   {
      int16_t *blk      = s_blocks[s_current_block];
      const uint8_t *qt = (s_current_block >= 2) ? s_iq_y : s_iq_uv;

      if (old_routines)
      {
         if (!decode_rle_old(blk, qt))
            return false;
         idct_old(blk);
      }
      else
      {
         if (!decode_rle_new(blk, qt))
            return false;
         idct_new(blk);
      }
   }

   if (!FIFO_IS_EMPTY(s_data_out_fifo))
      return false;

   reset_decoder();
   s_state = STATE_WRITING_MACROBLOCK;

   if (old_routines)
   {
      yuv_to_rgb_old(0, 0, s_blocks[0], s_blocks[1], s_blocks[2]);
      yuv_to_rgb_old(8, 0, s_blocks[0], s_blocks[1], s_blocks[3]);
      yuv_to_rgb_old(0, 8, s_blocks[0], s_blocks[1], s_blocks[4]);
      yuv_to_rgb_old(8, 8, s_blocks[0], s_blocks[1], s_blocks[5]);
   }
   else
   {
      yuv_to_rgb_new(0, 0, s_blocks[0], s_blocks[1], s_blocks[2]);
      yuv_to_rgb_new(8, 0, s_blocks[0], s_blocks[1], s_blocks[3]);
      yuv_to_rgb_new(0, 8, s_blocks[0], s_blocks[1], s_blocks[4]);
      yuv_to_rgb_new(8, 8, s_blocks[0], s_blocks[1], s_blocks[5]);
   }

   s_total_blocks_decoded += 4;

   timing_event_set_interval_and_schedule(&s_block_copy_out_event, TICKS_PER_BLOCK * 6);
   return true;
}

/* The decoded block goes to the output queue in the depth that was asked for. */
static void copy_out_block(void *param, TickCount ticks, TickCount ticks_late)
{
   const uint32_t *in_ptr = s_block_rgb;
   uint32_t i;

   (void)param;
   (void)ticks;
   (void)ticks_late;

   timing_event_deactivate(&s_block_copy_out_event);

   switch (s_status.data_output_depth)
   {
      case DATA_OUTPUT_DEPTH_4BIT:
         for (i = 0; i < (64 / 8); i++, in_ptr += 8)
         {
            const uint32_t value = (in_ptr[0] >> 4) | ((in_ptr[1] >> 4) << 4) | ((in_ptr[2] >> 4) << 8)
                                   | ((in_ptr[3] >> 4) << 12) | ((in_ptr[4] >> 4) << 16) | ((in_ptr[5] >> 4) << 20)
                                   | ((in_ptr[6] >> 4) << 24) | ((in_ptr[7] >> 4) << 28);
            FIFO_PUSH(s_data_out_fifo, value);
         }
         break;

      case DATA_OUTPUT_DEPTH_8BIT:
         for (i = 0; i < (64 / 4); i++, in_ptr += 4)
         {
            const uint32_t value = in_ptr[0] | (in_ptr[1] << 8) | (in_ptr[2] << 16) | (in_ptr[3] << 24);
            FIFO_PUSH(s_data_out_fifo, value);
         }
         break;

      case DATA_OUTPUT_DEPTH_24BIT:
         /* Four pixels of three bytes to every three words. */
         for (i = 0; i < 256; i += 4, in_ptr += 4)
         {
            const uint32_t word0 = in_ptr[0] | ((in_ptr[1] & 0xFF) << 24);
            const uint32_t word1 = (in_ptr[1] >> 8) | (in_ptr[2] << 16);
            const uint32_t word2 = (in_ptr[2] >> 16) | (in_ptr[3] << 8);
            FIFO_PUSH(s_data_out_fifo, word0);
            FIFO_PUSH(s_data_out_fifo, word1);
            FIFO_PUSH(s_data_out_fifo, word2);
         }
         break;

      case DATA_OUTPUT_DEPTH_15BIT:
      {
         /* The status flag goes to bit 15 of each pixel, where it is the
          * mask bit once the pixel is in VRAM. */
         const uint32_t a = (uint32_t)s_status.data_output_bit15 << 15;

         if (!g_settings.use_old_mdec_routines)
         {
#define E8TO5(color) (((((color) + 4) >> 3) < 0x1F) ? (((color) + 4) >> 3) : 0x1Fu)
#define RGB8TO15(color) \
   (E8TO5((color) & 0xFFu) | (E8TO5(((color) >> 8) & 0xFFu) << 5) | (E8TO5(((color) >> 16) & 0xFFu) << 10) | a)
            for (i = 0; i < 256; i += 2)
            {
               const uint32_t color15a = RGB8TO15(in_ptr[i]);
               const uint32_t color15b = RGB8TO15(in_ptr[i + 1]);
               FIFO_PUSH(s_data_out_fifo, color15a | (color15b << 16));
            }
#undef RGB8TO15
#undef E8TO5
         }
         else
         {
#define RGB8TO15(color) ((((color) >> 3) & 0x1Fu) | ((((color) >> 11) & 0x1Fu) << 5) | ((((color) >> 19) & 0x1Fu) << 10) | a)
            for (i = 0; i < 256; i += 2)
            {
               const uint32_t color15a = RGB8TO15(in_ptr[i]);
               const uint32_t color15b = RGB8TO15(in_ptr[i + 1]);
               FIFO_PUSH(s_data_out_fifo, color15a | (color15b << 16));
            }
#undef RGB8TO15
         }
      }
      break;

      default:
         break;
   }

   /* With every block copied out the command is complete. */
   s_state = (s_remaining_halfwords == 0) ? STATE_IDLE : STATE_DECODING_MACROBLOCK;
   execute();
}

static void execute(void)
{
   for (;;)
   {
      switch (s_state)
      {
         case STATE_IDLE:
         {
            uint32_t cw, num_words;

            if (FIFO_SIZE(s_data_in_fifo) < 2)
               goto finished;

            cw = (uint32_t)FIFO_PEEK(s_data_in_fifo, 0) | ((uint32_t)FIFO_PEEK(s_data_in_fifo, 1) << 16);
            s_status.data_output_depth  = COMMAND_WORD_DATA_OUTPUT_DEPTH(cw);
            s_status.data_output_signed = COMMAND_WORD_DATA_OUTPUT_SIGNED(cw);
            s_status.data_output_bit15  = COMMAND_WORD_DATA_OUTPUT_BIT15(cw);
            FIFO_REMOVE(s_data_in_fifo, 2);
            FIFO_CLEAR(s_data_out_fifo);

            switch (COMMAND_WORD_COMMAND(cw))
            {
               case COMMAND_DECODE_MACROBLOCK:
                  num_words = COMMAND_WORD_PARAMETER_WORD_COUNT(cw);
                  s_state   = STATE_DECODING_MACROBLOCK;
                  break;
               case COMMAND_SET_IQ_TABLE:
                  num_words = 16 + ((cw & 1) ? 16 : 0);
                  s_state   = STATE_SET_IQ_TABLE;
                  break;
               case COMMAND_SET_SCALE_TABLE:
                  num_words = 32;
                  s_state   = STATE_SET_SCALE_TABLE;
                  break;
               default:
                  num_words = COMMAND_WORD_PARAMETER_WORD_COUNT(cw);
                  s_state   = STATE_NO_COMMAND;
                  break;
            }

            s_remaining_halfwords = num_words * 2;
            update_status();
            continue;
         }

         case STATE_DECODING_MACROBLOCK:
         {
            bool decoded;
            if (s_status.data_output_depth <= DATA_OUTPUT_DEPTH_8BIT)
               decoded = decode_mono_macroblock();
            else
               decoded = decode_colored_macroblock();

            if (!decoded && s_remaining_halfwords == 0 && s_current_block != NUM_BLOCKS)
            {
               /* More data was expected, and none is coming. */
               reset_decoder();
               s_state = STATE_IDLE;
               continue;
            }

            goto finished;
         }

         case STATE_WRITING_MACROBLOCK:
            /* The event carries on from here. */
            goto finished;

         case STATE_SET_IQ_TABLE:
            if (FIFO_SIZE(s_data_in_fifo) < s_remaining_halfwords)
               goto finished;

            /* 64 bytes for luma, then as many for chroma if they were sent. */
            FIFO_POP_RANGE(s_data_in_fifo, s_iq_y, 32);
            s_remaining_halfwords -= 32;
            if (s_remaining_halfwords > 0)
               FIFO_POP_RANGE(s_data_in_fifo, s_iq_uv, 32);

            s_state = STATE_IDLE;
            update_status();
            continue;

         case STATE_SET_SCALE_TABLE:
            if (FIFO_SIZE(s_data_in_fifo) < s_remaining_halfwords)
               goto finished;

            FIFO_POP_RANGE(s_data_in_fifo, s_scale_table, 64);
            s_remaining_halfwords -= 32;

            s_state = STATE_IDLE;
            update_status();
            continue;

         case STATE_NO_COMMAND:
         {
            /* There can be a lot of these, so they are eaten as they come. */
            const uint32_t available = FIFO_SIZE(s_data_in_fifo);
            const uint32_t count     = (s_remaining_halfwords < available) ? s_remaining_halfwords : available;

            FIFO_REMOVE(s_data_in_fifo, count);
            s_remaining_halfwords -= count;
            if (s_remaining_halfwords == 0)
               goto finished;

            s_state = STATE_IDLE;
            update_status();
            continue;
         }

         default:
            return;
      }
   }

finished:
   update_status();
}

void mdec_initialize(void)
{
   timing_event_init(&s_block_copy_out_event, "MDEC Block Copy Out", 1, 1, copy_out_block, NULL, false);
   s_total_blocks_decoded = 0;
   mdec_reset();
}

void mdec_shutdown(void)
{
   timing_event_shutdown(&s_block_copy_out_event);
}

void mdec_reset(void)
{
   timing_event_deactivate(&s_block_copy_out_event);
   soft_reset();
}

bool mdec_do_state(state_wrapper_t *sw)
{
   bool block_copy_out_pending = s_block_copy_out_event.active;

   STATE_DO(sw, s_status.bits);
   state_do_bool(sw, &s_enable_dma_in);
   state_do_bool(sw, &s_enable_dma_out);
   FIFO_DO_STATE(sw, s_data_in_fifo);
   FIFO_DO_STATE(sw, s_data_out_fifo);
   STATE_DO(sw, s_state);
   STATE_DO(sw, s_remaining_halfwords);
   STATE_DO(sw, s_iq_uv);
   STATE_DO(sw, s_iq_y);
   STATE_DO(sw, s_scale_table);
   STATE_DO(sw, s_blocks);
   STATE_DO(sw, s_current_block);
   STATE_DO(sw, s_current_coefficient);
   STATE_DO(sw, s_current_q_scale);
   STATE_DO(sw, s_block_rgb);

   state_do_bool(sw, &block_copy_out_pending);
   if (sw->reading)
   {
      /* A block is only ever being written out with its copy-out scheduled. */
      const bool valid_state =
         s_state <= STATE_NO_COMMAND && (s_state == STATE_WRITING_MACROBLOCK) == block_copy_out_pending
         && (s_state != STATE_SET_IQ_TABLE || s_remaining_halfwords == 32 || s_remaining_halfwords == 64)
         && (s_state != STATE_SET_SCALE_TABLE || s_remaining_halfwords == 64);
      if (!valid_state)
      {
         soft_reset();
         return false;
      }

      timing_event_set_state(&s_block_copy_out_event, block_copy_out_pending);
   }

   return !sw->error;
}

static uint32_t read_data_register(void)
{
   uint32_t value;

   if (FIFO_IS_EMPTY(s_data_out_fifo))
   {
      if (!s_block_copy_out_event.active)
         return 0xFFFFFFFFu;

      /* The CPU waits for the block that is on its way; the event would only
       * run with the next events, so it runs now. */
      g_state.pending_ticks += timing_event_ticks_until_next_execution(&s_block_copy_out_event);
      timing_event_invoke_early(&s_block_copy_out_event, true);
      if (FIFO_IS_EMPTY(s_data_out_fifo))
         return 0xFFFFFFFFu;
   }

   value = FIFO_POP(s_data_out_fifo);
   if (FIFO_IS_EMPTY(s_data_out_fifo))
      execute();
   else
      update_status();

   return value;
}

uint32_t mdec_read_register(uint32_t offset)
{
   switch (offset)
   {
      case 0:
         return read_data_register();
      case 4:
         return s_status.bits;
      default:
         break;
   }
   return 0xFFFFFFFFu;
}

void mdec_write_register(uint32_t offset, uint32_t value)
{
   switch (offset)
   {
      case 0:
         /* A write to a full queue is dropped. */
         if (FIFO_SPACE(s_data_in_fifo) < 2)
            return;

         FIFO_PUSH(s_data_in_fifo, (uint16_t)value);
         FIFO_PUSH(s_data_in_fifo, (uint16_t)(value >> 16));
         execute();
         break;

      case 4:
         if (value & CONTROL_RESET)
            soft_reset();

         s_enable_dma_in  = (value & CONTROL_ENABLE_DMA_IN) != 0;
         s_enable_dma_out = (value & CONTROL_ENABLE_DMA_OUT) != 0;
         execute();
         break;

      default:
         break;
   }
}

uint32_t mdec_dma_read(uint32_t *words, uint32_t word_count)
{
   const uint32_t available = FIFO_SIZE(s_data_out_fifo);
   const uint32_t count     = (word_count < available) ? word_count : available;

   if (count > 0)
      FIFO_POP_RANGE(s_data_out_fifo, words, count);

   if (FIFO_IS_EMPTY(s_data_out_fifo))
      execute();

   return count;
}

void mdec_dma_write(const uint32_t *words, uint32_t word_count)
{
   const uint32_t space = FIFO_SPACE(s_data_in_fifo) & ~1u;
   const uint32_t count = (word_count * 2 < space) ? word_count * 2 : space;

   FIFO_PUSH_RANGE(s_data_in_fifo, words, count);
   execute();
}

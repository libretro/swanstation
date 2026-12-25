#include "cd_xa.h"

/* Sync pattern and sector header come before the subheader, which is
 * stored twice. */
#define XA_SUBHEADER_OFFSET (12 + 4)
#define XA_DATA_OFFSET      (XA_SUBHEADER_OFFSET + XA_SUBHEADER_SIZE + 4)

#define XA_NUM_CHUNKS       18
#define XA_CHUNK_SIZE       128
#define XA_WORDS_PER_BLOCK  28

static const int32_t s_xa_adpcm_filter_table_pos[4] = {0, 60, 115, 98};
static const int32_t s_xa_adpcm_filter_table_neg[4] = {0, 0, -52, -55};

/* Each word of a chunk interleaves its blocks, so a block is one pass
 * over the chunk's 28 words. The two history values stay in locals for
 * the pass. One decoder is generated per layout:
 *   BLOCKS       blocks per chunk (8 for 4-bit samples, 4 for 8-bit)
 *   BITS, MASK   sample width in the word
 *   OUT, STEP    first output sample of a block, and the stride
 *   PREV         the block's history pair */
#define XA_DEFINE_DECODER(name, BLOCKS, BITS, MASK, OUT, STEP, PREV) \
static void name(const uint8_t *chunk_ptr, int16_t *samples, int32_t *last_samples) \
{ \
   unsigned chunk; \
   for (chunk = 0; chunk < XA_NUM_CHUNKS; chunk++) \
   { \
      unsigned block; \
      const uint8_t *headers_ptr = chunk_ptr + 4; \
      for (block = 0; block < (BLOCKS); block++) \
      { \
         unsigned word; \
         const uint8_t  header     = headers_ptr[block]; \
         /* Reserved shift values 13..15 act as 9. */ \
         const unsigned shift      = ((header & 0x0F) > 12) ? 9 : (header & 0x0F); \
         const unsigned filter     = (header >> 4) & 0x03; \
         const int32_t  filter_pos = s_xa_adpcm_filter_table_pos[filter]; \
         const int32_t  filter_neg = s_xa_adpcm_filter_table_neg[filter]; \
         const uint8_t *in         = chunk_ptr + 16 + ((block * (BITS)) >> 3); \
         const unsigned in_shift   = (block * (BITS)) & 7; \
         int16_t       *out        = (OUT); \
         int32_t       *prev       = (PREV); \
         int32_t        prev0      = prev[0]; \
         int32_t        prev1      = prev[1]; \
         for (word = 0; word < XA_WORDS_PER_BLOCK; word++) \
         { \
            /* Words are little-endian: the block's sample sits in one byte of it. */ \
            const uint32_t nibble = ((uint32_t)in[word * 4] >> in_shift) & (MASK); \
            const int32_t  sample = (int32_t)(int16_t)(uint16_t)(nibble << 12) >> shift; \
            const int32_t  interp = sample + ((prev0 * filter_pos) + (prev1 * filter_neg) + 32) / 64; \
            prev1 = prev0; \
            prev0 = interp; \
            *out  = (int16_t)((interp < -0x8000) ? -0x8000 : ((interp > 0x7FFF) ? 0x7FFF : interp)); \
            out  += (STEP); \
         } \
         prev[0] = prev0; \
         prev[1] = prev1; \
      } \
      samples   += XA_WORDS_PER_BLOCK * (BLOCKS); \
      chunk_ptr += XA_CHUNK_SIZE; \
   } \
}

XA_DEFINE_DECODER(xa_decode_mono_4bit, 8, 4, 0x0F,
      &samples[block * XA_WORDS_PER_BLOCK], 1, last_samples)
XA_DEFINE_DECODER(xa_decode_stereo_4bit, 8, 4, 0x0F,
      &samples[(block / 2) * (XA_WORDS_PER_BLOCK * 2) + (block % 2)], 2, &last_samples[(block & 1) * 2])
XA_DEFINE_DECODER(xa_decode_mono_8bit, 4, 8, 0xFF,
      &samples[block * XA_WORDS_PER_BLOCK], 1, last_samples)
XA_DEFINE_DECODER(xa_decode_stereo_8bit, 4, 8, 0xFF,
      &samples[(block / 2) * (XA_WORDS_PER_BLOCK * 2) + (block % 2)], 2, &last_samples[(block & 1) * 2])

void cd_xa_decode_adpcm_sector(const uint8_t *data, int16_t *samples,
      int32_t *last_samples)
{
   const uint8_t  codinginfo = data[XA_SUBHEADER_OFFSET + 3];
   const uint8_t *chunk_ptr  = data + XA_DATA_OFFSET;

   if (!XA_CODING_IS_8BIT(codinginfo))
   {
      if (!XA_CODING_IS_STEREO(codinginfo))
         xa_decode_mono_4bit(chunk_ptr, samples, last_samples);
      else
         xa_decode_stereo_4bit(chunk_ptr, samples, last_samples);
   }
   else
   {
      if (!XA_CODING_IS_STEREO(codinginfo))
         xa_decode_mono_8bit(chunk_ptr, samples, last_samples);
      else
         xa_decode_stereo_8bit(chunk_ptr, samples, last_samples);
   }
}

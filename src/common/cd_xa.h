#ifndef SWANSTATION_COMMON_CD_XA_H
#define SWANSTATION_COMMON_CD_XA_H

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define XA_SUBHEADER_SIZE 4
/* 28 words * 8 nibbles per word * 18 chunks */
#define XA_ADPCM_SAMPLES_PER_SECTOR_4BIT 4032
/* 28 words * 4 bytes per word * 18 chunks */
#define XA_ADPCM_SAMPLES_PER_SECTOR_8BIT 2016

/* Submode byte. */
#define XA_SUBMODE_EOR      0x01
#define XA_SUBMODE_VIDEO    0x02
#define XA_SUBMODE_AUDIO    0x04
#define XA_SUBMODE_DATA     0x08
#define XA_SUBMODE_TRIGGER  0x10
#define XA_SUBMODE_FORM2    0x20
#define XA_SUBMODE_REALTIME 0x40
#define XA_SUBMODE_EOF      0x80

/* Coding info byte: mono/stereo in bits 0-1, sample rate in bits 2-3,
 * bits per sample in bits 4-5, emphasis in bit 6. */
#define XA_CODING_IS_STEREO(c)           (((c) & 0x03) == 0x01)
#define XA_CODING_IS_HALF_SAMPLE_RATE(c) (((c) & 0x0C) == 0x04)
#define XA_CODING_IS_8BIT(c)             (((c) & 0x30) == 0x10)
#define XA_CODING_SAMPLES_PER_SECTOR(c) \
   (XA_CODING_IS_8BIT(c) ? XA_ADPCM_SAMPLES_PER_SECTOR_8BIT : XA_ADPCM_SAMPLES_PER_SECTOR_4BIT)

typedef struct xa_subheader
{
   uint8_t file_number;
   uint8_t channel_number;
   uint8_t submode;
   uint8_t codinginfo;
} xa_subheader_t;

/* Decodes the ADPCM of one raw 2352-byte sector. last_samples holds
 * two history values per channel. */
void cd_xa_decode_adpcm_sector(const uint8_t *data, int16_t *samples,
      int32_t *last_samples);

RETRO_END_DECLS

#endif

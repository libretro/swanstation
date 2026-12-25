#ifndef SWANSTATION_CORE_CDROM_ASYNC_READER_H
#define SWANSTATION_CORE_CDROM_ASYNC_READER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "common/cd_image.h"

RETRO_BEGIN_DECLS

/* The disc in the drive, and the sectors read from it: ahead of time by a
 * thread, or when they are asked for if there is none. */

typedef struct cdrom_sector
{
   cd_lba_t          lba;
   bool              result; /* It could be read. */
   cd_subchannel_q_t subq;
   uint8_t           data[CD_RAW_SECTOR_SIZE];
} cdrom_sector_t;

/* Replaces the thread if there already is one. Sectors are read when asked
 * for if it cannot be started. */
void     cdrom_reader_start_thread(uint32_t readahead_count);
void     cdrom_reader_stop_thread(void);
/* How many sectors are read ahead, 0 without the thread. */
uint32_t cdrom_reader_readahead_count(void);

/* Puts media in, which is the reader's from then on, and returns what was
 * there before, which is the caller's. Either may be NULL. */
cd_image_t *cdrom_reader_swap_media(cd_image_t *media);
/* The table of contents and the file name may be read at any time. The
 * position belongs to the thread. */
const cd_image_t *cdrom_reader_media(void);

/* There has to be a disc. */
void cdrom_reader_queue_sector(cd_lba_t lba);
/* Waits for the sector asked for last; false if it could not be read. */
bool cdrom_reader_wait(void);
/* That sector: borrowed, until the next one is asked for. */
const cdrom_sector_t *cdrom_reader_sector(void);

/* Reads past the sectors read ahead. subq and data may be NULL. */
bool cdrom_reader_read_uncached(cd_lba_t lba, cd_subchannel_q_t *subq, uint8_t *data);

RETRO_END_DECLS

#endif

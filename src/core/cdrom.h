#ifndef SWANSTATION_CORE_CDROM_H
#define SWANSTATION_CORE_CDROM_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/cd_image.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

void cdrom_initialize(void);
void cdrom_shutdown(void);
void cdrom_reset(void);
bool cdrom_do_state(state_wrapper_t *sw);
void cdrom_cpu_clock_changed(void);
/* 0 reads sectors when they are needed instead of ahead of time. */
void cdrom_set_readahead_sectors(uint32_t readahead_sectors);

/* The disc in the drive, NULL if there is none; its position is not to be
 * looked at. */
const cd_image_t *cdrom_media(void);
/* The drive destroys the image when it is done with it. */
void cdrom_insert_media(cd_image_t *media);
/* The image goes back to the caller, NULL if there was none. For a swap the
 * drive takes a while before it sees the next disc. */
cd_image_t *cdrom_remove_media(bool for_disc_swap);
void cdrom_set_shell_open(bool open);
bool cdrom_is_shell_open(void);

/* offset is from 1F801800h. */
uint8_t cdrom_read_register(uint32_t offset);
void    cdrom_write_register(uint32_t offset, uint8_t value);
void    cdrom_dma_read(uint32_t *words, uint32_t word_count);

/* The next stereo frame of CD audio, silence if there is none. */
void cdrom_get_audio_frame(int16_t *frame);

RETRO_END_DECLS

#endif

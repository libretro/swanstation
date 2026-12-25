#ifndef SWANSTATION_CORE_MEMORY_CARD_H
#define SWANSTATION_CORE_MEMORY_CARD_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"
#include "timing_event.h"

RETRO_BEGIN_DECLS

#define MEMORY_CARD_DATA_SIZE  (128 * 1024) /* 1 Mbit */
#define MEMORY_CARD_BLOCK_SIZE 8192
#define MEMORY_CARD_FRAME_SIZE 128

typedef struct memory_card
{
   timing_event_t save_event;
   /* Where the card is kept; NULL for one that only lives in memory. */
   char *filename;
   uint16_t address;
   uint8_t state;
   uint8_t flag;
   uint8_t sector_offset;
   uint8_t checksum;
   uint8_t last_byte;
   bool changed;
   uint8_t data[MEMORY_CARD_DATA_SIZE];
} memory_card_t;

/* A formatted card with no file behind it. */
memory_card_t *memory_card_create(void);
/* The card in a file, or a formatted one that will be saved there if the
 * file cannot be read. */
memory_card_t *memory_card_open(const char *filename);
/* Saves the card if it changed, then frees it. */
void memory_card_destroy(memory_card_t *card);

void memory_card_reset(memory_card_t *card);
bool memory_card_do_state(memory_card_t *card, state_wrapper_t *sw);
void memory_card_reset_transfer_state(memory_card_t *card);
/* One byte each way; returns whether the card acknowledges. */
bool memory_card_transfer(memory_card_t *card, uint8_t data_in, uint8_t *data_out);
void memory_card_format(memory_card_t *card);

/* Replaces what cannot be in a file name, in place. */
void memory_card_sanitize_game_title(char *title);

RETRO_END_DECLS

#endif

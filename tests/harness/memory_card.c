/* Memory card test: the card's own code, linked with stand-ins for the
 * timing events and the system clock.
 *
 * A card opened on a file that does not exist is formatted. A sector is
 * written and read back through the serial protocol, byte for byte as a
 * console sends it; destroying the card saves it, leaving a file of the
 * card's size and no temporary one beside it, and the card opened again
 * holds the sector, which a save state restores after it is overwritten.
 *
 * usage: memory_card directory */
#include <stdio.h>
#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "../../src/core/memory_card.h"
#include "../../src/core/system.h"

static int s_failures;
static int s_scheduled;

#define CHECK(condition, message) \
   do \
   { \
      if (!(condition)) \
      { \
         s_failures++; \
         printf("FAILED: %s\n", message); \
      } \
   } while (0)

/* Stand-ins: the save event is only ever scheduled here, never run. */
system_info_t g_system = {SYSTEM_STATUS_RUNNING, CONSOLE_REGION_NTSC_U, PSX_MASTER_CLOCK, PSX_MASTER_CLOCK / 10, 1, 60.0f};

void timing_event_init(timing_event_t *event, const char *name, TickCount period, TickCount interval,
      timing_event_callback_t callback, void *callback_param, bool activate)
{
   memset(event, 0, sizeof(*event));
   event->name           = name;
   event->period         = period;
   event->interval       = interval;
   event->callback       = callback;
   event->callback_param = callback_param;
   event->active         = activate;
}

void timing_event_shutdown(timing_event_t *event) { event->active = false; }
void timing_event_deactivate(timing_event_t *event) { event->active = false; }

void timing_event_schedule(timing_event_t *event, TickCount ticks)
{
   (void)ticks;
   event->active = true;
   s_scheduled++;
}

static uint8_t exchange(memory_card_t *card, uint8_t data_in, bool *ack)
{
   uint8_t data_out = 0xFF;
   *ack = memory_card_transfer(card, data_in, &data_out);
   return data_out;
}

/* Writes one 128-byte sector; returns whether the card took all of it. */
static bool write_sector(memory_card_t *card, unsigned sector, const uint8_t *frame)
{
   uint8_t checksum = (uint8_t)(sector >> 8) ^ (uint8_t)sector;
   bool ack, ok = true;
   unsigned i;

   exchange(card, 0x81, &ack); ok = ok && ack;
   exchange(card, 0x57, &ack); ok = ok && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x5A && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x5D && ack;
   exchange(card, (uint8_t)(sector >> 8), &ack); ok = ok && ack;
   exchange(card, (uint8_t)sector, &ack); ok = ok && ack;
   for (i = 0; i < MEMORY_CARD_FRAME_SIZE; i++)
   {
      exchange(card, frame[i], &ack);
      ok        = ok && ack;
      checksum ^= frame[i];
   }
   exchange(card, checksum, &ack); ok = ok && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x5C && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x5D && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x47 && !ack;
   return ok;
}

/* Reads one sector; returns whether the framing and checksum were right. */
static bool read_sector(memory_card_t *card, unsigned sector, uint8_t *frame)
{
   uint8_t checksum = (uint8_t)(sector >> 8) ^ (uint8_t)sector;
   bool ack, ok = true;
   unsigned i;

   exchange(card, 0x81, &ack); ok = ok && ack;
   exchange(card, 0x52, &ack); ok = ok && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x5A && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x5D && ack;
   exchange(card, (uint8_t)(sector >> 8), &ack); ok = ok && ack;
   exchange(card, (uint8_t)sector, &ack); ok = ok && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x5C && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x5D && ack;
   ok = ok && exchange(card, 0x00, &ack) == (uint8_t)(sector >> 8) && ack;
   ok = ok && exchange(card, 0x00, &ack) == (uint8_t)sector && ack;
   for (i = 0; i < MEMORY_CARD_FRAME_SIZE; i++)
   {
      frame[i]  = exchange(card, 0x00, &ack);
      ok        = ok && ack;
      checksum ^= frame[i];
   }
   ok = ok && exchange(card, 0x00, &ack) == checksum && ack;
   ok = ok && exchange(card, 0x00, &ack) == 0x47 && ack;
   return ok;
}

int main(int argc, char **argv)
{
   char path[1024], temp_path[1024], title[] = "a/b\\c?d*e";
   uint8_t frame[MEMORY_CARD_FRAME_SIZE], back[MEMORY_CARD_FRAME_SIZE];
   memory_card_t *card;
   unsigned i;

   if (argc < 2)
      return 2;
   strlcpy(path, argv[1], sizeof(path));
   strlcat(path, "/test.mcd", sizeof(path));
   strlcpy(temp_path, path, sizeof(temp_path));
   strlcat(temp_path, ".tmp", sizeof(temp_path));
   filestream_delete(path);

   for (i = 0; i < sizeof(frame); i++)
      frame[i] = (uint8_t)(i * 7 + 3);

   memory_card_sanitize_game_title(title);
   CHECK(!strcmp(title, "a_b_c_d_e"), "a title is made fit for a file name");

   card = memory_card_open(path);
   CHECK(card != NULL, "a card opens on a file that does not exist");
   if (!card)
      return 1;
   CHECK(card->data[0] == 'M' && card->data[1] == 'C' && card->data[0x7F] == ('M' ^ 'C'),
         "a new card has the header frame of a formatted one");
   CHECK(card->data[0x80] == 0xA0 && card->data[MEMORY_CARD_BLOCK_SIZE] == 0xFF,
         "a new card has a free directory and empty blocks");

   CHECK(write_sector(card, 0x123, frame), "a sector is written through the protocol");
   CHECK(s_scheduled == 1, "a written card is queued to be saved");
   CHECK(read_sector(card, 0x123, back) && !memcmp(frame, back, sizeof(frame)),
         "the sector reads back through the protocol");
   memory_card_destroy(card);

   CHECK(path_get_size(path) == MEMORY_CARD_DATA_SIZE, "destroying a changed card saves it whole");
   CHECK(!path_is_valid(temp_path), "no temporary file is left beside it");

   card = memory_card_open(path);
   CHECK(card != NULL, "the saved card opens");
   if (card)
   {
      memset(back, 0, sizeof(back));
      CHECK(read_sector(card, 0x123, back) && !memcmp(frame, back, sizeof(frame)),
            "the saved card holds the sector");
      CHECK(!card->changed, "a card read from its file has nothing to save");

      /* A save state taken now brings the sector back after it is overwritten. */
      {
         state_stream_t stream;
         state_wrapper_t sw;
         bool ok = state_stream_init_growable(&stream, MEMORY_CARD_DATA_SIZE + 64);

         memset(&sw, 0, sizeof(sw));
         sw.stream  = &stream;
         sw.version = 60;
         ok         = ok && memory_card_do_state(card, &sw);
         memset(back, 0xEE, sizeof(back));
         ok         = ok && write_sector(card, 0x123, back);
         sw.reading = true;
         ok         = ok && state_stream_seek(&stream, 0) && memory_card_do_state(card, &sw);
         CHECK(ok && read_sector(card, 0x123, back) && !memcmp(frame, back, sizeof(frame)),
               "a save state restores the card");
         state_stream_free(&stream);
      }
      memory_card_destroy(card);
   }

   card = memory_card_create();
   CHECK(card != NULL && !card->filename, "a card can live in memory only");
   if (card)
   {
      const int scheduled = s_scheduled;
      CHECK(write_sector(card, 5, frame), "it takes a sector");
      CHECK(s_scheduled == scheduled, "and is not queued to be saved");
      memory_card_destroy(card);
   }

   filestream_delete(path);
   if (s_failures)
      printf("memcard: %d checks failed\n", s_failures);
   else
      printf("memcard: all checks passed\n");
   return s_failures ? 1 : 0;
}

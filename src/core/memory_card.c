#include "memory_card.h"

#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <streams/file_stream.h>

#include "c_bridge.h"
#include "system.h"
#include "common/log.h"

/* A changed card is saved this long after the last write to it, which is
 * long enough for a game to finish writing. */
#define SAVE_DELAY_IN_SECONDS 5

#define FLAG_WRITE_ERROR  (1u << 2)
#define FLAG_NO_WRITE_YET (1u << 3)

/* Save states hold the state as a byte. */
enum
{
   STATE_IDLE = 0,
   STATE_COMMAND,
   STATE_READ_CARD_ID1,
   STATE_READ_CARD_ID2,
   STATE_READ_ADDRESS_MSB,
   STATE_READ_ADDRESS_LSB,
   STATE_READ_ACK1,
   STATE_READ_ACK2,
   STATE_READ_CONFIRM_ADDRESS_MSB,
   STATE_READ_CONFIRM_ADDRESS_LSB,
   STATE_READ_DATA,
   STATE_READ_CHECKSUM,
   STATE_READ_END,
   STATE_WRITE_CARD_ID1,
   STATE_WRITE_CARD_ID2,
   STATE_WRITE_ADDRESS_MSB,
   STATE_WRITE_ADDRESS_LSB,
   STATE_WRITE_DATA,
   STATE_WRITE_CHECKSUM,
   STATE_WRITE_ACK1,
   STATE_WRITE_ACK2,
   STATE_WRITE_END
};

static const char s_channel[] = "MemoryCard";

static bool load_from_file(memory_card_t *card)
{
   RFILE *fp;
   bool result;

   if (path_get_size(card->filename) != MEMORY_CARD_DATA_SIZE)
      return false;

   /* Read straight into the card. */
   if (!(fp = filestream_open(card->filename, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;

   result = (filestream_get_size(fp) == MEMORY_CARD_DATA_SIZE
         && filestream_read(fp, card->data, MEMORY_CARD_DATA_SIZE) == MEMORY_CARD_DATA_SIZE);
   filestream_close(fp);
   return result;
}

/* Written beside the card and renamed over it, so that a write that fails
 * leaves the old card. */
static bool save_to_file(const memory_card_t *card)
{
   const size_t length  = strlen(card->filename);
   char *temp_filename  = (char*)malloc(length + sizeof(".tmp"));
   bool result          = false;
   RFILE *fp;

   if (!temp_filename)
      return false;
   memcpy(temp_filename, card->filename, length);
   memcpy(temp_filename + length, ".tmp", sizeof(".tmp"));

   if ((fp = filestream_open(temp_filename, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      /* The handle has to be closed before the file can be renamed or
       * deleted on Windows. */
      const bool written = (filestream_write(fp, card->data, MEMORY_CARD_DATA_SIZE) == MEMORY_CARD_DATA_SIZE
            && filestream_flush(fp) == 0);
      if (filestream_close(fp) == 0 && written)
      {
         result = (filestream_rename(temp_filename, card->filename) == 0);
         if (!result)
         {
            /* A rename that will not replace a file: not atomic this way,
             * but the new card is kept. */
            filestream_delete(card->filename);
            result = (filestream_rename(temp_filename, card->filename) == 0);
         }
      }
      if (!result)
         filestream_delete(temp_filename);
   }

   free(temp_filename);
   return result;
}

static bool save_if_changed(memory_card_t *card)
{
   timing_event_deactivate(&card->save_event);

   if (!card->changed)
      return true;

   card->changed = false;
   return card->filename && save_to_file(card);
}

static void save_event_callback(void *param, TickCount ticks, TickCount ticks_late)
{
   (void)ticks;
   (void)ticks_late;
   save_if_changed((memory_card_t*)param);
}

static memory_card_t *memory_card_new(void)
{
   memory_card_t *card = (memory_card_t*)calloc(1, sizeof(*card));
   const TickCount save_delay = g_system.ticks_per_second * SAVE_DELAY_IN_SECONDS;

   if (!card)
      return NULL;

   card->flag = FLAG_NO_WRITE_YET;
   timing_event_init(&card->save_event, "Memory Card Host Flush", save_delay, save_delay, save_event_callback, card,
         false);
   return card;
}

memory_card_t *memory_card_create(void)
{
   memory_card_t *card = memory_card_new();
   if (card)
      memory_card_format(card);
   return card;
}

memory_card_t *memory_card_open(const char *filename)
{
   memory_card_t *card = memory_card_new();
   const size_t size   = strlen(filename) + 1;

   if (!card)
      return NULL;

   if ((card->filename = (char*)malloc(size)))
      memcpy(card->filename, filename, size);

   if (!card->filename || !load_from_file(card))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Memory card at '%s' could not be read, formatting.", filename);
      memory_card_format(card);
   }
   return card;
}

void memory_card_destroy(memory_card_t *card)
{
   if (!card)
      return;

   save_if_changed(card);
   timing_event_shutdown(&card->save_event);
   free(card->filename);
   free(card);
}

void memory_card_sanitize_game_title(char *title)
{
   for (; *title; title++)
   {
      if (*title == '\\' || *title == '/' || *title == '?' || *title == '*')
         *title = '_';
   }
}

void memory_card_reset(memory_card_t *card)
{
   memory_card_reset_transfer_state(card);
   save_if_changed(card);
   card->flag |= FLAG_NO_WRITE_YET;
}

bool memory_card_do_state(memory_card_t *card, state_wrapper_t *sw)
{
   if (sw->reading)
      save_if_changed(card);

   STATE_DO(sw, card->state);
   STATE_DO(sw, card->flag);
   STATE_DO(sw, card->address);
   STATE_DO(sw, card->sector_offset);
   STATE_DO(sw, card->checksum);
   STATE_DO(sw, card->last_byte);
   STATE_DO(sw, card->data);
   state_do_bool(sw, &card->changed);

   if (sw->reading && (card->address > 0x3FF || card->sector_offset >= MEMORY_CARD_FRAME_SIZE))
      return false;

   return !sw->error;
}

void memory_card_reset_transfer_state(memory_card_t *card)
{
   card->state         = STATE_IDLE;
   card->address       = 0;
   card->sector_offset = 0;
   card->checksum      = 0;
   card->last_byte     = 0;
}

bool memory_card_transfer(memory_card_t *card, uint8_t data_in, uint8_t *data_out)
{
   bool ack = false;

#define FIXED_REPLY_STATE(from, reply, ack_value, next_state) \
   case from: \
      *data_out   = (reply); \
      ack         = (ack_value); \
      card->state = (next_state); \
      break

#define ADDRESS_STATE_MSB(from, next_state) \
   case from: \
      *data_out     = 0x00; \
      ack           = true; \
      card->address = (uint16_t)(((card->address & 0x00FFu) | ((uint16_t)data_in << 8)) & 0x3FF); \
      card->state   = (next_state); \
      break

#define ADDRESS_STATE_LSB(from, next_state) \
   case from: \
      *data_out           = card->last_byte; \
      ack                 = true; \
      card->address       = (uint16_t)(((card->address & 0xFF00u) | data_in) & 0x3FF); \
      card->sector_offset = 0; \
      card->state         = (next_state); \
      break

   switch (card->state)
   {
      /* reading a sector */
      FIXED_REPLY_STATE(STATE_READ_CARD_ID1, 0x5A, true, STATE_READ_CARD_ID2);
      FIXED_REPLY_STATE(STATE_READ_CARD_ID2, 0x5D, true, STATE_READ_ADDRESS_MSB);
      ADDRESS_STATE_MSB(STATE_READ_ADDRESS_MSB, STATE_READ_ADDRESS_LSB);
      ADDRESS_STATE_LSB(STATE_READ_ADDRESS_LSB, STATE_READ_ACK1);
      FIXED_REPLY_STATE(STATE_READ_ACK1, 0x5C, true, STATE_READ_ACK2);
      FIXED_REPLY_STATE(STATE_READ_ACK2, 0x5D, true, STATE_READ_CONFIRM_ADDRESS_MSB);
      FIXED_REPLY_STATE(STATE_READ_CONFIRM_ADDRESS_MSB, (uint8_t)(card->address >> 8), true,
            STATE_READ_CONFIRM_ADDRESS_LSB);
      FIXED_REPLY_STATE(STATE_READ_CONFIRM_ADDRESS_LSB, (uint8_t)card->address, true, STATE_READ_DATA);

      case STATE_READ_DATA:
      {
         const uint8_t bits = card->data[(uint32_t)card->address * MEMORY_CARD_FRAME_SIZE + card->sector_offset];
         if (card->sector_offset == 0)
            card->checksum = (uint8_t)(card->address >> 8) ^ (uint8_t)card->address ^ bits;
         else
            card->checksum ^= bits;

         *data_out = bits;
         ack       = true;

         if (++card->sector_offset == MEMORY_CARD_FRAME_SIZE)
         {
            card->state         = STATE_READ_CHECKSUM;
            card->sector_offset = 0;
         }
      }
      break;

      FIXED_REPLY_STATE(STATE_READ_CHECKSUM, card->checksum, true, STATE_READ_END);
      FIXED_REPLY_STATE(STATE_READ_END, 0x47, true, STATE_IDLE);

      /* writing a sector */
      FIXED_REPLY_STATE(STATE_WRITE_CARD_ID1, 0x5A, true, STATE_WRITE_CARD_ID2);
      FIXED_REPLY_STATE(STATE_WRITE_CARD_ID2, 0x5D, true, STATE_WRITE_ADDRESS_MSB);
      ADDRESS_STATE_MSB(STATE_WRITE_ADDRESS_MSB, STATE_WRITE_ADDRESS_LSB);
      ADDRESS_STATE_LSB(STATE_WRITE_ADDRESS_LSB, STATE_WRITE_DATA);

      case STATE_WRITE_DATA:
      {
         const uint32_t offset = (uint32_t)card->address * MEMORY_CARD_FRAME_SIZE + card->sector_offset;

         if (card->sector_offset == 0)
         {
            Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Writing memory card sector %u", (unsigned)card->address);
            card->checksum = (uint8_t)(card->address >> 8) ^ (uint8_t)card->address ^ data_in;
            card->flag    &= (uint8_t)~FLAG_NO_WRITE_YET;
         }
         else
            card->checksum ^= data_in;

         card->changed     |= (card->data[offset] != data_in);
         card->data[offset] = data_in;

         *data_out = card->last_byte;
         ack       = true;

         if (++card->sector_offset == MEMORY_CARD_FRAME_SIZE)
         {
            card->state         = STATE_WRITE_CHECKSUM;
            card->sector_offset = 0;
            /* Saved a while from now, unless that is pending or there is no file. */
            if (card->changed && !card->save_event.active && card->filename)
               timing_event_schedule(&card->save_event, g_system.ticks_per_second * SAVE_DELAY_IN_SECONDS);
         }
      }
      break;

      FIXED_REPLY_STATE(STATE_WRITE_CHECKSUM, card->checksum, true, STATE_WRITE_ACK1);
      FIXED_REPLY_STATE(STATE_WRITE_ACK1, 0x5C, true, STATE_WRITE_ACK2);
      FIXED_REPLY_STATE(STATE_WRITE_ACK2, 0x5D, true, STATE_WRITE_END);
      FIXED_REPLY_STATE(STATE_WRITE_END, 0x47, false, STATE_IDLE);

      case STATE_IDLE:
         /* The card is being selected. */
         if (data_in == 0x81)
         {
            *data_out   = 0xFF;
            ack         = true;
            card->state = STATE_COMMAND;
         }
         break;

      case STATE_COMMAND:
         switch (data_in)
         {
            case 0x52: /* read */
               *data_out   = card->flag;
               ack         = true;
               card->state = STATE_READ_CARD_ID1;
               break;
            case 0x57: /* write */
               *data_out   = card->flag;
               ack         = true;
               card->state = STATE_WRITE_CARD_ID1;
               break;
            case 0x53: /* get ID */
               break;
            default:
               Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid command 0x%02X", (unsigned)data_in);
               *data_out   = card->flag;
               card->state = STATE_IDLE;
               break;
         }
         break;

      default:
         break;
   }

#undef FIXED_REPLY_STATE
#undef ADDRESS_STATE_MSB
#undef ADDRESS_STATE_LSB

   card->last_byte = data_in;
   return ack;
}

static void finish_frame(uint8_t *frame)
{
   uint8_t checksum = frame[0];
   uint32_t i;
   for (i = 1; i < MEMORY_CARD_FRAME_SIZE - 1; i++)
      checksum ^= frame[i];
   frame[MEMORY_CARD_FRAME_SIZE - 1] = checksum;
}

void memory_card_format(memory_card_t *card)
{
   uint8_t *data = card->data;
   uint32_t frame;

   memset(data, 0xFF, MEMORY_CARD_DATA_SIZE);
   /* Block 0: the header, the directory, the broken sector list and its
    * replacement data, unused frames and the write test frame. */
   memset(data, 0x00, 63 * MEMORY_CARD_FRAME_SIZE);

   data[0] = 'M';
   data[1] = 'C';
   finish_frame(data);

   for (frame = 1; frame < 16; frame++)
   {
      uint8_t *fptr = data + frame * MEMORY_CARD_FRAME_SIZE;
      fptr[0] = 0xA0; /* free */
      fptr[8] = 0xFF; /* no next file */
      fptr[9] = 0xFF;
      finish_frame(fptr);
   }

   for (frame = 16; frame < 36; frame++)
   {
      uint8_t *fptr = data + frame * MEMORY_CARD_FRAME_SIZE;
      fptr[0] = 0xFF;
      fptr[1] = 0xFF;
      fptr[2] = 0xFF;
      fptr[3] = 0xFF;
      fptr[8] = 0xFF;
      fptr[9] = 0xFF;
      finish_frame(fptr);
   }

   memcpy(data + 63 * MEMORY_CARD_FRAME_SIZE, data, MEMORY_CARD_FRAME_SIZE);

   card->changed = true;
}

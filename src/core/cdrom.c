#include "cdrom.h"

#include <math.h>
#include <string.h>

#include "c_bridge.h"
#include "system.h"
#include "cdrom_async_reader.h"
#include "common/cd_xa.h"
#include "common/fifo.h"
#include "common/platform.h"
#include "dma.h"
#include "interrupt_controller.h"
#include "settings.h"
#include "spu.h"
#include "timing_event.h"

#if defined(CPU_X64)
#include <emmintrin.h>
#endif

#define RAW_SECTOR_OUTPUT_SIZE    (CD_RAW_SECTOR_SIZE - CD_SECTOR_SYNC_SIZE)
#define DATA_SECTOR_OUTPUT_SIZE   CD_DATA_SECTOR_SIZE
#define NUM_SECTOR_BUFFERS        8
#define PARAM_FIFO_SIZE           16
#define RESPONSE_FIFO_SIZE        16
#define AUDIO_FIFO_SIZE           (44100 * 2)
#define AUDIO_FIFO_LOW_WATERMARK  10
#define XA_RING_SIZE              32
#define XA_NUM_PHASES             7

#define MIN_SEEK_TICKS            20000
#define RESET_TICKS               400000
#define ID_READ_TICKS             33868
#define MOTOR_ON_RESPONSE_TICKS   400000
#define MAX_FAST_FORWARD_RATE     12
#define FAST_FORWARD_RATE_STEP    4

/* Status register, port 0. The low bits select what the others access. */
#define STATUS_INDEX    0x03
#define STATUS_PRMEMPTY 0x08
#define STATUS_PRMWRDY  0x10
#define STATUS_RSLRRDY  0x20
#define STATUS_DRQSTS   0x40
#define STATUS_BUSYSTS  0x80

#define REQUEST_BFRD    0x80

#define INTERRUPT_REGISTER_MASK 0x1F
#define INT_DATA_READY 1
#define INT_COMPLETE   2
#define INT_ACK        3
#define INT_DATA_END   4
#define INT_ERROR      5

/* The byte nearly every answer starts with. */
#define STAT_ERROR        0x01
#define STAT_MOTOR_ON     0x02
#define STAT_SEEK_ERROR   0x04
#define STAT_ID_ERROR     0x08
#define STAT_SHELL_OPEN   0x10
#define STAT_READING      0x20
#define STAT_SEEKING      0x40
#define STAT_PLAYING_CDDA 0x80
#define STAT_ACTIVE       (STAT_SEEKING | STAT_READING | STAT_PLAYING_CDDA)

#define ERROR_REASON_INVALID_ARGUMENT               0x10
#define ERROR_REASON_INCORRECT_NUMBER_OF_PARAMETERS 0x20
#define ERROR_REASON_INVALID_COMMAND                0x40
#define ERROR_REASON_NOT_READY                      0x80

#define MODE_CDDA            0x01
#define MODE_AUTO_PAUSE      0x02
#define MODE_REPORT_AUDIO    0x04
#define MODE_XA_FILTER       0x08
#define MODE_READ_RAW_SECTOR 0x20
#define MODE_XA_ENABLE       0x40
#define MODE_DOUBLE_SPEED    0x80

/* Save states hold the command as a halfword. */
#define COMMAND_SYNC        0x00
#define COMMAND_GETSTAT     0x01
#define COMMAND_SETLOC      0x02
#define COMMAND_PLAY        0x03
#define COMMAND_FORWARD     0x04
#define COMMAND_BACKWARD    0x05
#define COMMAND_READ_N      0x06
#define COMMAND_MOTOR_ON    0x07
#define COMMAND_STOP        0x08
#define COMMAND_PAUSE       0x09
#define COMMAND_RESET       0x0A
#define COMMAND_MUTE        0x0B
#define COMMAND_DEMUTE      0x0C
#define COMMAND_SETFILTER   0x0D
#define COMMAND_SETMODE     0x0E
#define COMMAND_GETPARAM    0x0F
#define COMMAND_GETLOC_L    0x10
#define COMMAND_GETLOC_P    0x11
#define COMMAND_SET_SESSION 0x12
#define COMMAND_GET_TN      0x13
#define COMMAND_GET_TD      0x14
#define COMMAND_SEEK_L      0x15
#define COMMAND_SEEK_P      0x16
#define COMMAND_TEST        0x19
#define COMMAND_GET_ID      0x1A
#define COMMAND_READ_S      0x1B
#define COMMAND_INIT        0x1C
#define COMMAND_READ_TOC    0x1E
#define COMMAND_VIDEO_CD    0x1F
#define COMMAND_NONE        0xFFFF

/* Save states hold these as a byte. The OLD ones only come from states of
 * versions that used them. */
#define DRIVE_IDLE                         0
#define DRIVE_SHELL_OPENING                1
#define DRIVE_OLD_RESETTING                2
#define DRIVE_SEEKING_PHYSICAL             3
#define DRIVE_SEEKING_LOGICAL              4
#define DRIVE_OLD_READING_ID               5
#define DRIVE_OLD_READING_TOC              6
#define DRIVE_READING                      7
#define DRIVE_PLAYING                      8
#define DRIVE_OLD_PAUSING                  9
#define DRIVE_OLD_STOPPING                 10
#define DRIVE_CHANGING_SESSION             11
#define DRIVE_SPINNING_UP                  12
#define DRIVE_SEEKING_IMPLICIT             13
#define DRIVE_CHANGING_SPEED_OR_TOC_READ   14

#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#define CLAMP16(value) \
   ((int16_t)(((value) < -0x8000) ? -0x8000 : (((value) > 0x7FFF) ? 0x7FFF : (value))))

typedef struct sector_buffer
{
   uint8_t  data[RAW_SECTOR_OUTPUT_SIZE];
   uint32_t size; /* 0 once it was taken */
} sector_buffer_t;

typedef FIFO_DECLARE(uint8_t, RESPONSE_FIFO_SIZE) response_fifo_t;

/* How many parameters a command needs; the ones from 20h on take none. */
static const uint8_t s_expected_parameters[0x20] = {
   0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 0,
   0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 6
};
#define EXPECTED_PARAMETERS(command) \
   ((((command) & 0xFF) < sizeof(s_expected_parameters)) ? s_expected_parameters[(command) & 0xFF] : 0)

/* The resampler's coefficients for each of the seven frames it makes of six,
 * for the oldest of 29 samples first. Three zeros make a row 32 long. */
static const int16_t s_zigzag_table[XA_NUM_PHASES][XA_RING_SIZE] = {
   {
    -0x0001,  0x0003, -0x0008,  0x0011, -0x0010,  0x000A,  0x006B, -0x016D,
     0x0350, -0x0623,  0x0BCD, -0x1780,  0x6794,  0x234C, -0x0A78,  0x0400,
    -0x010A,  0x0009,  0x0034, -0x0054,  0x0041, -0x0022,  0x000A, -0x0002,
     0x0000,  0x0000,  0x0000,  0x0000,  0x0000,  0x0000,  0x0000,  0x0000
   },
   {
     0x0000, -0x0001,  0x0003, -0x0008,  0x0006,  0x0005, -0x001B,  0x00A6,
    -0x01A8,  0x0372, -0x05BF,  0x09B8, -0x11B4,  0x74BB,  0x0C9D, -0x0267,
    -0x0043,  0x0132, -0x00E3,  0x00A2, -0x004B,  0x003C, -0x0013,  0x0003,
     0x0000, -0x0002,  0x0000,  0x0000,  0x0000,  0x0000,  0x0000,  0x0000
   },
   {
     0x0000,  0x0000, -0x0001,  0x0003, -0x0002, -0x0005,  0x001F, -0x004A,
     0x00B3, -0x0192,  0x02B1, -0x039E,  0x04F8, -0x05A6,  0x7939, -0x05A6,
     0x04F8, -0x039E,  0x02B1, -0x0192,  0x00B3, -0x004A,  0x001F, -0x0005,
    -0x0002,  0x0003, -0x0001,  0x0000,  0x0000,  0x0000,  0x0000,  0x0000
   },
   {
     0x0000,  0x0000,  0x0000, -0x0002,  0x0000,  0x0003, -0x0013,  0x003C,
    -0x004B,  0x00A2, -0x00E3,  0x0132, -0x0043, -0x0267,  0x0C9D,  0x74BB,
    -0x11B4,  0x09B8, -0x05BF,  0x0372, -0x01A8,  0x00A6, -0x001B,  0x0005,
     0x0006, -0x0008,  0x0003, -0x0001,  0x0000,  0x0000,  0x0000,  0x0000
   },
   {
     0x0000,  0x0000,  0x0000,  0x0001,  0x0000, -0x0001,  0x000A, -0x0022,
     0x0041, -0x0054,  0x0034,  0x0009, -0x010A,  0x0400, -0x0A78,  0x234C,
     0x6794, -0x1780,  0x0BCD, -0x0623,  0x0350, -0x016D,  0x006B,  0x000A,
    -0x0010,  0x0011, -0x0008,  0x0003, -0x0001,  0x0000,  0x0000,  0x0000
   },
   {
     0x0000,  0x0000,  0x0000,  0x0000,  0x0000,  0x0000, -0x0005,  0x0011,
    -0x0023,  0x0046, -0x0017, -0x0044,  0x015B, -0x0347,  0x080E, -0x1249,
     0x3C07,  0x53E0, -0x16FA,  0x0AFA, -0x0548,  0x027B, -0x00EB,  0x001A,
     0x002B, -0x0023,  0x0010, -0x0008,  0x0002,  0x0000,  0x0000,  0x0000
   },
   {
     0x0000,  0x0000,  0x0000,  0x0000,  0x0000,  0x0000,  0x0002, -0x0008,
     0x0010, -0x0023,  0x002B,  0x001A, -0x00EB,  0x027B, -0x0548,  0x0AFA,
    -0x16FA,  0x53E0,  0x3C07, -0x1249,  0x080E, -0x0347,  0x015B, -0x0044,
    -0x0017,  0x0046, -0x0023,  0x0011, -0x0005,  0x0000,  0x0000,  0x0000
   }
};

static timing_event_t s_command_event;
static timing_event_t s_second_response_event;
static timing_event_t s_drive_event;

static uint16_t s_command         = COMMAND_NONE;
static uint16_t s_second_response = COMMAND_NONE; /* the command it is for */
static uint8_t  s_drive_state;
static int      s_disc_region     = DISC_REGION_OTHER;

static uint8_t s_status;
static uint8_t s_stat;
static uint8_t s_mode;
static uint8_t s_interrupt_enable_register = INTERRUPT_REGISTER_MASK;
static uint8_t s_interrupt_flag_register;
static uint8_t s_pending_async_interrupt;

static cd_position_t s_setloc_position;
static cd_lba_t s_requested_lba;
static cd_lba_t s_current_lba; /* where the drive holds its position */
static cd_lba_t s_seek_start_lba;
static cd_lba_t s_seek_end_lba;
/* Where it is over the disc, which goes on turning, as of the tick given. */
static cd_lba_t s_physical_lba;
static uint32_t s_physical_lba_update_tick;
static uint32_t s_physical_lba_update_carry;
static bool s_setloc_pending;
static bool s_read_after_seek;
static bool s_play_after_seek;

static bool s_muted;
static bool s_adpcm_muted;
/* STAT_SHELL_OPEN stays on after it was closed, until Getstat. */
static bool s_shell_open;

static uint8_t s_xa_filter_file_number;
static uint8_t s_xa_filter_channel_number;
static uint8_t s_xa_current_file_number;
static uint8_t s_xa_current_channel_number;
static uint8_t s_xa_current_set;

static cd_sector_header_t s_last_sector_header;
static xa_subheader_t s_last_sector_subheader;
static bool s_last_sector_header_valid;
static cd_subchannel_q_t s_last_subq;
static uint8_t s_last_cdda_report_frame_nibble = 0xFF;
static uint8_t s_play_track_number_bcd = 0xFF;
static uint8_t s_async_command_parameter;
static int8_t  s_fast_forward_rate;

/* [from][to], left then right, in 1/128 */
static uint8_t s_volume_matrix[2][2];
static uint8_t s_next_volume_matrix[2][2];

static int32_t s_xa_last_samples[4];
static int16_t s_xa_ring[2][XA_RING_SIZE];
static uint8_t s_xa_ring_position;
static uint8_t s_xa_sixstep = 6;

static FIFO_DECLARE(uint8_t, PARAM_FIFO_SIZE) s_param_fifo;
static response_fifo_t s_response_fifo;
static response_fifo_t s_async_response_fifo; /* for the interrupt that waits */

static sector_buffer_t s_sector_buffers[NUM_SECTOR_BUFFERS];
static uint32_t s_read_sector_buffer;
static uint32_t s_write_sector_buffer;

/* The data FIFO is what is left of a sector buffer. When a sector comes for
 * that buffer, or a state is loaded, it is kept in s_data_copy instead. */
static uint8_t s_data_copy[RAW_SECTOR_OUTPUT_SIZE];
static const uint8_t *s_data = s_data_copy;
static uint32_t s_data_size;

/* Stereo frames, left in the low half. */
static FIFO_DECLARE(uint32_t, AUDIO_FIFO_SIZE) s_audio_fifo;
#define AUDIO_FRAME(left, right) ((uint32_t)(uint16_t)(left) | ((uint32_t)(uint16_t)(right) << 16))

#define HAS_MEDIA()                   (cdrom_reader_media() != NULL)
#define CAN_READ_MEDIA()              (s_drive_state != DRIVE_SHELL_OPENING && HAS_MEDIA())
#define IS_MOTOR_ON()                 ((s_stat & STAT_MOTOR_ON) != 0)
#define IS_DOUBLE_SPEED()             ((s_mode & MODE_DOUBLE_SPEED) != 0)
#define IS_SEEKING() \
   (s_drive_state == DRIVE_SEEKING_LOGICAL || s_drive_state == DRIVE_SEEKING_PHYSICAL || \
    s_drive_state == DRIVE_SEEKING_IMPLICIT)
#define IS_READING_OR_PLAYING()       (s_drive_state == DRIVE_READING || s_drive_state == DRIVE_PLAYING)
#define HAS_PENDING_COMMAND()         (s_command != COMMAND_NONE)
#define HAS_PENDING_INTERRUPT()       (s_interrupt_flag_register != 0)
#define HAS_PENDING_ASYNC_INTERRUPT() (s_pending_async_interrupt != 0)

#define CLEAR_ACTIVE_BITS()           (s_stat &= (uint8_t)~STAT_ACTIVE)

/* Answers nobody reads push the oldest bytes out. */
#define PUSH_RESPONSE(fifo, value) \
   do \
   { \
      if (FIFO_IS_FULL(fifo)) \
         FIFO_REMOVE(fifo, 1); \
      FIFO_PUSH(fifo, (uint8_t)(value)); \
   } while (0)

static void execute_command(void *param, TickCount ticks, TickCount ticks_late);
static void execute_second_response(void *param, TickCount ticks, TickCount ticks_late);
static void execute_drive(void *param, TickCount ticks, TickCount ticks_late);

/*
 * Interrupts and the status register
 */

static void update_status_register(void)
{
   uint8_t status = s_status & STATUS_INDEX;

   if (FIFO_IS_EMPTY(s_param_fifo))
      status |= STATUS_PRMEMPTY;
   if (!FIFO_IS_FULL(s_param_fifo))
      status |= STATUS_PRMWRDY;
   if (!FIFO_IS_EMPTY(s_response_fifo))
      status |= STATUS_RSLRRDY;
   if (s_data_size > 0)
      status |= STATUS_DRQSTS;
   if (HAS_PENDING_COMMAND())
      status |= STATUS_BUSYSTS;

   s_status = status;
   dma_set_request(DMA_CHANNEL_CDROM, s_data_size > 0);
}

static void update_interrupt_request(void)
{
   if (s_interrupt_flag_register & s_interrupt_enable_register)
      interrupt_controller_request(INTERRUPT_CDROM);
}

/* A command waits for the interrupt before it to be acknowledged. */
static void update_command_event(void)
{
   timing_event_set_state(&s_command_event, HAS_PENDING_COMMAND() && !HAS_PENDING_INTERRUPT());
}

static void set_interrupt(uint8_t interrupt)
{
   s_interrupt_flag_register = interrupt;
   update_interrupt_request();
}

static void deliver_async_interrupt(void)
{
   if (s_pending_async_interrupt == INT_DATA_READY)
      s_read_sector_buffer = s_write_sector_buffer;

   s_response_fifo = s_async_response_fifo;
   FIFO_CLEAR(s_async_response_fifo);
   s_interrupt_flag_register = s_pending_async_interrupt;
   s_pending_async_interrupt = 0;
   update_interrupt_request();
   update_status_register();
   update_command_event();
}

static void set_async_interrupt(uint8_t interrupt)
{
   if (s_interrupt_flag_register == interrupt)
   {
      FIFO_CLEAR(s_async_response_fifo);
      return;
   }

   s_pending_async_interrupt = interrupt;
   if (!HAS_PENDING_INTERRUPT())
      deliver_async_interrupt();
}

static void clear_async_interrupt(void)
{
   s_pending_async_interrupt = 0;
   FIFO_CLEAR(s_async_response_fifo);
}

static void send_ack_and_stat(void)
{
   PUSH_RESPONSE(s_response_fifo, s_stat);
   set_interrupt(INT_ACK);
}

static void send_error(uint8_t reason)
{
   PUSH_RESPONSE(s_response_fifo, s_stat | STAT_ERROR);
   PUSH_RESPONSE(s_response_fifo, reason);
   set_interrupt(INT_ERROR);
}

static void send_async_stat(uint8_t interrupt)
{
   PUSH_RESPONSE(s_async_response_fifo, s_stat);
   set_async_interrupt(interrupt);
}

static void send_async_error(uint8_t stat_bits, uint8_t reason)
{
   PUSH_RESPONSE(s_async_response_fifo, s_stat | stat_bits);
   PUSH_RESPONSE(s_async_response_fifo, reason);
   set_async_interrupt(INT_ERROR);
}

/*
 * State changes
 */

static void clear_drive_state(void)
{
   s_drive_state = DRIVE_IDLE;
   timing_event_deactivate(&s_drive_event);
}

static void clear_second_response(void)
{
   timing_event_deactivate(&s_second_response_event);
   s_second_response = COMMAND_NONE;
}

static void queue_second_response(uint16_t command, TickCount ticks)
{
   clear_second_response();
   s_second_response = command;
   timing_event_schedule(&s_second_response_event, ticks);
}

static void clear_command(void)
{
   s_command = COMMAND_NONE;
   timing_event_deactivate(&s_command_event);
}

static void end_command(void)
{
   FIFO_CLEAR(s_param_fifo);
   clear_command();
   update_status_register();
}

static void reset_current_xa_file(void)
{
   s_xa_current_channel_number = 0;
   s_xa_current_file_number    = 0;
   s_xa_current_set            = false;
}

static void reset_audio_decoder(void)
{
   reset_current_xa_file();

   memset(s_xa_last_samples, 0, sizeof(s_xa_last_samples));
   memset(s_xa_ring, 0, sizeof(s_xa_ring));
   s_xa_ring_position = 0;
   s_xa_sixstep       = 6;
   FIFO_CLEAR(s_audio_fifo);
}

static void clear_sector_buffers(void)
{
   unsigned i;
   for (i = 0; i < NUM_SECTOR_BUFFERS; i++)
      s_sector_buffers[i].size = 0;
}

/* The position from here on, as of now. */
static void set_physical_position(cd_lba_t lba)
{
   s_physical_lba              = lba;
   s_physical_lba_update_tick  = timing_events_global_tick_counter();
   s_physical_lba_update_carry = 0;
}

static void read_subq(cd_lba_t lba)
{
   cd_subchannel_q_t subq;
   if (cdrom_reader_read_uncached(lba, &subq, NULL) && CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq))
      s_last_subq = subq;
}

static void set_hold_position(cd_lba_t lba, bool update_subq)
{
   if (update_subq && s_physical_lba != lba && CAN_READ_MEDIA())
      read_subq(lba);

   s_current_lba = lba;
   set_physical_position(lba);
}

/* raw_sector is from its sync pattern on. */
static void process_data_sector_header(const uint8_t *raw_sector)
{
   memcpy(&s_last_sector_header, raw_sector + CD_SECTOR_SYNC_SIZE, sizeof(s_last_sector_header));
   memcpy(&s_last_sector_subheader, raw_sector + CD_SECTOR_SYNC_SIZE + CD_SECTOR_HEADER_SIZE,
         sizeof(s_last_sector_subheader));
   s_last_sector_header_valid = true;
}

/*
 * How long things take
 */

static TickCount ticks_for_spin_up(void)
{
   return g_system.ticks_per_second; /* 1 second */
}

static TickCount ticks_for_id_read(void)
{
   TickCount ticks = ID_READ_TICKS;
   if (s_drive_state == DRIVE_SPINNING_UP)
      ticks += timing_event_ticks_until_next_execution(&s_drive_event);
   return ticks;
}

static TickCount ticks_for_read(void)
{
   const TickCount ticks_per_second = g_system.ticks_per_second;

   if (IS_DOUBLE_SPEED())
   {
      if (!(s_mode & (MODE_CDDA | MODE_XA_ENABLE)))
      {
         const uint32_t speedup = g_settings.cdrom_read_speedup;
         if (speedup > 1)
            return (TickCount)((uint32_t)ticks_per_second / (150 * speedup));
      }
      return ticks_per_second / 150;
   }

   return ticks_per_second / 75;
}

static TickCount ticks_for_stop(bool motor_was_on)
{
   return system_scale_ticks_to_overclock(motor_was_on ? (IS_DOUBLE_SPEED() ? 25000000 : 13000000) : 7000);
}

static TickCount ticks_for_speed_change(void)
{
   /* 0.8 seconds to double speed, one second back. */
   return system_scale_ticks_to_overclock(IS_DOUBLE_SPEED() ? (PSX_MASTER_CLOCK / 5 * 4) : PSX_MASTER_CLOCK);
}

static TickCount ticks_for_toc_read(void)
{
   return HAS_MEDIA() ? (TickCount)((uint32_t)g_system.ticks_per_second / 2u) : 0;
}

/* The disc turns under the drive while it holds its position: what it is
 * over now. update_logical reads the header of that sector too. */
static void update_physical_position(bool update_logical)
{
   const uint32_t ticks = timing_events_global_tick_counter();
   uint32_t ticks_per_read, elapsed, sectors;

   if (IS_SEEKING() || IS_READING_OR_PLAYING() || !IS_MOTOR_ON())
   {
      /* Before the first sector of a seek and read (none of the bits set) this
       * is the position asked for, not the one before it. Mad Panic Coaster
       * seeks and plays over and over if GetlocP answers with that. */
      if ((s_stat & (STAT_READING | STAT_PLAYING_CDDA | STAT_MOTOR_ON)) == STAT_MOTOR_ON &&
            s_current_lba != s_physical_lba)
         set_hold_position(s_current_lba, true);

      /* Otherwise reading updates it. */
      return;
   }

   ticks_per_read = (uint32_t)ticks_for_read();
   elapsed        = ticks - s_physical_lba_update_tick + s_physical_lba_update_carry;
   sectors        = elapsed / ticks_per_read;
   if (sectors > 0)
   {
      cd_lba_t hold_position, sectors_per_track, base, lba;

      /* On the console it stays much closer to the target of a logical seek. */
      if (s_last_sector_header_valid)
      {
         hold_position     = s_current_lba + 2;
         sectors_per_track = 4;
      }
      else
      {
         hold_position     = s_current_lba;
         sectors_per_track = (cd_lba_t)(7.0f +
               2.811844405f * (float)log((double)((float)(s_current_lba / 4500u) + 1u)));
      }

      base = (hold_position >= (sectors_per_track - 1)) ? (hold_position - (sectors_per_track - 1)) : hold_position;
      if (s_physical_lba < base)
         s_physical_lba = base;

      lba = base + ((s_physical_lba - base) + sectors) % sectors_per_track;
      if (s_physical_lba != lba)
      {
         cd_subchannel_q_t subq;
         uint8_t raw_sector[CD_RAW_SECTOR_SIZE];

         s_physical_lba = lba;
         if (cdrom_reader_read_uncached(lba, &subq, update_logical ? raw_sector : NULL))
         {
            if (CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq))
               s_last_subq = subq;
            if (update_logical)
               process_data_sector_header(raw_sector);
         }

         s_physical_lba_update_tick  = ticks;
         s_physical_lba_update_carry = elapsed % ticks_per_read;
      }
   }
}

static TickCount ticks_for_seek(cd_lba_t new_lba, bool ignore_speed_change)
{
   const uint32_t speedup = g_settings.cdrom_seek_speedup;
   uint32_t ticks         = MIN_SEEK_TICKS;
   cd_lba_t current_lba, distance;

   if (speedup == 0)
      return MIN_SEEK_TICKS;

   if (IS_SEEKING())
      ticks += timing_event_ticks_until_next_execution(&s_drive_event);
   else
      update_physical_position(false);

   if (IS_MOTOR_ON())
      current_lba = IS_SEEKING() ? s_seek_end_lba : s_physical_lba;
   else
   {
      current_lba = 0;
      ticks      += (s_drive_state == DRIVE_SPINNING_UP) ?
         timing_event_ticks_until_next_execution(&s_drive_event) : ticks_for_spin_up();
      if (s_drive_state == DRIVE_SHELL_OPENING || s_drive_state == DRIVE_SPINNING_UP)
         clear_drive_state();
   }
   distance = (new_lba > current_lba) ? (new_lba - current_lba) : (current_lba - new_lba);

   if (distance < 32)
   {
      /* Landing on the very sector is already too late for it. */
      const uint32_t ticks_per_sector = IS_DOUBLE_SPEED() ? (PSX_MASTER_CLOCK / 150) : (PSX_MASTER_CLOCK / 75);
      ticks += ticks_per_sector * ((distance == 0) ? 4u : MIN(distance, 5u));
   }
   else
   {
      /* Not very accurate, but roughly what tests on the console show. */
      const float disc_distance = 0.2323384936f * (float)log((double)((new_lba / 4500) + 1u));
      float seconds;

      if (distance <= CD_FRAMES_PER_SECOND)
         seconds = 0.03f + (((float)distance / (float)CD_FRAMES_PER_SECOND) * 0.03f) + (disc_distance * 0.03f);
      else if (distance <= CD_FRAMES_PER_MINUTE)
         seconds = 0.15f + (((float)distance / (float)CD_FRAMES_PER_MINUTE) * 0.03f) + (disc_distance * 0.05f);
      else
         seconds = 0.2f + (((float)distance / (float)(72 * CD_FRAMES_PER_MINUTE)) * 0.4f);

      ticks += (uint32_t)(seconds * (float)PSX_MASTER_CLOCK);
   }

   /* The table of contents or the new speed comes first. */
   if (s_drive_state == DRIVE_CHANGING_SPEED_OR_TOC_READ && !ignore_speed_change)
      ticks += timing_event_ticks_until_next_execution(&s_drive_event);

   if (speedup > 1)
   {
      ticks /= speedup;
      ticks  = MIN(ticks, (uint32_t)MIN_SEEK_TICKS);
   }

   return system_scale_ticks_to_overclock((TickCount)ticks);
}

/*
 * The motor, seeking and starting to read
 */

static void start_motor(void)
{
   if (s_drive_state == DRIVE_SPINNING_UP)
      return;

   s_drive_state = DRIVE_SPINNING_UP;
   timing_event_schedule(&s_drive_event, ticks_for_spin_up());
}

static void stop_motor(void)
{
   s_stat &= (uint8_t)~(STAT_ACTIVE | STAT_MOTOR_ON);
   clear_drive_state();
   set_hold_position(0, false);
   s_last_sector_header_valid = false;
}

static void queue_sector(cd_lba_t lba)
{
   s_requested_lba = lba;
   cdrom_reader_queue_sector(lba);
}

static void begin_seeking(bool logical, bool read_after_seek, bool play_after_seek)
{
   const cd_lba_t lba = CD_POSITION_TO_LBA(s_setloc_position);
   TickCount ticks;

   s_read_after_seek = read_after_seek;
   s_play_after_seek = play_after_seek;
   s_setloc_pending  = false;

   ticks  = ticks_for_seek(lba, play_after_seek);
   s_stat = (uint8_t)((s_stat & ~(STAT_READING | STAT_PLAYING_CDDA)) | STAT_MOTOR_ON | STAT_SEEKING);
   s_last_sector_header_valid = false;
   reset_audio_decoder();

   s_drive_state = logical ? DRIVE_SEEKING_LOGICAL : DRIVE_SEEKING_PHYSICAL;
   timing_event_set_interval_and_schedule(&s_drive_event, ticks);

   s_seek_start_lba = s_current_lba;
   s_seek_end_lba   = lba;
   queue_sector(lba);
}

/* Sectors come from the current position on. */
static void start_sectors(uint8_t drive_state, TickCount seek_ticks, TickCount ticks_late)
{
   const TickCount ticks = ticks_for_read();

   reset_audio_decoder();

   s_drive_state          = drive_state;
   s_drive_event.interval = ticks;
   timing_event_schedule(&s_drive_event, ticks + seek_ticks - ticks_late);
   s_read_sector_buffer   = 0;
   s_write_sector_buffer  = 0;
   queue_sector(s_current_lba);
}

static void begin_reading(TickCount ticks_late, bool after_seek)
{
   clear_sector_buffers();

   if (!after_seek && s_setloc_pending)
   {
      begin_seeking(true, true, false);
      return;
   }

   /* During a seek, read from where that goes and not from here: Disney's
    * The Lion King - Simba's Mighty Adventure crashes otherwise. */
   if (IS_SEEKING())
   {
      /* Implicit ones do not go on to read. */
      if (s_drive_state == DRIVE_SEEKING_IMPLICIT)
         s_drive_state = DRIVE_SEEKING_LOGICAL;

      s_read_after_seek = true;
      s_play_after_seek = false;
      return;
   }

   start_sectors(DRIVE_READING, after_seek ? 0 : ticks_for_seek(s_current_lba, false), ticks_late);
}

/* From where the drive is if track is 0. */
static void begin_playing(uint8_t track, TickCount ticks_late, bool after_seek)
{
   TickCount seek_ticks;

   s_last_cdda_report_frame_nibble = 0xFF;
   s_play_track_number_bcd         = track;
   s_fast_forward_rate             = 0;

   if (track != 0)
   {
      const cd_image_t *media = cdrom_reader_media();

      if (track > media->num_tracks)
      {
         /* Restart the track the drive is at. The image's own position is ahead of
          * it, maybe in the lead-out, and belongs to the thread that reads. */
         track = (uint8_t)media->num_tracks;
         while (track > 1 && CD_IMAGE_TRACK(media, track)->start_lba > s_current_lba)
            track--;
      }

      s_setloc_position = cd_position_from_lba(CD_IMAGE_TRACK(media, track)->start_lba);
      s_setloc_pending  = true;
   }

   if (s_setloc_pending)
   {
      begin_seeking(false, false, true);
      return;
   }

   seek_ticks = after_seek ? 0 : ticks_for_seek(s_current_lba, true);
   clear_sector_buffers();
   start_sectors(DRIVE_PLAYING, seek_ticks, ticks_late);
}

static void update_position_while_seeking(void)
{
   /* A speed change during the seek leaves more ticks than its interval has. */
   const TickCount interval = MAX(s_drive_event.interval, 1);
   TickCount remaining      = timing_event_ticks_until_next_execution(&s_drive_event);
   float completed;
   cd_lba_t sectors;

   remaining = MAX(remaining, 0);
   remaining = MIN(remaining, interval);
   completed = 1.0f - ((float)remaining / (float)interval);

   if (s_seek_end_lba > s_seek_start_lba)
   {
      sectors       = (cd_lba_t)((float)(s_seek_end_lba - s_seek_start_lba) * completed);
      s_current_lba = s_seek_start_lba + MAX(sectors, 1u);
   }
   else if (s_seek_end_lba < s_seek_start_lba)
   {
      sectors       = (cd_lba_t)((float)(s_seek_start_lba - s_seek_end_lba) * completed);
      s_current_lba = s_seek_start_lba - MAX(sectors, 1u);
   }
   else
      return;

   /* The sector at the end of the seek stays queued. */
   read_subq(s_current_lba);
   set_physical_position(s_current_lba);
}

/* Ends a seek; false if the sector is not there or not of the right kind. */
static bool complete_seek(void)
{
   const bool logical = (s_drive_state == DRIVE_SEEKING_LOGICAL);
   bool okay;

   clear_drive_state();

   okay = cdrom_reader_wait();
   if (okay)
   {
      const cdrom_sector_t *sector  = cdrom_reader_sector();
      const cd_subchannel_q_t *subq = &sector->subq;

      if (CD_SUBCHANNEL_Q_IS_CRC_VALID(subq))
      {
         const cd_position_t position = cd_position_from_lba(sector->lba);
         const uint8_t minute = CD_BINARY_TO_BCD(position.minute);
         const uint8_t second = CD_BINARY_TO_BCD(position.second);
         const uint8_t frame  = CD_BINARY_TO_BCD(position.frame);

         s_last_subq = *subq;
         okay = (subq->absolute_minute_bcd == minute && subq->absolute_second_bcd == second &&
                 subq->absolute_frame_bcd == frame);
         if (okay && logical)
         {
            if (subq->control_bits & CD_Q_CONTROL_DATA)
            {
               process_data_sector_header(sector->data);
               okay = (s_last_sector_header.minute == minute && s_last_sector_header.second == second &&
                       s_last_sector_header.frame == frame);
            }
            /* A read may only start at an audio sector in CD-DA mode, which
             * Vib-Ribbon counts on. Just seeking to one works, which Wizard's
             * Harmony does. */
            else if (s_read_after_seek)
               okay = (s_mode & MODE_CDDA) != 0;
         }

         if (subq->track_number_bcd == CD_LEAD_OUT_TRACK_NUMBER)
            okay = false;
      }

      s_current_lba = sector->lba;
   }

   set_physical_position(s_current_lba);
   return okay;
}

/* The drive starts over, for the Reset command. */
static void soft_reset(TickCount ticks_late)
{
   const bool was_double_speed = IS_DOUBLE_SPEED();
   unsigned i;

   clear_second_response();
   clear_drive_state();
   s_stat = 0;
   if (CAN_READ_MEDIA())
      s_stat |= STAT_MOTOR_ON;
   if (s_shell_open)
      s_stat |= STAT_SHELL_OPEN;
   s_mode                    = MODE_READ_RAW_SECTOR;
   s_pending_async_interrupt = 0;
   memset(&s_setloc_position, 0, sizeof(s_setloc_position));
   s_setloc_pending  = false;
   s_read_after_seek = false;
   s_play_after_seek = false;
   s_muted           = false;
   s_adpcm_muted     = false;
   s_last_cdda_report_frame_nibble = 0xFF;

   reset_audio_decoder();

   FIFO_CLEAR(s_param_fifo);
   FIFO_CLEAR(s_async_response_fifo);
   s_data_size = 0;

   s_read_sector_buffer  = 0;
   s_write_sector_buffer = 0;
   for (i = 0; i < NUM_SECTOR_BUFFERS; i++)
      memset(&s_sector_buffers[i], 0, sizeof(s_sector_buffers[i]));

   update_status_register();

   if (HAS_MEDIA())
   {
      TickCount ticks = ticks_for_toc_read() - ticks_late;

      if (was_double_speed)
         ticks += ticks_for_speed_change();

      if (s_current_lba != 0)
      {
         ticks        += ticks_for_seek(0, false);
         s_drive_state = DRIVE_SEEKING_IMPLICIT;
         timing_event_set_interval_and_schedule(&s_drive_event, ticks);
         queue_sector(0);
         s_seek_start_lba = s_current_lba;
         s_seek_end_lba   = 0;
      }
      else
      {
         s_drive_state = DRIVE_CHANGING_SPEED_OR_TOC_READ;
         timing_event_schedule(&s_drive_event, ticks);
      }
   }
}

/*
 * Set-up, save states and the disc
 */

void cdrom_initialize(void)
{
   const uint32_t readahead_sectors = g_settings.cdrom_readahead_sectors;

   timing_event_init(&s_command_event, "CDROM Command Event", 1, 1, execute_command, NULL, false);
   timing_event_init(&s_second_response_event, "CDROM Command Second Response Event", 1, 1,
         execute_second_response, NULL, false);
   timing_event_init(&s_drive_event, "CDROM Drive Event", 1, 1, execute_drive, NULL, false);

   if (readahead_sectors > 0)
      cdrom_reader_start_thread(readahead_sectors);

   cdrom_reset();
}

void cdrom_shutdown(void)
{
   s_shell_open = false;
   timing_event_shutdown(&s_command_event);
   timing_event_shutdown(&s_second_response_event);
   timing_event_shutdown(&s_drive_event);
   cdrom_reader_stop_thread();
   cd_image_destroy(cdrom_reader_swap_media(NULL));
}

void cdrom_reset(void)
{
   unsigned i;

   clear_command();
   clear_second_response();
   clear_drive_state();
   s_status = 0;
   s_stat   = 0;
   if (CAN_READ_MEDIA())
      s_stat |= STAT_MOTOR_ON;
   if (s_shell_open)
      s_stat |= STAT_SHELL_OPEN;
   s_mode                      = MODE_READ_RAW_SECTOR;
   s_interrupt_enable_register = INTERRUPT_REGISTER_MASK;
   s_interrupt_flag_register   = 0;
   s_pending_async_interrupt   = 0;
   memset(&s_setloc_position, 0, sizeof(s_setloc_position));
   s_seek_start_lba            = 0;
   s_seek_end_lba              = 0;
   s_setloc_pending            = false;
   s_read_after_seek           = false;
   s_play_after_seek           = false;
   s_muted                     = false;
   s_adpcm_muted               = false;
   s_xa_filter_file_number     = 0;
   s_xa_filter_channel_number  = 0;
   memset(&s_last_sector_header, 0, sizeof(s_last_sector_header));
   memset(&s_last_sector_subheader, 0, sizeof(s_last_sector_subheader));
   s_last_sector_header_valid  = false;
   memset(&s_last_subq, 0, sizeof(s_last_subq));
   s_last_cdda_report_frame_nibble = 0xFF;

   s_next_volume_matrix[0][0] = 0x80;
   s_next_volume_matrix[0][1] = 0x00;
   s_next_volume_matrix[1][0] = 0x00;
   s_next_volume_matrix[1][1] = 0x80;
   memcpy(s_volume_matrix, s_next_volume_matrix, sizeof(s_volume_matrix));
   reset_audio_decoder();

   FIFO_CLEAR(s_param_fifo);
   FIFO_CLEAR(s_response_fifo);
   FIFO_CLEAR(s_async_response_fifo);
   s_data_size = 0;

   s_read_sector_buffer  = 0;
   s_write_sector_buffer = 0;
   for (i = 0; i < NUM_SECTOR_BUFFERS; i++)
      memset(&s_sector_buffers[i], 0, sizeof(s_sector_buffers[i]));

   update_status_register();

   set_hold_position(0, true);
}

bool cdrom_do_state(state_wrapper_t *sw)
{
   unsigned i;
   bool double_speed;

   STATE_DO(sw, s_command);
   STATE_DO_EX(sw, s_second_response, 53, COMMAND_NONE);
   STATE_DO(sw, s_drive_state);
   STATE_DO(sw, s_status);
   STATE_DO(sw, s_stat);
   /* The disc is already back; in older states a drive without one is open. */
   STATE_DO_BOOL_EX(sw, s_shell_open, 56, !HAS_MEDIA());
   STATE_DO(sw, s_mode);

   double_speed = IS_DOUBLE_SPEED();
   state_do_bool(sw, &double_speed);

   STATE_DO(sw, s_interrupt_enable_register);
   STATE_DO(sw, s_interrupt_flag_register);
   STATE_DO(sw, s_pending_async_interrupt);
   STATE_DO(sw, s_setloc_position);
   STATE_DO(sw, s_current_lba);
   STATE_DO(sw, s_seek_start_lba);
   STATE_DO(sw, s_seek_end_lba);
   STATE_DO_EX(sw, s_physical_lba, 49, s_current_lba);
   STATE_DO_EX(sw, s_physical_lba_update_tick, 49, 0);
   STATE_DO_EX(sw, s_physical_lba_update_carry, 54, 0);
   state_do_bool(sw, &s_setloc_pending);
   state_do_bool(sw, &s_read_after_seek);
   state_do_bool(sw, &s_play_after_seek);
   state_do_bool(sw, &s_muted);
   state_do_bool(sw, &s_adpcm_muted);
   STATE_DO(sw, s_xa_filter_file_number);
   STATE_DO(sw, s_xa_filter_channel_number);
   STATE_DO(sw, s_xa_current_file_number);
   STATE_DO(sw, s_xa_current_channel_number);
   STATE_DO(sw, s_xa_current_set);
   STATE_DO(sw, s_last_sector_header);
   STATE_DO(sw, s_last_sector_subheader);
   state_do_bool(sw, &s_last_sector_header_valid);
   STATE_DO(sw, s_last_subq);
   STATE_DO(sw, s_last_cdda_report_frame_nibble);
   STATE_DO(sw, s_play_track_number_bcd);
   STATE_DO(sw, s_async_command_parameter);
   STATE_DO_EX(sw, s_fast_forward_rate, 49, 0);

   STATE_DO(sw, s_volume_matrix);
   STATE_DO(sw, s_next_volume_matrix);
   STATE_DO(sw, s_xa_last_samples);
   STATE_DO(sw, s_xa_ring);
   STATE_DO(sw, s_xa_ring_position);
   STATE_DO(sw, s_xa_sixstep);
   FIFO_DO_STATE(sw, s_param_fifo);
   FIFO_DO_STATE(sw, s_response_fifo);
   FIFO_DO_STATE(sw, s_async_response_fifo);

   STATE_DO(sw, s_data_size);
   if (sw->reading)
   {
      if (s_data_size > sizeof(s_data_copy))
      {
         s_data_size = 0;
         sw->error   = true;
      }
      state_do_bytes(sw, s_data_copy, s_data_size);
      s_data = s_data_copy;
   }
   else
      state_do_bytes(sw, (void*)s_data, s_data_size);

   STATE_DO(sw, s_read_sector_buffer);
   STATE_DO(sw, s_write_sector_buffer);
   for (i = 0; i < NUM_SECTOR_BUFFERS; i++)
   {
      STATE_DO(sw, s_sector_buffers[i].data);
      STATE_DO(sw, s_sector_buffers[i].size);
   }

   FIFO_DO_STATE(sw, s_audio_fifo);
   STATE_DO(sw, s_requested_lba);

   if (sw->reading)
   {
      if (     s_xa_ring_position >= XA_RING_SIZE
            || s_read_sector_buffer >= NUM_SECTOR_BUFFERS
            || s_write_sector_buffer >= NUM_SECTOR_BUFFERS)
         return false;
      for (i = 0; i < NUM_SECTOR_BUFFERS; i++)
      {
         if (s_sector_buffers[i].size > RAW_SECTOR_OUTPUT_SIZE)
            return false;
      }

      if (HAS_MEDIA())
         cdrom_reader_queue_sector(s_requested_lba);
      else if (IS_SEEKING() || IS_READING_OR_PLAYING())
         return false; /* There is nothing to read. */
      update_command_event();

      /* Their times are loaded later. */
      timing_event_set_state(&s_drive_event, s_drive_state != DRIVE_IDLE);
      timing_event_set_state(&s_second_response_event, s_second_response != COMMAND_NONE);
   }

   return !sw->error;
}

void cdrom_cpu_clock_changed(void)
{
   if (IS_READING_OR_PLAYING())
      s_drive_event.interval = ticks_for_read();
}

void cdrom_set_readahead_sectors(uint32_t readahead_sectors)
{
   if (readahead_sectors == cdrom_reader_readahead_count())
      return;

   if (readahead_sectors > 0)
      cdrom_reader_start_thread(readahead_sectors);
   else
      cdrom_reader_stop_thread();

   if (HAS_MEDIA())
      cdrom_reader_queue_sector(s_requested_lba);
}

const cd_image_t *cdrom_media(void)
{
   return cdrom_reader_media();
}

void cdrom_insert_media(cd_image_t *media)
{
   if (CAN_READ_MEDIA())
      cd_image_destroy(cdrom_remove_media(true));
   s_shell_open  = false;
   s_disc_region = system_disc_region_for_image(media);

   /* The motor starts by itself. */
   if (s_drive_state != DRIVE_SHELL_OPENING)
      start_motor();

   cd_image_destroy(cdrom_reader_swap_media(media));
   set_hold_position(0, true);
}

cd_image_t *cdrom_remove_media(bool for_disc_swap)
{
   cd_image_t *media;
   TickCount stop_ticks;

   if (!HAS_MEDIA() && s_shell_open)
      return NULL;
   s_shell_open = true;

   stop_ticks = ticks_for_stop(true);
   media      = cdrom_reader_swap_media(NULL);

   s_last_sector_header_valid = false;
   s_stat        = (uint8_t)((s_stat & ~(STAT_ACTIVE | STAT_MOTOR_ON)) | STAT_SHELL_OPEN);
   s_disc_region = DISC_REGION_OTHER;

   /* Whatever the drive was doing ends here. */
   clear_drive_state();
   clear_second_response();
   clear_command();

   /* Opening the shell raises an interrupt, command or not. */
   if (HAS_PENDING_ASYNC_INTERRUPT())
      clear_async_interrupt();
   send_async_error(STAT_ERROR, 0x08);

   if (for_disc_swap)
   {
      /* Some games, Metal Gear Solid for one, do not take it well if the next
       * disc is there at once: give them two seconds more. */
      s_drive_state = DRIVE_SHELL_OPENING;
      timing_event_set_interval_and_schedule(&s_drive_event,
            stop_ticks + system_scale_ticks_to_overclock(PSX_MASTER_CLOCK * 2));
   }

   return media;
}

void cdrom_set_shell_open(bool open)
{
   s_shell_open = open;
}

bool cdrom_is_shell_open(void)
{
   return s_shell_open;
}

static bool is_media_ps1_disc(void)
{
   /* Those start with a data track. */
   const cd_image_t *media = cdrom_reader_media();
   return media && CD_IMAGE_TRACK(media, 1)->mode != CD_TRACK_AUDIO;
}

static bool does_media_region_match_console(void)
{
   return !g_settings.cdrom_region_check ||
      g_system.region == system_console_region_for_disc_region(s_disc_region);
}

/*
 * Registers
 */

static void load_data_fifo(void)
{
   sector_buffer_t *sector;

   if (s_data_size > 0)
      return;

   /* One that was already taken comes again, whole. */
   sector       = &s_sector_buffers[s_read_sector_buffer];
   s_data       = sector->data;
   s_data_size  = (sector->size > 0) ? sector->size : RAW_SECTOR_OUTPUT_SIZE;
   sector->size = 0;

   /* There is another one. */
   if (s_sector_buffers[s_write_sector_buffer].size > 0)
      send_async_stat(INT_DATA_READY);
}

static void begin_command(uint16_t command)
{
   /* The controller is slower to answer with a disc to look after. */
   TickCount ack_delay = CAN_READ_MEDIA() ? 25000 : 15000;

   if (command == COMMAND_INIT)
      ack_delay = 120000;

   if (HAS_PENDING_COMMAND())
   {
      /* Which of two commands wins is not simple: Getstat and then GetlocP
       * answers GetlocP, and the other way round Getstat. Setloc and then ReadN
       * fails for the number of parameters, which Voice Idol Collection - Pool
       * Bar Story counts on: it loads for longer and its sound slows down
       * otherwise. So if the old one needs more parameters than the new one,
       * empty the FIFO and let it fail; else the new one takes its place. */
      if (EXPECTED_PARAMETERS(s_command) > EXPECTED_PARAMETERS(command))
      {
         FIFO_CLEAR(s_param_fifo);
         return;
      }

      /* The time that already went by counts. */
      if (s_command_event.active)
      {
         ack_delay -= s_command_event.interval - timing_event_ticks_until_next_execution(&s_command_event);
         ack_delay  = MAX(ack_delay, 1);
         timing_event_deactivate(&s_command_event);
      }
   }

   if (s_second_response != COMMAND_NONE)
      clear_second_response();

   s_command = command;
   timing_event_set_interval_and_schedule(&s_command_event, ack_delay);
   update_command_event();
   update_status_register();
}

static void apply_volume_register(uint8_t value)
{
   const bool adpcm_muted  = (value & 0x01) != 0;
   const bool apply_matrix = (value & 0x20) != 0;

   if (adpcm_muted != s_adpcm_muted ||
         (apply_matrix && memcmp(s_volume_matrix, s_next_volume_matrix, sizeof(s_volume_matrix)) != 0))
   {
      /* What came before this has the old volume. */
      if (s_drive_event.active && timing_event_ticks_until_next_execution(&s_drive_event) <= 0)
         timing_event_invoke_early(&s_drive_event, false);
      spu_generate_pending_samples();
   }

   s_adpcm_muted = adpcm_muted;
   if (apply_matrix)
      memcpy(s_volume_matrix, s_next_volume_matrix, sizeof(s_volume_matrix));
}

uint8_t cdrom_read_register(uint32_t offset)
{
   uint8_t value;

   switch (offset)
   {
      case 0:
         return s_status;

      case 1:
         if (FIFO_IS_EMPTY(s_response_fifo))
            return 0;
         value = FIFO_POP(s_response_fifo);
         update_status_register();
         return value;

      case 2:
         if (s_data_size == 0)
            return 0;
         value = *s_data++;
         s_data_size--;
         update_status_register();
         return value;

      case 3:
         if (s_status & 1)
            return s_interrupt_flag_register | (uint8_t)~INTERRUPT_REGISTER_MASK;
         return s_interrupt_enable_register | (uint8_t)~INTERRUPT_REGISTER_MASK;

      default:
         return 0;
   }
}

void cdrom_write_register(uint32_t offset, uint8_t value)
{
   if (offset == 0)
   {
      s_status = (uint8_t)((s_status & ~STATUS_INDEX) | (value & STATUS_INDEX));
      return;
   }

   switch ((s_status & STATUS_INDEX) * 3u + (offset - 1))
   {
      case 0:
         begin_command(value);
         break;

      case 1:
         if (FIFO_IS_FULL(s_param_fifo))
            FIFO_REMOVE(s_param_fifo, 1);
         FIFO_PUSH(s_param_fifo, value);
         update_status_register();
         break;

      case 2:
         if (value & REQUEST_BFRD)
            load_data_fifo();
         else
            s_data_size = 0;
         update_status_register();
         break;

      case 4:
         s_interrupt_enable_register = value & INTERRUPT_REGISTER_MASK;
         update_interrupt_request();
         break;

      case 5:
         s_interrupt_flag_register &= (uint8_t)~(value & INTERRUPT_REGISTER_MASK);
         if (!HAS_PENDING_INTERRUPT())
         {
            if (HAS_PENDING_ASYNC_INTERRUPT())
               deliver_async_interrupt();
            else
               update_command_event();
         }

         /* This bit is for the parameters. */
         if (value & 0x40)
         {
            FIFO_CLEAR(s_param_fifo);
            update_status_register();
         }
         break;

      case 7:
         s_next_volume_matrix[0][0] = value;
         break;

      case 8:
         s_next_volume_matrix[0][1] = value;
         break;

      case 9:
         s_next_volume_matrix[1][1] = value;
         break;

      case 10:
         s_next_volume_matrix[1][0] = value;
         break;

      case 11:
         apply_volume_register(value);
         break;

      default:
         break;
   }
}

void cdrom_dma_read(uint32_t *words, uint32_t word_count)
{
   const uint32_t bytes = word_count * sizeof(uint32_t);
   const uint32_t count = MIN(bytes, s_data_size);

   /* Past the end of the sector there are zeros. */
   memcpy(words, s_data, count);
   if (count < bytes)
      memset((uint8_t*)words + count, 0, bytes - count);
   s_data      += count;
   s_data_size -= count;
}

/*
 * Commands
 */

static void execute_test_command(uint8_t subcommand)
{
   static const uint8_t version[4] = {0x95, 0x05, 0x16, 0xC1};

   switch (subcommand)
   {
      case 0x04: /* Start counting SCEx strings. */
         s_stat |= STAT_MOTOR_ON;
         send_ack_and_stat();
         break;

      case 0x05: /* How many there were: reads of the TOC, strings. */
         PUSH_RESPONSE(s_response_fifo, s_stat);
         PUSH_RESPONSE(s_response_fifo, 0);
         PUSH_RESPONSE(s_response_fifo, 0);
         set_interrupt(INT_ACK);
         break;

      case 0x20: /* The date and version of the controller's BIOS. */
         FIFO_PUSH_RANGE(s_response_fifo, version, sizeof(version));
         set_interrupt(INT_ACK);
         break;

      case 0x22:
      {
         const char *region;
         switch (g_system.region)
         {
            case CONSOLE_REGION_NTSC_J:
               region = "for Japan";
               break;
            case CONSOLE_REGION_PAL:
               region = "for Europe";
               break;
            default:
               region = "for U/C";
               break;
         }
         FIFO_PUSH_RANGE(s_response_fifo, region, (uint32_t)strlen(region));
         set_interrupt(INT_ACK);
         break;
      }

      default:
         send_error(ERROR_REASON_INVALID_COMMAND);
         break;
   }
}

static void command_setmode(uint8_t mode)
{
   const bool speed_change = ((mode ^ s_mode) & MODE_DOUBLE_SPEED) != 0;
   TickCount ticks;

   s_mode = mode;
   send_ack_and_stat();
   end_command();

   if (!speed_change)
      return;

   switch (s_drive_state)
   {
      case DRIVE_CHANGING_SPEED_OR_TOC_READ:
         /* Not a quarter done yet: call it off. */
         if (timing_event_ticks_until_next_execution(&s_drive_event) >= (ticks_for_speed_change() / 4))
            clear_drive_state();
         break;

      case DRIVE_SEEKING_IMPLICIT:
      case DRIVE_SHELL_OPENING:
         break;

      case DRIVE_IDLE:
         ticks         = ticks_for_speed_change();
         s_drive_state = DRIVE_CHANGING_SPEED_OR_TOC_READ;
         timing_event_schedule(&s_drive_event, ticks);
         break;

      default:
         /* What it is doing takes longer. */
         timing_event_delay(&s_drive_event, ticks_for_speed_change());
         break;
   }
}

static void command_setloc(uint8_t mm, uint8_t ss, uint8_t ff)
{
   if ((mm & 0x0F) > 0x09 || mm > 0x99 || (ss & 0x0F) > 0x09 || ss >= 0x60 || (ff & 0x0F) > 0x09 || ff >= 0x75)
   {
      send_error(ERROR_REASON_INVALID_ARGUMENT);
      return;
   }

   send_ack_and_stat();
   s_setloc_position.minute = CD_BCD_TO_BINARY(mm);
   s_setloc_position.second = CD_BCD_TO_BINARY(ss);
   s_setloc_position.frame  = CD_BCD_TO_BINARY(ff);
   s_setloc_pending         = true;
}

/* Setloc was not used, or gave the sector that comes next anyway. */
static bool is_setloc_here(void)
{
   cd_lba_t next_lba = s_current_lba;

   if (!s_setloc_pending)
      return true;

   if (IS_READING_OR_PLAYING())
   {
      cdrom_reader_wait();
      next_lba = cdrom_reader_sector()->lba;
   }
   return CD_POSITION_TO_LBA(s_setloc_position) == next_lba;
}

static void command_read(void)
{
   if (!CAN_READ_MEDIA())
      send_error(ERROR_REASON_NOT_READY);
   else if ((!is_media_ps1_disc() || !does_media_region_match_console()) && !(s_mode & MODE_CDDA))
      send_error(ERROR_REASON_INVALID_COMMAND);
   else
   {
      send_ack_and_stat();

      if (is_setloc_here() && (s_drive_state == DRIVE_READING || (IS_SEEKING() && s_read_after_seek)))
         s_setloc_pending = false;
      else
      {
         if (IS_SEEKING())
            update_position_while_seeking();
         begin_reading(0, false);
      }
   }
}

static void command_play(uint8_t track)
{
   send_ack_and_stat();

   if (track == 0 && is_setloc_here() &&
         (s_drive_state == DRIVE_PLAYING || (IS_SEEKING() && s_play_after_seek)))
      s_fast_forward_rate = 0;
   else
   {
      if (IS_SEEKING())
         update_position_while_seeking();
      begin_playing(track, 0, false);
   }
}

static void command_fast_forward(int step)
{
   int rate = s_fast_forward_rate;

   if (s_drive_state != DRIVE_PLAYING || !CAN_READ_MEDIA())
   {
      send_error(ERROR_REASON_NOT_READY);
      return;
   }

   send_ack_and_stat();

   /* The other direction starts from normal speed. */
   if ((step > 0 && rate < 0) || (step < 0 && rate > 0))
      rate = 0;
   rate               += step;
   rate                = MIN(rate, MAX_FAST_FORWARD_RATE);
   s_fast_forward_rate = (int8_t)MAX(rate, -MAX_FAST_FORWARD_RATE);
}

static void command_pause(void)
{
   const TickCount ticks = IS_READING_OR_PLAYING() ? (IS_DOUBLE_SPEED() ? 2000000 : 1000000) : 7000;

   send_ack_and_stat();

   if (s_drive_state == DRIVE_SEEKING_LOGICAL || s_drive_state == DRIVE_SEEKING_PHYSICAL)
   {
      /* The console answers this with an error, maybe not at every stage of a
       * seek. */
      s_read_after_seek = false;
      s_play_after_seek = false;
      complete_seek();
   }
   else
   {
      clear_drive_state();
      CLEAR_ACTIVE_BITS();
   }

   /* The sound of Dino Crisis's control room scene repeats without this. */
   reset_audio_decoder();

   queue_second_response(COMMAND_PAUSE, ticks);
}

static void command_getloc_p(void)
{
   if (IS_SEEKING())
      update_position_while_seeking();
   else
      update_physical_position(false);

   PUSH_RESPONSE(s_response_fifo, s_last_subq.track_number_bcd);
   PUSH_RESPONSE(s_response_fifo, s_last_subq.index_number_bcd);
   PUSH_RESPONSE(s_response_fifo, s_last_subq.relative_minute_bcd);
   PUSH_RESPONSE(s_response_fifo, s_last_subq.relative_second_bcd);
   PUSH_RESPONSE(s_response_fifo, s_last_subq.relative_frame_bcd);
   PUSH_RESPONSE(s_response_fifo, s_last_subq.absolute_minute_bcd);
   PUSH_RESPONSE(s_response_fifo, s_last_subq.absolute_second_bcd);
   PUSH_RESPONSE(s_response_fifo, s_last_subq.absolute_frame_bcd);
   set_interrupt(INT_ACK);
}

/* Where a track starts, or the disc ends for track 0. */
static void command_get_td(uint8_t track)
{
   const cd_image_t *media = cdrom_reader_media();
   cd_position_t position;

   if (track > media->num_tracks)
   {
      send_error(ERROR_REASON_INVALID_ARGUMENT);
      return;
   }

   position = cd_position_from_lba((track == 0) ? media->lba_count : CD_IMAGE_TRACK(media, track)->start_lba);
   PUSH_RESPONSE(s_response_fifo, s_stat);
   PUSH_RESPONSE(s_response_fifo, CD_BINARY_TO_BCD(position.minute));
   PUSH_RESPONSE(s_response_fifo, CD_BINARY_TO_BCD(position.second));
   set_interrupt(INT_ACK);
}

/* The commands that fail if there is no disc to read. */
#define NEEDS_MEDIA(command) \
   ((command) == COMMAND_PLAY || (command) == COMMAND_GETLOC_P || (command) == COMMAND_SET_SESSION || \
    (command) == COMMAND_GET_TN || (command) == COMMAND_GET_TD || (command) == COMMAND_SEEK_L || \
    (command) == COMMAND_SEEK_P || (command) == COMMAND_GET_ID || (command) == COMMAND_READ_TOC)

static void execute_command(void *param, TickCount ticks, TickCount ticks_late)
{
   const uint16_t command = s_command;

   if (FIFO_SIZE(s_param_fifo) < EXPECTED_PARAMETERS(command))
   {
      send_error(ERROR_REASON_INCORRECT_NUMBER_OF_PARAMETERS);
      end_command();
      return;
   }

   FIFO_CLEAR(s_response_fifo);

   if (NEEDS_MEDIA(command) && !CAN_READ_MEDIA())
   {
      send_error(ERROR_REASON_NOT_READY);
      end_command();
      return;
   }

   switch (command)
   {
      case COMMAND_GETSTAT:
         send_ack_and_stat();
         if (!s_shell_open && s_drive_state != DRIVE_SHELL_OPENING)
            s_stat &= (uint8_t)~STAT_SHELL_OPEN;
         break;

      case COMMAND_TEST:
         execute_test_command(FIFO_PEEK(s_param_fifo, 0));
         break;

      case COMMAND_GET_ID:
         send_ack_and_stat();
         queue_second_response(COMMAND_GET_ID, ticks_for_id_read());
         break;

      case COMMAND_READ_TOC:
         send_ack_and_stat();
         set_hold_position(0, true);
         queue_second_response(COMMAND_READ_TOC, ticks_for_toc_read());
         break;

      case COMMAND_SETFILTER:
         s_xa_filter_file_number    = FIFO_PEEK(s_param_fifo, 0);
         s_xa_filter_channel_number = FIFO_PEEK(s_param_fifo, 1);
         s_xa_current_set           = false;
         send_ack_and_stat();
         break;

      case COMMAND_SETMODE:
         command_setmode(FIFO_PEEK(s_param_fifo, 0));
         return; /* It ended the command itself. */

      case COMMAND_SETLOC:
         command_setloc(FIFO_PEEK(s_param_fifo, 0), FIFO_PEEK(s_param_fifo, 1), FIFO_PEEK(s_param_fifo, 2));
         break;

      case COMMAND_SEEK_L:
      case COMMAND_SEEK_P:
         if (IS_SEEKING())
            update_position_while_seeking();
         send_ack_and_stat();
         begin_seeking(command == COMMAND_SEEK_L, false, false);
         break;

      case COMMAND_SET_SESSION:
         if (IS_READING_OR_PLAYING())
            send_error(ERROR_REASON_NOT_READY);
         else if (FIFO_PEEK(s_param_fifo, 0) == 0)
            send_error(ERROR_REASON_INVALID_ARGUMENT);
         else
         {
            send_ack_and_stat();
            s_async_command_parameter = FIFO_PEEK(s_param_fifo, 0);
            s_drive_state             = DRIVE_CHANGING_SESSION;
            timing_event_schedule(&s_drive_event, ticks_for_toc_read());
         }
         break;

      case COMMAND_READ_N:
      case COMMAND_READ_S:
         command_read();
         break;

      case COMMAND_PLAY:
         command_play(FIFO_IS_EMPTY(s_param_fifo) ? 0 : CD_BCD_TO_BINARY(FIFO_PEEK(s_param_fifo, 0)));
         break;

      case COMMAND_FORWARD:
         command_fast_forward(FAST_FORWARD_RATE_STEP);
         break;

      case COMMAND_BACKWARD:
         command_fast_forward(-FAST_FORWARD_RATE_STEP);
         break;

      case COMMAND_PAUSE:
         command_pause();
         break;

      case COMMAND_STOP:
      {
         const TickCount stop_ticks = ticks_for_stop(IS_MOTOR_ON());
         send_ack_and_stat();
         stop_motor();
         queue_second_response(COMMAND_STOP, stop_ticks);
         break;
      }

      case COMMAND_RESET:
         send_ack_and_stat();
         if (s_second_response != COMMAND_RESET)
         {
            if (IS_SEEKING())
               update_position_while_seeking();
            soft_reset(ticks_late);
            queue_second_response(COMMAND_RESET, RESET_TICKS);
         }
         break;

      case COMMAND_MOTOR_ON:
         if (IS_MOTOR_ON())
            send_error(ERROR_REASON_INCORRECT_NUMBER_OF_PARAMETERS);
         else
         {
            send_ack_and_stat();
            if (s_second_response != COMMAND_MOTOR_ON)
            {
               if (CAN_READ_MEDIA())
                  start_motor();
               queue_second_response(COMMAND_MOTOR_ON, MOTOR_ON_RESPONSE_TICKS);
            }
         }
         break;

      case COMMAND_MUTE:
         s_muted = true;
         send_ack_and_stat();
         break;

      case COMMAND_DEMUTE:
         s_muted = false;
         send_ack_and_stat();
         break;

      case COMMAND_GETLOC_L:
         if (!s_last_sector_header_valid)
            send_error(ERROR_REASON_NOT_READY);
         else
         {
            update_physical_position(true);
            FIFO_PUSH_RANGE(s_response_fifo, &s_last_sector_header, sizeof(s_last_sector_header));
            FIFO_PUSH_RANGE(s_response_fifo, &s_last_sector_subheader, sizeof(s_last_sector_subheader));
            set_interrupt(INT_ACK);
         }
         break;

      case COMMAND_GETLOC_P:
         command_getloc_p();
         break;

      case COMMAND_GET_TN:
         PUSH_RESPONSE(s_response_fifo, s_stat);
         PUSH_RESPONSE(s_response_fifo, CD_BINARY_TO_BCD(CD_IMAGE_FIRST_TRACK_NUMBER(cdrom_reader_media())));
         PUSH_RESPONSE(s_response_fifo, CD_BINARY_TO_BCD(CD_IMAGE_LAST_TRACK_NUMBER(cdrom_reader_media())));
         set_interrupt(INT_ACK);
         break;

      case COMMAND_GET_TD:
         command_get_td(CD_BCD_TO_BINARY(FIFO_PEEK(s_param_fifo, 0)));
         break;

      case COMMAND_GETPARAM:
         PUSH_RESPONSE(s_response_fifo, s_stat);
         PUSH_RESPONSE(s_response_fifo, s_mode);
         PUSH_RESPONSE(s_response_fifo, 0);
         PUSH_RESPONSE(s_response_fifo, s_xa_filter_file_number);
         PUSH_RESPONSE(s_response_fifo, s_xa_filter_channel_number);
         set_interrupt(INT_ACK);
         break;

      case COMMAND_VIDEO_CD:
         /* This one leaves the parameters where they are, says nocash. */
         send_error(ERROR_REASON_INVALID_COMMAND);
         clear_command();
         update_status_register();
         return;

      default:
         send_error(ERROR_REASON_INVALID_COMMAND);
         break;
   }

   end_command();
}

/*
 * What comes after a command was acknowledged
 */

static void send_stat_second_response(void)
{
   if (!CAN_READ_MEDIA())
   {
      send_async_error(STAT_ERROR, 0x08);
      return;
   }

   FIFO_CLEAR(s_async_response_fifo);
   send_async_stat(INT_COMPLETE);
}

static void send_id(void)
{
   static const char region_strings[DISC_REGION_COUNT][4] = {
      {'S', 'C', 'E', 'I'}, {'S', 'C', 'E', 'A'}, {'S', 'C', 'E', 'E'}, {0, 0, 0, 0}
   };
   uint8_t flags = 0;
   uint8_t stat;

   CLEAR_ACTIVE_BITS();
   s_stat &= (uint8_t)~STAT_MOTOR_ON;

   if (!CAN_READ_MEDIA())
      flags = 0x40; /* no disc */
   else
   {
      s_stat |= STAT_MOTOR_ON;
      if (!is_media_ps1_disc())
         flags = 0x80 | 0x10; /* unlicensed, audio */
      else if (!does_media_region_match_console())
         flags = 0x80;
   }

   stat = s_stat;
   if (flags)
      stat |= STAT_ID_ERROR;

   FIFO_CLEAR(s_async_response_fifo);
   PUSH_RESPONSE(s_async_response_fifo, stat);
   PUSH_RESPONSE(s_async_response_fifo, flags);
   PUSH_RESPONSE(s_async_response_fifo, 0x20); /* the type of disc, from the TOC */
   PUSH_RESPONSE(s_async_response_fifo, 0x00);
   FIFO_PUSH_RANGE(s_async_response_fifo, region_strings[s_disc_region], 4);
   set_async_interrupt(flags ? INT_ERROR : INT_COMPLETE);
}

static void execute_second_response(void *param, TickCount ticks, TickCount ticks_late)
{
   switch (s_second_response)
   {
      case COMMAND_GET_ID:
         send_id();
         break;

      case COMMAND_READ_TOC:
      case COMMAND_PAUSE:
      case COMMAND_RESET:
      case COMMAND_MOTOR_ON:
      case COMMAND_STOP:
         send_stat_second_response();
         break;

      default:
         break;
   }

   clear_second_response();
}

/*
 * Sound
 */

void cdrom_get_audio_frame(int16_t *frame)
{
   uint32_t packed;
   int32_t left, right, left_out, right_out;

   if (FIFO_IS_EMPTY(s_audio_fifo))
   {
      frame[0] = frame[1] = 0;
      return;
   }

   packed    = FIFO_POP(s_audio_fifo);
   left      = (int16_t)(uint16_t)packed;
   right     = (int16_t)(uint16_t)(packed >> 16);
   left_out  = ((left * s_volume_matrix[0][0]) >> 7) + ((right * s_volume_matrix[1][0]) >> 7);
   right_out = ((left * s_volume_matrix[0][1]) >> 7) + ((right * s_volume_matrix[1][1]) >> 7);
   frame[0]  = CLAMP16(left_out);
   frame[1]  = CLAMP16(right_out);
}

/* samples starts at the oldest of the 29. */
static INLINE int16_t interpolate(const int16_t *samples, const int16_t *table)
{
   int32_t sum = 0;
   unsigned i;
   for (i = 0; i < XA_RING_SIZE; i++)
      sum += ((int32_t)samples[i] * table[i]) / 0x8000;
   return CLAMP16(sum);
}

/* The ring from the oldest of the last 29 samples on, in one piece. */
static INLINE void unroll_ring(int16_t *out, const int16_t *ring, uint32_t position)
{
   const uint32_t start = (position + 4) % XA_RING_SIZE;
   memcpy(out, ring + start, (XA_RING_SIZE - start) * sizeof(*out));
   memcpy(out + (XA_RING_SIZE - start), ring, start * sizeof(*out));
}

/* From 37.8 kHz to the 44.1 kHz of the SPU, or from 18.9 kHz with each frame
 * taken twice. */
static void resample_xa(const int16_t *in, uint32_t num_frames, bool stereo, unsigned repeat)
{
   uint32_t position = s_xa_ring_position;
   unsigned sixstep  = s_xa_sixstep;
   uint32_t frame;

   /* The disc and the SPU do not run in step: with more than this left it is
    * a little behind, and catches up in the next batch. */
   if (FIFO_SIZE(s_audio_fifo) > AUDIO_FIFO_LOW_WATERMARK)
      return;

   for (frame = 0; frame < num_frames; frame++)
   {
      const int16_t left  = *in++;
      const int16_t right = stereo ? *in++ : left;
      unsigned i;

      for (i = 0; i < repeat; i++)
      {
         s_xa_ring[0][position] = left;
         if (stereo)
            s_xa_ring[1][position] = right;
         position = (position + 1) % XA_RING_SIZE;
         sixstep  = (sixstep - 1) & 0xFF;

         if (sixstep == 0)
         {
            int16_t samples[2][XA_RING_SIZE];
            unsigned phase;

            sixstep = 6;
            unroll_ring(samples[0], s_xa_ring[0], position);
            if (stereo)
               unroll_ring(samples[1], s_xa_ring[1], position);
            for (phase = 0; phase < XA_NUM_PHASES; phase++)
            {
               const int16_t left_out  = interpolate(samples[0], s_zigzag_table[phase]);
               const int16_t right_out = stereo ? interpolate(samples[1], s_zigzag_table[phase]) : left_out;
               FIFO_PUSH(s_audio_fifo, AUDIO_FRAME(left_out, right_out));
            }
         }
      }
   }

   s_xa_ring_position = (uint8_t)position;
   s_xa_sixstep       = (uint8_t)sixstep;
}

static void process_xa_sector(const uint8_t *raw_sector)
{
   const xa_subheader_t *subheader = &s_last_sector_subheader;
   int16_t samples[XA_ADPCM_SAMPLES_PER_SECTOR_4BIT];
   uint32_t num_samples;
   bool stereo;

   if ((s_mode & MODE_XA_FILTER) && (subheader->file_number != s_xa_filter_file_number ||
            subheader->channel_number != s_xa_filter_channel_number))
      return;

   /* What the filter does not choose, the first sector does: the sound of Tomb
    * Raider III's menu needs it. */
   if (!s_xa_current_set)
   {
      /* Taxi 2 and Blues Blues have junk in channel 255, which would be taken for
       * the one to play. */
      if (subheader->channel_number == 255 &&
            (!(s_mode & MODE_XA_FILTER) || s_xa_filter_channel_number != 255))
         return;

      s_xa_current_file_number    = subheader->file_number;
      s_xa_current_channel_number = subheader->channel_number;
      s_xa_current_set            = true;
   }
   else if (subheader->file_number != s_xa_current_file_number ||
         subheader->channel_number != s_xa_current_channel_number)
      return;

   /* After the end of the file the next sector chooses again. */
   if (subheader->submode & XA_SUBMODE_EOF)
      reset_current_xa_file();

   cd_xa_decode_adpcm_sector(raw_sector, samples, s_xa_last_samples);

   if (s_muted || s_adpcm_muted || g_settings.cdrom_mute_cd_audio)
      return;

   spu_generate_pending_samples();

   stereo      = XA_CODING_IS_STEREO(subheader->codinginfo);
   num_samples = XA_CODING_SAMPLES_PER_SECTOR(subheader->codinginfo);
   resample_xa(samples, stereo ? (num_samples / 2) : num_samples, stereo,
         XA_CODING_IS_HALF_SAMPLE_RATE(subheader->codinginfo) ? 2 : 1);
}

/* The highest sample of a sector's left (0) or right (1) channel. */
static uint16_t peak_volume(const uint8_t *raw_sector, unsigned channel)
{
   int peak = 0;
   unsigned i;
#if defined(CPU_X64)
   __m128i peaks = _mm_setzero_si128();
   int16_t values[8];

   for (i = 0; i < CD_RAW_SECTOR_SIZE; i += 16)
      peaks = _mm_max_epi16(peaks, _mm_loadu_si128((const __m128i*)(const void*)(raw_sector + i)));
   _mm_storeu_si128((__m128i*)(void*)values, peaks);
   for (i = channel; i < 8; i += 2)
      peak = MAX(peak, values[i]);
#else
   for (i = channel * 2; i < CD_RAW_SECTOR_SIZE; i += 4)
   {
      const int sample = (int16_t)(uint16_t)(raw_sector[i] | (raw_sector[i + 1] << 8));
      peak = MAX(peak, sample);
   }
#endif
   return (uint16_t)peak;
}

static void report_cdda_position(const cdrom_sector_t *sector)
{
   const cd_subchannel_q_t *subq = &sector->subq;
   const unsigned channel        = subq->absolute_second_bcd & 1;
   const uint16_t peak           = (uint16_t)((channel << 15) | peak_volume(sector->data, channel));

   clear_async_interrupt();
   PUSH_RESPONSE(s_async_response_fifo, s_stat);
   PUSH_RESPONSE(s_async_response_fifo, subq->track_number_bcd);
   PUSH_RESPONSE(s_async_response_fifo, subq->index_number_bcd);
   if (subq->absolute_frame_bcd & 0x10)
   {
      PUSH_RESPONSE(s_async_response_fifo, subq->relative_minute_bcd);
      PUSH_RESPONSE(s_async_response_fifo, 0x80 | subq->relative_second_bcd);
      PUSH_RESPONSE(s_async_response_fifo, subq->relative_frame_bcd);
   }
   else
   {
      PUSH_RESPONSE(s_async_response_fifo, subq->absolute_minute_bcd);
      PUSH_RESPONSE(s_async_response_fifo, subq->absolute_second_bcd);
      PUSH_RESPONSE(s_async_response_fifo, subq->absolute_frame_bcd);
   }
   PUSH_RESPONSE(s_async_response_fifo, peak);
   PUSH_RESPONSE(s_async_response_fifo, peak >> 8);
   set_async_interrupt(INT_DATA_READY);
}

static void process_cdda_sector(const cdrom_sector_t *sector)
{
   const uint32_t num_frames = CD_RAW_SECTOR_SIZE / 4;

   /* There are no reports of sectors that are read, not played. */
   if (s_drive_state == DRIVE_PLAYING && (s_mode & MODE_REPORT_AUDIO))
   {
      const uint8_t frame_nibble = sector->subq.absolute_frame_bcd >> 4;
      if (s_last_cdda_report_frame_nibble != frame_nibble)
      {
         s_last_cdda_report_frame_nibble = frame_nibble;
         report_cdda_position(sector);
      }
   }

   if (s_muted || g_settings.cdrom_mute_cd_audio)
      return;

   spu_generate_pending_samples();

   if (FIFO_SPACE(s_audio_fifo) < num_frames)
      FIFO_REMOVE(s_audio_fifo, num_frames - FIFO_SPACE(s_audio_fifo));

#if defined(MSB_FIRST)
   {
      uint32_t i;
      for (i = 0; i < CD_RAW_SECTOR_SIZE; i += 4)
      {
         const uint8_t *in = sector->data + i;
         FIFO_PUSH(s_audio_fifo, in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24));
      }
   }
#else
   /* It is a sector's worth of such frames. */
   FIFO_PUSH_RANGE(s_audio_fifo, sector->data, num_frames);
#endif
}

/*
 * Sectors
 */

static void process_data_sector(const uint8_t *raw_sector)
{
   const uint32_t index   = (s_write_sector_buffer + 1) % NUM_SECTOR_BUFFERS;
   sector_buffer_t *sector = &s_sector_buffers[index];

   /* Compressed audio goes to the SPU and not to the CPU. */
   if ((s_mode & MODE_XA_ENABLE) && s_last_sector_header.sector_mode == 2 &&
         (s_last_sector_subheader.submode & (XA_SUBMODE_REALTIME | XA_SUBMODE_AUDIO)) ==
         (XA_SUBMODE_REALTIME | XA_SUBMODE_AUDIO))
   {
      process_xa_sector(raw_sector);
      return;
   }

   if (!(s_mode & MODE_READ_RAW_SECTOR) && s_last_sector_header.sector_mode != 2)
      return;

   /* What the data FIFO still has of the sector that was here. */
   if (s_data_size > 0 && s_data >= sector->data && s_data < sector->data + RAW_SECTOR_OUTPUT_SIZE)
   {
      memcpy(s_data_copy, s_data, s_data_size);
      s_data = s_data_copy;
   }

   if (s_mode & MODE_READ_RAW_SECTOR)
   {
      memcpy(sector->data, raw_sector + CD_SECTOR_SYNC_SIZE, RAW_SECTOR_OUTPUT_SIZE);
      sector->size = RAW_SECTOR_OUTPUT_SIZE;
   }
   else
   {
      /* past the header and both subheaders */
      memcpy(sector->data, raw_sector + CD_SECTOR_SYNC_SIZE + 12, DATA_SECTOR_OUTPUT_SIZE);
      sector->size = DATA_SECTOR_OUTPUT_SIZE;
   }
   s_write_sector_buffer = index;

   if (HAS_PENDING_ASYNC_INTERRUPT())
      clear_async_interrupt();
   send_async_stat(INT_DATA_READY);
}

static void stop_reading_with_data_end(void)
{
   clear_async_interrupt();
   send_async_stat(INT_DATA_END);

   CLEAR_ACTIVE_BITS();
   clear_drive_state();
}

static void read_sector(void)
{
   const cdrom_sector_t *sector;
   uint32_t next_lba;

   cdrom_reader_wait();
   sector        = cdrom_reader_sector();
   s_current_lba = sector->lba;
   set_physical_position(s_current_lba);

   s_stat = (uint8_t)((s_stat & ~STAT_ACTIVE) | STAT_MOTOR_ON |
         ((s_drive_state == DRIVE_PLAYING) ? STAT_PLAYING_CDDA : STAT_READING));

   if (CD_SUBCHANNEL_Q_IS_CRC_VALID(&sector->subq))
      s_last_subq = sector->subq;

   if (sector->subq.track_number_bcd == CD_LEAD_OUT_TRACK_NUMBER)
   {
      stop_reading_with_data_end();
      stop_motor();
      return;
   }

   next_lba = s_current_lba + 1;
   if (sector->subq.control_bits & CD_Q_CONTROL_DATA)
   {
      process_data_sector_header(sector->data);
      if (s_drive_state == DRIVE_READING)
         process_data_sector(sector->data);
   }
   else
   {
      /* Play without a track number: this is the one. */
      if (s_play_track_number_bcd == 0)
         s_play_track_number_bcd = sector->subq.track_number_bcd;
      else if ((s_mode & MODE_AUTO_PAUSE) && sector->subq.track_number_bcd != s_play_track_number_bcd)
      {
         stop_reading_with_data_end();
         return;
      }

      if (s_drive_state == DRIVE_PLAYING || (s_drive_state == DRIVE_READING && (s_mode & MODE_CDDA)))
      {
         process_cdda_sector(sector);
         if (s_fast_forward_rate != 0)
            next_lba = s_current_lba + (uint32_t)(int32_t)s_fast_forward_rate;
      }
   }

   queue_sector(next_lba);
}

/*
 * The drive
 */

static void finish_seek(TickCount ticks_late)
{
   if (complete_seek())
   {
      /* Going on to read or play raises no interrupt. */
      if (s_read_after_seek)
         begin_reading(ticks_late, true);
      else if (s_play_after_seek)
         begin_playing(0, ticks_late, true);
      else
      {
         CLEAR_ACTIVE_BITS();
         send_async_stat(INT_COMPLETE);
      }
   }
   else
   {
      CLEAR_ACTIVE_BITS();
      send_async_error(STAT_SEEK_ERROR, 0x04);
      s_last_sector_header_valid = false;
   }

   s_setloc_pending  = false;
   s_read_after_seek = false;
   s_play_after_seek = false;
   update_status_register();
}

static void finish_session_change(void)
{
   clear_drive_state();
   s_stat = (uint8_t)((s_stat & ~STAT_ACTIVE) | STAT_MOTOR_ON);

   FIFO_CLEAR(s_async_response_fifo);
   if (s_async_command_parameter == 1)
      send_async_stat(INT_COMPLETE);
   else /* Discs only have one here. */
      send_async_error(STAT_SEEK_ERROR, 0x40);
}

static void execute_drive(void *param, TickCount ticks, TickCount ticks_late)
{
   switch (s_drive_state)
   {
      case DRIVE_SHELL_OPENING:
         /* The disc, if there is one, can be read from here on. */
         clear_drive_state();
         if (CAN_READ_MEDIA())
            start_motor();
         break;

      case DRIVE_SEEKING_PHYSICAL:
      case DRIVE_SEEKING_LOGICAL:
         finish_seek(ticks_late);
         break;

      case DRIVE_SEEKING_IMPLICIT:
         complete_seek();
         break;

      case DRIVE_READING:
      case DRIVE_PLAYING:
         read_sector();
         break;

      case DRIVE_CHANGING_SESSION:
         finish_session_change();
         break;

      case DRIVE_SPINNING_UP:
         clear_drive_state();
         s_stat = (uint8_t)((s_stat & ~STAT_ACTIVE) | STAT_MOTOR_ON);
         break;

      case DRIVE_CHANGING_SPEED_OR_TOC_READ:
         clear_drive_state();
         break;

      case DRIVE_OLD_READING_ID:
         clear_drive_state();
         send_id();
         break;

      case DRIVE_OLD_RESETTING:
      case DRIVE_OLD_READING_TOC:
         clear_drive_state();
         send_stat_second_response();
         break;

      case DRIVE_OLD_PAUSING:
         clear_drive_state();
         CLEAR_ACTIVE_BITS();
         send_stat_second_response();
         break;

      case DRIVE_OLD_STOPPING:
         clear_drive_state();
         stop_motor();
         send_stat_second_response();
         break;

      default:
         break;
   }
}

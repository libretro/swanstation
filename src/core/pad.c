#include "pad.h"

#include <string.h>

#include "interrupt_controller.h"
#include "timing_event.h"

#define STATE_IDLE            0
#define STATE_TRANSMITTING    1
#define STATE_WAITING_FOR_ACK 2

/* Save states hold the active device as a byte. */
#define ACTIVE_DEVICE_NONE        0
#define ACTIVE_DEVICE_CONTROLLER  1
#define ACTIVE_DEVICE_MEMORY_CARD 2
#define ACTIVE_DEVICE_MULTITAP    3

#define JOY_CTRL_TXEN     (1u << 0)
#define JOY_CTRL_SELECT   (1u << 1)
#define JOY_CTRL_RXEN     (1u << 2)
#define JOY_CTRL_ACK      (1u << 4)
#define JOY_CTRL_RESET    (1u << 6)
#define JOY_CTRL_ACKINTEN (1u << 12)
#define JOY_CTRL_SLOT(bits) (((bits) >> 13) & 1u)

#define JOY_STAT_TXRDY        (1u << 0)
#define JOY_STAT_RXFIFONEMPTY (1u << 1)
#define JOY_STAT_TXDONE       (1u << 2)
#define JOY_STAT_ACKINPUT     (1u << 7)
#define JOY_STAT_INTR         (1u << 9)

/* The acknowledgement comes about 10 us after the byte from a controller
 * and 5 us after it from a memory card. */
#define ACK_TICKS_CONTROLLER  450
#define ACK_TICKS_MEMORY_CARD 170

#define MULTITAP_STATE_IDLE               0
#define MULTITAP_STATE_MEMORY_CARD        1
#define MULTITAP_STATE_CONTROLLER_COMMAND 2
#define MULTITAP_STATE_SINGLE_CONTROLLER  3
#define MULTITAP_STATE_ALL_CONTROLLERS    4

#define MULTITAP_ID_BYTE     0x80
#define MULTITAP_STATUS_BYTE 0x5A

typedef struct multitap
{
   uint32_t controller_transfer_step;
   uint32_t base_index;
   uint8_t transfer_buffer[32];
   uint8_t transfer_state;
   uint8_t selected_slot;
   bool invalid_transfer_all_command;
   bool transfer_all_controllers;
   bool current_controller_done;
   bool enabled;
} multitap_t;

uint32_t g_pad_state;

static timing_event_t s_transfer_event;
static controller_t *s_controllers[NUM_CONTROLLER_AND_CARD_PORTS];
static memory_card_t *s_memory_cards[NUM_CONTROLLER_AND_CARD_PORTS];
static multitap_t s_multitaps[NUM_MULTITAPS];

static uint32_t s_JOY_STAT;
static uint16_t s_JOY_CTRL;
static uint16_t s_JOY_MODE;
static uint16_t s_JOY_BAUD;

static uint8_t s_active_device;
static uint8_t s_receive_buffer;
static uint8_t s_transmit_buffer;
static uint8_t s_transmit_value;
static bool s_receive_buffer_full;
static bool s_transmit_buffer_full;

#define CAN_TRANSFER() \
   (s_transmit_buffer_full && (s_JOY_CTRL & (JOY_CTRL_SELECT | JOY_CTRL_TXEN)) == (JOY_CTRL_SELECT | JOY_CTRL_TXEN))

/*
 * Multitap
 */

static void multitap_reset_transfer_state(multitap_t *tap)
{
   tap->transfer_state           = MULTITAP_STATE_IDLE;
   tap->selected_slot            = 0;
   tap->controller_transfer_step = 0;
   tap->current_controller_done  = false;
   /* Whether all controllers are transferred stays: it is queued for the
    * next sequence. */
}

static void multitap_reset(multitap_t *tap)
{
   multitap_reset_transfer_state(tap);
   tap->transfer_all_controllers     = false;
   tap->invalid_transfer_all_command = false;
   memset(tap->transfer_buffer, 0xFF, sizeof(tap->transfer_buffer));
}

static bool multitap_do_state(multitap_t *tap, state_wrapper_t *sw)
{
   STATE_DO(sw, tap->transfer_state);
   STATE_DO(sw, tap->selected_slot);
   STATE_DO(sw, tap->controller_transfer_step);
   state_do_bool(sw, &tap->invalid_transfer_all_command);
   state_do_bool(sw, &tap->transfer_all_controllers);
   state_do_bool(sw, &tap->current_controller_done);
   STATE_DO(sw, tap->transfer_buffer);

   if (sw->reading
         && (tap->transfer_state > MULTITAP_STATE_ALL_CONTROLLERS || tap->selected_slot >= 4
            || tap->controller_transfer_step >= sizeof(tap->transfer_buffer)))
   {
      /* No index from a rejected state stays live if the caller carries on. */
      multitap_reset_transfer_state(tap);
      return false;
   }

   return !sw->error;
}

static bool multitap_transfer_controller(const multitap_t *tap, uint32_t slot, uint8_t data_in, uint8_t *data_out)
{
   controller_t *controller = s_controllers[tap->base_index + slot];
   if (!controller)
   {
      *data_out = 0xFF;
      return false;
   }
   return controller_transfer(controller, data_in, data_out);
}

static bool multitap_transfer_memory_card(const multitap_t *tap, uint32_t slot, uint8_t data_in, uint8_t *data_out)
{
   memory_card_t *card = s_memory_cards[tap->base_index + slot];
   if (!card)
   {
      *data_out = 0xFF;
      return false;
   }
   return memory_card_transfer(card, data_in, data_out);
}

static bool multitap_transfer(multitap_t *tap, uint8_t data_in, uint8_t *data_out)
{
   bool ack = false;

   switch (tap->transfer_state)
   {
      case MULTITAP_STATE_IDLE:
         switch (data_in)
         {
            case 0x81:
            case 0x82:
            case 0x83:
            case 0x84:
               tap->selected_slot = (uint8_t)((data_in & 0x0F) - 1u);
               ack                = multitap_transfer_memory_card(tap, tap->selected_slot, 0x81, data_out);
               if (ack)
                  tap->transfer_state = MULTITAP_STATE_MEMORY_CARD;
               break;

            case 0x01:
            case 0x02:
            case 0x03:
            case 0x04:
               tap->selected_slot = (uint8_t)(data_in - 1u);
               ack                = multitap_transfer_controller(tap, tap->selected_slot, 0x01, data_out);
               if (ack)
               {
                  tap->transfer_state = MULTITAP_STATE_CONTROLLER_COMMAND;

                  if (tap->transfer_all_controllers)
                  {
                     /* The other controllers get the access byte too. */
                     uint8_t dummy_value;
                     uint32_t i;
                     for (i = 0; i < 4; i++)
                     {
                        if (i != tap->selected_slot)
                           multitap_transfer_controller(tap, i, 0x01, &dummy_value);
                     }
                  }
               }
               break;

            default:
               *data_out = 0xFF;
               break;
         }
         break;

      case MULTITAP_STATE_MEMORY_CARD:
         ack = multitap_transfer_memory_card(tap, tap->selected_slot, data_in, data_out);
         if (!ack)
            tap->transfer_state = MULTITAP_STATE_IDLE;
         break;

      case MULTITAP_STATE_CONTROLLER_COMMAND:
         if (tap->controller_transfer_step == 0) /* the command byte */
         {
            if (tap->transfer_all_controllers)
            {
               /* Command bytes other than 0x42 were seen to end the
                * transfer early. */
               *data_out                         = MULTITAP_ID_BYTE;
               tap->invalid_transfer_all_command = (data_in != 0x42);
               ack                               = true;
            }
            else
               ack = multitap_transfer_controller(tap, tap->selected_slot, data_in, data_out);

            tap->controller_transfer_step++;
         }
         else if (tap->controller_transfer_step == 1) /* the request byte */
         {
            if (tap->transfer_all_controllers)
            {
               *data_out           = MULTITAP_STATUS_BYTE;
               ack                 = !tap->invalid_transfer_all_command;
               tap->selected_slot  = 0;
               tap->transfer_state = MULTITAP_STATE_ALL_CONTROLLERS;
            }
            else
            {
               ack                 = multitap_transfer_controller(tap, tap->selected_slot, 0x00, data_out);
               tap->transfer_state = MULTITAP_STATE_SINGLE_CONTROLLER;
            }

            /* What it asks for applies to the next transfer cycle. */
            tap->transfer_all_controllers = (data_in & 0x01);
            tap->controller_transfer_step = 0;
         }
         break;

      case MULTITAP_STATE_SINGLE_CONTROLLER:
         ack = multitap_transfer_controller(tap, tap->selected_slot, data_in, data_out);
         if (!ack)
            tap->transfer_state = MULTITAP_STATE_IDLE;
         break;

      case MULTITAP_STATE_ALL_CONTROLLERS:
         /* Each controller gets 8 bytes, or as many as it responds with;
          * its response goes out one cycle later, from the buffer. */
         *data_out = tap->transfer_buffer[tap->controller_transfer_step];
         ack       = true;

         if (tap->current_controller_done)
            tap->transfer_buffer[tap->controller_transfer_step] = 0xFF;
         else
            tap->current_controller_done = !multitap_transfer_controller(tap, tap->selected_slot, data_in,
                  &tap->transfer_buffer[tap->controller_transfer_step]);

         tap->controller_transfer_step++;
         if (tap->controller_transfer_step % 8 == 0)
         {
            tap->current_controller_done = false;
            tap->selected_slot           = (uint8_t)((tap->selected_slot + 1) % 4);
            if (tap->controller_transfer_step >= sizeof(tap->transfer_buffer))
            {
               ack = false;
               multitap_reset_transfer_state(tap);
            }
         }
         break;

      default:
         break;
   }

   return ack;
}

/*
 * Serial port
 */

static void update_joy_stat(void)
{
   s_JOY_STAT &= ~(JOY_STAT_RXFIFONEMPTY | JOY_STAT_TXDONE | JOY_STAT_TXRDY);
   if (s_receive_buffer_full)
      s_JOY_STAT |= JOY_STAT_RXFIFONEMPTY;
   if (!s_transmit_buffer_full)
      s_JOY_STAT |= (g_pad_state != STATE_TRANSMITTING) ? (JOY_STAT_TXDONE | JOY_STAT_TXRDY) : JOY_STAT_TXRDY;
}

static void end_transfer(void)
{
   g_pad_state = STATE_IDLE;
   timing_event_deactivate(&s_transfer_event);
}

/* The byte goes out a transfer time from now. The BIOS acknowledges the
 * previous interrupt after it writes the first byte, so a transfer done at
 * once would have its own interrupt cleared and the device taken for
 * missing. */
static void begin_transfer(void)
{
   s_JOY_CTRL            |= JOY_CTRL_RXEN;
   s_transmit_value       = s_transmit_buffer;
   s_transmit_buffer_full = false;

   g_pad_state = STATE_TRANSMITTING;
   timing_event_set_period_and_schedule(&s_transfer_event, (TickCount)(s_JOY_BAUD * 8));
}

static void reset_device_transfer_state(void)
{
   uint32_t i;

   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      if (s_controllers[i])
         controller_reset_transfer_state(s_controllers[i]);
      if (s_memory_cards[i])
         memory_card_reset_transfer_state(s_memory_cards[i]);
   }

   for (i = 0; i < NUM_MULTITAPS; i++)
      multitap_reset_transfer_state(&s_multitaps[i]);

   s_active_device = ACTIVE_DEVICE_NONE;
}

static void soft_reset(void)
{
   if (PAD_IS_TRANSMITTING())
      end_transfer();

   s_JOY_CTRL             = 0;
   s_JOY_STAT             = 0;
   s_JOY_MODE             = 0;
   s_receive_buffer       = 0;
   s_receive_buffer_full  = false;
   s_transmit_buffer      = 0;
   s_transmit_buffer_full = false;
   reset_device_transfer_state();
   update_joy_stat();
}

static void do_transfer(void)
{
   const uint32_t slot           = JOY_CTRL_SLOT(s_JOY_CTRL);
   multitap_t *tap               = &s_multitaps[slot];
   const uint32_t device_index   = s_multitaps[0].enabled ? 4u : slot;
   controller_t *controller      = s_controllers[device_index];
   memory_card_t *memory_card    = s_memory_cards[device_index];
   const uint8_t data_out        = s_transmit_value;
   uint8_t data_in               = 0xFF;
   bool ack                      = false;

   s_JOY_CTRL |= JOY_CTRL_RXEN;

   switch (s_active_device)
   {
      case ACTIVE_DEVICE_NONE:
         /* Whatever responds is the active device until it stops
          * acknowledging. */
         if (tap->enabled)
         {
            if ((ack = multitap_transfer(tap, data_out, &data_in)))
               s_active_device = ACTIVE_DEVICE_MULTITAP;
         }
         else if (controller && (ack = controller_transfer(controller, data_out, &data_in)))
            s_active_device = ACTIVE_DEVICE_CONTROLLER;
         else if (memory_card && (ack = memory_card_transfer(memory_card, data_out, &data_in)))
            s_active_device = ACTIVE_DEVICE_MEMORY_CARD;
         break;

      case ACTIVE_DEVICE_CONTROLLER:
         if (controller)
            ack = controller_transfer(controller, data_out, &data_in);
         break;

      case ACTIVE_DEVICE_MEMORY_CARD:
         if (memory_card)
            ack = memory_card_transfer(memory_card, data_out, &data_in);
         break;

      case ACTIVE_DEVICE_MULTITAP:
         if (tap->enabled)
            ack = multitap_transfer(tap, data_out, &data_in);
         break;

      default:
         break;
   }

   s_receive_buffer      = data_in;
   s_receive_buffer_full = true;

   if (!ack)
   {
      s_active_device = ACTIVE_DEVICE_NONE;
      end_transfer();
   }
   else
   {
      const bool memory_card_transfer_active =
         s_active_device == ACTIVE_DEVICE_MEMORY_CARD
         || (s_active_device == ACTIVE_DEVICE_MULTITAP && tap->enabled
            && tap->transfer_state == MULTITAP_STATE_MEMORY_CARD);

      g_pad_state = STATE_WAITING_FOR_ACK;
      timing_event_set_period_and_schedule(&s_transfer_event,
            memory_card_transfer_active ? ACK_TICKS_MEMORY_CARD : ACK_TICKS_CONTROLLER);
   }

   update_joy_stat();
}

static void do_ack(void)
{
   s_JOY_STAT |= JOY_STAT_ACKINPUT;

   if (s_JOY_CTRL & JOY_CTRL_ACKINTEN)
   {
      s_JOY_STAT |= JOY_STAT_INTR;
      interrupt_controller_request(INTERRUPT_IRQ7);
   }

   end_transfer();
   update_joy_stat();

   if (CAN_TRANSFER())
      begin_transfer();
}

static void transfer_event(void *param, TickCount ticks, TickCount ticks_late)
{
   (void)param;
   (void)ticks;
   (void)ticks_late;

   if (g_pad_state == STATE_TRANSMITTING)
      do_transfer();
   else
      do_ack();
}

void pad_initialize(void)
{
   uint32_t i;

   timing_event_init(&s_transfer_event, "Pad Serial Transfer", 1, 1, transfer_event, NULL, false);
   for (i = 0; i < NUM_MULTITAPS; i++)
      multitap_reset(&s_multitaps[i]);
   pad_reset();
}

void pad_shutdown(void)
{
   uint32_t i;

   timing_event_shutdown(&s_transfer_event);

   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      pad_set_controller(i, NULL);
      pad_set_memory_card(i, NULL);
   }
}

void pad_reset(void)
{
   uint32_t i;

   soft_reset();

   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      if (s_controllers[i])
         controller_reset(s_controllers[i]);
      if (s_memory_cards[i])
         memory_card_reset(s_memory_cards[i]);
   }

   for (i = 0; i < NUM_MULTITAPS; i++)
      multitap_reset(&s_multitaps[i]);
}

static bool do_state_controller(state_wrapper_t *sw, uint32_t i)
{
   const uint32_t controller_type = s_controllers[i] ? s_controllers[i]->type : CONTROLLER_TYPE_NONE;
   uint32_t state_controller_type = controller_type;
   bool result                    = true;
   controller_t *dummy;

   STATE_DO(sw, state_controller_type);

   /* The state is for another type of controller than the one plugged in,
    * which stays and starts over, as if it had just been plugged in. */
   if (controller_type != state_controller_type && s_controllers[i])
      controller_reset(s_controllers[i]);

   /* The state has no more than the type for an empty port. */
   if (state_controller_type == CONTROLLER_TYPE_NONE)
      return true;

   if (!state_do_marker(sw, "Controller"))
      return false;

   if (controller_type == state_controller_type)
      return controller_do_state(s_controllers[i], sw);

   /* What the state holds for its controller still has to be read past. */
   if ((dummy = controller_create(state_controller_type, i)))
   {
      result = controller_do_state(dummy, sw);
      controller_destroy(dummy);
   }
   return result;
}

static bool do_state_memory_card(state_wrapper_t *sw, uint32_t i)
{
   bool card_present_in_state = (s_memory_cards[i] != NULL);

   state_do_bool(sw, &card_present_in_state);

   if (card_present_in_state)
   {
      if (!s_memory_cards[i] && !(s_memory_cards[i] = memory_card_create()))
         return false;
      if (!state_do_marker(sw, "MemoryCard") || !memory_card_do_state(s_memory_cards[i], sw))
         return false;
   }
   else if (sw->reading)
      pad_set_memory_card(i, NULL);

   return true;
}

bool pad_do_state(state_wrapper_t *sw)
{
   uint32_t i;

   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      if (sw->version < 50 && i >= 2)
      {
         /* States that old have nothing for the ports behind a multitap. */
         if (s_controllers[i])
            controller_reset(s_controllers[i]);
         pad_set_memory_card(i, NULL);
         continue;
      }

      if (!do_state_controller(sw, i) || !do_state_memory_card(sw, i))
         return false;
   }

   if (sw->version >= 50)
   {
      for (i = 0; i < NUM_MULTITAPS; i++)
      {
         if (!multitap_do_state(&s_multitaps[i], sw))
            return false;
      }
   }

   STATE_DO(sw, g_pad_state);
   STATE_DO(sw, s_JOY_CTRL);
   STATE_DO(sw, s_JOY_STAT);
   STATE_DO(sw, s_JOY_MODE);
   STATE_DO(sw, s_JOY_BAUD);
   STATE_DO(sw, s_receive_buffer);
   STATE_DO(sw, s_transmit_buffer);
   state_do_bool(sw, &s_receive_buffer_full);
   state_do_bool(sw, &s_transmit_buffer_full);
   STATE_DO_EX(sw, s_active_device, 57, ACTIVE_DEVICE_NONE);
   STATE_DO_EX(sw, s_transmit_value, 57, 0);

   if (sw->reading)
   {
      if (s_active_device > ACTIVE_DEVICE_MULTITAP)
         return false;

      /* The transfer event is pending exactly while a byte is on the wire,
       * whatever the system the state is loaded into was doing. */
      timing_event_set_state(&s_transfer_event, PAD_IS_TRANSMITTING());
   }

   return !sw->error;
}

controller_t *pad_get_controller(uint32_t slot)
{
   return s_controllers[slot];
}

void pad_set_controller(uint32_t slot, controller_t *controller)
{
   controller_destroy(s_controllers[slot]);
   s_controllers[slot] = controller;
}

memory_card_t *pad_get_memory_card(uint32_t slot)
{
   return s_memory_cards[slot];
}

void pad_set_memory_card(uint32_t slot, memory_card_t *card)
{
   memory_card_destroy(s_memory_cards[slot]);
   s_memory_cards[slot] = card;
}

void pad_set_multitap_enable(uint32_t multitap, bool enable, uint32_t base_index)
{
   multitap_t *tap = &s_multitaps[multitap];
   if (tap->enabled != enable || tap->base_index != base_index)
   {
      tap->enabled    = enable;
      tap->base_index = base_index;
      multitap_reset(tap);
   }
}

uint32_t pad_read_register(uint32_t offset)
{
   switch (offset)
   {
      case 0x00: /* JOY_DATA */
      {
         uint32_t value;

         if (PAD_IS_TRANSMITTING())
            timing_event_invoke_early(&s_transfer_event, false);

         value                 = s_receive_buffer_full ? s_receive_buffer : 0xFF;
         s_receive_buffer_full = false;
         update_joy_stat();

         return value * 0x01010101u;
      }

      case 0x04: /* JOY_STAT */
      {
         uint32_t bits;

         if (PAD_IS_TRANSMITTING())
            timing_event_invoke_early(&s_transfer_event, false);

         bits        = s_JOY_STAT;
         s_JOY_STAT &= ~JOY_STAT_ACKINPUT;
         return bits;
      }

      case 0x08: /* JOY_MODE */
         return s_JOY_MODE;
      case 0x0A: /* JOY_CTRL */
         return s_JOY_CTRL;
      case 0x0E: /* JOY_BAUD */
         return s_JOY_BAUD;
      default:
         break;
   }
   return 0xFFFFFFFFu;
}

void pad_write_register(uint32_t offset, uint32_t value)
{
   switch (offset)
   {
      case 0x00: /* JOY_DATA */
         s_transmit_buffer      = (uint8_t)value;
         s_transmit_buffer_full = true;

         if (!PAD_IS_TRANSMITTING() && CAN_TRANSFER())
            begin_transfer();
         break;

      case 0x0A: /* JOY_CTRL */
         s_JOY_CTRL = (uint16_t)value;
         if (s_JOY_CTRL & JOY_CTRL_RESET)
            soft_reset();

         if (s_JOY_CTRL & JOY_CTRL_ACK)
            s_JOY_STAT &= ~JOY_STAT_INTR;

         if (!(s_JOY_CTRL & JOY_CTRL_SELECT))
            reset_device_transfer_state();

         if ((s_JOY_CTRL & (JOY_CTRL_SELECT | JOY_CTRL_TXEN)) != (JOY_CTRL_SELECT | JOY_CTRL_TXEN))
         {
            if (PAD_IS_TRANSMITTING())
               end_transfer();
         }
         else if (!PAD_IS_TRANSMITTING() && CAN_TRANSFER())
            begin_transfer();

         update_joy_stat();
         break;

      case 0x08: /* JOY_MODE */
         s_JOY_MODE = (uint16_t)value;
         break;

      case 0x0E: /* JOY_BAUD */
         s_JOY_BAUD = (uint16_t)value;
         break;

      default:
         break;
   }
}

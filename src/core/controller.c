#include "controller.h"

#include <stdlib.h>
#include <string.h>

#include "c_bridge.h"
#include "gpu.h"
#include "host_display.h"
#include "host_interface.h"
#include "libretro/libretro_options.h"
#include "system.h"

/* The states of the controllers that only have one command. After the ID and
 * the buttons come up to four more bytes. */
#define TRANSFER_IDLE        0
#define TRANSFER_READY       1
#define TRANSFER_ID_MSB      2
#define TRANSFER_BUTTONS_LSB 3
#define TRANSFER_BUTTONS_MSB 4
#define TRANSFER_EXTRA       5

/* The commands of the DualShock and the NeGcon with rumble. */
#define COMMAND_IDLE            0
#define COMMAND_READY           1
#define COMMAND_READ_PAD        2 /* 0x42 */
#define COMMAND_CONFIG_MODE     3 /* 0x43 */
#define COMMAND_SET_ANALOG_MODE 4 /* 0x44 */
#define COMMAND_GET_ANALOG_MODE 5 /* 0x45 */
#define COMMAND_46              6
#define COMMAND_47              7
#define COMMAND_4C              8
#define COMMAND_GET_SET_RUMBLE  9 /* 0x4D */

#define ID_LSB_DIGITAL  0x41
#define ID_LSB_JOYSTICK 0x53
#define ID_LSB_NEGCON   0x23
#define ID_LSB_GUNCON   0x63
#define ID_LSB_MOUSE    0x12
#define ID_MSB          0x5A

#define TWIST_RESPONSE_LINEAR    0
#define TWIST_RESPONSE_QUADRATIC 1
#define TWIST_RESPONSE_CUBIC     2

/* An analog stick this far over is a press of the D-pad. */
#define DPAD_NEGATIVE_THRESHOLD 64
#define DPAD_POSITIVE_THRESHOLD 191

#define HAS_COMMANDS(c) ((c)->type == CONTROLLER_TYPE_ANALOG_CONTROLLER || (c)->type == CONTROLLER_TYPE_NEGCON_RUMBLE)
#define IS_NEGCON(c)    ((c)->type == CONTROLLER_TYPE_NEGCON || (c)->type == CONTROLLER_TYPE_NEGCON_RUMBLE)

#define CLAMP(value, low, high) (((value) < (low)) ? (low) : (((value) > (high)) ? (high) : (value)))

/* Axis n in the order they are sent: the right stick goes first. */
#define RESPONSE_AXIS(c, n) ((c)->axis_state[IS_NEGCON(c) ? (n) : (((n) + 2) & 3)])

static void set_analog_mode(controller_t *c, bool enabled)
{
   if (c->type == CONTROLLER_TYPE_ANALOG_CONTROLLER && c->force_analog && c->analog_mode)
      return;

   if (c->analog_mode == enabled)
      return;

   host_osd_message(5.0f, enabled ? "Controller %u switched to analog mode."
                                   : "Controller %u switched to digital mode.", c->index + 1);
   c->analog_mode = enabled;
}

static void reset_rumble_config(controller_t *c)
{
   memset(c->rumble_config, 0xFF, sizeof(c->rumble_config));
   c->rumble_config_large_motor_index     = -1;
   c->rumble_config_small_motor_index     = -1;
   c->motor_state[CONTROLLER_MOTOR_LARGE] = 0;
   c->motor_state[CONTROLLER_MOTOR_SMALL] = 0;
}

static void process_analog_mode_toggle(controller_t *c)
{
   if (c->analog_locked)
   {
      host_osd_message(5.0f, c->analog_mode ? "Controller %u is locked to analog mode by the game."
                                             : "Controller %u is locked to digital mode by the game.", c->index + 1);
      return;
   }

   set_analog_mode(c, !c->analog_mode);
   reset_rumble_config(c);
   if (c->dualshock_enabled)
      c->status_byte = 0x00;
}

/* At once between commands, else when the one under way is over. */
static void toggle_analog_mode(controller_t *c)
{
   if (c->state == COMMAND_IDLE)
      process_analog_mode_toggle(c);
   else
      c->analog_toggle_queued = true;
}

controller_t *controller_create(uint32_t type, uint32_t index)
{
   controller_t *c;

   if (type == CONTROLLER_TYPE_NONE || type >= CONTROLLER_TYPE_COUNT || !(c = (controller_t*)calloc(1, sizeof(*c))))
      return NULL;

   c->type         = type;
   c->index        = index;
   c->button_state = 0xFFFF;
   c->axis_scale   = 1.0f;
   c->x_scale      = 1.0f;
   c->y_scale      = 1.0f;
   c->rumble_bias  = 8;

   if (IS_NEGCON(c))
      c->axis_state[CONTROLLER_AXIS_STEERING] = 0x80;
   else
      memset(c->axis_state, 0x80, sizeof(c->axis_state));

   /* On the console's joystick this is a switch rather than a button. */
   if (type == CONTROLLER_TYPE_ANALOG_JOYSTICK)
      c->analog_mode = true;
   else if (type == CONTROLLER_TYPE_PLAYSTATION_MOUSE)
      host_display_get_mouse_position(&c->last_host_position_x, &c->last_host_position_y);

   controller_reset(c);
   return c;
}

void controller_destroy(controller_t *c)
{
   free(c);
}

void controller_load_settings(controller_t *c)
{
   char section[] = "Controller1";
   section[sizeof(section) - 2] = (char)('1' + c->index);

   switch (c->type)
   {
      case CONTROLLER_TYPE_ANALOG_CONTROLLER:
      {
         float scale = libretro_option_float(section, "AxisScale", 1.33f);
         if (scale < 0.0f)
            scale = -scale;
         c->axis_scale                  = CLAMP(scale, 0.01f, 1.50f);
         c->force_analog                = libretro_option_bool(section, "ForceAnalog", false);
         c->analog_dpad_in_digital_mode = libretro_option_bool(section, "AnalogDPadInDigitalMode", false);
      }
      break;

      case CONTROLLER_TYPE_ANALOG_JOYSTICK:
      {
         const float scale = libretro_option_float(section, "AxisScale", 1.33f);
         c->axis_scale     = CLAMP(scale, 0.01f, 1.50f);
      }
      break;

      case CONTROLLER_TYPE_NAMCO_GUNCON:
         c->x_scale = libretro_option_float(section, "XScale", 1.0f);
         c->y_scale = libretro_option_float(section, "YScale", 1.0f);
         break;

      case CONTROLLER_TYPE_NEGCON:
      case CONTROLLER_TYPE_NEGCON_RUMBLE:
      {
         const char *response = libretro_option_string(section, "TwistResponse", "");
         if (!strcmp(response, "quadratic"))
            c->twist_response = TWIST_RESPONSE_QUADRATIC;
         else if (!strcmp(response, "cubic"))
            c->twist_response = TWIST_RESPONSE_CUBIC;
         else
            c->twist_response = TWIST_RESPONSE_LINEAR;
         c->steering_deadzone = libretro_option_float(section, "SteeringDeadzone", 0.10f);
      }
      break;

      default:
         break;
   }

   if (HAS_COMMANDS(c))
   {
      const uint32_t bias = (uint32_t)libretro_option_int(section, "VibrationBias", 8);
      c->rumble_bias      = (uint8_t)((bias < 255) ? bias : 255);
   }
}

void controller_reset(controller_t *c)
{
   c->state = TRANSFER_IDLE;
   if (!HAS_COMMANDS(c))
      return;

   c->command_step = 0;
   memset(c->rx_buffer, 0, sizeof(c->rx_buffer));
   memset(c->tx_buffer, 0, sizeof(c->tx_buffer));
   c->analog_mode        = (c->type == CONTROLLER_TYPE_NEGCON_RUMBLE);
   c->dualshock_enabled  = (c->type == CONTROLLER_TYPE_NEGCON_RUMBLE);
   c->configuration_mode = false;
   reset_rumble_config(c);
   c->status_byte = 0x5A;
}

void controller_reset_transfer_state(controller_t *c)
{
   if (c->analog_toggle_queued)
   {
      process_analog_mode_toggle(c);
      c->analog_toggle_queued = false;
   }
   c->state        = TRANSFER_IDLE;
   c->command_step = 0;
}

static bool do_state_with_commands(controller_t *c, state_wrapper_t *sw)
{
   /* Read past, as is the mode, which the player sets. */
   uint16_t button_state = c->button_state;
   bool analog_mode      = c->analog_mode;
   uint8_t motor_state[CONTROLLER_NUM_MOTORS];

   memcpy(motor_state, c->motor_state, sizeof(motor_state));

   state_do_bool(sw, &analog_mode);
   state_do_bool(sw, &c->dualshock_enabled);
   if (c->type == CONTROLLER_TYPE_ANALOG_CONTROLLER)
      STATE_DO_BOOL_EX(sw, c->legacy_rumble_unlocked, 44, false);
   state_do_bool(sw, &c->configuration_mode);
   if (c->type == CONTROLLER_TYPE_ANALOG_CONTROLLER)
      STATE_DO(sw, c->command_param);
   STATE_DO_EX(sw, c->status_byte, 55, 0x5A);
   STATE_DO_EX(sw, button_state, 44, 0xFFFF);
   STATE_DO(sw, c->state);
   STATE_DO_EX(sw, c->command_step, 57, 0);
   STATE_DO_EX(sw, c->response_length, 57, 0);
   if (sw->version >= 57)
   {
      STATE_DO(sw, c->rx_buffer);
      STATE_DO(sw, c->tx_buffer);
   }
   if (sw->version < 45)
      memset(c->rumble_config, 0xFF, sizeof(c->rumble_config));
   else
      STATE_DO(sw, c->rumble_config);
   STATE_DO_EX(sw, c->rumble_config_large_motor_index, 45, -1);
   STATE_DO_EX(sw, c->rumble_config_small_motor_index, 45, -1);
   STATE_DO_BOOL_EX(sw, c->analog_toggle_queued, 45, false);
   STATE_DO(sw, motor_state);

   if (sw->reading)
   {
      if (sw->version < 57)
      {
         /* Older states have no step or response, so a command in progress
          * cannot resume. */
         c->state        = COMMAND_IDLE;
         c->command_step = 0;
      }
      /* Idle and ready do not read the response length; every other command
       * set it before its first byte. */
      else if (c->state > COMMAND_GET_SET_RUMBLE || c->command_step < 0 || c->command_step >= CONTROLLER_MAX_RESPONSE
            || (c->state > COMMAND_READY
               && (c->response_length == 0 || c->response_length > CONTROLLER_MAX_RESPONSE
                  || (uint32_t)c->command_step >= c->response_length)))
      {
         /* No index from a rejected state stays live. */
         c->state        = COMMAND_IDLE;
         c->command_step = 0;
         return false;
      }

      memcpy(c->motor_state, motor_state, sizeof(motor_state));
   }

   return true;
}

bool controller_do_state(controller_t *c, state_wrapper_t *sw)
{
   uint16_t button_state = c->button_state;

   if (sw->error)
      return false;

   if (HAS_COMMANDS(c))
      return do_state_with_commands(c, sw);

   if (c->type == CONTROLLER_TYPE_ANALOG_JOYSTICK)
   {
      const bool old_analog_mode = c->analog_mode;
      uint8_t axis_state[CONTROLLER_NUM_AXES];

      memcpy(axis_state, c->axis_state, sizeof(axis_state));
      state_do_bool(sw, &c->analog_mode);
      STATE_DO(sw, button_state);
      STATE_DO(sw, axis_state);
      STATE_DO(sw, c->state);

      if (sw->reading && old_analog_mode != c->analog_mode)
         host_osd_message(5.0f, c->analog_mode ? "Controller %u switched to analog mode."
                                                : "Controller %u switched to digital mode.", c->index + 1);
      return true;
   }

   STATE_DO(sw, button_state);
   if (c->type == CONTROLLER_TYPE_NAMCO_GUNCON)
   {
      uint16_t position_x = c->position_x;
      uint16_t position_y = c->position_y;
      STATE_DO(sw, position_x);
      STATE_DO(sw, position_y);
   }
   else if (c->type == CONTROLLER_TYPE_PLAYSTATION_MOUSE)
   {
      int8_t delta_x = c->delta_x;
      int8_t delta_y = c->delta_y;
      STATE_DO(sw, delta_x);
      STATE_DO(sw, delta_y);
   }
   STATE_DO(sw, c->state);
   return true;
}

/* Where the light gun points, in units of 8 MHz along the line and in lines. */
static void update_guncon_position(controller_t *c)
{
   int32_t mouse_x, mouse_y;
   uint32_t tick, line;

   host_display_get_mouse_position(&mouse_x, &mouse_y);

   if (mouse_x < 0 || mouse_y < 0
         || !gpu_convert_screen_coordinates_to_beam(mouse_x, mouse_y, c->x_scale, c->y_scale, &tick, &line)
         || c->shoot_offscreen)
   {
      /* It sees no beam. */
      c->position_x = 0x01;
      c->position_y = 0x0A;
      return;
   }

   c->position_x = (uint16_t)(((double)tick / ((double)gpu_crtc_frequency() / 8000000.0)) + 0.5);
   c->position_y = (uint16_t)line;
}

static void update_mouse_position(controller_t *c)
{
   int32_t mouse_x, mouse_y, delta_x, delta_y;

   host_display_get_mouse_position(&mouse_x, &mouse_y);
   delta_x                 = mouse_x - c->last_host_position_x;
   delta_y                 = mouse_y - c->last_host_position_y;
   c->last_host_position_x = mouse_x;
   c->last_host_position_y = mouse_y;
   c->delta_x              = (int8_t)CLAMP(delta_x, -128, 127);
   c->delta_y              = (int8_t)CLAMP(delta_y, -128, 127);
}

/* The bytes after the buttons. */
static bool transfer_extra(controller_t *c, uint32_t n, uint8_t *data_out)
{
   uint32_t last = CONTROLLER_NUM_AXES - 1;

   switch (c->type)
   {
      case CONTROLLER_TYPE_ANALOG_JOYSTICK:
      case CONTROLLER_TYPE_NEGCON:
         if (n > last)
            return false;
         *data_out = RESPONSE_AXIS(c, n);
         break;

      case CONTROLLER_TYPE_NAMCO_GUNCON:
         if (n > last)
            return false;
         if (n == 0)
            update_guncon_position(c);
         *data_out = (uint8_t)(((n < 2) ? c->position_x : c->position_y) >> ((n & 1) * 8));
         break;

      case CONTROLLER_TYPE_PLAYSTATION_MOUSE:
         last = 1;
         if (n > last)
            return false;
         if (n == 0)
            update_mouse_position(c);
         *data_out = (uint8_t)((n == 0) ? c->delta_x : c->delta_y);
         break;

      default:
         return false;
   }

   c->state = (n == last) ? TRANSFER_IDLE : (uint8_t)(c->state + 1);
   return n != last;
}

static bool transfer_simple(controller_t *c, uint8_t data_in, uint8_t *data_out)
{
   switch (c->state)
   {
      case TRANSFER_IDLE:
         *data_out = 0xFF;
         if (data_in != 0x01)
            return false;
         c->state = TRANSFER_READY;
         return true;

      case TRANSFER_READY:
         if (data_in != 0x42)
         {
            *data_out = 0xFF;
            return false;
         }
         switch (c->type)
         {
            case CONTROLLER_TYPE_ANALOG_JOYSTICK:
               *data_out = c->analog_mode ? ID_LSB_JOYSTICK : ID_LSB_DIGITAL;
               break;
            case CONTROLLER_TYPE_NEGCON:
               *data_out = ID_LSB_NEGCON;
               break;
            case CONTROLLER_TYPE_NAMCO_GUNCON:
               *data_out = ID_LSB_GUNCON;
               break;
            case CONTROLLER_TYPE_PLAYSTATION_MOUSE:
               *data_out = ID_LSB_MOUSE;
               break;
            default:
               *data_out = ID_LSB_DIGITAL;
               break;
         }
         c->state = TRANSFER_ID_MSB;
         return true;

      case TRANSFER_ID_MSB:
         *data_out = ID_MSB;
         c->state  = TRANSFER_BUTTONS_LSB;
         return true;

      case TRANSFER_BUTTONS_LSB:
         *data_out = (uint8_t)c->button_state;
         c->state  = TRANSFER_BUTTONS_MSB;
         return true;

      case TRANSFER_BUTTONS_MSB:
         *data_out = (uint8_t)(c->button_state >> 8);
         if (c->type == CONTROLLER_TYPE_DIGITAL_CONTROLLER
               || (c->type == CONTROLLER_TYPE_ANALOG_JOYSTICK && !c->analog_mode))
         {
            c->state = TRANSFER_IDLE;
            return false;
         }
         c->state = TRANSFER_EXTRA;
         return true;

      default:
         break;
   }

   return transfer_extra(c, c->state - TRANSFER_EXTRA, data_out);
}

/* Makes the first bytes of the response to a command that was just sent;
 * returns false if it is not one, or only is in configuration mode. */
static bool begin_command(controller_t *c, uint8_t data_in)
{
   const bool long_response = c->configuration_mode || c->analog_mode;
   uint8_t *tx              = c->tx_buffer;
   uint8_t command, mode_id;

   switch (data_in)
   {
      case 0x42: command = COMMAND_READ_PAD;        break;
      case 0x43: command = COMMAND_CONFIG_MODE;     break;
      case 0x44: command = COMMAND_SET_ANALOG_MODE; break;
      case 0x45: command = COMMAND_GET_ANALOG_MODE; break;
      case 0x46: command = COMMAND_46;              break;
      case 0x47: command = COMMAND_47;              break;
      case 0x4C: command = COMMAND_4C;              break;
      case 0x4D: command = COMMAND_GET_SET_RUMBLE;  break;
      default:
         return false;
   }
   if (command > COMMAND_CONFIG_MODE && !c->configuration_mode)
      return false;

   if (c->configuration_mode)
      mode_id = 0xF;
   else if (c->analog_mode)
      mode_id = (c->type == CONTROLLER_TYPE_NEGCON_RUMBLE) ? 0x2 : 0x7;
   else
      mode_id = 0x4;

   /* The ID has the number of halfwords that follow it. */
   c->state           = command;
   c->response_length = long_response ? 8 : 4;
   memset(tx, 0, sizeof(c->tx_buffer));
   tx[0] = (uint8_t)((mode_id << 4) | (long_response ? 3 : 1));
   tx[1] = c->status_byte;

   switch (command)
   {
      case COMMAND_SET_ANALOG_MODE:
         reset_rumble_config(c);
         break;
      case COMMAND_GET_ANALOG_MODE:
         tx[2] = 0x01;
         tx[3] = 0x02;
         tx[4] = c->analog_mode ? 1 : 0;
         tx[5] = 0x02;
         tx[6] = 0x01;
         break;
      case COMMAND_47:
         tx[4] = 0x02;
         tx[6] = 0x01;
         break;
      case COMMAND_GET_SET_RUMBLE:
         c->rumble_config_large_motor_index = -1;
         c->rumble_config_small_motor_index = -1;
         break;
      default:
         break;
   }
   return true;
}

/* The buttons and axes. */
static void fill_pad_response(controller_t *c, int32_t step)
{
   if (step == 2)
   {
      uint8_t buttons = (uint8_t)c->button_state;

      if (c->type == CONTROLLER_TYPE_ANALOG_CONTROLLER && c->analog_dpad_in_digital_mode && !c->analog_mode
            && !c->configuration_mode)
      {
         const uint8_t x = c->axis_state[CONTROLLER_AXIS_LEFT_X];
         const uint8_t y = c->axis_state[CONTROLLER_AXIS_LEFT_Y];
         if (x <= DPAD_NEGATIVE_THRESHOLD)
            buttons &= (uint8_t)~CONTROLLER_BUTTON_LEFT;
         if (x >= DPAD_POSITIVE_THRESHOLD)
            buttons &= (uint8_t)~CONTROLLER_BUTTON_RIGHT;
         if (y <= DPAD_NEGATIVE_THRESHOLD)
            buttons &= (uint8_t)~CONTROLLER_BUTTON_UP;
         if (y >= DPAD_POSITIVE_THRESHOLD)
            buttons &= (uint8_t)~CONTROLLER_BUTTON_DOWN;
      }
      c->tx_buffer[2] = buttons;
   }
   else if (step == 3)
      c->tx_buffer[3] = (uint8_t)(c->button_state >> 8);
   else if (step >= 4 && (c->configuration_mode || c->analog_mode))
      c->tx_buffer[step] = RESPONSE_AXIS(c, step - 4);
}

static bool transfer_with_commands(controller_t *c, uint8_t data_in, uint8_t *data_out)
{
   const int32_t step = c->command_step;
   uint8_t *tx        = c->tx_buffer;

   c->rx_buffer[step] = data_in;

   switch (c->state)
   {
      case COMMAND_IDLE:
         *data_out = 0xFF;
         if (data_in != 0x01)
            return false;
         c->state = COMMAND_READY;
         return true;

      case COMMAND_READY:
         if (!begin_command(c, data_in))
         {
            *data_out = 0xFF;
            return false;
         }
         break;

      case COMMAND_READ_PAD:
         fill_pad_response(c, step);
         if (step < 2)
            break;
         if (c->dualshock_enabled)
         {
            if (c->rumble_config_small_motor_index == step - 2)
               c->motor_state[CONTROLLER_MOTOR_SMALL] = (data_in & 0x01) ? 255 : 0;
            else if (c->rumble_config_large_motor_index == step - 2)
               c->motor_state[CONTROLLER_MOTOR_LARGE] = data_in;
         }
         else if (step == 3)
         {
            /* As the first controllers with a motor took it. */
            const bool on = (c->rx_buffer[2] & 0xC0) == 0x40 && (c->rx_buffer[3] & 0x01) != 0;
            c->motor_state[CONTROLLER_MOTOR_SMALL] = on ? 255 : 0;
         }
         break;

      case COMMAND_CONFIG_MODE:
         if (!c->configuration_mode)
            fill_pad_response(c, step);

         if (step == (int32_t)c->response_length - 1)
         {
            c->configuration_mode = (c->rx_buffer[2] == 1);
            if (c->configuration_mode)
            {
               c->dualshock_enabled = true;
               c->status_byte       = 0x5A;
            }
         }
         break;

      case COMMAND_SET_ANALOG_MODE:
         if (step == 2)
         {
            if (c->type == CONTROLLER_TYPE_ANALOG_CONTROLLER && data_in <= 0x01)
               set_analog_mode(c, data_in == 0x01);
         }
         else if (step == 3)
         {
            if (data_in == 0x02 || data_in == 0x03)
               c->analog_locked = (data_in == 0x03);
         }
         break;

      case COMMAND_46:
         if (step == 2 && data_in <= 0x01)
         {
            tx[4] = 0x01;
            tx[5] = (data_in == 0x00) ? 0x02 : 0x01;
            tx[6] = (data_in == 0x00) ? 0x00 : 0x01;
            tx[7] = (data_in == 0x00) ? 0x0A : 0x14;
         }
         break;

      case COMMAND_47:
         if (step == 2 && data_in != 0x00)
            memset(&tx[4], 0, 4);
         break;

      case COMMAND_4C:
         if (step == 2 && data_in <= 0x01)
            tx[5] = (data_in == 0x00) ? 0x04 : 0x07;
         break;

      case COMMAND_GET_SET_RUMBLE:
         if (step >= 2)
         {
            tx[step]                   = c->rumble_config[step - 2];
            c->rumble_config[step - 2] = data_in;

            if (data_in == 0x00)
               c->rumble_config_small_motor_index = step - 2;
            else if (data_in == 0x01)
               c->rumble_config_large_motor_index = step - 2;
         }
         if (step == 7)
         {
            if (c->rumble_config_large_motor_index == -1)
               c->motor_state[CONTROLLER_MOTOR_LARGE] = 0;
            if (c->rumble_config_small_motor_index == -1)
               c->motor_state[CONTROLLER_MOTOR_SMALL] = 0;
         }
         break;

      case COMMAND_GET_ANALOG_MODE: /* all of it was known at the start */
      default:
         break;
   }

   *data_out = tx[step];

   if ((uint32_t)step + 1 < c->response_length)
   {
      c->command_step = step + 1;
      return true;
   }

   c->command_step = 0;
   c->state        = COMMAND_IDLE;
   memset(c->rx_buffer, 0, sizeof(c->rx_buffer));
   memset(c->tx_buffer, 0, sizeof(c->tx_buffer));
   return false;
}

bool controller_transfer(controller_t *c, uint8_t data_in, uint8_t *data_out)
{
   if (HAS_COMMANDS(c))
      return transfer_with_commands(c, data_in, data_out);
   return transfer_simple(c, data_in, data_out);
}

void controller_set_buttons(controller_t *c, uint16_t pressed)
{
   const uint16_t new_state = (uint16_t)~pressed;

   if (c->force_analog != c->old_force_analog)
   {
      c->old_force_analog = c->force_analog;
      toggle_analog_mode(c);
   }

   if (new_state != c->button_state)
   {
      /* Frames run ahead with the input as it was have to be run again. */
      system_set_runahead_replay_flag();
      c->button_state = new_state;
   }
}

void controller_set_guncon_buttons(controller_t *c, uint16_t pressed, bool shoot_offscreen)
{
   if (c->shoot_offscreen != shoot_offscreen)
   {
      c->shoot_offscreen = shoot_offscreen;
      system_set_runahead_replay_flag();
      if (shoot_offscreen)
         pressed |= CONTROLLER_GUNCON_BUTTON_TRIGGER;
      else
         pressed &= (uint16_t)~CONTROLLER_GUNCON_BUTTON_TRIGGER;
   }
   controller_set_buttons(c, pressed);
}

void controller_press_analog(controller_t *c)
{
   if (HAS_COMMANDS(c))
      toggle_analog_mode(c);
   else if (c->type == CONTROLLER_TYPE_ANALOG_JOYSTICK)
      set_analog_mode(c, !c->analog_mode);
}

void controller_set_axis(controller_t *c, uint32_t axis, float value)
{
   uint8_t new_value;

   if (IS_NEGCON(c) && axis != CONTROLLER_AXIS_STEERING)
   {
      /* A button that goes from 0 to 1. */
      const float scaled = value * 255.0f;
      new_value          = (uint8_t)CLAMP(scaled, 0.0f, 255.0f);
   }
   else
   {
      if (IS_NEGCON(c))
      {
         const float magnitude = (value < 0.0f) ? -value : value;
         float turn            = 0.0f;

         if (magnitude >= c->steering_deadzone && c->steering_deadzone < 1.0f)
            turn = (magnitude - c->steering_deadzone) / (1.0f - c->steering_deadzone);
         if (value < 0.0f)
            turn = -turn;

         if (c->twist_response == TWIST_RESPONSE_QUADRATIC)
            value = (turn < 0.0f) ? -(turn * turn) : (turn * turn);
         else if (c->twist_response == TWIST_RESPONSE_CUBIC)
            value = turn * turn * turn;
         else
            value = turn;
      }
      else
         value *= c->axis_scale;

      /* -1 to 1 becomes 0 to 255, to the nearest. */
      value     = CLAMP(value, -1.0f, 1.0f);
      value     = ((value + 1.0f) / 2.0f) * 255.0f;
      new_value = (uint8_t)((double)value + 0.5);
   }

   if (c->axis_state[axis] != new_value)
   {
      system_set_runahead_replay_flag();
      c->axis_state[axis] = new_value;
   }
}

float controller_vibration_strength(const controller_t *c, uint32_t motor)
{
   uint32_t value;
   double x;

   if (c->motor_state[motor] == 0)
      return 0.0f;

   value = (uint32_t)c->motor_state[motor] + c->rumble_bias;
   x     = (double)((value < 255) ? value : 255);

   /* Curve from https://github.com/KrossX/Pokopom/blob/master/Pokopom/Input_XInput.cpp#L210 */
   x = 0.006474549734772402 * (x * x * x) - 1.258165252213538 * (x * x) + 156.82454281087692 * x
       + 3.637978807091713e-11;
   return (float)(x / 65535.0);
}

uint32_t controller_button_bits(const controller_t *c)
{
   if (c->type == CONTROLLER_TYPE_NAMCO_GUNCON || c->type == CONTROLLER_TYPE_PLAYSTATION_MOUSE)
      return 0;
   return c->button_state ^ 0xFFFFu;
}

bool controller_analog_input_bytes(const controller_t *c, uint32_t *bytes)
{
   if (!HAS_COMMANDS(c) && c->type != CONTROLLER_TYPE_ANALOG_JOYSTICK && c->type != CONTROLLER_TYPE_NEGCON)
      return false;

   *bytes = (uint32_t)RESPONSE_AXIS(c, 0) | ((uint32_t)RESPONSE_AXIS(c, 1) << 8)
            | ((uint32_t)RESPONSE_AXIS(c, 2) << 16) | ((uint32_t)RESPONSE_AXIS(c, 3) << 24);
   return true;
}

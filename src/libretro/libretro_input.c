#include "libretro_input.h"

#include <boolean.h>

#include "core/c_bridge.h"
#include "core/controller.h"
#include "core/host_display.h"
#include "core/pad.h"
#include "core/settings.h"

#define JOYPAD(id) (1u << RETRO_DEVICE_ID_JOYPAD_##id)

/* What the combo to change the analog mode is made of, and what has to be
 * let go before it works again. */
#define ANALOG_COMBO_BUTTONS \
   (JOYPAD(L) | JOYPAD(R) | JOYPAD(L2) | JOYPAD(R2) | JOYPAD(L3) | JOYPAD(R3) | JOYPAD(START) | JOYPAD(SELECT))

/* The controllers' bits, in the order of the RETRO_DEVICE_ID_JOYPAD ids. */
static const uint16_t s_pad_buttons[16] = {
   CONTROLLER_BUTTON_CROSS, CONTROLLER_BUTTON_SQUARE, CONTROLLER_BUTTON_SELECT, CONTROLLER_BUTTON_START,
   CONTROLLER_BUTTON_UP, CONTROLLER_BUTTON_DOWN, CONTROLLER_BUTTON_LEFT, CONTROLLER_BUTTON_RIGHT,
   CONTROLLER_BUTTON_CIRCLE, CONTROLLER_BUTTON_TRIANGLE, CONTROLLER_BUTTON_L1, CONTROLLER_BUTTON_R1,
   CONTROLLER_BUTTON_L2, CONTROLLER_BUTTON_R2, CONTROLLER_BUTTON_L3, CONTROLLER_BUTTON_R3};
static const uint16_t s_negcon_buttons[16] = {
   0, 0, 0, CONTROLLER_BUTTON_START,
   CONTROLLER_BUTTON_UP, CONTROLLER_BUTTON_DOWN, CONTROLLER_BUTTON_LEFT, CONTROLLER_BUTTON_RIGHT,
   CONTROLLER_NEGCON_BUTTON_A, CONTROLLER_NEGCON_BUTTON_B, 0, CONTROLLER_NEGCON_BUTTON_R,
   0, 0, 0, 0};

/* The combos of the analog mode option; 0 is not one. */
static const uint16_t s_analog_combos[12] = {
   0,
   JOYPAD(L) | JOYPAD(R) | JOYPAD(L3) | JOYPAD(R3),
   JOYPAD(L) | JOYPAD(R) | JOYPAD(L2) | JOYPAD(R2) | JOYPAD(START) | JOYPAD(SELECT),
   JOYPAD(L) | JOYPAD(R) | JOYPAD(SELECT),
   JOYPAD(L) | JOYPAD(R) | JOYPAD(START),
   JOYPAD(L) | JOYPAD(R) | JOYPAD(L3),
   JOYPAD(L) | JOYPAD(R) | JOYPAD(R3),
   JOYPAD(L2) | JOYPAD(R2) | JOYPAD(SELECT),
   JOYPAD(L2) | JOYPAD(R2) | JOYPAD(START),
   JOYPAD(L2) | JOYPAD(R2) | JOYPAD(L3),
   JOYPAD(L2) | JOYPAD(R2) | JOYPAD(R3),
   JOYPAD(L3) | JOYPAD(R3)};

static struct retro_rumble_interface s_rumble_interface;
static bool s_rumble_interface_valid;
static bool s_supports_input_bitmasks;

/* The port whose analog combo is held, so that it counts once; -1 for none. */
static int s_analog_combo_port = -1;

void libretro_input_init(void)
{
   unsigned dummy = 0;
   s_rumble_interface_valid  = g_retro_environment_callback(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE,
         &s_rumble_interface);
   s_supports_input_bitmasks = g_retro_environment_callback(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, &dummy);
}

/* The joypad buttons held, by id. */
static uint32_t read_joypad(unsigned port)
{
   uint32_t held = 0;
   unsigned id;

   if (s_supports_input_bitmasks)
      return (uint16_t)g_retro_input_state_callback(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);

   for (id = 0; id < 16; id++)
   {
      if (g_retro_input_state_callback(port, RETRO_DEVICE_JOYPAD, 0, id))
         held |= 1u << id;
   }
   return held;
}

static uint16_t translate_buttons(uint32_t held, const uint16_t *buttons)
{
   uint32_t pressed = 0;
   unsigned id;

   for (id = 0; id < 16; id++)
   {
      if (held & (1u << id))
         pressed |= buttons[id];
   }
   return (uint16_t)pressed;
}

static void set_axis(controller_t *controller, uint32_t axis, int16_t value)
{
   controller_set_axis(controller, axis, (value <= -32767) ? -1.0f : ((float)value / 32767.0f));
}

static void update_sticks(controller_t *controller, unsigned port)
{
   set_axis(controller, CONTROLLER_AXIS_LEFT_X, g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X));
   set_axis(controller, CONTROLLER_AXIS_LEFT_Y, g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y));
   set_axis(controller, CONTROLLER_AXIS_RIGHT_X, g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X));
   set_axis(controller, CONTROLLER_AXIS_RIGHT_Y, g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y));
}

/* The NeGcon's I and II are on the face buttons or, where those are not
 * pressed, on the triggers. */
static void update_negcon_axes(controller_t *controller, unsigned port)
{
   int16_t value;

   set_axis(controller, CONTROLLER_AXIS_STEERING, g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X));

   if (!(value = g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON,
               RETRO_DEVICE_ID_JOYPAD_B)))
      value = g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON,
            RETRO_DEVICE_ID_JOYPAD_R2);
   set_axis(controller, CONTROLLER_AXIS_I, value);

   if (!(value = g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON,
               RETRO_DEVICE_ID_JOYPAD_Y)))
      value = g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON,
            RETRO_DEVICE_ID_JOYPAD_L2);
   set_axis(controller, CONTROLLER_AXIS_II, value);

   set_axis(controller, CONTROLLER_AXIS_L, g_retro_input_state_callback(port, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_L));
}

static void update_rumble(const controller_t *controller, unsigned port)
{
   if (!s_rumble_interface_valid || !g_settings.controller_enable_rumble)
      return;

   s_rumble_interface.set_rumble_state(port, RETRO_RUMBLE_STRONG,
         (uint16_t)(controller_vibration_strength(controller, CONTROLLER_MOTOR_LARGE) * 65535.0f));
   s_rumble_interface.set_rumble_state(port, RETRO_RUMBLE_WEAK,
         (uint16_t)(controller_vibration_strength(controller, CONTROLLER_MOTOR_SMALL) * 65535.0f));
}

/* Presses the analog button when all of combo is held, once until all of
 * release is let go on the same port. */
static void update_analog_combo(controller_t *controller, unsigned port, uint32_t held, uint32_t combo,
      uint32_t release)
{
   if (s_analog_combo_port < 0 && combo && (held & combo) == combo)
   {
      s_analog_combo_port = (int)port;
      controller_press_analog(controller);
   }
   else if (s_analog_combo_port == (int)port && !(held & release))
      s_analog_combo_port = -1;
}

static void update_guncon(controller_t *controller, unsigned port)
{
   uint16_t pressed = 0;
   int16_t gun_x, gun_y;
   int32_t x = 0, y = 0;
   bool reload, offscreen;

   if (g_retro_input_state_callback(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_TRIGGER))
      pressed |= CONTROLLER_GUNCON_BUTTON_TRIGGER;
   if (g_retro_input_state_callback(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_AUX_A))
      pressed |= CONTROLLER_GUNCON_BUTTON_A;
   if (g_retro_input_state_callback(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_AUX_B))
      pressed |= CONTROLLER_GUNCON_BUTTON_B;
   reload = g_retro_input_state_callback(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD) != 0;
   controller_set_guncon_buttons(controller, pressed, reload);

   gun_x     = g_retro_input_state_callback(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X);
   gun_y     = g_retro_input_state_callback(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
   offscreen = g_retro_input_state_callback(port, RETRO_DEVICE_LIGHTGUN, 0,
         RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN) != 0;

   if (!offscreen)
   {
      const uint32_t window = host_display_window_size();
      x = (((int32_t)gun_x + 0x7FFF) * (int32_t)HOST_SIZE_WIDTH(window)) / 0xFFFF;
      y = (((int32_t)gun_y + 0x7FFF) * (int32_t)HOST_SIZE_HEIGHT(window)) / 0xFFFF;
   }
   host_display_set_mouse_position(x, y);

   /* Kept for the renderers, which draw the cursor at their own resolution
    * and cannot ask the frontend again in the same frame. */
   host_display_set_lightgun_state(gun_x, gun_y, offscreen);
}

static void update_mouse(controller_t *controller, unsigned port)
{
   uint16_t pressed = 0;
   int32_t x, y;

   if (g_retro_input_state_callback(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT))
      pressed |= CONTROLLER_MOUSE_BUTTON_LEFT;
   if (g_retro_input_state_callback(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT))
      pressed |= CONTROLLER_MOUSE_BUTTON_RIGHT;
   controller_set_buttons(controller, pressed);

   host_display_get_mouse_position(&x, &y);
   x += g_retro_input_state_callback(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
   y += g_retro_input_state_callback(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
   host_display_set_mouse_position(x, y);
}

void libretro_input_update(void)
{
   unsigned port;

   g_retro_input_poll_callback();

   for (port = 0; port < NUM_CONTROLLER_AND_CARD_PORTS; port++)
   {
      controller_t *controller = pad_get_controller(port);
      uint32_t held;

      if (!controller)
         continue;

      switch (controller->type)
      {
         case CONTROLLER_TYPE_DIGITAL_CONTROLLER:
            held = read_joypad(port) & ~(JOYPAD(L3) | JOYPAD(R3));
            controller_set_buttons(controller, translate_buttons(held, s_pad_buttons));
            break;

         case CONTROLLER_TYPE_ANALOG_CONTROLLER:
         {
            const uint32_t combo = g_settings.controller_analog_combo;
            held                 = read_joypad(port);
            controller_set_buttons(controller, translate_buttons(held, s_pad_buttons));
            update_sticks(controller, port);
            update_rumble(controller, port);
            update_analog_combo(controller, port, held, (combo < 12) ? s_analog_combos[combo] : 0,
                  ANALOG_COMBO_BUTTONS);
         }
         break;

         case CONTROLLER_TYPE_ANALOG_JOYSTICK:
            controller_set_buttons(controller, translate_buttons(read_joypad(port), s_pad_buttons));
            update_sticks(controller, port);
            break;

         case CONTROLLER_TYPE_NEGCON:
            controller_set_buttons(controller, translate_buttons(read_joypad(port), s_negcon_buttons));
            update_negcon_axes(controller, port);
            break;

         case CONTROLLER_TYPE_NEGCON_RUMBLE:
            held = read_joypad(port);
            controller_set_buttons(controller, translate_buttons(held, s_negcon_buttons));
            update_negcon_axes(controller, port);
            update_rumble(controller, port);
            update_analog_combo(controller, port, held, JOYPAD(SELECT), JOYPAD(SELECT));
            break;

         case CONTROLLER_TYPE_NAMCO_GUNCON:
            update_guncon(controller, port);
            break;

         case CONTROLLER_TYPE_PLAYSTATION_MOUSE:
            update_mouse(controller, port);
            break;

         default:
            break;
      }
   }
}

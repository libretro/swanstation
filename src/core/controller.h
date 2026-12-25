#ifndef SWANSTATION_CORE_CONTROLLER_H
#define SWANSTATION_CORE_CONTROLLER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

#define CONTROLLER_NUM_AXES     4
#define CONTROLLER_NUM_MOTORS   2
#define CONTROLLER_MAX_RESPONSE 8

/* Axes of the DualShock and the analog joystick, and of the two NeGcons. */
#define CONTROLLER_AXIS_LEFT_X   0
#define CONTROLLER_AXIS_LEFT_Y   1
#define CONTROLLER_AXIS_RIGHT_X  2
#define CONTROLLER_AXIS_RIGHT_Y  3
#define CONTROLLER_AXIS_STEERING 0
#define CONTROLLER_AXIS_I        1
#define CONTROLLER_AXIS_II       2
#define CONTROLLER_AXIS_L        3

#define CONTROLLER_MOTOR_LARGE 0
#define CONTROLLER_MOTOR_SMALL 1

/* A button is its bit in what the console reads, where 0 is pressed; here
 * and in controller_set_buttons() 1 is. */
#define CONTROLLER_BUTTON_SELECT   (1u << 0)
#define CONTROLLER_BUTTON_L3       (1u << 1)
#define CONTROLLER_BUTTON_R3       (1u << 2)
#define CONTROLLER_BUTTON_START    (1u << 3)
#define CONTROLLER_BUTTON_UP       (1u << 4)
#define CONTROLLER_BUTTON_RIGHT    (1u << 5)
#define CONTROLLER_BUTTON_DOWN     (1u << 6)
#define CONTROLLER_BUTTON_LEFT     (1u << 7)
#define CONTROLLER_BUTTON_L2       (1u << 8)
#define CONTROLLER_BUTTON_R2       (1u << 9)
#define CONTROLLER_BUTTON_L1       (1u << 10)
#define CONTROLLER_BUTTON_R1       (1u << 11)
#define CONTROLLER_BUTTON_TRIANGLE (1u << 12)
#define CONTROLLER_BUTTON_CIRCLE   (1u << 13)
#define CONTROLLER_BUTTON_CROSS    (1u << 14)
#define CONTROLLER_BUTTON_SQUARE   (1u << 15)

#define CONTROLLER_NEGCON_BUTTON_R (1u << 11)
#define CONTROLLER_NEGCON_BUTTON_B (1u << 12)
#define CONTROLLER_NEGCON_BUTTON_A (1u << 13)

#define CONTROLLER_GUNCON_BUTTON_A       (1u << 3)
#define CONTROLLER_GUNCON_BUTTON_TRIGGER (1u << 13)
#define CONTROLLER_GUNCON_BUTTON_B       (1u << 14)

#define CONTROLLER_MOUSE_BUTTON_RIGHT (1u << 10)
#define CONTROLLER_MOUSE_BUTTON_LEFT  (1u << 11)

typedef struct controller
{
   uint32_t type;  /* CONTROLLER_TYPE_* */
   uint32_t index; /* the slot it is in */

   /* The DualShock and the NeGcon with rumble: where in the response the
    * command is, and which of its bytes drive the motors (-1 for none). */
   int32_t command_step;
   uint32_t response_length;
   int32_t rumble_config_large_motor_index;
   int32_t rumble_config_small_motor_index;

   /* Settings */
   float axis_scale;
   float steering_deadzone;
   float x_scale;
   float y_scale;
   uint32_t twist_response;

   /* The mouse reports how far the host's went since it was last asked. */
   int32_t last_host_position_x;
   int32_t last_host_position_y;

   uint16_t button_state; /* active low */
   uint16_t position_x;   /* where the light gun points */
   uint16_t position_y;

   uint8_t state; /* of the transfer; for the two above, the command */
   uint8_t axis_state[CONTROLLER_NUM_AXES];
   uint8_t rx_buffer[CONTROLLER_MAX_RESPONSE];
   uint8_t tx_buffer[CONTROLLER_MAX_RESPONSE];
   uint8_t rumble_config[6];
   uint8_t motor_state[CONTROLLER_NUM_MOTORS];
   uint8_t rumble_bias;
   uint8_t status_byte;
   int8_t delta_x;
   int8_t delta_y;

   bool analog_mode;
   bool analog_locked;
   bool analog_toggle_queued;
   bool dualshock_enabled;
   bool configuration_mode;
   bool force_analog;
   bool old_force_analog;
   bool analog_dpad_in_digital_mode;
   bool shoot_offscreen;

   /* Not used any more; save states have them. */
   uint8_t command_param;
   bool legacy_rumble_unlocked;
} controller_t;

/* NULL for a type there is none of. */
controller_t *controller_create(uint32_t type, uint32_t index);
void controller_destroy(controller_t *controller);
/* Reads the settings for the slot it is in. */
void controller_load_settings(controller_t *controller);

void controller_reset(controller_t *controller);
void controller_reset_transfer_state(controller_t *controller);
/* What the player is doing, such as the buttons held, stays as it is when a
 * state is loaded. */
bool controller_do_state(controller_t *controller, state_wrapper_t *sw);
/* One byte each way; returns whether the controller acknowledges. */
bool controller_transfer(controller_t *controller, uint8_t data_in, uint8_t *data_out);

/* All buttons at once: those in pressed are, the others are not. */
void controller_set_buttons(controller_t *controller, uint16_t pressed);
/* Reloading is done by shooting while pointing off the screen, so going
 * from one to the other works the trigger too. */
void controller_set_guncon_buttons(controller_t *controller, uint16_t pressed, bool shoot_offscreen);
/* The button or switch that goes between digital and analog mode. */
void controller_press_analog(controller_t *controller);
/* value is -1 to 1. */
void controller_set_axis(controller_t *controller, uint32_t axis, float value);

/* 0 to 1 */
float controller_vibration_strength(const controller_t *controller, uint32_t motor);

/* For cheats: the buttons held, or 0 for a light gun or mouse, and the axes
 * in the order they are sent, the first in the low byte. */
uint32_t controller_button_bits(const controller_t *controller);
bool controller_analog_input_bytes(const controller_t *controller, uint32_t *bytes);

RETRO_END_DECLS

#endif

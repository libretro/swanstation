#ifndef SWANSTATION_LIBRETRO_INPUT_H
#define SWANSTATION_LIBRETRO_INPUT_H

#include <libretro.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

extern retro_environment_t g_retro_environment_callback;
extern retro_input_poll_t g_retro_input_poll_callback;
extern retro_input_state_t g_retro_input_state_callback;

/* Asks the frontend what it offers. */
void libretro_input_init(void);
/* Polls the frontend once and hands what is held to the controllers. */
void libretro_input_update(void);

RETRO_END_DECLS

#endif

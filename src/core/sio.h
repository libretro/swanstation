#ifndef SWANSTATION_CORE_SIO_H
#define SWANSTATION_CORE_SIO_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

/* The serial port: nothing is ever connected to it. */
void sio_initialize(void);
void sio_reset(void);
bool sio_do_state(state_wrapper_t *sw);

uint32_t sio_read_register(uint32_t offset);
void sio_write_register(uint32_t offset, uint32_t value);

RETRO_END_DECLS

#endif

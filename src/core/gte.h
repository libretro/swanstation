#ifndef SWANSTATION_CORE_GTE_H
#define SWANSTATION_CORE_GTE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"
#include "gte_types.h"

/* A command, with the instruction it came from. */
typedef void (*gte_command_t)(gte_instruction_t inst);

RETRO_BEGIN_DECLS

void gte_initialize(void);
void gte_reset(void);
bool gte_do_state(state_wrapper_t *sw);
/* After the settings for it, or the size of the window, were changed. */
void gte_update_aspect_ratio(void);

/* Control registers come 32 after the data registers. */
uint32_t gte_read_register(uint32_t index);
void gte_write_register(uint32_t index, uint32_t value);

void gte_execute_instruction(uint32_t inst_bits);
/* What an instruction does, and how long the GTE is busy with it. NULL if it does nothing. */
gte_command_t gte_get_command(uint32_t inst_bits, TickCount *ticks);

RETRO_END_DECLS

#endif

#ifndef SWANSTATION_CORE_PAD_H
#define SWANSTATION_CORE_PAD_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"
#include "memory_card.h"

RETRO_BEGIN_DECLS

/* The controller and memory card ports, with their multitaps. */

/* Not idle while a byte is on the wire or its acknowledgement is awaited. */
extern uint32_t g_pad_state;
#define PAD_IS_TRANSMITTING() (g_pad_state != 0)

void pad_initialize(void);
void pad_shutdown(void);
void pad_reset(void);
bool pad_do_state(state_wrapper_t *sw);

/* A controller is a Controller object of the C++ side until those are
 * converted. The pad owns what it is given and destroys what it replaces. */
void *pad_get_controller(uint32_t slot);
void pad_set_controller(uint32_t slot, void *controller);
memory_card_t *pad_get_memory_card(uint32_t slot);
void pad_set_memory_card(uint32_t slot, memory_card_t *card);

/* base_index is the first of the four slots the multitap serves. */
void pad_set_multitap_enable(uint32_t multitap, bool enable, uint32_t base_index);

uint32_t pad_read_register(uint32_t offset);
void pad_write_register(uint32_t offset, uint32_t value);

RETRO_END_DECLS

#endif

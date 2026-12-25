#ifndef SWANSTATION_CORE_MDEC_H
#define SWANSTATION_CORE_MDEC_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

void mdec_initialize(void);
void mdec_shutdown(void);
void mdec_reset(void);
bool mdec_do_state(state_wrapper_t *sw);

uint32_t mdec_read_register(uint32_t offset);
void mdec_write_register(uint32_t offset, uint32_t value);

/* Returns how many words there were to read, which can be fewer. */
uint32_t mdec_dma_read(uint32_t *words, uint32_t word_count);
void mdec_dma_write(const uint32_t *words, uint32_t word_count);

RETRO_END_DECLS

#endif

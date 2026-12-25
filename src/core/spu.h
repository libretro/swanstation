#ifndef SWANSTATION_CORE_SPU_H
#define SWANSTATION_CORE_SPU_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

void spu_initialize(void);
void spu_cpu_clock_changed(void);
void spu_shutdown(void);
void spu_reset(void);
bool spu_do_state(state_wrapper_t *sw);

/* offset is from 1F801C00h. */
uint16_t spu_read_register(uint32_t offset);
void spu_write_register(uint32_t offset, uint16_t value);

void spu_dma_read(uint32_t *words, uint32_t word_count);
void spu_dma_write(const uint32_t *words, uint32_t word_count);

/* Runs the SPU up to the present. */
void spu_generate_pending_samples(void);

RETRO_END_DECLS

#endif

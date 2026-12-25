#ifndef SWANSTATION_CORE_DMA_H
#define SWANSTATION_CORE_DMA_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

enum
{
   DMA_CHANNEL_MDEC_IN  = 0,
   DMA_CHANNEL_MDEC_OUT = 1,
   DMA_CHANNEL_GPU      = 2,
   DMA_CHANNEL_CDROM    = 3,
   DMA_CHANNEL_SPU      = 4,
   DMA_CHANNEL_PIO      = 5,
   DMA_CHANNEL_OTC      = 6,
   DMA_CHANNEL_COUNT    = 7
};

void dma_initialize(void);
void dma_shutdown(void);
void dma_reset(void);
bool dma_do_state(state_wrapper_t *sw);

uint32_t dma_read_register(uint32_t offset);
void dma_write_register(uint32_t offset, uint32_t value);

/* A device has, or no longer has, data for its channel or room for more. */
void dma_set_request(uint32_t channel, bool request);

/* How long a linked-list or block transfer runs before the CPU gets a turn,
 * and for how long that turn is. */
void dma_set_max_slice_ticks(TickCount ticks);
void dma_set_halt_ticks(TickCount ticks);

RETRO_END_DECLS

#endif

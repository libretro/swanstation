#ifndef SWANSTATION_CORE_INTERRUPT_CONTROLLER_H
#define SWANSTATION_CORE_INTERRUPT_CONTROLLER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

enum
{
   INTERRUPT_VBLANK = 0,
   INTERRUPT_GPU    = 1,  /* through GP0(1Fh) */
   INTERRUPT_CDROM  = 2,
   INTERRUPT_DMA    = 3,
   INTERRUPT_TMR0   = 4,  /* system clock or dot clock */
   INTERRUPT_TMR1   = 5,  /* system clock or horizontal blank */
   INTERRUPT_TMR2   = 6,  /* system clock or an eighth of it */
   INTERRUPT_IRQ7   = 7,  /* a byte from a controller or memory card */
   INTERRUPT_SIO    = 8,
   INTERRUPT_SPU    = 9,
   INTERRUPT_IRQ10  = 10, /* light pen, PIO */
   INTERRUPT_COUNT  = 11
};

void interrupt_controller_initialize(void);
void interrupt_controller_reset(void);
bool interrupt_controller_do_state(state_wrapper_t *sw);

/* Interrupts are edge-triggered: one requested while it is masked still
 * shows in the status register. */
void interrupt_controller_request(uint32_t irq);

uint32_t interrupt_controller_read_register(uint32_t offset);
void interrupt_controller_write_register(uint32_t offset, uint32_t value);

RETRO_END_DECLS

#endif

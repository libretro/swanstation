#ifndef SWANSTATION_CORE_C_BRIDGE_H
#define SWANSTATION_CORE_C_BRIDGE_H

/* What the units written in C call in the ones that are still C++. Each
 * entry goes to its own unit's header when that unit is converted. */

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

/* Bus */
extern uint8_t *g_ram;      /* 2 to 8 MB */
extern uint32_t g_ram_mask; /* the address bits in use */

/* Marks the code compiled from word_count words at address as stale. */
void cpu_code_cache_invalidate_code_pages(PhysicalMemoryAddress address, uint32_t word_count);

/* System and settings */
/* The longest the CPU runs before the events do, with overclocking applied. */
TickCount system_max_slice_ticks(void);
TickCount system_ticks_per_second(void);
TickCount system_scale_ticks_to_overclock(TickCount ticks);
/* Without overclocking this is ticks, and remainder is left alone. */
TickCount system_unscale_ticks_to_overclock(TickCount ticks, TickCount *remainder);
TickCount settings_dma_max_slice_ticks(void);
TickCount settings_dma_halt_ticks(void);
bool settings_use_old_mdec_routines(void);

/* GPU */
bool gpu_is_crtc_scanline_pending(void);
void gpu_synchronize_crtc(void);
void gpu_dma_read(uint32_t *words, uint32_t word_count);
/* Feeds word_count words of RAM, from address on in steps of increment, to GP0. */
void gpu_dma_write_ram(uint32_t address, uint32_t increment, uint32_t mask, uint32_t word_count);

/* Controllers: each is a Controller object. The type is 0 for none. */
void controller_destroy(void *controller);
void controller_reset(void *controller);
void controller_reset_transfer_state(void *controller);
/* One byte each way; returns whether the controller acknowledges. */
bool controller_transfer(void *controller, uint8_t data_in, uint8_t *data_out);
uint32_t controller_type_of(void *controller);
bool controller_do_state(void *controller, state_wrapper_t *sw);
/* Reads or writes the state of a controller of a type that is not plugged
 * into port index. */
bool controller_do_state_of_type(uint32_t type, uint32_t index, state_wrapper_t *sw);

/* CD-ROM and SPU */
void cdrom_dma_read(uint32_t *words, uint32_t word_count);
void spu_dma_read(uint32_t *words, uint32_t word_count);
void spu_dma_write(const uint32_t *words, uint32_t word_count);

RETRO_END_DECLS

#endif

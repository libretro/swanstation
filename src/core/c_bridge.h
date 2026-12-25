#ifndef SWANSTATION_CORE_C_BRIDGE_H
#define SWANSTATION_CORE_C_BRIDGE_H

/* What the units written in C call in the ones that are still C++. Each
 * entry goes to its own unit's header when that unit is converted. */

#include <stddef.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

/* CPU */
void cpu_initialize(void);
void cpu_shutdown(void);
void cpu_reset(void);
bool cpu_do_state(state_wrapper_t *sw);
/* Until the frame is done, in the mode the settings say. */
void cpu_execute(void);
void cpu_raise_exception(uint32_t excode);
/* With the bits of cause that say which exception it is, at epc. */
void cpu_raise_exception_at(uint32_t cause, uint32_t epc);
/* After RAM was moved. */
void cpu_update_fastmem_base(void);

void cpu_code_cache_initialize(void);
void cpu_code_cache_shutdown(void);
/* After the execution mode or the settings for memory accesses were changed. */
void cpu_code_cache_reinitialize(void);
void cpu_code_cache_flush(void);
/* Blocks are checked against RAM before they run again. */
void cpu_code_cache_invalidate_all(void);
/* Marks the code compiled from a page of RAM as stale. */
void cpu_code_cache_invalidate_page(uint32_t page_index);
/* Marks the code compiled from word_count words at address as stale. */
void cpu_code_cache_invalidate_code_pages(PhysicalMemoryAddress address, uint32_t word_count);

void gte_update_aspect_ratio(void);

void pgxp_initialize(void);
void pgxp_reset(void);
void pgxp_shutdown(void);
/* The vertex value came from address and is at x, y with the drawing offset. Gives where it was before it was
 * rounded, or just that. True if it has a W as well; w is 1 without. */
bool pgxp_get_precise_vertex(uint32_t address, uint32_t value, int32_t x, int32_t y, float *precise_x,
      float *precise_y, float *w);

RETRO_END_DECLS

#endif

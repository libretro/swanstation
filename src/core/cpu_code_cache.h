#ifndef SWANSTATION_CORE_CPU_CODE_CACHE_H
#define SWANSTATION_CORE_CPU_CODE_CACHE_H

#include <retro_common_api.h>

#include "c_types.h"

RETRO_BEGIN_DECLS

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

/* Until the frame is done, by interpreting blocks. */
void cpu_code_cache_execute(void);
#ifdef WITH_RECOMPILER
/* The same with blocks that were compiled. */
void cpu_code_cache_execute_recompiler(void);
#endif

RETRO_END_DECLS

#endif

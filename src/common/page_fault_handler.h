#ifndef SWANSTATION_COMMON_PAGE_FAULT_HANDLER_H
#define SWANSTATION_COMMON_PAGE_FAULT_HANDLER_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Returns true when the fault was dealt with and the faulting
 * instruction can be run again. Called from the fault context. */
typedef bool (*page_fault_callback_t)(void *exception_pc, void *fault_address, bool is_write);

/* One handler at a time. */
bool page_fault_handler_install(page_fault_callback_t callback);
bool page_fault_handler_remove(void);

RETRO_END_DECLS

#endif

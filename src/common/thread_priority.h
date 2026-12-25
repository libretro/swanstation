#ifndef SWANSTATION_COMMON_THREAD_PRIORITY_H
#define SWANSTATION_COMMON_THREAD_PRIORITY_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The calling thread gives way to the others from here on, as something that
 * works in the background should. It is fine to go on where the system does
 * not let it, which is false. */
bool thread_lower_priority(void);

RETRO_END_DECLS

#endif

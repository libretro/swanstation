#ifndef SWANSTATION_COMMON_SWITCH_HOST_H
#define SWANSTATION_COMMON_SWITCH_HOST_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

/* What the recompiler needs of the Switch and the Switch 2. SWITCH_HOST_TEST is
 * this on Linux, on a system of the tests' own (tests/switch). */
#if defined(__SWITCH__) || defined(SWITCH_HOST_TEST)
#define HOST_SWITCH 1

RETRO_BEGIN_DECLS

/* Memory for one buffer of code: where it runs, or NULL if the system has
 * none to give. It is written *write_offset further on, and what was written
 * is not what runs before it was published. */
void *switch_code_make(size_t size, ptrdiff_t *write_offset);
void  switch_code_free(void);
void  switch_code_publish(void *address, size_t size);

RETRO_END_DECLS

#endif
#endif

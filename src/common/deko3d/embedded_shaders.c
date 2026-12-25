#include "embedded_shaders.h"

/* The Switch 2's GPU runs other code than the Switch's. */
#ifdef __SWITCH2__
#include "embedded_dksh2/table.inc"
#else
#include "embedded_dksh/table.inc"
#endif

#ifndef SWANSTATION_CORE_EXE_LOADER_H
#define SWANSTATION_CORE_EXE_LOADER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"

RETRO_BEGIN_DECLS

/* Programs that run without a disc: PS-EXE files, and PSF files, which are
 * compressed ones with music in them. */

/* DISC_REGION_OTHER if the file does not say, or is none. */
DiscRegion exe_region(const char *path);
DiscRegion psf_region(const char *path);

/* Puts the program into RAM, along with the libps.exe next to it or the
 * libraries it names, and has the BIOS start it. */
bool exe_load(const char *path);
bool psf_load(const char *path);

RETRO_END_DECLS

#endif

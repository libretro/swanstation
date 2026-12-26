#ifndef SWANSTATION_CORE_BIOS_H
#define SWANSTATION_CORE_BIOS_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"

RETRO_BEGIN_DECLS

#define BIOS_BASE     0x1FC00000u
#define BIOS_SIZE     0x80000u
#define BIOS_MASK     (BIOS_SIZE - 1u)
/* The files of these start with a BIOS of the usual size. */
#define BIOS_SIZE_PS2 0x400000u
#define BIOS_SIZE_PS3 0x3E66F0u

typedef struct bios_info
{
   const char   *description;
   ConsoleRegion region; /* CONSOLE_REGION_AUTO: any */
   bool          patch_compatible;
   uint8_t       hash[16]; /* MD5 */
} bios_info_t;

/* The first BIOS_SIZE bytes of a file, which has to have one of the sizes above. */
bool bios_load_image(const char *path, uint8_t *image);

/* All images are BIOS_SIZE bytes. NULL if it is not a known one. */
const bios_info_t *bios_info(const uint8_t *image);

/* Reads one for the region from a directory, or else the first known one of another region. False if there is
 * none, and what is in image then is no use. */
bool bios_find_image(ConsoleRegion region, const char *directory, uint8_t *image);

/* Skips the BIOS's intro; false if this one cannot be patched. */
bool bios_patch_fast_boot(uint8_t *image);
/* Starts the program at pc in place of the BIOS's shell; false if it is not known where that is started. */
bool bios_patch_for_exe(uint8_t *image, uint32_t pc, uint32_t gp, uint32_t sp, uint32_t fp);

RETRO_END_DECLS

#endif

#ifndef SWANSTATION_CORE_RESOURCES_H
#define SWANSTATION_CORE_RESOURCES_H

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Adapted from https://icons8.com/icon/15970/target */
#define CROSSHAIR_IMAGE_WIDTH  96
#define CROSSHAIR_IMAGE_HEIGHT 96
extern const uint32_t g_crosshair_image[CROSSHAIR_IMAGE_WIDTH * CROSSHAIR_IMAGE_HEIGHT];

RETRO_END_DECLS

#endif

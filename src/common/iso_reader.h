#ifndef SWANSTATION_COMMON_ISO_READER_H
#define SWANSTATION_COMMON_ISO_READER_H

#include "cd_image.h"

RETRO_BEGIN_DECLS

#define ISO_SECTOR_SIZE 2048

/* The ISO 9660 file system of one track of an image. */
typedef struct iso_reader
{
   cd_image_t *image;
   uint32_t    track_number;
   /* The primary volume descriptor, as it is on the disc. */
   uint8_t     pvd[ISO_SECTOR_SIZE];
} iso_reader_t;

bool iso_reader_open(iso_reader_t *iso, cd_image_t *image, uint32_t track_number);

/* The contents of a file in a buffer the caller frees; *data is NULL for an empty file. */
bool iso_reader_read_file(iso_reader_t *iso, const char *path, uint8_t **data, uint32_t *size);

RETRO_END_DECLS

#endif

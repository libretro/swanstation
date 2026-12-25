#ifndef SWANSTATION_COMMON_FILE_VIEW_H
#define SWANSTATION_COMMON_FILE_VIEW_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <streams/file_stream.h>

RETRO_BEGIN_DECLS

/* A whole file, read-only, for as long as it is held: the VFS's mapping of it
 * where there is one, so nothing is read or copied ahead of use, and a
 * buffer read once otherwise. */
typedef struct file_view
{
   const uint8_t *data;
   size_t         size;
   RFILE         *mapping; /* the handle that owns the mapping, or NULL */
   void          *buffer;  /* the malloc'd contents when there is no mapping */
} file_view_t;

/* False, with nothing to close, when the file cannot be read. */
bool file_view_open(file_view_t *view, const char *path);
void file_view_close(file_view_t *view);

RETRO_END_DECLS

#endif

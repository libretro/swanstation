#include "file_view.h"

#include <stdlib.h>

bool file_view_open(file_view_t *view, const char *path)
{
   void *data   = NULL;
   int64_t size = 0;

   view->data    = NULL;
   view->size    = 0;
   view->mapping = NULL;
   view->buffer  = NULL;

   if (!filestream_read_file_or_map(path, &data, &size, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS, &view->mapping))
      return false;

   if (!view->mapping)
      view->buffer = data;

   if (size < 0 || (uint64_t)size > (size_t)-1)
   {
      file_view_close(view);
      return false;
   }

   view->data = (const uint8_t*)data;
   view->size = (size_t)size;
   return true;
}

void file_view_close(file_view_t *view)
{
   if (view->mapping)
      filestream_close(view->mapping);
   else
      free(view->buffer);

   view->data    = NULL;
   view->size    = 0;
   view->mapping = NULL;
   view->buffer  = NULL;
}

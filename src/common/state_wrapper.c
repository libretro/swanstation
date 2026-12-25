#include "state_wrapper.h"

#include <stdlib.h>
#include <string.h>

#include "log.h"

void state_stream_init_fixed(state_stream_t *stream, void *memory, size_t size)
{
   stream->data      = (uint8_t*)memory;
   stream->position  = 0;
   stream->size      = size;
   stream->capacity  = size;
   stream->growable  = false;
   stream->read_only = false;
}

void state_stream_init_read_only(state_stream_t *stream, const void *memory, size_t size)
{
   state_stream_init_fixed(stream, (void*)memory, size);
   stream->read_only = true;
}

bool state_stream_init_growable(state_stream_t *stream, size_t initial_capacity)
{
   if (initial_capacity < 64)
      initial_capacity = 64;

   stream->data      = (uint8_t*)malloc(initial_capacity);
   stream->position  = 0;
   stream->size      = 0;
   stream->capacity  = stream->data ? initial_capacity : 0;
   stream->growable  = true;
   stream->read_only = false;
   return stream->data != NULL;
}

void state_stream_free(state_stream_t *stream)
{
   if (stream->growable)
      free(stream->data);
   memset(stream, 0, sizeof(*stream));
}

state_stream_t *state_stream_new(size_t initial_capacity)
{
   state_stream_t *stream = (state_stream_t*)malloc(sizeof(*stream));
   if (stream && !state_stream_init_growable(stream, initial_capacity))
   {
      free(stream);
      stream = NULL;
   }
   return stream;
}

void state_stream_delete(state_stream_t *stream)
{
   if (stream)
   {
      state_stream_free(stream);
      free(stream);
   }
}

bool state_stream_read(state_stream_t *stream, void *data, size_t length)
{
   if (length > (stream->size - stream->position))
   {
      stream->position = stream->size;
      return false;
   }

   /* Nothing to copy may come with no pointer to copy it to. */
   if (length)
   {
      memcpy(data, stream->data + stream->position, length);
      stream->position += length;
   }
   return true;
}

bool state_stream_write(state_stream_t *stream, const void *data, size_t length)
{
   if (stream->read_only)
      return false;
   if (!length)
      return true;

   if (length > (stream->capacity - stream->position))
   {
      size_t   capacity = stream->capacity;
      uint8_t *grown;

      if (!stream->growable || !stream->data)
         return false;

      /* Doubled until it fits. */
      while (length > (capacity - stream->position))
      {
         if (capacity > ((size_t)-1) / 2)
            return false;
         capacity *= 2;
      }
      if (!(grown = (uint8_t*)realloc(stream->data, capacity)))
         return false;
      stream->data     = grown;
      stream->capacity = capacity;
   }

   memcpy(stream->data + stream->position, data, length);
   stream->position += length;
   if (stream->size < stream->position)
      stream->size = stream->position;
   return true;
}

bool state_stream_seek(state_stream_t *stream, size_t position)
{
   if (position > stream->size)
      return false;
   stream->position = position;
   return true;
}

void state_do_bytes(state_wrapper_t *sw, void *data, size_t length)
{
   if (sw->reading)
   {
      if (sw->error || !state_stream_read(sw->stream, data, length))
      {
         sw->error = true;
         if (length)
            memset(data, 0, length);
      }
   }
   else if (!sw->error)
      sw->error = !state_stream_write(sw->stream, data, length);
}

void state_do_bool(state_wrapper_t *sw, bool *value)
{
   uint8_t byte = *value ? 1 : 0;
   state_do_bytes(sw, &byte, 1);
   if (sw->reading)
      *value = (byte != 0);
}

bool state_check_read_count(state_wrapper_t *sw, uint32_t count)
{
   if (sw->error || count > (sw->stream->size - sw->stream->position))
   {
      sw->error = true;
      return false;
   }
   return true;
}

void state_do_cstring(state_wrapper_t *sw, char *buffer, uint32_t buffer_size)
{
   uint32_t length = sw->reading ? 0 : (uint32_t)strlen(buffer);

   STATE_DO(sw, length);
   if (!sw->reading)
   {
      state_do_bytes(sw, buffer, length);
      return;
   }

   if (length >= buffer_size)
      sw->error = true;
   if (sw->error)
   {
      buffer[0] = '\0';
      return;
   }

   state_do_bytes(sw, buffer, length);
   buffer[length] = '\0';
}

bool state_do_marker(state_wrapper_t *sw, const char *marker)
{
   char file_value[64];

   if (!sw->reading)
   {
      uint32_t length = (uint32_t)strlen(marker);
      STATE_DO(sw, length);
      if (!sw->error)
         sw->error = !state_stream_write(sw->stream, marker, length);
      return !sw->error;
   }

   state_do_cstring(sw, file_value, sizeof(file_value));
   if (sw->error)
      return false;
   if (strcmp(file_value, marker) == 0)
      return true;

   Log_Writef("StateWrapper", "DoMarker", LOGLEVEL_ERROR, "Marker mismatch at offset %lu: found '%s' expected '%s'",
         (unsigned long)sw->stream->position, file_value, marker);
   return false;
}

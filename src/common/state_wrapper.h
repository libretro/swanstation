#ifndef SWANSTATION_COMMON_STATE_WRAPPER_H
#define SWANSTATION_COMMON_STATE_WRAPPER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* A block of memory read or written front to back: the caller's, or one of
 * its own that grows as it is written. */
typedef struct state_stream
{
   uint8_t *data;
   size_t   position;
   size_t   size;     /* bytes that hold something */
   size_t   capacity;
   bool     growable; /* owns data */
   bool     read_only;
} state_stream_t;

/* Over size bytes of the caller's memory, all of which count as written. */
void state_stream_init_fixed(state_stream_t *stream, void *memory, size_t size);
void state_stream_init_read_only(state_stream_t *stream, const void *memory, size_t size);
/* Empty, with room for initial_capacity bytes before it has to grow. */
bool state_stream_init_growable(state_stream_t *stream, size_t initial_capacity);
void state_stream_free(state_stream_t *stream);
/* A growable stream allocated along with its first block. */
state_stream_t *state_stream_new(size_t initial_capacity);
void            state_stream_delete(state_stream_t *stream);

/* All of length bytes, or nothing. */
bool state_stream_read(state_stream_t *stream, void *data, size_t length);
bool state_stream_write(state_stream_t *stream, const void *data, size_t length);
/* Anywhere up to the end of what was written. */
bool state_stream_seek(state_stream_t *stream, size_t position);

/* Saves or loads the pieces of a state through one stream. After an error
 * nothing more is read or written, and what is read comes back as zero. */
typedef struct state_wrapper
{
   state_stream_t *stream;
   uint32_t        version;
   bool            reading;
   bool            error;
} state_wrapper_t;

#define STATE_WRAPPER_INIT(wrapper, stream_, reading_, version_) \
   ((wrapper)->stream = (stream_), (wrapper)->version = (version_), (wrapper)->reading = (reading_), \
    (wrapper)->error = false)

void state_do_bytes(state_wrapper_t *sw, void *data, size_t length);
/* One byte; anything but zero reads as true. */
void state_do_bool(state_wrapper_t *sw, bool *value);
/* A 32-bit length and that many characters, into a buffer of buffer_size
 * bytes that ends up terminated. Reading a longer string is an error. */
void state_do_cstring(state_wrapper_t *sw, char *buffer, uint32_t buffer_size);
/* Writes the marker, or reads one and says whether it is this one. */
bool state_do_marker(state_wrapper_t *sw, const char *marker);
/* Reading: false, and the error set, when count bytes are not left in the stream. */
bool state_check_read_count(state_wrapper_t *sw, uint32_t count);

/* A value, or an array of them, stored as the bytes it is made of. */
#define STATE_DO(sw, value)             state_do_bytes((sw), &(value), sizeof(value))
#define STATE_DO_ARRAY(sw, ptr, count)  state_do_bytes((sw), (ptr), (size_t)(count) * sizeof(*(ptr)))

/* For what a state older than version_introduced does not hold. */
#define STATE_DO_EX(sw, value, version_introduced, default_value) \
   do \
   { \
      if ((sw)->version < (version_introduced)) \
         (value) = (default_value); \
      else \
         STATE_DO(sw, value); \
   } while (0)
#define STATE_DO_BOOL_EX(sw, value, version_introduced, default_value) \
   do \
   { \
      if ((sw)->version < (version_introduced)) \
         (value) = (default_value); \
      else \
         state_do_bool((sw), &(value)); \
   } while (0)

RETRO_END_DECLS

#endif

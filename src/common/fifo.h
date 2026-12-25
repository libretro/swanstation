#ifndef SWANSTATION_COMMON_FIFO_H
#define SWANSTATION_COMMON_FIFO_H

#include <stdint.h>
#include <string.h>

#include <retro_inline.h>

#include "state_wrapper.h"

/* A queue of a fixed number of values kept in place:
 *
 *    static FIFO_DECLARE(uint16_t, 512) s_words;
 *
 * The macros take the queue itself, not a pointer to it. */

typedef struct fifo_header
{
   uint32_t head; /* the oldest value */
   uint32_t tail; /* where the next one goes */
   uint32_t size;
} fifo_header_t;

#define FIFO_DECLARE(type, capacity) \
   struct \
   { \
      fifo_header_t h; \
      type          data[capacity]; \
   }

#define FIFO_CAPACITY(f) ((uint32_t)(sizeof((f).data) / sizeof((f).data[0])))
#define FIFO_SIZE(f)     ((f).h.size)
#define FIFO_SPACE(f)    (FIFO_CAPACITY(f) - (f).h.size)
#define FIFO_IS_EMPTY(f) ((f).h.size == 0)
#define FIFO_IS_FULL(f)  ((f).h.size == FIFO_CAPACITY(f))
#define FIFO_CLEAR(f)    ((f).h.head = (f).h.tail = (f).h.size = 0)

/* None of these check for room or for values: the caller has. */
#define FIFO_PUSH(f, value) \
   ((f).data[(f).h.tail] = (value), (f).h.tail = ((f).h.tail + 1) % FIFO_CAPACITY(f), (f).h.size++)
/* The value offset places behind the oldest. */
#define FIFO_PEEK(f, offset) ((f).data[((f).h.head + (offset)) % FIFO_CAPACITY(f)])
#define FIFO_REMOVE(f, count) \
   ((f).h.head = ((f).h.head + (count)) % FIFO_CAPACITY(f), (f).h.size -= (count))
/* An expression with the oldest value, which it removes. */
#define FIFO_POP(f) \
   ((f).h.size--, (f).h.head = ((f).h.head + 1) % FIFO_CAPACITY(f), \
    (f).data[((f).h.head + FIFO_CAPACITY(f) - 1) % FIFO_CAPACITY(f)])

/* count values to or from memory, as one or two block copies. */
#define FIFO_PUSH_RANGE(f, src, count) \
   fifo_push_range(&(f).h, (f).data, sizeof((f).data[0]), FIFO_CAPACITY(f), (src), (count))
#define FIFO_POP_RANGE(f, dst, count) \
   fifo_pop_range(&(f).h, (f).data, sizeof((f).data[0]), FIFO_CAPACITY(f), (dst), (count))

/* In a save state: the number of values, then the values from the oldest on. */
#define FIFO_DO_STATE(sw, f) \
   fifo_do_state((sw), &(f).h, (f).data, sizeof((f).data[0]), FIFO_CAPACITY(f))

static INLINE void fifo_push_range(fifo_header_t *h, void *data, size_t element_size, uint32_t capacity,
      const void *src, uint32_t count)
{
   const uint32_t before_end = capacity - h->tail;
   const uint32_t first      = (count > before_end) ? before_end : count;

   memcpy((uint8_t*)data + h->tail * element_size, src, first * element_size);
   if (count > first)
      memcpy(data, (const uint8_t*)src + first * element_size, (count - first) * element_size);
   h->tail  = (h->tail + count) % capacity;
   h->size += count;
}

static INLINE void fifo_pop_range(fifo_header_t *h, const void *data, size_t element_size, uint32_t capacity,
      void *dst, uint32_t count)
{
   const uint32_t before_end = capacity - h->head;
   const uint32_t first      = (count > before_end) ? before_end : count;

   memcpy(dst, (const uint8_t*)data + h->head * element_size, first * element_size);
   if (count > first)
      memcpy((uint8_t*)dst + first * element_size, data, (count - first) * element_size);
   h->head  = (h->head + count) % capacity;
   h->size -= count;
}

static INLINE void fifo_do_state(state_wrapper_t *sw, fifo_header_t *h, void *data, size_t element_size,
      uint32_t capacity)
{
   uint32_t size = h->size;

   STATE_DO(sw, size);
   if (sw->reading)
   {
      h->head = h->tail = h->size = 0;
      if (sw->error || size > capacity)
      {
         sw->error = true;
         return;
      }
      state_do_bytes(sw, data, size * element_size);
      h->tail = size % capacity;
      h->size = size;
   }
   else
   {
      const uint32_t before_end = capacity - h->head;
      const uint32_t first      = (size > before_end) ? before_end : size;

      state_do_bytes(sw, (uint8_t*)data + h->head * element_size, first * element_size);
      if (size > first)
         state_do_bytes(sw, data, (size - first) * element_size);
   }
}

#endif

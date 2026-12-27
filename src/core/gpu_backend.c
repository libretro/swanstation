#include "gpu_backend.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <retro_spsc.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "common/log.h"
#include "gpu.h"
#include "gpu_sw_backend.h"
#include "settings.h"

/* Bytes in the queue. */
#define COMMAND_QUEUE_SIZE    (4 * 1024 * 1024)
#define THRESHOLD_TO_WAKE_GPU 256
/* How often the thread looks for more work after a batch before it sleeps, unless a sync allowed that. */
#define SPIN_ITERATIONS       16384

/* Without a thread there is one command at a time. The longest is a poly-line: the vertices of one in progress
 * from a state, a word each, and then a full FIFO. */
#define MAX_LINE_VERTICES  (GPU_MAX_POLYLINE_VERTICES * 2u + GPU_FIFO_SIZE * 2u)
#define LOCAL_COMMAND_SIZE (sizeof(gpu_line_command_t) + MAX_LINE_VERTICES * sizeof(gpu_line_vertex_t))

#define COMMAND_WRAPAROUND       0
#define COMMAND_SYNC             1
#define COMMAND_FILL_VRAM        2
#define COMMAND_UPDATE_VRAM      3
#define COMMAND_COPY_VRAM        4
#define COMMAND_SET_DRAWING_AREA 5
#define COMMAND_DRAW_POLYGON     6
#define COMMAND_DRAW_RECTANGLE   7
#define COMMAND_DRAW_LINES       8
#define COMMAND_LOAD_PALETTE     9

typedef struct sync_command
{
   gpu_command_t header;
   bool          allow_sleep;
} sync_command_t;

typedef struct fill_vram_command
{
   gpu_command_t header;
   uint32_t      position;
   uint32_t      size;
   uint32_t      color;
} fill_vram_command_t;

typedef struct update_vram_command
{
   gpu_command_t header;
   uint32_t      position;
   uint32_t      size;
   uint16_t      data[2]; /* all the pixels there are */
} update_vram_command_t;

typedef struct copy_vram_command
{
   gpu_command_t header;
   uint32_t      source;
   uint32_t      destination;
   uint32_t      size;
} copy_vram_command_t;

typedef struct load_palette_command
{
   gpu_command_t header;
   uint32_t      palette;
} load_palette_command_t;

typedef struct drawing_area_command
{
   gpu_command_t header;
   gpu_rect_t    area;
} drawing_area_command_t;

static const char s_channel[] = "GPUBackend";

/* Only with a thread. Commands are built in place; one never straddles the end. */
static retro_spsc_t       s_ring;
static retro_eventcount_t s_work;
static retro_eventcount_t s_space;
static retro_eventcount_t s_sync;
static retro_atomic_int_t s_quit;
static retro_atomic_int_t s_syncs_done;
static sthread_t         *s_thread;

/* The side that queues. */
static size_t   s_notified_head;
static int      s_syncs_queued;
/* The place for a command without a thread. */
static uint8_t *s_local_command;

/* The thread */

static void handle_command(const gpu_command_t *command)
{
   switch (command->type)
   {
      case COMMAND_FILL_VRAM:
      {
         const fill_vram_command_t *fill = (const fill_vram_command_t*)command;
         gpu_sw_fill_vram(fill->position, fill->size, fill->color, command->params);
         break;
      }

      case COMMAND_UPDATE_VRAM:
      {
         const update_vram_command_t *update = (const update_vram_command_t*)command;
         gpu_sw_update_vram(update->position, update->size, update->data, command->params);
         break;
      }

      case COMMAND_COPY_VRAM:
      {
         const copy_vram_command_t *copy = (const copy_vram_command_t*)command;
         gpu_sw_copy_vram(copy->source, copy->destination, copy->size, command->params);
         break;
      }

      case COMMAND_LOAD_PALETTE:
         gpu_sw_load_palette(((const load_palette_command_t*)command)->palette);
         break;

      case COMMAND_SET_DRAWING_AREA:
         gpu_sw_set_drawing_area(&((const drawing_area_command_t*)command)->area);
         break;

      case COMMAND_DRAW_POLYGON:
         gpu_sw_draw_polygon((const gpu_polygon_command_t*)command);
         break;

      case COMMAND_DRAW_RECTANGLE:
         gpu_sw_draw_rectangle((const gpu_rectangle_command_t*)command);
         break;

      case COMMAND_DRAW_LINES:
         gpu_sw_draw_lines((const gpu_line_command_t*)command);
         break;

      default:
         break;
   }
}

static void gpu_thread(void *userdata)
{
   bool allow_sleep = true;

   (void)userdata;

   for (;;)
   {
      const void    *data;
      const uint8_t *base;
      size_t         offset;
      const size_t   available = retro_spsc_read_begin(&s_ring, &data);

      if (available == 0)
      {
         if (!allow_sleep)
         {
            unsigned i;
            for (i = 0; i < SPIN_ITERATIONS && retro_spsc_read_avail(&s_ring) == 0; i++)
               retro_cpu_relax();
            allow_sleep = true;
            continue;
         }

         if (retro_atomic_load_acquire_int(&s_quit))
            break;

         {
            const int key = retro_eventcount_prepare_wait(&s_work);
            if (retro_spsc_read_avail(&s_ring) != 0 || retro_atomic_load_acquire_int(&s_quit))
               retro_eventcount_cancel_wait(&s_work);
            else
               retro_eventcount_commit_wait(&s_work, key);
         }
         continue;
      }

      allow_sleep = false;
      base        = (const uint8_t*)data;
      for (offset = 0; offset < available;)
      {
         const gpu_command_t *command = (const gpu_command_t*)(base + offset);
         offset += command->size;

         if (command->type == COMMAND_SYNC)
         {
            allow_sleep = ((const sync_command_t*)command)->allow_sleep;
            retro_atomic_fetch_add_int(&s_syncs_done, 1);
            retro_eventcount_notify(&s_sync);
         }
         else
            handle_command(command);
      }

      retro_spsc_read_end(&s_ring, available);
      retro_eventcount_notify(&s_space);
   }
}

static void wake_thread(void)
{
   s_notified_head = retro_atomic_load_relaxed_size(&s_ring.head);
   retro_eventcount_notify(&s_work);
}

static void start_thread(void)
{
   const char *error = "GPU thread unavailable, rendering on the CPU thread";

   if (retro_spsc_init(&s_ring, COMMAND_QUEUE_SIZE))
   {
      if (retro_eventcount_init(&s_work))
      {
         if (retro_eventcount_init(&s_space))
         {
            if (retro_eventcount_init(&s_sync))
            {
               s_notified_head = 0;
               s_syncs_queued  = 0;
               retro_atomic_int_init(&s_syncs_done, 0);
               retro_atomic_int_init(&s_quit, 0);
               if ((s_thread = sthread_create(gpu_thread, NULL)))
                  return;
               error = "Failed to create GPU thread, rendering on the CPU thread";
               retro_eventcount_free(&s_sync);
            }
            retro_eventcount_free(&s_space);
         }
         retro_eventcount_free(&s_work);
      }
      retro_spsc_free(&s_ring);
   }
   Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, error);
}

static void stop_thread(void)
{
   if (!s_thread)
      return;

   retro_atomic_store_release_int(&s_quit, 1);
   wake_thread();
   sthread_join(s_thread);
   s_thread = NULL;
   retro_eventcount_free(&s_sync);
   retro_eventcount_free(&s_space);
   retro_eventcount_free(&s_work);
   retro_spsc_free(&s_ring);
}

/* The queue */

static void wait_for_space(size_t size)
{
   const size_t head = retro_atomic_load_relaxed_size(&s_ring.head);

   wake_thread();
   for (;;)
   {
      int key;
      s_ring.cached_tail = retro_atomic_load_acquire_size(&s_ring.tail);
      if (s_ring.capacity - (head - s_ring.cached_tail) >= size)
         return;

      key                = retro_eventcount_prepare_wait(&s_space);
      s_ring.cached_tail = retro_atomic_load_acquire_size(&s_ring.tail);
      if (s_ring.capacity - (head - s_ring.cached_tail) >= size)
      {
         retro_eventcount_cancel_wait(&s_space);
         return;
      }
      retro_eventcount_commit_wait(&s_space, key);
   }
}

/* Room for size bytes, with the header filled in. Without a thread size is at most LOCAL_COMMAND_SIZE. */
static void *new_command(uint32_t type, size_t size, uint32_t params)
{
   gpu_command_t *command;

   /* The next one has to be aligned. */
   size = (size + 3u) & ~(size_t)3u;

   if (!s_thread)
      command = (gpu_command_t*)s_local_command;
   else
   {
      for (;;)
      {
         const size_t head   = retro_atomic_load_relaxed_size(&s_ring.head);
         const size_t offset = head & (s_ring.capacity - 1u);
         const size_t to_end = s_ring.capacity - offset;
         /* There is always room left for a marker in front of the end. */
         const bool   wrap   = size + sizeof(gpu_command_t) > to_end;
         const size_t needed = wrap ? to_end : size;

         if (s_ring.capacity - (head - s_ring.cached_tail) < needed)
         {
            s_ring.cached_tail = retro_atomic_load_acquire_size(&s_ring.tail);
            if (s_ring.capacity - (head - s_ring.cached_tail) < needed)
            {
               wait_for_space(needed);
               continue;
            }
         }

         command = (gpu_command_t*)(s_ring.buffer + offset);
         if (!wrap)
            break;

         command->type   = COMMAND_WRAPAROUND;
         command->size   = (uint32_t)to_end;
         command->params = 0;
         retro_spsc_write_end(&s_ring, to_end);
      }
   }

   command->type   = (uint8_t)type;
   command->size   = (uint32_t)size;
   command->params = (uint8_t)params;
   return command;
}

static void push_command(const gpu_command_t *command)
{
   if (!s_thread)
   {
      handle_command(command);
      return;
   }

   retro_spsc_write_end(&s_ring, command->size);
   if (retro_atomic_load_relaxed_size(&s_ring.head) - s_notified_head >= THRESHOLD_TO_WAKE_GPU)
      wake_thread();
}

void gpu_backend_sync(bool allow_sleep)
{
   sync_command_t *command;
   int             ticket;

   if (!s_thread)
      return;

   command              = (sync_command_t*)new_command(COMMAND_SYNC, sizeof(sync_command_t), 0);
   command->allow_sleep = allow_sleep;
   push_command(&command->header);
   /* They wrap around rather than overflow. */
   s_syncs_queued = ticket = (int)((unsigned)s_syncs_queued + 1u);
   wake_thread();

   for (;;)
   {
      int key;
      if (retro_atomic_load_acquire_int(&s_syncs_done) == ticket)
         return;

      key = retro_eventcount_prepare_wait(&s_sync);
      if (retro_atomic_load_acquire_int(&s_syncs_done) == ticket)
      {
         retro_eventcount_cancel_wait(&s_sync);
         return;
      }
      retro_eventcount_commit_wait(&s_sync, key);
   }
}

bool gpu_backend_start(bool threaded)
{
   static const gpu_rect_t nothing = { 0, 0, 0, 0 };

   if (!s_local_command && !(s_local_command = (uint8_t*)malloc(LOCAL_COMMAND_SIZE)))
      return false;

   gpu_sw_set_drawing_area(&nothing);
   if (threaded || g_settings.gpu_use_thread)
      start_thread();
   return true;
}

void gpu_backend_stop(void)
{
   stop_thread();
   free(s_local_command);
   s_local_command = NULL;
}

void gpu_backend_update_settings(void)
{
   gpu_backend_sync(true);
   if (!g_settings.gpu_use_thread)
      stop_thread();
   else if (!s_thread)
      start_thread();
}

void gpu_backend_reset(bool clear_vram)
{
   static const gpu_rect_t nothing = { 0, 0, 0, 0 };

   gpu_backend_sync(true);
   gpu_sw_set_drawing_area(&nothing);
   if (clear_vram)
      memset(g_vram, 0, sizeof(g_vram));
}

/* Commands */

static uint32_t current_params(void)
{
   return (GPU_IS_INTERLACED_RENDERING_ENABLED() ? GPU_PARAM_INTERLACED_RENDERING : 0u) |
      ((uint32_t)g_gpu.crtc.active_line_lsb << 1) |
      ((g_gpu.stat & (GPUSTAT_SET_MASK | GPUSTAT_CHECK_MASK)) >> 9);
}

void gpu_backend_set_drawing_area(void)
{
   if (!s_thread)
      gpu_sw_set_drawing_area(&g_gpu.drawing_area);
   else
   {
      drawing_area_command_t *command = (drawing_area_command_t*)new_command(COMMAND_SET_DRAWING_AREA,
            sizeof(drawing_area_command_t), 0);
      command->area = g_gpu.drawing_area;
      push_command(&command->header);
   }
}

void gpu_backend_fill_vram(uint32_t position, uint32_t size, uint32_t color)
{
   if (!s_thread)
      gpu_sw_fill_vram(position, size, color, current_params());
   else
   {
      fill_vram_command_t *command = (fill_vram_command_t*)new_command(COMMAND_FILL_VRAM,
            sizeof(fill_vram_command_t), current_params());
      command->position = position;
      command->size     = size;
      command->color    = color;
      push_command(&command->header);
   }
}

void gpu_backend_update_vram(uint32_t position, uint32_t size, const void *data, bool set_mask, bool check_mask)
{
   const uint32_t params = (set_mask ? GPU_PARAM_SET_MASK : 0u) | (check_mask ? GPU_PARAM_CHECK_MASK : 0u);

   if (data == g_vram)
      return;

   if (!s_thread)
      gpu_sw_update_vram(position, size, data, params);
   else
   {
      const size_t           bytes   = (size_t)GPU_XY_W(size) * GPU_XY_H(size) * sizeof(uint16_t);
      update_vram_command_t *command = (update_vram_command_t*)new_command(COMMAND_UPDATE_VRAM,
            offsetof(update_vram_command_t, data) + bytes, params);
      command->position = position;
      command->size     = size;
      memcpy(command->data, data, bytes);
      push_command(&command->header);
   }
}

void gpu_backend_copy_vram(uint32_t source, uint32_t destination, uint32_t size)
{
   if (!s_thread)
      gpu_sw_copy_vram(source, destination, size, current_params());
   else
   {
      copy_vram_command_t *command = (copy_vram_command_t*)new_command(COMMAND_COPY_VRAM,
            sizeof(copy_vram_command_t), current_params());
      command->source      = source;
      command->destination = destination;
      command->size        = size;
      push_command(&command->header);
   }
}

void gpu_backend_load_palette(uint32_t palette)
{
   if (!s_thread)
      gpu_sw_load_palette(palette);
   else
   {
      load_palette_command_t *command = (load_palette_command_t*)new_command(COMMAND_LOAD_PALETTE,
            sizeof(load_palette_command_t), 0);
      command->palette = palette;
      push_command(&command->header);
   }
}

void gpu_backend_get_palette(uint16_t *colors)
{
   gpu_backend_sync(false);
   memcpy(colors, g_sw_palette, sizeof(g_sw_palette));
}

void gpu_backend_set_palette(const uint16_t *colors)
{
   gpu_backend_sync(false);
   memcpy(g_sw_palette, colors, sizeof(g_sw_palette));
}

static void *new_draw_command(uint32_t type, size_t size, uint32_t rc, uint32_t num_vertices)
{
   gpu_draw_command_t *command = (gpu_draw_command_t*)new_command(type, size, current_params());
   command->draw_mode    = g_gpu.draw_mode.mode;
   command->rc           = rc;
   command->num_vertices = (uint16_t)num_vertices;
   command->window       = g_gpu.draw_mode.texture_window;
   return command;
}

gpu_polygon_command_t *gpu_backend_new_polygon(uint32_t rc)
{
   const uint32_t num_vertices = (rc & GPU_RC_QUAD) ? 4 : 3;
   return (gpu_polygon_command_t*)new_draw_command(COMMAND_DRAW_POLYGON,
         offsetof(gpu_polygon_command_t, vertices) + num_vertices * sizeof(gpu_vertex_t), rc, num_vertices);
}

gpu_rectangle_command_t *gpu_backend_new_rectangle(uint32_t rc)
{
   return (gpu_rectangle_command_t*)new_draw_command(COMMAND_DRAW_RECTANGLE, sizeof(gpu_rectangle_command_t), rc, 0);
}

gpu_line_command_t *gpu_backend_new_line(uint32_t rc, uint32_t num_vertices)
{
   return (gpu_line_command_t*)new_draw_command(COMMAND_DRAW_LINES,
         offsetof(gpu_line_command_t, vertices) + num_vertices * sizeof(gpu_line_vertex_t), rc, num_vertices);
}

void gpu_backend_push(gpu_draw_command_t *command)
{
   push_command(&command->header);
}

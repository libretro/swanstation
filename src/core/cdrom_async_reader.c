#include "cdrom_async_reader.h"

#include <stdlib.h>

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "common/log.h"

#if defined(RETRO_ATOMIC_BACKEND_CXX11) || !defined(RETRO_ATOMIC_LOCK_FREE)
#error "swanstation needs a lock-free retro_atomic backend other than std::atomic (RETRO_ATOMIC_FORCE_*)"
#endif

/* Sequence counters wrap rather than overflow. */
#define NEXT_SEQUENCE(seq) ((int)((unsigned)(seq) + 1u))

#define OP_READ_UNCACHED 0
#define OP_SWAP_MEDIA    1

/* The worker owns the media while it runs. The emulation thread posts
 * seek requests and ops by sequence number and reads sectors out of the
 * ring between tail (its front sector) and head (published by the
 * worker); no lock is taken on either side. */
typedef struct reader_thread
{
   sthread_t *thread;
   cdrom_sector_t *sectors; /* the ring */
   uint32_t num_sectors;

   retro_eventcount_t worker_ec;
   retro_eventcount_t reader_ec;

   retro_atomic_size_t head;
   retro_atomic_size_t tail;
   retro_atomic_int_t request_seq;
   retro_atomic_int_t request_lba;
   retro_atomic_int_t ack_seq;
   retro_atomic_int_t error_seq;
   retro_atomic_int_t op_seq;
   retro_atomic_int_t op_done;
   retro_atomic_int_t quit;

   /* Published by op_seq, answered by op_done. */
   int op;
   cd_lba_t op_lba;
   cd_subchannel_q_t *op_subq;
   uint8_t *op_data;
   cd_image_t *op_media;
   bool op_result;
} reader_thread_t;

static const char s_channel[] = "CDROMAsyncReader";

static reader_thread_t s_thread; /* It runs if s_thread.thread is set. */
static cd_image_t *s_media;

/* Without the thread. */
static cdrom_sector_t s_sector;

/* The sector asked for last: s_sector, or one in the ring. */
static const cdrom_sector_t *s_front = &s_sector;

static bool read_uncached(cd_lba_t lba, cd_subchannel_q_t *subq, uint8_t *data)
{
   if (s_media->position_on_disc != lba && !cd_image_seek(s_media, lba))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Seek to LBA %u failed", (unsigned)lba);
      return false;
   }

   if (!cd_image_read_raw_sector(s_media, data, subq))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Read of LBA %u failed", (unsigned)lba);
      return false;
   }

   return true;
}

static void read_next_sector(cdrom_sector_t *sector)
{
   sector->lba    = s_media->position_on_disc;
   sector->result = cd_image_read_raw_sector(s_media, sector->data, &sector->subq);
}

/*
 * The thread
 */

static void worker_thread(void *userdata)
{
   reader_thread_t *t     = (reader_thread_t*)userdata;
   size_t head            = 0;
   int ops_done           = 0;
   int requests_done      = 0;
   bool can_readahead     = false;

   while (!retro_atomic_load_acquire_int(&t->quit))
   {
      int key, request;
      const int op = retro_atomic_load_acquire_int(&t->op_seq);

      if (op != ops_done)
      {
         if (t->op == OP_READ_UNCACHED)
         {
            const cd_lba_t prev_lba = s_media->position_on_disc;

            t->op_result = read_uncached(t->op_lba, t->op_subq, t->op_data);
            if (!cd_image_seek(s_media, prev_lba))
            {
               Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to re-seek to cached position %u",
                     (unsigned)prev_lba);
               can_readahead = false;
            }
         }
         else
         {
            cd_image_t *media = s_media;

            head = retro_atomic_load_acquire_size(&t->tail);
            retro_atomic_store_release_size(&t->head, head);
            can_readahead = false;
            s_media       = t->op_media;
            t->op_media   = media;
         }

         ops_done = op;
         retro_atomic_store_release_int(&t->op_done, op);
         retro_eventcount_notify(&t->reader_ec);
         continue;
      }

      request = retro_atomic_load_acquire_int(&t->request_seq);
      if (request != requests_done)
      {
         /* Discard what was read ahead: this is somewhere else. */
         const cd_lba_t lba = (cd_lba_t)retro_atomic_load_relaxed_int(&t->request_lba);

         requests_done = request;
         head          = retro_atomic_load_acquire_size(&t->tail);
         retro_atomic_store_release_size(&t->head, head);

         can_readahead = s_media && (s_media->position_on_disc == lba || cd_image_seek(s_media, lba));
         if (!can_readahead)
         {
            Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Seek to LBA %u failed", (unsigned)lba);
            retro_atomic_store_release_int(&t->error_seq, request);
         }

         retro_atomic_store_release_int(&t->ack_seq, request);
         retro_eventcount_notify(&t->reader_ec);
         continue;
      }

      /* Read on for as long as there is room. */
      if (can_readahead && (head - retro_atomic_load_acquire_size(&t->tail)) < t->num_sectors)
      {
         read_next_sector(&t->sectors[head % t->num_sectors]);
         retro_atomic_store_release_size(&t->head, ++head);
         retro_eventcount_notify(&t->reader_ec);
         continue;
      }

      key = retro_eventcount_prepare_wait(&t->worker_ec);
      if (     retro_atomic_load_acquire_int(&t->quit)
            || retro_atomic_load_acquire_int(&t->op_seq) != ops_done
            || retro_atomic_load_acquire_int(&t->request_seq) != requests_done
            || (can_readahead && (head - retro_atomic_load_acquire_size(&t->tail)) < t->num_sectors))
         retro_eventcount_cancel_wait(&t->worker_ec);
      else
         retro_eventcount_commit_wait(&t->worker_ec, key);
   }
}

/* Has the worker carry out what was put into the op fields. */
static void run_on_worker(reader_thread_t *t, int op)
{
   const int seq = NEXT_SEQUENCE(retro_atomic_load_relaxed_int(&t->op_seq));

   t->op = op;
   retro_atomic_store_release_int(&t->op_seq, seq);
   retro_eventcount_notify(&t->worker_ec);

   while (retro_atomic_load_acquire_int(&t->op_done) != seq)
   {
      const int key = retro_eventcount_prepare_wait(&t->reader_ec);
      if (retro_atomic_load_acquire_int(&t->op_done) == seq)
      {
         retro_eventcount_cancel_wait(&t->reader_ec);
         break;
      }
      retro_eventcount_commit_wait(&t->reader_ec, key);
   }
}

void cdrom_reader_start_thread(uint32_t readahead_count)
{
   reader_thread_t *t = &s_thread;
   bool worker_ec, reader_ec;

   cdrom_reader_stop_thread();

   t->sectors     = (cdrom_sector_t*)calloc(readahead_count, sizeof(*t->sectors));
   t->num_sectors = readahead_count;
   if (!t->sectors)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "No memory to read ahead, reading synchronously");
      return;
   }

   retro_atomic_size_init(&t->head, 0);
   retro_atomic_size_init(&t->tail, 0);
   retro_atomic_int_init(&t->request_seq, 0);
   retro_atomic_int_init(&t->request_lba, 0);
   retro_atomic_int_init(&t->ack_seq, 0);
   retro_atomic_int_init(&t->error_seq, 0);
   retro_atomic_int_init(&t->op_seq, 0);
   retro_atomic_int_init(&t->op_done, 0);
   retro_atomic_int_init(&t->quit, 0);

   worker_ec = retro_eventcount_init(&t->worker_ec);
   reader_ec = retro_eventcount_init(&t->reader_ec);
   if (worker_ec && reader_ec)
      t->thread = sthread_create(worker_thread, t);
   if (!t->thread)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to start the read thread, reading synchronously");
      retro_eventcount_free(&t->reader_ec);
      retro_eventcount_free(&t->worker_ec);
      free(t->sectors);
      t->sectors = NULL;
      return;
   }

   s_front = t->sectors;
   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Read thread started with readahead of %u sectors",
         (unsigned)readahead_count);
}

void cdrom_reader_stop_thread(void)
{
   reader_thread_t *t = &s_thread;

   if (!t->thread)
      return;

   retro_atomic_store_release_int(&t->quit, 1);
   retro_eventcount_notify(&t->worker_ec);
   sthread_join(t->thread);
   t->thread = NULL;

   retro_eventcount_free(&t->reader_ec);
   retro_eventcount_free(&t->worker_ec);
   free(t->sectors);
   t->sectors      = NULL;
   s_sector.result = false;
   s_front         = &s_sector;
}

uint32_t cdrom_reader_readahead_count(void)
{
   return s_thread.thread ? s_thread.num_sectors : 0;
}

/*
 * The emulation thread
 */

cd_image_t *cdrom_reader_swap_media(cd_image_t *media)
{
   cd_image_t *previous;

   if (s_thread.thread)
   {
      s_thread.op_media = media;
      run_on_worker(&s_thread, OP_SWAP_MEDIA);
      return s_thread.op_media;
   }

   previous = s_media;
   s_media  = media;
   return previous;
}

const cd_image_t *cdrom_reader_media(void)
{
   return s_media;
}

const cdrom_sector_t *cdrom_reader_sector(void)
{
   return s_front;
}

void cdrom_reader_queue_sector(cd_lba_t lba)
{
   reader_thread_t *t = &s_thread;
   int request;

   if (!t->thread)
   {
      s_sector.result = false;
      if (s_media->position_on_disc != lba && !cd_image_seek(s_media, lba))
         Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Seek to LBA %u failed", (unsigned)lba);
      else
         read_next_sector(&s_sector);
      return;
   }

   request = retro_atomic_load_relaxed_int(&t->request_seq);
   if (retro_atomic_load_acquire_int(&t->ack_seq) == request)
   {
      const size_t tail  = retro_atomic_load_relaxed_size(&t->tail);
      const size_t count = retro_atomic_load_acquire_size(&t->head) - tail;

      if (count > 0)
      {
         const cdrom_sector_t *next;

         /* The same one again, as when a seek turns into a read. */
         if (s_front->lba == lba)
            return;

         /* The next one, which was read ahead: the worker may read one more. */
         next = &t->sectors[(tail + 1) % t->num_sectors];
         if (count > 1 && next->lba == lba)
         {
            s_front = next;
            retro_atomic_store_release_size(&t->tail, tail + 1);
            retro_eventcount_notify(&t->worker_ec);
            return;
         }
      }
   }

   retro_atomic_store_relaxed_int(&t->request_lba, (int)lba);
   retro_atomic_store_release_int(&t->request_seq, NEXT_SEQUENCE(request));
   retro_eventcount_notify(&t->worker_ec);
}

bool cdrom_reader_read_uncached(cd_lba_t lba, cd_subchannel_q_t *subq, uint8_t *data)
{
   if (!s_media)
      return false;
   if (!s_thread.thread)
      return read_uncached(lba, subq, data);

   s_thread.op_lba  = lba;
   s_thread.op_subq = subq;
   s_thread.op_data = data;
   run_on_worker(&s_thread, OP_READ_UNCACHED);
   return s_thread.op_result;
}

/* 1 if the sector is there, 0 if the seek failed, -1 if it is still to come. */
static int poll_sector(reader_thread_t *t, int request, size_t tail)
{
   if (retro_atomic_load_acquire_int(&t->ack_seq) != request)
      return -1;
   if (retro_atomic_load_acquire_int(&t->error_seq) == request)
      return 0;
   return (retro_atomic_load_acquire_size(&t->head) != tail) ? 1 : -1;
}

bool cdrom_reader_wait(void)
{
   reader_thread_t *t = &s_thread;
   int request, state;
   size_t tail;

   if (!t->thread)
      return s_sector.result;

   request = retro_atomic_load_relaxed_int(&t->request_seq);
   tail    = retro_atomic_load_relaxed_size(&t->tail);
   while ((state = poll_sector(t, request, tail)) < 0)
   {
      const int key = retro_eventcount_prepare_wait(&t->reader_ec);
      if ((state = poll_sector(t, request, tail)) >= 0)
      {
         retro_eventcount_cancel_wait(&t->reader_ec);
         break;
      }
      retro_eventcount_commit_wait(&t->reader_ec, key);
   }

   return state && s_front->result;
}

#include "timing_event.h"

#include <string.h>

#include "system.h"
#include "cpu_core.h"

static timing_event_t *s_active_events_tail;
static timing_event_t *s_current_event;
static uint32_t s_active_event_count;
static uint32_t s_global_tick_counter;

timing_event_t *g_timing_events_head;

uint32_t timing_events_global_tick_counter(void)
{
   return s_global_tick_counter;
}

void timing_events_initialize(void)
{
   timing_events_reset();
}

void timing_events_reset(void)
{
   s_global_tick_counter = 0;
}

void timing_events_update_cpu_downcount(void)
{
   if (!g_state.frame_done && (!CPU_HAS_PENDING_INTERRUPT() || g_using_interpreter))
      g_state.downcount = g_timing_events_head->downcount;
}

/* Moves an event whose downcount changed to its place in the list. */
static void sort_event(timing_event_t *event)
{
   const TickCount event_downcount = event->downcount;

   if (event->prev && event->prev->downcount > event_downcount)
   {
      /* Towards the head. */
      timing_event_t *current = event->prev;
      while (current && current->downcount > event_downcount)
         current = current->prev;

      event->prev->next = event->next;
      if (event->next)
         event->next->prev = event->prev;
      else
         s_active_events_tail = event->prev;

      if (current)
      {
         event->next = current->next;
         if (current->next)
            current->next->prev = event;
         else
            s_active_events_tail = event;

         event->prev   = current;
         current->next = event;
      }
      else
      {
         g_timing_events_head->prev = event;
         event->prev                = NULL;
         event->next                = g_timing_events_head;
         g_timing_events_head       = event;
         timing_events_update_cpu_downcount();
      }
   }
   else if (event->next && event_downcount > event->next->downcount)
   {
      /* Towards the tail. */
      timing_event_t *current = event->next;
      while (current && event_downcount > current->downcount)
         current = current->next;

      if (event->prev)
         event->prev->next = event->next;
      else
         g_timing_events_head = event->next;
      event->next->prev = event->prev;

      if (current)
      {
         event->next = current;
         event->prev = current->prev;

         if (current->prev)
            current->prev->next = event;
         else
            g_timing_events_head = event;

         current->prev = event;
      }
      else
      {
         s_active_events_tail->next = event;
         event->next                = NULL;
         event->prev                = s_active_events_tail;
         s_active_events_tail       = event;
      }
   }
   else if (!event->prev)
   {
      /* Still the first, but not when it was: the CPU would stop too late. */
      timing_events_update_cpu_downcount();
   }
}

static void add_active_event(timing_event_t *event)
{
   timing_event_t *current = NULL;
   timing_event_t *next    = g_timing_events_head;

   s_active_event_count++;

   while (next && event->downcount > next->downcount)
   {
      current = next;
      next    = next->next;
   }

   if (!next)
   {
      /* The new tail. */
      event->prev = s_active_events_tail;
      if (s_active_events_tail)
      {
         s_active_events_tail->next = event;
         s_active_events_tail       = event;
      }
      else
      {
         s_active_events_tail = event;
         g_timing_events_head = event;
         timing_events_update_cpu_downcount();
      }
   }
   else if (!current)
   {
      /* The new head. */
      event->next                = g_timing_events_head;
      g_timing_events_head->prev = event;
      g_timing_events_head       = event;
      timing_events_update_cpu_downcount();
   }
   else
   {
      event->prev   = current;
      event->next   = next;
      current->next = event;
      next->prev    = event;
   }
}

static void remove_active_event(timing_event_t *event)
{
   if (event->next)
      event->next->prev = event->prev;
   else
      s_active_events_tail = event->prev;

   if (event->prev)
      event->prev->next = event->next;
   else
   {
      g_timing_events_head = event->next;
      if (g_timing_events_head)
         timing_events_update_cpu_downcount();
   }

   event->prev = NULL;
   event->next = NULL;

   s_active_event_count--;
}

/* Puts every event back in order after their downcounts were replaced. */
static void sort_events(void)
{
   timing_event_t *next = g_timing_events_head;

   g_timing_events_head = NULL;
   s_active_events_tail = NULL;
   s_active_event_count = 0;

   while (next)
   {
      timing_event_t *current = next;
      next          = current->next;
      current->prev = NULL;
      current->next = NULL;
      add_active_event(current);
   }
}

static timing_event_t *find_active_event(const char *name)
{
   timing_event_t *event;
   for (event = g_timing_events_head; event; event = event->next)
   {
      if (!strcmp(event->name, name))
         return event;
   }
   return NULL;
}

void timing_events_run(void)
{
   TickCount pending_ticks = g_state.pending_ticks;
   CPU_RESET_PENDING_TICKS();

   while (pending_ticks > 0)
   {
      timing_event_t *event;
      const TickCount head_downcount = g_timing_events_head->downcount;
      const TickCount time           = (pending_ticks < head_downcount) ? pending_ticks : head_downcount;

      s_global_tick_counter += (uint32_t)time;
      pending_ticks         -= time;

      /* Events that are late end up with a negative downcount. */
      for (event = g_timing_events_head; event; event = event->next)
      {
         event->downcount           -= time;
         event->time_since_last_run += time;
      }

      while (g_timing_events_head->downcount <= 0)
      {
         TickCount ticks_late, ticks_to_execute;

         event           = g_timing_events_head;
         s_current_event = event;

         /* The lateness comes off the time to the next run; it does not
          * change the time this run accounts for. */
         ticks_late                 = -event->downcount;
         ticks_to_execute           = event->time_since_last_run;
         event->downcount          += event->interval;
         event->time_since_last_run = 0;

         event->callback(event->callback_param, ticks_to_execute, ticks_late);
         if (event->active)
            sort_event(event);
      }
   }

   s_current_event = NULL;
   timing_events_update_cpu_downcount();
}

bool timing_events_do_state(state_wrapper_t *sw)
{
   timing_event_t *event;

   STATE_DO(sw, s_global_tick_counter);

   if (sw->reading)
   {
      /* States are saved with every due event run, so each is pending; one
       * already due never runs, as the CPU would not advance. An event that
       * ran early has the time the CPU is ahead by against it, which is a
       * slice at most; a crafted state could stall for minutes. */
      const TickCount max_ticks       = INT32_MAX / 2;
      const TickCount max_slice_ticks = g_system.max_slice_ticks;
      uint32_t event_count            = 0;
      uint32_t i;

      STATE_DO(sw, event_count);

      for (i = 0; i < event_count; i++)
      {
         char event_name[64];
         TickCount downcount, time_since_last_run, period, interval;

         state_do_cstring(sw, event_name, sizeof(event_name));
         STATE_DO(sw, downcount);
         STATE_DO(sw, time_since_last_run);
         STATE_DO(sw, period);
         STATE_DO(sw, interval);
         if (sw->error || period <= 0 || interval <= 0 || downcount <= 0 || downcount > max_ticks
               || time_since_last_run < -max_slice_ticks || time_since_last_run > max_ticks
               || downcount + time_since_last_run < 0)
            return false;

         /* One-shot events are set up again by the device that owns them;
          * the others get their times here. */
         if (!(event = find_active_event(event_name)))
            continue;

         /* The CRTC event is recalculated from the restored GPU state and
          * must run regularly to finish a frame. */
         if (!strcmp(event->name, "GPU CRTC Tick")
               && (downcount > max_slice_ticks || time_since_last_run > max_slice_ticks || period != 1
                  || interval != 1))
            return false;

         event->downcount           = downcount;
         event->time_since_last_run = time_since_last_run;
         event->period              = period;
         event->interval            = interval;
      }

      if (sw->version < 43)
      {
         uint32_t last_event_run_time = 0;
         STATE_DO(sw, last_event_run_time);
      }

      sort_events();
   }
   else
   {
      STATE_DO(sw, s_active_event_count);

      for (event = g_timing_events_head; event; event = event->next)
      {
         uint32_t length = (uint32_t)strlen(event->name);
         STATE_DO(sw, length);
         state_do_bytes(sw, (void*)event->name, length);
         STATE_DO(sw, event->downcount);
         STATE_DO(sw, event->time_since_last_run);
         STATE_DO(sw, event->period);
         STATE_DO(sw, event->interval);
      }
   }

   return !sw->error;
}

void timing_event_init(timing_event_t *event, const char *name, TickCount period, TickCount interval,
      timing_event_callback_t callback, void *callback_param, bool activate)
{
   timing_event_shutdown(event);

   event->prev                = NULL;
   event->next                = NULL;
   event->callback            = callback;
   event->callback_param      = callback_param;
   event->downcount           = interval;
   event->time_since_last_run = 0;
   event->period              = period;
   event->interval            = interval;
   event->active              = false;
   event->name                = name;

   if (activate)
      timing_event_activate(event);
}

void timing_event_shutdown(timing_event_t *event)
{
   if (event->active)
   {
      event->active = false;
      remove_active_event(event);
   }
}

TickCount timing_event_ticks_since_last_execution(const timing_event_t *event)
{
   return g_state.pending_ticks + event->time_since_last_run;
}

TickCount timing_event_ticks_until_next_execution(const timing_event_t *event)
{
   const TickCount ticks = event->downcount - g_state.pending_ticks;
   return (ticks > 0) ? ticks : 0;
}

void timing_event_delay(timing_event_t *event, TickCount ticks)
{
   if (!event->active)
      return;

   event->downcount += ticks;
   sort_event(event);
}

void timing_event_schedule(timing_event_t *event, TickCount ticks)
{
   const TickCount pending_ticks = g_state.pending_ticks;
   event->downcount = pending_ticks + ticks;

   if (!event->active)
   {
      /* Going active: it only accounts for time from now on. */
      event->time_since_last_run = -pending_ticks;
      event->active              = true;
      add_active_event(event);
   }
   else if (s_current_event != event)
   {
      /* Already active, so the time since it last ran stands. Inside its own
       * callback the event loop sorts it. */
      sort_event(event);
   }
}

void timing_event_set_interval_and_schedule(timing_event_t *event, TickCount ticks)
{
   event->interval = ticks;
   timing_event_schedule(event, ticks);
}

void timing_event_set_period_and_schedule(timing_event_t *event, TickCount ticks)
{
   event->period   = ticks;
   event->interval = ticks;
   timing_event_schedule(event, ticks);
}

void timing_event_invoke_early(timing_event_t *event, bool force)
{
   TickCount pending_ticks, ticks_to_execute;

   if (!event->active)
      return;

   pending_ticks    = g_state.pending_ticks;
   ticks_to_execute = event->time_since_last_run + pending_ticks;
   if ((!force && ticks_to_execute < event->period) || ticks_to_execute <= 0)
      return;

   event->downcount            = pending_ticks + event->interval;
   event->time_since_last_run -= ticks_to_execute;
   event->callback(event->callback_param, ticks_to_execute, 0);

   sort_event(event);
}

void timing_event_activate(timing_event_t *event)
{
   TickCount pending_ticks;

   if (event->active)
      return;

   /* The downcount stands, counted from now. */
   pending_ticks               = g_state.pending_ticks;
   event->downcount           += pending_ticks;
   event->time_since_last_run -= pending_ticks;

   event->active = true;
   add_active_event(event);
}

void timing_event_deactivate(timing_event_t *event)
{
   TickCount pending_ticks;

   if (!event->active)
      return;

   pending_ticks               = g_state.pending_ticks;
   event->downcount           -= pending_ticks;
   event->time_since_last_run += pending_ticks;

   event->active = false;
   remove_active_event(event);
}

void timing_event_set_state(timing_event_t *event, bool active)
{
   if (active)
      timing_event_activate(event);
   else
      timing_event_deactivate(event);
}

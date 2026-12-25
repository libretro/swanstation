#ifndef SWANSTATION_CORE_TIMING_EVENT_H
#define SWANSTATION_CORE_TIMING_EVENT_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

/* ticks is the time the event has to account for; ticks_late how long ago it
 * was due. */
typedef void (*timing_event_callback_t)(void *param, TickCount ticks, TickCount ticks_late);

/* An event lives inside the device that owns it; nothing is allocated. One
 * that was never set up has to be zeroed. */
typedef struct timing_event
{
   struct timing_event *prev;
   struct timing_event *next;

   timing_event_callback_t callback;
   void *callback_param;

   TickCount downcount;
   TickCount time_since_last_run;
   TickCount period;
   TickCount interval;
   /* Borrowed; save states find the event by it. */
   const char *name;

   bool active;
} timing_event_t;

/* The soonest event, which the recompiler's dispatcher reads the downcount of. */
extern timing_event_t *g_timing_events_head;

uint32_t timing_events_global_tick_counter(void);
void timing_events_initialize(void);
void timing_events_reset(void);
bool timing_events_do_state(state_wrapper_t *sw);
void timing_events_run(void);
void timing_events_update_cpu_downcount(void);

/* name has to outlive the event. */
void timing_event_init(timing_event_t *event, const char *name, TickCount period, TickCount interval,
      timing_event_callback_t callback, void *callback_param, bool activate);
/* Takes the event off the list for good, without accounting for its time. */
void timing_event_shutdown(timing_event_t *event);

/* Both include the time the CPU has run since the events last did. */
TickCount timing_event_ticks_since_last_execution(const timing_event_t *event);
TickCount timing_event_ticks_until_next_execution(const timing_event_t *event);

/* Puts the next execution off by ticks. */
void timing_event_delay(timing_event_t *event, TickCount ticks);

void timing_event_schedule(timing_event_t *event, TickCount ticks);
void timing_event_set_interval_and_schedule(timing_event_t *event, TickCount ticks);
void timing_event_set_period_and_schedule(timing_event_t *event, TickCount ticks);

/* Runs the callback for the time accumulated so far. With force it runs even
 * when that is less than a period, as long as it is any time at all. */
void timing_event_invoke_early(timing_event_t *event, bool force);

/* Not to be called for an event from inside its own callback. */
void timing_event_activate(timing_event_t *event);
void timing_event_deactivate(timing_event_t *event);
void timing_event_set_state(timing_event_t *event, bool active);

RETRO_END_DECLS

#endif

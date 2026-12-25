#ifndef SWANSTATION_CORE_TIMERS_H
#define SWANSTATION_CORE_TIMERS_H

#include <boolean.h>
#include <retro_common_api.h>

#include "c_types.h"
#include "common/state_wrapper.h"

RETRO_BEGIN_DECLS

#define TIMERS_COUNT 3

/* What the gate (a blanking period) does to a counter that syncs to it. */
#define TIMER_SYNC_PAUSE_ON_GATE         0
#define TIMER_SYNC_RESET_ON_GATE         1
#define TIMER_SYNC_RESET_AND_RUN_ON_GATE 2
#define TIMER_SYNC_FREE_RUN_ON_GATE      3

typedef union timer_counter_mode
{
   uint32_t bits;
   struct
   {
#ifdef MSB_FIRST
      uint32_t                     : 19;
      uint32_t reached_overflow    : 1;
      uint32_t reached_target      : 1;
      uint32_t interrupt_request_n : 1;
      uint32_t clock_source        : 2;
      uint32_t irq_pulse_n         : 1;
      uint32_t irq_repeat          : 1;
      uint32_t irq_on_overflow     : 1;
      uint32_t irq_at_target       : 1;
      uint32_t reset_at_target     : 1;
      uint32_t sync_mode           : 2;
      uint32_t sync_enable         : 1;
#else
      uint32_t sync_enable         : 1;
      uint32_t sync_mode           : 2;
      uint32_t reset_at_target     : 1;
      uint32_t irq_at_target       : 1;
      uint32_t irq_on_overflow     : 1;
      uint32_t irq_repeat          : 1;
      uint32_t irq_pulse_n         : 1;
      uint32_t clock_source        : 2;
      uint32_t interrupt_request_n : 1;
      uint32_t reached_target      : 1;
      uint32_t reached_overflow    : 1;
      uint32_t                     : 19;
#endif
   };
} timer_counter_mode_t;

typedef struct timer_counter_state
{
   timer_counter_mode_t mode;
   uint32_t counter;
   uint32_t target;
   bool gate;
   bool use_external_clock;
   bool external_counting_enabled;
   bool counting_enabled;
   bool irq_done;
} timer_counter_state_t;

/* The GPU, which clocks timers 0 and 1, reads these. */
extern timer_counter_state_t g_timer_states[TIMERS_COUNT];

/* Counting the dot clock, horizontal blanks or an eighth of the system clock. */
#define TIMERS_IS_USING_EXTERNAL_CLOCK(timer) (g_timer_states[timer].external_counting_enabled)
#define TIMERS_IS_SYNC_ENABLED(timer)         (g_timer_states[timer].mode.sync_enable)
/* On such a clock, with an interrupt at the target or on overflow. */
#define TIMERS_IS_EXTERNAL_IRQ_ENABLED(timer) \
   (g_timer_states[timer].external_counting_enabled && (g_timer_states[timer].mode.bits & ((1u << 4) | (1u << 5))) != 0)

void timers_initialize(void);
void timers_shutdown(void);
void timers_reset(void);
bool timers_do_state(state_wrapper_t *sw);

void timers_set_gate(uint32_t timer, bool state);
void timers_cpu_clocks_changed(void);

/* In ticks of the timer's own clock; INT32_MAX when none is coming. */
TickCount timers_ticks_until_irq(uint32_t timer);
void timers_add_ticks(uint32_t timer, TickCount ticks);

uint32_t timers_read_register(uint32_t offset);
void timers_write_register(uint32_t offset, uint32_t value);

RETRO_END_DECLS

#endif

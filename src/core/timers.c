#include "timers.h"

#include "c_bridge.h"
#include "system.h"
#include "interrupt_controller.h"
#include "timing_event.h"

#define MODE_WRITE_MASK 0xE3FFu

timer_counter_state_t g_timer_states[TIMERS_COUNT];

static timing_event_t s_sysclk_event;
static TickCount s_sysclk_ticks_carry;  /* 0 unless overclocking */
static uint32_t s_sysclk_div_8_carry;   /* ticks short of one of timer 2's eighths */

static TickCount ticks_until_next_interrupt(void)
{
   TickCount min_ticks = g_system.max_slice_ticks;
   uint32_t i;

   for (i = 0; i < TIMERS_COUNT; i++)
   {
      const timer_counter_state_t *cs = &g_timer_states[i];
      if (!cs->counting_enabled || (i < 2 && cs->external_counting_enabled)
            || (!cs->mode.irq_at_target && !cs->mode.irq_on_overflow && (cs->mode.irq_repeat || !cs->irq_done)))
         continue;

      if (cs->mode.irq_at_target)
      {
         TickCount ticks = (cs->counter <= cs->target) ? (TickCount)(cs->target - cs->counter)
                                                       : (TickCount)((0xFFFFu - cs->counter) + cs->target);
         if (cs->external_counting_enabled) /* an eighth of the system clock, for timer 2 */
            ticks *= 8;
         if (ticks < min_ticks)
            min_ticks = ticks;
      }
      if (cs->mode.irq_on_overflow)
      {
         TickCount ticks = (TickCount)(0xFFFFu - cs->counter);
         if (cs->external_counting_enabled)
            ticks *= 8;
         if (ticks < min_ticks)
            min_ticks = ticks;
      }
   }

   /* Always ahead: with an event that is due at once the CPU would never run again. */
   min_ticks = system_scale_ticks_to_overclock(min_ticks);
   return (min_ticks > 1) ? min_ticks : 1;
}

static void update_sysclk_event(void)
{
   timing_event_schedule(&s_sysclk_event, ticks_until_next_interrupt());
}

static void update_counting_enabled(timer_counter_state_t *cs)
{
   if (cs->mode.sync_enable)
   {
      switch (cs->mode.sync_mode)
      {
         case TIMER_SYNC_PAUSE_ON_GATE:
            cs->counting_enabled = !cs->gate;
            break;
         case TIMER_SYNC_RESET_ON_GATE:
            cs->counting_enabled = true;
            break;
         case TIMER_SYNC_RESET_AND_RUN_ON_GATE:
         case TIMER_SYNC_FREE_RUN_ON_GATE:
            cs->counting_enabled = cs->gate;
            break;
      }
   }
   else
      cs->counting_enabled = true;

   cs->external_counting_enabled = cs->use_external_clock && cs->counting_enabled;
}

static void update_irq(uint32_t index)
{
   timer_counter_state_t *cs = &g_timer_states[index];
   if (cs->mode.interrupt_request_n || (!cs->mode.irq_repeat && cs->irq_done))
      return;

   cs->irq_done = true;
   interrupt_controller_request(INTERRUPT_TMR0 + index);
}

static void check_for_irq(uint32_t timer, uint32_t old_counter)
{
   timer_counter_state_t *cs = &g_timer_states[timer];
   bool interrupt_request    = false;

   if (cs->counter >= cs->target && (old_counter < cs->target || cs->target == 0))
   {
      interrupt_request      |= cs->mode.irq_at_target;
      cs->mode.reached_target = 1;

      if (cs->mode.reset_at_target && cs->target > 0)
         cs->counter %= cs->target;
   }
   if (cs->counter >= 0xFFFF)
   {
      interrupt_request        |= cs->mode.irq_on_overflow;
      cs->mode.reached_overflow = 1;
      cs->counter              %= 0xFFFFu;
   }

   if (!interrupt_request)
      return;

   if (!cs->mode.irq_pulse_n)
   {
      /* On the console the line is low for a few cycles. */
      cs->mode.interrupt_request_n = 0;
      update_irq(timer);
      cs->mode.interrupt_request_n = 1;
   }
   else
   {
      cs->mode.interrupt_request_n ^= 1;
      update_irq(timer);
   }
}

static void add_sysclk_ticks(void *param, TickCount sysclk_ticks, TickCount ticks_late)
{
   (void)param;
   (void)ticks_late;

   sysclk_ticks = system_unscale_ticks_to_overclock(sysclk_ticks, &s_sysclk_ticks_carry);

   if (!g_timer_states[0].external_counting_enabled && g_timer_states[0].counting_enabled)
      timers_add_ticks(0, sysclk_ticks);
   if (!g_timer_states[1].external_counting_enabled && g_timer_states[1].counting_enabled)
      timers_add_ticks(1, sysclk_ticks);
   if (g_timer_states[2].external_counting_enabled)
   {
      const uint32_t total = (uint32_t)sysclk_ticks + s_sysclk_div_8_carry;
      s_sysclk_div_8_carry = total % 8;
      timers_add_ticks(2, (TickCount)(total / 8));
   }
   else if (g_timer_states[2].counting_enabled)
      timers_add_ticks(2, sysclk_ticks);

   update_sysclk_event();
}

/* Timers 0 and 1 can count what the GPU produces, which has to catch up
 * before their registers are looked at. */
static void synchronize_external_clock(uint32_t timer_index, const timer_counter_state_t *cs)
{
   if (timer_index < 2 && cs->external_counting_enabled)
   {
      if (timer_index == 0 || gpu_is_crtc_scanline_pending())
         gpu_synchronize_crtc();
   }

   timing_event_invoke_early(&s_sysclk_event, false);
}

void timers_initialize(void)
{
   timing_event_init(&s_sysclk_event, "Timer SysClk Interrupt", 1, 1, add_sysclk_ticks, NULL, false);
   timers_reset();
}

void timers_shutdown(void)
{
   timing_event_shutdown(&s_sysclk_event);
}

void timers_reset(void)
{
   uint32_t i;
   for (i = 0; i < TIMERS_COUNT; i++)
   {
      timer_counter_state_t *cs     = &g_timer_states[i];
      cs->mode.bits                 = 0;
      cs->mode.interrupt_request_n  = 1;
      cs->counter                   = 0;
      cs->target                    = 0;
      cs->gate                      = false;
      cs->external_counting_enabled = false;
      cs->counting_enabled          = true;
      cs->irq_done                  = false;
   }

   s_sysclk_ticks_carry = 0;
   s_sysclk_div_8_carry = 0;
   update_sysclk_event();
}

bool timers_do_state(state_wrapper_t *sw)
{
   uint32_t i;

   for (i = 0; i < TIMERS_COUNT; i++)
   {
      timer_counter_state_t *cs = &g_timer_states[i];
      STATE_DO(sw, cs->mode.bits);
      STATE_DO(sw, cs->counter);
      STATE_DO(sw, cs->target);
      state_do_bool(sw, &cs->gate);
      state_do_bool(sw, &cs->use_external_clock);
      state_do_bool(sw, &cs->external_counting_enabled);
      state_do_bool(sw, &cs->counting_enabled);
      state_do_bool(sw, &cs->irq_done);
   }

   STATE_DO(sw, s_sysclk_ticks_carry);
   STATE_DO(sw, s_sysclk_div_8_carry);

   if (sw->reading)
   {
      /* The counter and target registers are 16 bits wide. A rejected state
       * must not leave values here that the GPU's CRTC scheduling would read
       * before the timers are loaded again. */
      bool valid = (s_sysclk_ticks_carry >= 0 && s_sysclk_div_8_carry < 8);
      for (i = 0; i < TIMERS_COUNT; i++)
         valid = valid && g_timer_states[i].counter <= 0xFFFFu && g_timer_states[i].target <= 0xFFFFu;
      if (!valid)
      {
         timers_reset();
         return false;
      }

      update_sysclk_event();
   }

   return !sw->error;
}

void timers_cpu_clocks_changed(void)
{
   s_sysclk_ticks_carry = 0;
}

void timers_set_gate(uint32_t timer, bool state)
{
   timer_counter_state_t *cs = &g_timer_states[timer];
   if (cs->gate == state)
      return;

   cs->gate = state;

   if (!cs->mode.sync_enable)
      return;

   if (cs->counting_enabled && !cs->use_external_clock)
      timing_event_invoke_early(&s_sysclk_event, false);

   if (state)
   {
      switch (cs->mode.sync_mode)
      {
         case TIMER_SYNC_RESET_ON_GATE:
         case TIMER_SYNC_RESET_AND_RUN_ON_GATE:
            cs->counter = 0;
            break;
         case TIMER_SYNC_FREE_RUN_ON_GATE:
            cs->mode.sync_enable = 0;
            break;
         default:
            break;
      }
   }

   update_counting_enabled(cs);
   update_sysclk_event();
}

TickCount timers_ticks_until_irq(uint32_t timer)
{
   const timer_counter_state_t *cs = &g_timer_states[timer];
   TickCount ticks_until_irq       = INT32_MAX;

   if (!cs->counting_enabled)
      return INT32_MAX;

   if (cs->mode.irq_at_target && cs->counter < cs->target)
      ticks_until_irq = (TickCount)(cs->target - cs->counter);
   if (cs->mode.irq_on_overflow && (TickCount)(0xFFFFu - cs->counter) < ticks_until_irq)
      ticks_until_irq = (TickCount)(0xFFFFu - cs->counter);

   return ticks_until_irq;
}

void timers_add_ticks(uint32_t timer, TickCount count)
{
   timer_counter_state_t *cs  = &g_timer_states[timer];
   const uint32_t old_counter = cs->counter;
   cs->counter               += (uint32_t)count;
   check_for_irq(timer, old_counter);
}

uint32_t timers_read_register(uint32_t offset)
{
   const uint32_t timer_index = (offset >> 4) & 0x03u;
   const uint32_t port_offset = offset & 0x0Fu;
   timer_counter_state_t *cs;

   if (timer_index >= TIMERS_COUNT)
      return 0xFFFFFFFFu;

   cs = &g_timer_states[timer_index];

   switch (port_offset)
   {
      case 0x00:
         synchronize_external_clock(timer_index, cs);
         return cs->counter;

      case 0x04:
      {
         uint32_t bits;
         synchronize_external_clock(timer_index, cs);
         /* Reading the mode clears what it reports as reached. */
         bits                      = cs->mode.bits;
         cs->mode.reached_overflow = 0;
         cs->mode.reached_target   = 0;
         return bits;
      }

      case 0x08:
         return cs->target;

      default:
         break;
   }
   return 0xFFFFFFFFu;
}

void timers_write_register(uint32_t offset, uint32_t value)
{
   const uint32_t timer_index = (offset >> 4) & 0x03u;
   const uint32_t port_offset = offset & 0x0Fu;
   timer_counter_state_t *cs;

   if (timer_index >= TIMERS_COUNT)
      return;

   cs = &g_timer_states[timer_index];
   synchronize_external_clock(timer_index, cs);

   /* Strictly these interrupt checks belong on the next tick. */
   switch (port_offset)
   {
      case 0x00:
      {
         const uint32_t old_counter = cs->counter;
         cs->counter                = value & 0xFFFFu;
         check_for_irq(timer_index, old_counter);
         if (timer_index == 2 || !cs->external_counting_enabled)
            update_sysclk_event();
      }
      break;

      case 0x04:
         cs->mode.bits          = (value & MODE_WRITE_MASK) | (cs->mode.bits & ~MODE_WRITE_MASK);
         cs->use_external_clock = (cs->mode.clock_source & (timer_index == 2 ? 2u : 1u)) != 0;
         cs->counter            = 0;
         cs->irq_done           = false;

         update_counting_enabled(cs);
         check_for_irq(timer_index, cs->counter);
         update_irq(timer_index);
         update_sysclk_event();
         break;

      case 0x08:
         cs->target = value & 0xFFFFu;
         check_for_irq(timer_index, cs->counter);
         if (timer_index == 2 || !cs->external_counting_enabled)
            update_sysclk_event();
         break;

      default:
         break;
   }
}

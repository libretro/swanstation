#include "timers.h"

#include "gpu.h"
#include "system.h"
#include "interrupt_controller.h"
#include "timing_event.h"

#define MODE_WRITE_MASK 0x03FFu

timer_counter_state_t g_timer_states[TIMERS_COUNT];

static timing_event_t s_sysclk_event;
static TickCount s_sysclk_ticks_carry;  /* 0 unless overclocking */
static uint32_t s_sysclk_div_8_carry;   /* ticks short of one of timer 2's eighths */

/* In what the timer counts, or INT32_MAX. It is always ahead: a counter that is at the target has been there. */
static TickCount counts_until_irq(const timer_counter_state_t *cs)
{
   TickCount counts = INT32_MAX;

   if (!cs->counting_enabled || (!cs->mode.irq_repeat && cs->irq_done))
      return INT32_MAX;

   if (cs->mode.irq_at_target && (cs->target > 0 || cs->counter > 0 || !cs->mode.reset_at_target))
   {
      if (cs->counter < cs->target)
         counts = (TickCount)(cs->target - cs->counter);
      else if (cs->counter == cs->target && cs->mode.reset_at_target)
         counts = (TickCount)cs->target;
      else
         counts = (TickCount)(0x10000u - cs->counter + cs->target);
   }
   if (cs->mode.irq_on_overflow && (!cs->mode.reset_at_target || cs->counter > cs->target || cs->target == 0xFFFFu))
   {
      const TickCount end = (cs->counter < 0xFFFFu) ? (TickCount)(0xFFFFu - cs->counter) : 0x10000;
      counts              = (end < counts) ? end : counts;
   }

   return counts;
}

static TickCount ticks_until_next_interrupt(void)
{
   TickCount min_ticks = g_system.max_slice_ticks;
   uint32_t i;

   for (i = 0; i < TIMERS_COUNT; i++)
   {
      const timer_counter_state_t *cs = &g_timer_states[i];
      TickCount ticks;

      if (i < 2 && cs->external_counting_enabled)
         continue;
      ticks = counts_until_irq(cs);
      if (ticks == INT32_MAX)
         continue;
      if (cs->external_counting_enabled) /* an eighth of the system clock, for timer 2 */
         ticks = ticks * 8 - (TickCount)s_sysclk_div_8_carry;
      if (ticks < min_ticks)
         min_ticks = ticks;
   }

   /* Always ahead: with an event that is due at once the CPU would never run again. */
   min_ticks = system_scale_ticks_to_overclock(min_ticks);
   return (min_ticks > 1) ? min_ticks : 1;
}

static void update_sysclk_event(void)
{
   timing_event_schedule(&s_sysclk_event, ticks_until_next_interrupt());
}

static void update_counting_enabled(uint32_t timer)
{
   timer_counter_state_t *cs = &g_timer_states[timer];

   cs->counting_enabled = true;
   if (cs->mode.sync_enable)
   {
      /* Timer 2 has nothing to go by: two of the modes stop it. The other two have a gate, but hblank does not move
       * timer 0's: there it is at least let go at once where a console waits for one. */
      switch (cs->mode.sync_mode)
      {
         case TIMER_SYNC_PAUSE_ON_GATE:
            cs->counting_enabled = (timer == 2) ? false : !cs->gate;
            break;
         case TIMER_SYNC_RESET_ON_GATE:
            break;
         case TIMER_SYNC_RESET_AND_RUN_ON_GATE:
            cs->counting_enabled = (timer == 2) || cs->gate;
            break;
         case TIMER_SYNC_FREE_RUN_ON_GATE:
            cs->counting_enabled = (timer == 0);
            break;
      }
   }

   cs->external_counting_enabled = cs->use_external_clock && cs->counting_enabled;
}

/* The target or the end was reached. The flags are set in any case. */
static void timer_hit(uint32_t timer, bool target, bool overflow)
{
   timer_counter_state_t *cs = &g_timer_states[timer];

   if (target)
      cs->mode.reached_target = 1;
   if (overflow)
      cs->mode.reached_overflow = 1;

   if (!(target && cs->mode.irq_at_target) && !(overflow && cs->mode.irq_on_overflow))
      return;
   if (!cs->mode.irq_repeat && cs->irq_done)
      return;
   cs->irq_done = true;

   /* The bit goes low for a few cycles, or changes and stays. The interrupt is when it goes low. */
   if (cs->mode.irq_pulse_n)
   {
      cs->mode.interrupt_request_n ^= 1;
      if (cs->mode.interrupt_request_n)
         return;
   }
   interrupt_controller_request(INTERRUPT_TMR0 + timer);
}

/* A write that makes the count and the target equal is a hit too (nugget, tests/timers/irq-modes). */
static void set_counter(uint32_t timer, uint32_t value)
{
   timer_counter_state_t *cs  = &g_timer_states[timer];
   const uint32_t old_counter = cs->counter;

   cs->counter = value;
   if (value != old_counter && value == cs->target)
      timer_hit(timer, true, false);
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

   /* All of it is at the end of the blanking (nugget, tests/timers/irq-modes). */
   if (!state)
   {
      if (cs->mode.sync_mode == TIMER_SYNC_RESET_ON_GATE || cs->mode.sync_mode == TIMER_SYNC_RESET_AND_RUN_ON_GATE)
         set_counter(timer, 0);
      else if (cs->mode.sync_mode == TIMER_SYNC_FREE_RUN_ON_GATE)
         cs->mode.sync_enable = 0;
   }

   update_counting_enabled(timer);
   update_sysclk_event();
}

TickCount timers_ticks_until_irq(uint32_t timer)
{
   return counts_until_irq(&g_timer_states[timer]);
}

void timers_add_ticks(uint32_t timer, TickCount count)
{
   timer_counter_state_t *cs = &g_timer_states[timer];
   const uint32_t target     = cs->target;
   uint32_t before           = cs->counter;
   uint32_t now              = before + (uint32_t)count;
   bool hit                  = false;
   bool overflow             = false;

   if (count <= 0)
      return;

   /* A count above the target goes to the end before the target applies. */
   if (before > target || !cs->mode.reset_at_target)
   {
      overflow = now >= ((before < 0xFFFFu) ? 0xFFFFu : 0x1FFFFu);
      hit      = now >= ((before < target) ? target : (target + 0x10000u));
      now     &= 0xFFFFu;
      if (hit && cs->mode.reset_at_target)
         now = (target > 0) ? (now % target) : 0;
   }
   else if (target == 0)
   {
      /* It stays there, and the flag with it. */
      cs->mode.reached_target = 1;
      now                     = 0;
   }
   else
   {
      if (before == target)
         now -= target;
      hit      = now >= target;
      overflow = hit && target == 0xFFFFu;
      now     %= target;
   }

   cs->counter = now;
   if (hit || overflow)
      timer_hit(timer, hit, overflow);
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
         cs->mode.reached_target   = (cs->counter == cs->target); /* as long as it is there */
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
   if (timer_index < 2)
      gpu_synchronize_crtc();
   timing_event_invoke_early(&s_sysclk_event, false);

   switch (port_offset)
   {
      case 0x00:
         cs->irq_done                 = false;
         cs->mode.interrupt_request_n = 1;
         /* With a target of 0 to reset at it stays at 0. */
         if (cs->target > 0 || cs->counter > 0 || !cs->mode.reset_at_target)
            set_counter(timer_index, value & 0xFFFFu);
         break;

      case 0x04:
         cs->mode.bits                = (value & MODE_WRITE_MASK) | (cs->mode.bits & ~MODE_WRITE_MASK & 0x1FFFu);
         cs->mode.interrupt_request_n = 1;
         cs->use_external_clock       = (cs->mode.clock_source & (timer_index == 2 ? 2u : 1u)) != 0;
         cs->irq_done                 = false;
         set_counter(timer_index, 0);
         update_counting_enabled(timer_index);
         break;

      case 0x08:
      {
         const uint32_t old_target = cs->target;
         cs->target                = value & 0xFFFFu;
         if (cs->target != old_target && cs->target == cs->counter)
            timer_hit(timer_index, true, false);
      }
      break;

      default:
         break;
   }

   update_sysclk_event();
   if (timer_index < 2 && cs->external_counting_enabled)
      gpu_update_crtc_tick_event();
}

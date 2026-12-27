#include "gpu.h"

#include <stdlib.h>
#include <string.h>

#include "bus.h"
#include "cpu_core.h"
#include "dma.h"
#include "gpu_backend.h"
#include "interrupt_controller.h"
#include "settings.h"
#include "system.h"
#include "timers.h"

#define DOT_TIMER    0
#define HBLANK_TIMER 1

/* DMA time one batch of commands may take before it counts as GPU time; see execute_commands(). */
#define MAX_DMA_TICKS_PER_BATCH 65536

#define NTSC_TICKS_PER_LINE 3413
#define NTSC_HSYNC_TICKS    200
#define NTSC_TOTAL_LINES    263
#define NTSC_FIELD_LINES    262 /* the shorter of the two when interlaced; the other has one more */
#define PAL_TICKS_PER_LINE  3406
#define PAL_HSYNC_TICKS     200 /* actually one more on odd lines */
#define PAL_TOTAL_LINES     314
#define PAL_FIELD_LINES     312

/* Save states hold these as a byte. */
#define BLITTER_IDLE             0
#define BLITTER_READING_VRAM     1
#define BLITTER_WRITING_VRAM     2
#define BLITTER_DRAWING_POLYLINE 3

#define DMA_DIRECTION_OFF         0u
#define DMA_DIRECTION_FIFO        1u
#define DMA_DIRECTION_CPU_TO_GP0  2u
#define DMA_DIRECTION_GPUREAD     3u
#define DMA_DIRECTION() (g_gpu.stat >> GPUSTAT_DMA_DIRECTION_SHIFT & 3u)

#define DISPLAY_ADDRESS_START_MASK    0x0007FFFEu
#define HORIZONTAL_DISPLAY_RANGE_MASK 0x00FFFFFFu
#define VERTICAL_DISPLAY_RANGE_MASK   0x000FFFFFu
#define TEXTURE_WINDOW_MASK           0x000FFFFFu

#define MIN_OF(a, b) (((a) < (b)) ? (a) : (b))
#define MAX_OF(a, b) (((a) > (b)) ? (a) : (b))
#define CLAMP(value, low, high) (((value) < (low)) ? (low) : (((value) > (high)) ? (high) : (value)))

/* The GPU seems to run at twice the system clock. */
#define GPU_TO_SYSTEM_TICKS(ticks) MAX_OF(((ticks) + 1) >> 1, 1)
#define SYSTEM_TO_GPU_TICKS(ticks) ((TickCount)((uint32_t)(ticks) << 1))

#define ADD_COMMAND_TICKS(ticks) (g_gpu.pending_command_ticks += (TickCount)(ticks))
#define END_COMMAND() (g_gpu.blitter_state = BLITTER_IDLE, g_gpu.command_total_words = 0)

gpu_state_t g_gpu;
uint16_t    g_vram[VRAM_WIDTH * VRAM_HEIGHT];

static void execute_commands(void);
static void finish_vram_write(void);

/* NTSC GPU clock 53.693175 MHz, PAL GPU clock 53.203425 MHz, courtesy of
 * @ggrtk: the system clock * 715909 / 451584 and * 709379 / 451584. */
#define CRTC_CLOCK_MULTIPLIER() (g_gpu.console_is_pal ? 709379u : 715909u)
#define CRTC_CLOCK_DIVIDER      451584u

/* Without what overclocking the CPU does to the lines */
#define CONSOLE_TICKS_PER_LINE() \
   (((g_gpu.stat & GPUSTAT_PAL) && !g_gpu.force_ntsc_timings) ? PAL_TICKS_PER_LINE : NTSC_TICKS_PER_LINE)

/* Rounds up: overshooting is better than undershooting. */
static TickCount crtc_to_system_ticks(TickCount crtc_ticks, TickCount fractional_ticks)
{
   const uint32_t multiplier = CRTC_CLOCK_MULTIPLIER();
   return (TickCount)(((uint64_t)crtc_ticks * CRTC_CLOCK_DIVIDER + (uint64_t)fractional_ticks + (multiplier - 1u)) /
         multiplier);
}

static TickCount system_to_crtc_ticks(TickCount ticks, TickCount *fractional_ticks)
{
   const uint64_t scaled = (uint64_t)ticks * CRTC_CLOCK_MULTIPLIER() + (uint64_t)*fractional_ticks;
   *fractional_ticks = (TickCount)(scaled % CRTC_CLOCK_DIVIDER);
   return (TickCount)(scaled / CRTC_CLOCK_DIVIDER);
}

/* Display timing */

/* The dot clock counts the whole dots of a line, and starts again with the next (nugget, tests/gpu/gpustat-mirror). A
 * line has the console's number of them with the CPU overclocked, too. */
static uint32_t dots_until(uint32_t tick)
{
   const gpu_crtc_t *crtc = &g_gpu.crtc;
   return (uint32_t)(((uint64_t)tick * CONSOLE_TICKS_PER_LINE()) /
         ((uint32_t)crtc->horizontal_total * crtc->dot_clock_divider));
}

/* How long it is until so many more dots */
static int64_t ticks_until_dots(TickCount dots)
{
   const gpu_crtc_t *crtc     = &g_gpu.crtc;
   const uint32_t    of_line  = CONSOLE_TICKS_PER_LINE() / crtc->dot_clock_divider;
   const uint64_t    last     = (uint64_t)dots_until((uint32_t)crtc->current_tick_in_scanline) + (uint32_t)dots - 1u;
   const uint64_t    clocks   = (last % of_line + 1u) * crtc->dot_clock_divider * crtc->horizontal_total;
   return (int64_t)((last / of_line) * crtc->horizontal_total) +
      (int64_t)((clocks + CONSOLE_TICKS_PER_LINE() - 1u) / CONSOLE_TICKS_PER_LINE()) - crtc->current_tick_in_scanline;
}

void gpu_update_crtc_tick_event(void)
{
   const gpu_crtc_t *crtc = &g_gpu.crtc;
   TickCount lines;
   TickCount ticks;

   /* Up to the start of vblank, and with the hblank timer's gate on also to its end. */
   if ((TickCount)crtc->current_scanline < (TickCount)crtc->vertical_display_end)
      lines = (TickCount)(crtc->vertical_display_end - crtc->current_scanline);
   else
      lines = (TickCount)(crtc->vertical_total - crtc->current_scanline) +
         (TIMERS_IS_SYNC_ENABLED(HBLANK_TIMER) ? crtc->vertical_display_start : crtc->vertical_display_end);
   if (TIMERS_IS_EXTERNAL_IRQ_ENABLED(HBLANK_TIMER))
   {
      const TickCount lines_until_irq = timers_ticks_until_irq(HBLANK_TIMER);
      lines = MIN_OF(lines, lines_until_irq);
   }

   ticks = lines * crtc->horizontal_total - crtc->current_tick_in_scanline;
   if (TIMERS_IS_EXTERNAL_IRQ_ENABLED(DOT_TIMER))
   {
      /* This is INT_MAX dots when the timer never fires, more than fit once they are ticks. */
      const int64_t ticks_until_irq = ticks_until_dots(timers_ticks_until_irq(DOT_TIMER));
      if (ticks_until_irq < ticks)
         ticks = (TickCount)MAX_OF(ticks_until_irq, 0);
   }

   timing_event_schedule(&g_gpu.crtc_tick_event, crtc_to_system_ticks(ticks, crtc->fractional_ticks));
}

/* The range the active region can be cropped to: all of it, less what is
 * usually overscan, or what the game shows, the last two as moved by the
 * settings. */
typedef struct active_region
{
   uint16_t horizontal_start, horizontal_end;
   uint16_t vertical_start, vertical_end;
   uint16_t cropped_horizontal_start, cropped_horizontal_end;
   uint16_t cropped_vertical_start, cropped_vertical_end;
} active_region_t;

static const active_region_t s_ntsc_region = { 488, 3288, 16, 256, 608, 3168, 24, 248 };
static const active_region_t s_pal_region  = { 487, 3282, 20, 308, 628, 3188, 30, 298 }; /* TODO: verify */

static void update_crtc_display_parameters(void)
{
   gpu_crtc_t            *crtc         = &g_gpu.crtc;
   const bool             pal          = (g_gpu.stat & GPUSTAT_PAL) != 0;
   const active_region_t *region       = pal ? &s_pal_region : &s_ntsc_region;
   const uint32_t         divider      = crtc->dot_clock_divider;
   const uint32_t         total_ticks  = pal ? PAL_TICKS_PER_LINE : NTSC_TICKS_PER_LINE;
   const uint32_t         total_lines  = pal ? PAL_TOTAL_LINES : NTSC_TOTAL_LINES;
   const uint32_t         x1           = crtc->horizontal_display_range & 0xFFFu;
   const uint32_t         x2           = (crtc->horizontal_display_range >> 12) & 0xFFFu;
   const uint32_t         y1           = crtc->vertical_display_range & 0x3FFu;
   const uint32_t         y2           = (crtc->vertical_display_range >> 10) & 0x3FFu;
   const uint32_t         display_left   = (MIN_OF(x1, total_ticks) / divider) * divider;
   const uint32_t         display_right  = (MIN_OF(x2, total_ticks) / divider) * divider;
   const uint32_t         display_top    = MIN_OF(y1, total_lines);
   const uint32_t         display_bottom = MIN_OF(y2, total_lines);
   /* With interlacing off only 480 line pictures are twice as high, so ones without both fields in VRAM still
    * come out right. */
   const unsigned         y_shift      = (g_gpu.stat & (GPUSTAT_VERTICAL_INTERLACE | GPUSTAT_VERTICAL_RESOLUTION)) ==
      (GPUSTAT_VERTICAL_INTERLACE | GPUSTAT_VERTICAL_RESOLUTION);
   const unsigned         height_shift = g_gpu.force_progressive_scan ? y_shift
      : (unsigned)((g_gpu.stat & GPUSTAT_VERTICAL_INTERLACE) != 0);
   uint32_t left, right, top, bottom, width, height, pixels, skip, vram_width, vram_height, start;

   switch (g_settings.display_crop_mode)
   {
      case DISPLAY_CROP_MODE_NONE:
         left   = region->horizontal_start;
         right  = region->horizontal_end;
         top    = region->vertical_start;
         bottom = region->vertical_end;
         break;

      case DISPLAY_CROP_MODE_OVERSCAN:
      {
         int32_t value;
         value  = region->cropped_horizontal_start + g_settings.display_active_start_offset;
         left   = (uint16_t)MAX_OF(value, 0);
         value  = region->cropped_horizontal_end + g_settings.display_active_end_offset;
         right  = (uint16_t)MAX_OF(value, (int32_t)left);
         value  = region->cropped_vertical_start + g_settings.display_line_start_offset;
         top    = (uint16_t)MAX_OF(value, 0);
         value  = region->cropped_vertical_end + g_settings.display_line_end_offset;
         bottom = (uint16_t)MAX_OF(value, (int32_t)top);
         break;
      }

      case DISPLAY_CROP_MODE_BORDERS:
      default:
         left   = (uint16_t)(display_left + (uint32_t)(int32_t)g_settings.display_active_start_offset);
         right  = (uint16_t)(display_right + (uint32_t)(int32_t)g_settings.display_active_end_offset);
         top    = (uint16_t)(display_top + (uint32_t)(int32_t)g_settings.display_line_start_offset);
         bottom = (uint16_t)(display_bottom + (uint32_t)(int32_t)g_settings.display_line_end_offset);
         break;
   }
   left   = CLAMP(left, region->horizontal_start, region->horizontal_end);
   right  = CLAMP(right, left, region->horizontal_end);
   top    = CLAMP(top, region->vertical_start, region->vertical_end);
   bottom = CLAMP(bottom, top, region->vertical_end);
   crtc->horizontal_visible_start = (uint16_t)left;
   crtc->horizontal_visible_end   = (uint16_t)right;
   crtc->vertical_visible_start   = (uint16_t)top;
   crtc->vertical_visible_end     = (uint16_t)bottom;

   width  = (right - left) / divider;
   height = (bottom - top) << height_shift;

   /* Pixels come from VRAM four at a time. TODO: check what is outside of the active region. */
   pixels     = (display_right < display_left) ? 0 : ((display_right - display_left) / divider);
   vram_width = (pixels == 1) ? 4 : ((pixels + 2u) & ~3u);

   /* A display that starts left of the picture is cropped, and one that starts later gets a border. */
   if (display_left >= left)
   {
      start = (display_left - left) / divider;
      skip  = 0;
   }
   else
   {
      start = 0;
      skip  = (left - display_left) / divider;
   }
   crtc->display_vram_left = (uint16_t)((GPU_DISPLAY_START_X() + skip) % VRAM_WIDTH);
   vram_width             -= MIN_OF(vram_width, skip);

   /* The same on the right. A display that starts past the picture must not put the start of it outside, or the
    * size of what is left, which subtracts it, wraps around. */
   start                     = MIN_OF(start, width);
   crtc->display_width       = (uint16_t)width;
   crtc->display_origin_left = (uint16_t)start;
   crtc->display_vram_width  = (uint16_t)MIN_OF(vram_width, width - start);

   if (display_top >= top)
   {
      start = (display_top - top) << y_shift;
      skip  = 0;
   }
   else
   {
      start = 0;
      skip  = (top - display_top) << y_shift;
   }
   crtc->display_vram_top = (uint16_t)((GPU_DISPLAY_START_Y() + skip) % VRAM_HEIGHT);

   {
      const uint32_t first = MAX_OF(display_top, top);
      const uint32_t last  = MIN_OF(display_bottom, bottom);
      vram_height          = (last - MIN_OF(last, first)) << height_shift;
   }
   start                    = MIN_OF(start, height);
   crtc->display_height     = (uint16_t)height;
   crtc->display_origin_top = (uint16_t)start;
   crtc->display_vram_height = (uint16_t)MIN_OF(vram_height, height - start);
}

/* The lines of the field on screen. Interlaced ones are longer and shorter in turns, the longer with the bit for the
 * field set in GPUSTAT: 263 and 262, or 313 and 312 in PAL. */
static uint32_t lines_of_field(void)
{
   const bool pal = (g_gpu.stat & GPUSTAT_PAL) != 0 && !g_gpu.force_ntsc_timings;
   if (!(g_gpu.stat & GPUSTAT_VERTICAL_INTERLACE))
      return pal ? PAL_TOTAL_LINES : NTSC_TOTAL_LINES;
   return (pal ? PAL_FIELD_LINES : NTSC_FIELD_LINES) + (g_gpu.crtc.interlaced_field ^ 1u);
}

static void update_crtc_config(void)
{
   static const uint8_t dot_clock_dividers[8] = { 10, 8, 5, 4, 7, 7, 7, 7 };
   gpu_crtc_t    *crtc    = &g_gpu.crtc;
   const bool     pal     = (g_gpu.stat & GPUSTAT_PAL) != 0;
   const uint32_t divider = dot_clock_dividers[((g_gpu.stat >> 17) & 3u) | (((g_gpu.stat >> 16) & 1u) << 2)];
   uint32_t       lines   = pal ? PAL_TOTAL_LINES : NTSC_TOTAL_LINES;
   uint32_t       ticks   = pal ? PAL_TICKS_PER_LINE : NTSC_TICKS_PER_LINE;
   uint32_t       left    = crtc->horizontal_display_range & 0xFFFu;
   uint32_t       right   = (crtc->horizontal_display_range >> 12) & 0xFFFu;
   uint32_t       top     = crtc->vertical_display_range & 0x3FFu;
   uint32_t       bottom  = (crtc->vertical_display_range >> 10) & 0x3FFu;
   TickCount      fractional_ticks = 0;
   double         field_lines;

   crtc->horizontal_sync_start     = pal ? PAL_HSYNC_TICKS : NTSC_HSYNC_TICKS;
   crtc->current_scanline         %= lines;
   crtc->current_tick_in_scanline %= system_scale_ticks_to_overclock((TickCount)ticks);
   crtc->in_hblank                 = crtc->current_tick_in_scanline >= crtc->horizontal_sync_start;

   crtc->dot_clock_divider = (uint16_t)divider;
   left   = (MIN_OF(left, ticks) / divider) * divider;
   right  = (MIN_OF(right, ticks) / divider) * divider;
   top    = MIN_OF(top, lines);
   bottom = MIN_OF(bottom, lines);

   if (pal && g_gpu.force_ntsc_timings)
   {
      left   = (left * NTSC_TICKS_PER_LINE) / PAL_TICKS_PER_LINE;
      right  = ((right * NTSC_TICKS_PER_LINE) + (PAL_TICKS_PER_LINE - 1)) / PAL_TICKS_PER_LINE;
      top    = (top * NTSC_TOTAL_LINES) / PAL_TOTAL_LINES;
      bottom = ((bottom * NTSC_TOTAL_LINES) + (PAL_TOTAL_LINES - 1)) / PAL_TOTAL_LINES;
      lines  = NTSC_TOTAL_LINES;
      ticks  = NTSC_TICKS_PER_LINE;
      crtc->current_scanline         %= NTSC_TOTAL_LINES;
      crtc->current_tick_in_scanline %= NTSC_TICKS_PER_LINE;
   }

   field_lines                    = lines;
   crtc->vertical_display_start   = (uint16_t)top;
   crtc->vertical_display_end     = (uint16_t)bottom;
   crtc->vertical_total           = (uint16_t)lines_of_field();
   if (g_gpu.stat & GPUSTAT_VERTICAL_INTERLACE)
   {
      /* On a console the shorter field may not get to the end of its display; here every field has one. */
      const uint32_t shorter = (lines == PAL_TOTAL_LINES) ? PAL_FIELD_LINES : NTSC_FIELD_LINES;
      crtc->vertical_display_end = (uint16_t)MIN_OF(bottom, shorter);
      crtc->current_scanline    %= crtc->vertical_total;
      field_lines                = shorter + 0.5;
   }
   crtc->horizontal_display_start = (uint16_t)system_scale_ticks_to_overclock((TickCount)left);
   crtc->horizontal_display_end   = (uint16_t)system_scale_ticks_to_overclock((TickCount)right);
   crtc->horizontal_total         = (uint16_t)system_scale_ticks_to_overclock((TickCount)ticks);

   g_system.vertical_frequency = (float)((double)system_to_crtc_ticks(g_system.ticks_per_second, &fractional_ticks) /
         ((double)crtc->horizontal_total * field_lines));

   update_crtc_display_parameters();
   gpu_update_crtc_tick_event();
}

static TickCount pending_crtc_ticks(void)
{
   TickCount fractional_ticks = g_gpu.crtc.fractional_ticks;
   return system_to_crtc_ticks(timing_event_ticks_since_last_execution(&g_gpu.crtc_tick_event), &fractional_ticks);
}

bool gpu_is_crtc_scanline_pending(void)
{
   const TickCount ticks = pending_crtc_ticks() + g_gpu.crtc.current_tick_in_scanline;
   return ticks >= (g_gpu.crtc.in_hblank ? g_gpu.crtc.horizontal_total : g_gpu.crtc.horizontal_sync_start);
}

/* What is drawn depends on the field on screen. */
#define SYNCHRONIZE_FIELD() \
   do \
   { \
      if (GPU_IS_INTERLACED_RENDERING_ENABLED() && gpu_is_crtc_scanline_pending()) \
         gpu_synchronize_crtc(); \
   } while (0)

static void crtc_tick_event(void *param, TickCount ticks, TickCount ticks_late)
{
   gpu_crtc_t *crtc = &g_gpu.crtc;
   const bool  old_hblank = crtc->in_hblank;
   uint32_t    lines;
   uint32_t    start_y;

   (void)param;
   (void)ticks_late;

   {
      const TickCount gpu_ticks = system_to_crtc_ticks(ticks, &crtc->fractional_ticks);
      crtc->current_tick_in_scanline += gpu_ticks;

      if (TIMERS_IS_USING_EXTERNAL_CLOCK(DOT_TIMER))
      {
         const uint32_t now    = (uint32_t)crtc->current_tick_in_scanline;
         const uint32_t before = dots_until(now - (uint32_t)gpu_ticks);
         const uint32_t dots   = (now / crtc->horizontal_total) * dots_until(crtc->horizontal_total) +
            dots_until(now % crtc->horizontal_total) - before;
         if (dots > 0)
            timers_add_ticks(DOT_TIMER, (TickCount)dots);
      }
   }

   if (crtc->current_tick_in_scanline < crtc->horizontal_total)
   {
      /* Still on the same line, which does not happen often. */
      crtc->in_hblank = crtc->current_tick_in_scanline >= crtc->horizontal_sync_start;
      if (!old_hblank && crtc->in_hblank && TIMERS_IS_USING_EXTERNAL_CLOCK(HBLANK_TIMER))
         timers_add_ticks(HBLANK_TIMER, 1);
      gpu_update_crtc_tick_event();
      return;
   }

   lines = (uint32_t)(crtc->current_tick_in_scanline / crtc->horizontal_total);
   crtc->current_tick_in_scanline %= crtc->horizontal_total;
   crtc->in_hblank = crtc->current_tick_in_scanline >= crtc->horizontal_sync_start;
   if (TIMERS_IS_USING_EXTERNAL_CLOCK(HBLANK_TIMER))
      timers_add_ticks(HBLANK_TIMER, (TickCount)((uint32_t)!old_hblank + (uint32_t)crtc->in_hblank + (lines - 1u)));

   while (lines > 0)
   {
      const uint32_t lines_left    = crtc->vertical_total - crtc->current_scanline;
      const uint32_t lines_now     = MIN_OF(lines, lines_left);
      const uint32_t prev_scanline = crtc->current_scanline;
      bool           vblank;

      crtc->current_scanline += lines_now;
      lines                  -= lines_now;

      /* The beam went all the way through the display. */
      if (prev_scanline < crtc->vertical_display_start && crtc->current_scanline >= crtc->vertical_display_end)
      {
         timers_set_gate(HBLANK_TIMER, false);
         crtc->in_vblank = false;
      }

      vblank = crtc->current_scanline < crtc->vertical_display_start ||
         crtc->current_scanline >= crtc->vertical_display_end;
      if (crtc->in_vblank != vblank)
      {
         if (vblank)
         {
            interrupt_controller_request(INTERRUPT_VBLANK);

            /* The picture is complete. */
            g_gpu.renderer->flush();
            g_gpu.renderer->update_display();
            system_frame_done();

            /* The other field is on screen from here on, so drawing goes to the right one. */
            crtc->interlaced_display_field =
               ((g_gpu.stat & (GPUSTAT_VERTICAL_RESOLUTION | GPUSTAT_VERTICAL_INTERLACE)) ==
                (GPUSTAT_VERTICAL_RESOLUTION | GPUSTAT_VERTICAL_INTERLACE)) ? (crtc->interlaced_field ^ 1u) : 0;
         }

         timers_set_gate(HBLANK_TIMER, vblank);
         crtc->in_vblank = vblank;
      }

      if (crtc->current_scanline == crtc->vertical_total)
      {
         crtc->current_scanline = 0;
         if (g_gpu.stat & GPUSTAT_VERTICAL_INTERLACE)
         {
            crtc->interlaced_field ^= 1u;
            crtc->vertical_total    = (uint16_t)lines_of_field();
         }
         else
            crtc->interlaced_field = 0; /* and the bit in GPUSTAT stays what it is, which is set after a reset */
      }
   }

   /* With 240 lines the bit alternates between lines, with 480 between fields. */
   start_y     = GPU_DISPLAY_START_Y();
   g_gpu.stat &= ~GPUSTAT_DISPLAY_LINE_LSB;
   if ((g_gpu.stat & (GPUSTAT_VERTICAL_RESOLUTION | GPUSTAT_VERTICAL_INTERLACE)) ==
         (GPUSTAT_VERTICAL_RESOLUTION | GPUSTAT_VERTICAL_INTERLACE))
   {
      /* The lines that are not drawn go by the bit, also during vblank (nugget, tests/gpu/dfe-480i). */
      crtc->active_line_lsb = (uint8_t)((start_y + (crtc->in_vblank ? 0u : crtc->interlaced_display_field)) & 1u);
      g_gpu.stat           |= (uint32_t)crtc->active_line_lsb << 31;
   }
   else
   {
      crtc->active_line_lsb = 0;
      g_gpu.stat           |= (start_y + (crtc->in_vblank ? 0u : crtc->current_scanline)) << 31;
   }
   /* It is the next field's from the last line of this one. */
   if (g_gpu.stat & GPUSTAT_VERTICAL_INTERLACE)
   {
      const uint32_t field = crtc->interlaced_field ^ (uint32_t)(crtc->current_scanline + 1u == crtc->vertical_total);
      g_gpu.stat = (g_gpu.stat & ~GPUSTAT_INTERLACED_FIELD) | (field ? 0 : GPUSTAT_INTERLACED_FIELD);
   }

   gpu_update_crtc_tick_event();
}

/* Command timing */

static void update_dma_request(void)
{
   bool send    = false;
   bool receive = false;
   bool request = false;

   switch (g_gpu.blitter_state)
   {
      /* A poly-line takes its vertices from the FIFO until the word that ends it, so to the DMA controller it
       * is no different from an idle GPU. */
      case BLITTER_IDLE:
      case BLITTER_DRAWING_POLYLINE:
         receive = FIFO_IS_EMPTY(g_gpu.fifo) || FIFO_SIZE(g_gpu.fifo) < g_gpu.command_total_words;
         break;

      case BLITTER_WRITING_VRAM:
         receive = FIFO_SIZE(g_gpu.fifo) < g_gpu.fifo_size;
         break;

      case BLITTER_READING_VRAM:
      default:
         send    = true;
         receive = FIFO_IS_EMPTY(g_gpu.fifo);
         break;
   }

   switch (DMA_DIRECTION())
   {
      case DMA_DIRECTION_OFF:
         break;
      case DMA_DIRECTION_GPUREAD:
         request = send;
         break;
      default:
         request = receive;
         break;
   }

   g_gpu.stat = (g_gpu.stat & ~(GPUSTAT_READY_TO_SEND_VRAM | GPUSTAT_READY_TO_RECEIVE_DMA | GPUSTAT_DMA_REQUEST)) |
      (send ? GPUSTAT_READY_TO_SEND_VRAM : 0) | (receive ? GPUSTAT_READY_TO_RECEIVE_DMA : 0) |
      (request ? GPUSTAT_DMA_REQUEST : 0);
   dma_set_request(DMA_CHANNEL_GPU, request);
}

static void update_gpu_idle(void)
{
   if (g_gpu.blitter_state == BLITTER_IDLE && g_gpu.pending_command_ticks <= 0 && FIFO_IS_EMPTY(g_gpu.fifo))
      g_gpu.stat |= GPUSTAT_IDLE;
   else
      g_gpu.stat &= ~GPUSTAT_IDLE;
}

static void update_command_tick_event(void)
{
   if (g_gpu.pending_command_ticks <= 0)
      timing_event_deactivate(&g_gpu.command_tick_event);
   else if (!g_gpu.command_tick_event.active)
      timing_event_set_interval_and_schedule(&g_gpu.command_tick_event,
            GPU_TO_SYSTEM_TICKS(g_gpu.pending_command_ticks));
}

static void command_tick_event(void *param, TickCount ticks, TickCount ticks_late)
{
   (void)param;
   (void)ticks_late;

   g_gpu.pending_command_ticks -= SYSTEM_TO_GPU_TICKS(ticks);
   timing_event_deactivate(&g_gpu.command_tick_event);

   /* A write by the DMA can lead here while commands run. */
   if (!g_gpu.syncing)
      execute_commands();

   update_gpu_idle();

   if (g_gpu.pending_command_ticks <= 0)
      g_gpu.pending_command_ticks = 0;
   else
      timing_event_set_interval_and_schedule(&g_gpu.command_tick_event,
            GPU_TO_SYSTEM_TICKS(g_gpu.pending_command_ticks));
}

/* Drawing state */

static void set_draw_mode(uint32_t mode)
{
   const uint32_t old_mode = g_gpu.draw_mode.mode;

   mode &= g_gpu.texture_disable_allowed ? GPU_DRAW_MODE_MASK : (GPU_DRAW_MODE_MASK & ~GPU_DRAW_MODE_TEXTURE_DISABLE);
   if (mode == old_mode)
      return;

   if ((mode ^ old_mode) & GPU_DRAW_MODE_TEXTURE_PAGE_MASK)
   {
      g_gpu.draw_mode.texture_page_x       = GPU_DRAW_MODE_PAGE_X(mode);
      g_gpu.draw_mode.texture_page_y       = GPU_DRAW_MODE_PAGE_Y(mode);
      g_gpu.draw_mode.texture_page_changed = true;
   }
   /* How deep its texels are says how wide it is, and whether it has a palette. */
   if (GPU_DRAW_MODE_TEXTURE_MODE(mode) != GPU_DRAW_MODE_TEXTURE_MODE(old_mode))
      g_gpu.draw_mode.texture_page_changed = true;
   g_gpu.draw_mode.mode = (uint16_t)mode;

   if ((g_gpu.stat ^ mode) & GPUSTAT_DRAW_TO_DISPLAYED_FIELD)
      g_gpu.renderer->flush();

   g_gpu.stat = (g_gpu.stat & ~(GPU_DRAW_MODE_GPUSTAT_MASK | GPUSTAT_TEXTURE_DISABLE)) |
      (mode & GPU_DRAW_MODE_GPUSTAT_MASK) | ((mode & GPU_DRAW_MODE_TEXTURE_DISABLE) ? GPUSTAT_TEXTURE_DISABLE : 0);
}

/* The console copies row after row, so where the destination is over the source and further down, rows are read that
 * were written before. A hardware renderer reads all of it first: it copies as many rows at a time as are not. */
static void copy_vram(uint32_t source, uint32_t destination, uint32_t width, uint32_t height)
{
   const uint32_t right = (GPU_XY_W(destination) - GPU_XY_W(source)) & VRAM_WIDTH_MASK;
   const uint32_t down  = (GPU_XY_H(destination) - GPU_XY_H(source)) & VRAM_HEIGHT_MASK;
   uint32_t       row   = 0;

   if (g_gpu.renderer != &g_gpu_sw_renderer && down != 0 && (right < width || VRAM_WIDTH - right < width))
   {
      for (; height - row > down; row += down)
         g_gpu.renderer->copy_vram(GPU_XY(GPU_XY_W(source), (GPU_XY_H(source) + row) & VRAM_HEIGHT_MASK),
               GPU_XY(GPU_XY_W(destination), (GPU_XY_H(destination) + row) & VRAM_HEIGHT_MASK), GPU_XY(width, down));
   }
   g_gpu.renderer->copy_vram(GPU_XY(GPU_XY_W(source), (GPU_XY_H(source) + row) & VRAM_HEIGHT_MASK),
         GPU_XY(GPU_XY_W(destination), (GPU_XY_H(destination) + row) & VRAM_HEIGHT_MASK), GPU_XY(width, height - row));
}

static void set_texture_palette(uint32_t palette)
{
   palette &= GPU_PALETTE_MASK;
   if (g_gpu.draw_mode.palette == palette)
      return;

   g_gpu.draw_mode.texture_palette_x    = GPU_PALETTE_X(palette);
   g_gpu.draw_mode.texture_palette_y    = GPU_PALETTE_Y(palette);
   g_gpu.draw_mode.palette              = (uint16_t)palette;
}

/* For a textured primitive, once its page and palette are set. */
static void load_palette(void)
{
   uint32_t palette, rest;

   if (!GPU_DRAW_MODE_USES_PALETTE(g_gpu.draw_mode.mode))
      return;
   palette = g_gpu.draw_mode.palette;
   rest    = GPU_LOADED_PALETTE_REST(g_gpu.loaded_palette);
   if (GPU_DRAW_MODE_TEXTURE_MODE(g_gpu.draw_mode.mode) == GPU_TEXTURE_MODE_PALETTE_8BIT && rest != palette)
   {
      rest     = palette;
      palette |= GPU_LOAD_PALETTE_256;
   }
   else if (GPU_LOADED_PALETTE_FIRST(g_gpu.loaded_palette) == palette)
      return;

   g_gpu.loaded_palette           = (rest << 16) | (palette & GPU_PALETTE_MASK);
   g_gpu.draw_mode.palette_loaded = true;
   if (g_gpu.renderer == &g_gpu_sw_renderer || g_gpu.software_readbacks)
      gpu_backend_load_palette(palette);
}

/* All that is said to be loaded, from what is in VRAM now, for a software renderer that did not see it */
void gpu_load_loaded_palette(void)
{
   const uint32_t first = GPU_LOADED_PALETTE_FIRST(g_gpu.loaded_palette);
   const uint32_t rest  = GPU_LOADED_PALETTE_REST(g_gpu.loaded_palette);
   if (rest != 0xFFFFu)
      gpu_backend_load_palette(rest | GPU_LOAD_PALETTE_256);
   if (first != rest)
      gpu_backend_load_palette(first);
}

static void set_texture_window(uint32_t value)
{
   uint32_t mask_x, mask_y;

   value &= TEXTURE_WINDOW_MASK;
   if (g_gpu.draw_mode.texture_window_value == value)
      return;

   g_gpu.renderer->flush();

   mask_x = value & 0x1Fu;
   mask_y = (value >> 5) & 0x1Fu;
   g_gpu.draw_mode.texture_window.and_x   = (uint8_t)~(mask_x * 8u);
   g_gpu.draw_mode.texture_window.and_y   = (uint8_t)~(mask_y * 8u);
   g_gpu.draw_mode.texture_window.or_x    = (uint8_t)(((value >> 10) & mask_x) * 8u);
   g_gpu.draw_mode.texture_window.or_y    = (uint8_t)(((value >> 15) & mask_y) * 8u);
   g_gpu.draw_mode.texture_window_value   = value;
   g_gpu.draw_mode.texture_window_changed = true;
}

void gpu_set_display_parameters(void)
{
   const gpu_crtc_t *crtc    = &g_gpu.crtc;
   host_display_t   *display = g_gpu.display;

   display->size         = HOST_SIZE(crtc->display_width, crtc->display_height);
   display->active_start = HOST_SIZE(crtc->display_origin_left, crtc->display_origin_top);
   display->active_size  = HOST_SIZE(crtc->display_vram_width, crtc->display_vram_height);
   display->aspect_ratio = gpu_display_aspect_ratio();
}

void gpu_clip_to_drawing_area(gpu_rect_t *clip, int32_t min_x, int32_t min_y, int32_t max_x, int32_t max_y)
{
   const int32_t left   = (int32_t)g_gpu.drawing_area.left;
   const int32_t top    = (int32_t)g_gpu.drawing_area.top;
   const int32_t right  = (int32_t)g_gpu.drawing_area.right;
   const int32_t bottom = (int32_t)g_gpu.drawing_area.bottom;

   /* Right and bottom win if the area is upside down, in which case poly-lines still take time. */
   min_x = MAX_OF(min_x, left);
   min_y = MAX_OF(min_y, top);
   max_x = MAX_OF(max_x, left);
   max_y = MAX_OF(max_y, top);
   clip->left   = (uint32_t)MIN_OF(min_x, right);
   clip->top    = (uint32_t)MIN_OF(min_y, bottom);
   clip->right  = (uint32_t)MIN_OF(max_x, right) + 1u;
   clip->bottom = (uint32_t)MIN_OF(max_y, bottom) + 1u;
}

void gpu_add_triangle_ticks(uint32_t v0, uint32_t v1, uint32_t v2, uint32_t rc)
{
   /* Wrong for triangles that are partly outside of the drawing area, usually too little rather than too much.
    * Better would be to intersect the edges with it. */
   const int32_t left   = (int32_t)g_gpu.drawing_area.left;
   const int32_t top    = (int32_t)g_gpu.drawing_area.top;
   const int32_t right  = (int32_t)g_gpu.drawing_area.right;
   const int32_t bottom = (int32_t)g_gpu.drawing_area.bottom;
   int32_t       x1 = GPU_XY_X(v0), y1 = GPU_XY_Y(v0);
   int32_t       x2 = GPU_XY_X(v1), y2 = GPU_XY_Y(v1);
   int32_t       x3 = GPU_XY_X(v2), y3 = GPU_XY_Y(v2);
   int32_t       pixels;

#define CLAMP_COORDINATE(value, low, high) \
   ((value) = ((value) < (low)) ? (low) : (((value) >= (high)) ? ((high) - 1) : (value)))
   CLAMP_COORDINATE(x1, left, right);
   CLAMP_COORDINATE(x2, left, right);
   CLAMP_COORDINATE(x3, left, right);
   CLAMP_COORDINATE(y1, top, bottom);
   CLAMP_COORDINATE(y2, top, bottom);
   CLAMP_COORDINATE(y3, top, bottom);
#undef CLAMP_COORDINATE

   pixels = (x1 * y2 + x2 * y3 + x3 * y1 - x1 * y3 - x2 * y1 - x3 * y2) / 2;
   if (pixels < 0)
      pixels = -pixels;
   if (rc & GPU_RC_TEXTURED)
      pixels += pixels;
   if ((rc & GPU_RC_TRANSPARENT) || (g_gpu.stat & GPUSTAT_CHECK_MASK))
      pixels += (pixels + 1) / 2;
   if (GPUSTAT_SKIPS_ACTIVE_FIELD(g_gpu.stat))
      pixels /= 2;

   ADD_COMMAND_TICKS(pixels);
}

void gpu_add_rectangle_ticks(uint32_t width, uint32_t height, uint32_t rc)
{
   uint32_t ticks_per_row = width;
   if (rc & GPU_RC_TEXTURED)
      ticks_per_row += width;
   if ((rc & GPU_RC_TRANSPARENT) || (g_gpu.stat & GPUSTAT_CHECK_MASK))
      ticks_per_row += (width + 1u) / 2u;
   if (GPUSTAT_SKIPS_ACTIVE_FIELD(g_gpu.stat))
      height = MAX_OF(height / 2u, 1u);

   ADD_COMMAND_TICKS(ticks_per_row * height);
}

void gpu_add_line_ticks(uint32_t width, uint32_t height)
{
   if (GPUSTAT_SKIPS_ACTIVE_FIELD(g_gpu.stat))
      height = MAX_OF(height / 2u, 1u);

   ADD_COMMAND_TICKS(MAX_OF(width, height));
}

/* GP0 commands */

#define ZERO_IS(value, value_for_zero) (((value) == 0) ? (value_for_zero) : (value))

/* Up to count words of the FIFO go behind those that are there. */
static void blit_from_fifo(uint32_t count)
{
   uint32_t       *dst    = g_gpu.blit_buffer + g_gpu.blit_size;
   const uint32_t  head   = g_gpu.fifo.h.head;
   const uint32_t  to_end = GPU_FIFO_SIZE - head;
   const uint32_t  first  = MIN_OF(count, to_end);
   uint32_t        i;

   for (i = 0; i < first; i++)
      dst[i] = (uint32_t)g_gpu.fifo.data[head + i];
   for (; i < count; i++)
      dst[i] = (uint32_t)g_gpu.fifo.data[i - first];

   FIFO_REMOVE(g_gpu.fifo, count);
   g_gpu.blit_size += count;
}

static void finish_vram_write(void)
{
   const uint32_t x      = g_gpu.vram_transfer.x;
   const uint32_t y      = g_gpu.vram_transfer.y;
   const uint32_t width  = g_gpu.vram_transfer.width;
   const uint32_t height = g_gpu.vram_transfer.height;
   bool           set_mask, check_mask;

   SYNCHRONIZE_FIELD();
   g_gpu.renderer->flush();

   set_mask   = (g_gpu.stat & GPUSTAT_SET_MASK) != 0;
   check_mask = (g_gpu.stat & GPUSTAT_CHECK_MASK) != 0;
   if (g_gpu.blit_remaining_words == 0)
      g_gpu.renderer->update_vram(GPU_XY(x, y), GPU_XY(width, height), g_gpu.blit_buffer, set_mask, check_mask);
   else
   {
      /* It was cut short. Whole lines, and what there is of the next one. */
      const uint32_t words  = (width * height + 1u) / 2u - g_gpu.blit_remaining_words;
      const uint32_t rows   = (words * 2u) / width;
      const uint32_t pixels = (words * 2u) % width;
      const uint16_t *image = (const uint16_t*)g_gpu.blit_buffer;
      if (rows > 0)
         g_gpu.renderer->update_vram(GPU_XY(x, y), GPU_XY(width, rows), image, set_mask, check_mask);
      if (pixels > 0)
         g_gpu.renderer->update_vram(GPU_XY(x, (y + rows) & VRAM_HEIGHT_MASK), GPU_XY(pixels, 1),
               image + width * rows, set_mask, check_mask);
   }

   g_gpu.blit_size = 0;
   memset(&g_gpu.vram_transfer, 0, sizeof(g_gpu.vram_transfer));
   g_gpu.blitter_state = BLITTER_IDLE;
}

/* A primitive whose words are all there; the first one is rc. */
static void draw_primitive(uint32_t rc)
{
   g_gpu.render_command = rc;
   FIFO_REMOVE(g_gpu.fifo, 1);
   g_gpu.renderer->draw();
   END_COMMAND();
}

#define NEED_WORDS(count) \
   do \
   { \
      if (FIFO_SIZE(g_gpu.fifo) < (count)) \
      { \
         g_gpu.command_total_words = (count); \
         return false; \
      } \
   } while (0)

/* The command the FIFO starts with; false if not all of its words are there yet. */
static bool execute_command(void)
{
   const uint32_t word = GPU_FIFO_PEEK(0);

   switch (word >> 29)
   {
      case 0:
         switch (word >> 24)
         {
            case 0x01: /* clear cache */
               g_gpu.loaded_palette = GPU_LOADED_PALETTE_NONE;
               ADD_COMMAND_TICKS(1);
               break;

            case 0x02: /* fill */
            {
               uint32_t position, size, width, height;
               NEED_WORDS(3);
               SYNCHRONIZE_FIELD();
               g_gpu.renderer->flush();

               position = GPU_FIFO_PEEK(1) & ((VRAM_HEIGHT_MASK << 16) | 0x3F0u);
               size     = GPU_FIFO_PEEK(2);
               width    = ((size & VRAM_WIDTH_MASK) + 0xFu) & ~0xFu;
               height   = (size >> 16) & VRAM_HEIGHT_MASK;
               FIFO_REMOVE(g_gpu.fifo, 3);
               if (width > 0 && height > 0)
                  g_gpu.renderer->fill_vram(position, GPU_XY(width, height), word & 0x00FFFFFFu);

               ADD_COMMAND_TICKS(46u + ((width / 8u) + 9u) * height);
               END_COMMAND();
               return true;
            }

            case 0x1F: /* interrupt */
               if (!(g_gpu.stat & GPUSTAT_INTERRUPT))
               {
                  g_gpu.stat |= GPUSTAT_INTERRUPT;
                  interrupt_controller_request(INTERRUPT_GPU);
               }
               ADD_COMMAND_TICKS(1);
               break;

            default:
               break;
         }
         break;

      case GPU_PRIMITIVE_POLYGON:
      {
         /* quad, shaded, textured */
         static const uint16_t setup_ticks[2][2][2] = { { { 46, 226 }, { 334, 496 } }, { { 82, 262 }, { 370, 532 } } };
         const uint32_t quad     = (word & GPU_RC_QUAD) != 0;
         const uint32_t shaded   = (word & GPU_RC_SHADED) != 0;
         const uint32_t textured = (word & GPU_RC_TEXTURED) != 0;
         /* The colour of the first vertex is in the first word. */
         NEED_WORDS((1u + textured + shaded) * (3u + quad) + (shaded ^ 1u));
         SYNCHRONIZE_FIELD();

         ADD_COMMAND_TICKS(setup_ticks[quad][shaded][textured]);
         if (textured)
         {
            const uint32_t mode = GPU_FIFO_PEEK(4u + shaded) >> 16;
            set_draw_mode((mode & GPU_DRAW_MODE_POLYGON_MASK) | (g_gpu.draw_mode.mode & ~GPU_DRAW_MODE_POLYGON_MASK));
            set_texture_palette(GPU_FIFO_PEEK(2) >> 16);
            load_palette();
         }
         draw_primitive(word);
         return true;
      }

      case GPU_PRIMITIVE_LINE:
         if (!(word & GPU_RC_POLYLINE))
         {
            NEED_WORDS((word & GPU_RC_SHADED) ? 4u : 3u);
            SYNCHRONIZE_FIELD();
            draw_primitive(word);
            return true;
         }

         /* At least two vertices; the word that ends it is looked for after them. */
         NEED_WORDS((word & GPU_RC_SHADED) ? 4u : 3u);
         SYNCHRONIZE_FIELD();
         ADD_COMMAND_TICKS(16);
         g_gpu.render_command = word;
         FIFO_REMOVE(g_gpu.fifo, 1);
         g_gpu.blit_size = 0;
         blit_from_fifo((word & GPU_RC_SHADED) ? 3u : 2u);
         g_gpu.blitter_state       = BLITTER_DRAWING_POLYLINE;
         g_gpu.command_total_words = 0;
         return true;

      case GPU_PRIMITIVE_RECTANGLE:
         NEED_WORDS(2u + ((word & GPU_RC_TEXTURED) != 0) +
               (GPU_RC_RECTANGLE_SIZE(word) == GPU_RECTANGLE_SIZE_VARIABLE));
         SYNCHRONIZE_FIELD();
         if (word & GPU_RC_TEXTURED)
         {
            set_texture_palette(GPU_FIFO_PEEK(2) >> 16);
            load_palette();
         }
         ADD_COMMAND_TICKS(16);
         draw_primitive(word);
         return true;

      case 4: /* VRAM to VRAM */
      {
         uint32_t source, destination, width, height;
         NEED_WORDS(4);
         source      = GPU_FIFO_PEEK(1) & ((VRAM_HEIGHT_MASK << 16) | VRAM_WIDTH_MASK);
         destination = GPU_FIFO_PEEK(2) & ((VRAM_HEIGHT_MASK << 16) | VRAM_WIDTH_MASK);
         width       = GPU_FIFO_PEEK(3) & VRAM_WIDTH_MASK;
         height      = (GPU_FIFO_PEEK(3) >> 16) & VRAM_HEIGHT_MASK;
         width       = ZERO_IS(width, VRAM_WIDTH);
         height      = ZERO_IS(height, VRAM_HEIGHT);
         FIFO_REMOVE(g_gpu.fifo, 4);

         /* Most games end a frame with a 2x2 copy onto itself. */
         if (source != destination || (g_gpu.stat & GPUSTAT_SET_MASK))
         {
            g_gpu.renderer->flush();
            copy_vram(source, destination, width, height);
         }

         ADD_COMMAND_TICKS(width * height * 2u);
         END_COMMAND();
         return true;
      }

      case 5: /* CPU to VRAM */
      {
         uint32_t width, height;
         NEED_WORDS(3);
         width  = GPU_FIFO_PEEK(2) & VRAM_WIDTH_MASK;
         height = (GPU_FIFO_PEEK(2) >> 16) & VRAM_HEIGHT_MASK;
         width  = ZERO_IS(width, VRAM_WIDTH);
         height = ZERO_IS(height, VRAM_HEIGHT);
         g_gpu.vram_transfer.x      = (uint16_t)(GPU_FIFO_PEEK(1) & VRAM_WIDTH_MASK);
         g_gpu.vram_transfer.y      = (uint16_t)((GPU_FIFO_PEEK(1) >> 16) & VRAM_HEIGHT_MASK);
         g_gpu.vram_transfer.width  = (uint16_t)width;
         g_gpu.vram_transfer.height = (uint16_t)height;
         g_gpu.blit_remaining_words = (width * height + 1u) / 2u;
         g_gpu.command_total_words  = 0;
         g_gpu.blitter_state        = BLITTER_WRITING_VRAM;
         FIFO_REMOVE(g_gpu.fifo, 3);
         return true;
      }

      case 6: /* VRAM to CPU */
      {
         uint32_t position, size;
         NEED_WORDS(3);
         position = GPU_FIFO_PEEK(1) & ((VRAM_HEIGHT_MASK << 16) | VRAM_WIDTH_MASK);
         size     = GPU_FIFO_PEEK(2);
         g_gpu.vram_transfer.x      = (uint16_t)GPU_XY_W(position);
         g_gpu.vram_transfer.y      = (uint16_t)GPU_XY_H(position);
         g_gpu.vram_transfer.width  = (uint16_t)((((size & 0xFFFFu) - 1u) & VRAM_WIDTH_MASK) + 1u);
         g_gpu.vram_transfer.height = (uint16_t)((((size >> 16) - 1u) & VRAM_HEIGHT_MASK) + 1u);
         FIFO_REMOVE(g_gpu.fifo, 3);

         g_gpu.renderer->flush();
         g_gpu.renderer->read_vram(position, GPU_XY(g_gpu.vram_transfer.width, g_gpu.vram_transfer.height));
         g_gpu.blitter_state       = BLITTER_READING_VRAM;
         g_gpu.command_total_words = 0;
         return true;
      }

      default: /* the drawing state */
         switch (word >> 24)
         {
            case 0xE1:
               set_draw_mode(word & 0xFFFFu);
               ADD_COMMAND_TICKS(1);
               break;

            case 0xE2:
               set_texture_window(word & 0x00FFFFFFu);
               ADD_COMMAND_TICKS(1);
               break;

            case 0xE3:
            {
               const uint32_t left = word & VRAM_WIDTH_MASK;
               const uint32_t top  = (word >> 10) & VRAM_HEIGHT_MASK;
               if (g_gpu.drawing_area.left != left || g_gpu.drawing_area.top != top)
               {
                  g_gpu.renderer->flush();
                  g_gpu.drawing_area.left    = left;
                  g_gpu.drawing_area.top     = top;
                  g_gpu.drawing_area_changed = true;
               }
               ADD_COMMAND_TICKS(1);
               break;
            }

            case 0xE4:
            {
               const uint32_t right  = word & VRAM_WIDTH_MASK;
               const uint32_t bottom = (word >> 10) & VRAM_HEIGHT_MASK;
               if (g_gpu.drawing_area.right != right || g_gpu.drawing_area.bottom != bottom)
               {
                  g_gpu.renderer->flush();
                  g_gpu.drawing_area.right   = right;
                  g_gpu.drawing_area.bottom  = bottom;
                  g_gpu.drawing_area_changed = true;
               }
               ADD_COMMAND_TICKS(1);
               break;
            }

            case 0xE5:
            {
               const int32_t x = GPU_TRUNCATE_POSITION(word);
               const int32_t y = GPU_TRUNCATE_POSITION(word >> 11);
               if (g_gpu.drawing_offset_x != x || g_gpu.drawing_offset_y != y)
               {
                  g_gpu.renderer->flush();
                  g_gpu.drawing_offset_x = x;
                  g_gpu.drawing_offset_y = y;
               }
               ADD_COMMAND_TICKS(1);
               break;
            }

            case 0xE6:
            {
               const uint32_t stat = (g_gpu.stat & ~(GPUSTAT_SET_MASK | GPUSTAT_CHECK_MASK)) | ((word & 3u) << 11);
               if (g_gpu.stat != stat)
               {
                  g_gpu.renderer->flush();
                  g_gpu.stat = stat;
               }
               ADD_COMMAND_TICKS(1);
               break;
            }

            default:
               break;
         }
         break;
   }

   /* The ones of a single word, and those that do nothing. */
   FIFO_REMOVE(g_gpu.fifo, 1);
   END_COMMAND();
   return true;
}

/* Takes vertices until the word that ends the poly-line. */
static void execute_polyline(void)
{
   const bool     shaded = (g_gpu.render_command & GPU_RC_SHADED) != 0;
   const uint32_t size   = FIFO_SIZE(g_gpu.fifo);
   /* It takes the place of the first word of a vertex. */
   uint32_t       end    = shaded ? ((g_gpu.blit_size & 1u) ^ 1u) : 0u;
   bool           found;

   while (end < size && (GPU_FIFO_PEEK(end) & 0xF000F000u) != 0x50005000u)
      end += shaded ? 2u : 1u;
   found = end < size;
   blit_from_fifo(MIN_OF(end, size));

   if (found)
   {
      FIFO_REMOVE(g_gpu.fifo, 1);
      g_gpu.renderer->draw();
      g_gpu.blit_size = 0;
      END_COMMAND();
      return;
   }

   /* Without one the game can send vertices forever: draw what is there, and carry on from its last vertex.
    * Shaded words alternate between colour and position after the first position, so an even count ends with the
    * colour of a vertex still to come, which is kept. */
   if (GPU_POLYLINE_VERTEX_COUNT() >= GPU_MAX_POLYLINE_VERTICES)
   {
      const uint32_t  count = g_gpu.blit_size;
      uint32_t       *words = g_gpu.blit_buffer;

      g_gpu.renderer->draw();
      if (!shaded)
      {
         words[0]        = words[count - 1u];
         g_gpu.blit_size = 1;
      }
      else
      {
         const uint32_t last    = ((count & 1u) == 0) ? (count - 2u) : (count - 1u);
         g_gpu.render_command   = (g_gpu.render_command & ~GPU_RC_COLOR_MASK) | (words[last - 1u] & GPU_RC_COLOR_MASK);
         words[0]               = words[last];
         words[1]               = words[count - 1u];
         g_gpu.blit_size        = count - last;
      }
   }
}

/* The next words of an image; there are count of them. */
#define TOOK_IMAGE_WORDS(count) \
   do \
   { \
      g_gpu.blit_remaining_words -= (count); \
      if (g_gpu.blit_remaining_words == 0) \
         finish_vram_write(); \
   } while (0)

static void execute_commands(void)
{
   /* Only DMA transfers that feed the FIFO advance the CPU's pending ticks in here. */
   TickCount dma_start_ticks = g_state.pending_ticks;

   g_gpu.syncing = true;
   for (;;)
   {
      TickCount dma_ticks;

      while (g_gpu.pending_command_ticks <= g_gpu.max_run_ahead && !FIFO_IS_EMPTY(g_gpu.fifo))
      {
         if (g_gpu.blitter_state == BLITTER_IDLE)
         {
            if (!execute_command())
               break;
         }
         else if (g_gpu.blitter_state == BLITTER_WRITING_VRAM)
         {
            const uint32_t count = MIN_OF(g_gpu.blit_remaining_words, FIFO_SIZE(g_gpu.fifo));
            blit_from_fifo(count);
            TOOK_IMAGE_WORDS(count);
         }
         else if (g_gpu.blitter_state == BLITTER_DRAWING_POLYLINE)
         {
            execute_polyline();
            if (g_gpu.blitter_state == BLITTER_DRAWING_POLYLINE)
               break;
         }
         else
            break;
      }

      g_gpu.fifo_pushed = false;
      update_dma_request();
      if (!g_gpu.fifo_pushed)
         break;

      /* Commands that take no GPU time let a linked list that loops refill the FIFO forever without time passing.
       * Past this much DMA time it counts as GPU time, so the FIFO fills and the events get a turn. */
      dma_ticks = g_state.pending_ticks - dma_start_ticks;
      if (dma_ticks > MAX_DMA_TICKS_PER_BATCH)
      {
         ADD_COMMAND_TICKS(SYSTEM_TO_GPU_TICKS(dma_ticks));
         dma_start_ticks = g_state.pending_ticks;
      }
   }

   update_gpu_idle();
   g_gpu.syncing = false;
}

/* Registers and DMA */

static uint32_t read_gpuread(void)
{
   uint32_t value = 0;
   unsigned i;

   if (g_gpu.blitter_state != BLITTER_READING_VRAM)
      return g_gpu.gpuread_latch;

   /* Two pixels, or one and zero at the end of an odd number of them. */
   for (i = 0; i < 2; i++)
   {
      const uint32_t x = (uint32_t)(g_gpu.vram_transfer.x + g_gpu.vram_transfer.col) & VRAM_WIDTH_MASK;
      const uint32_t y = (uint32_t)(g_gpu.vram_transfer.y + g_gpu.vram_transfer.row) & VRAM_HEIGHT_MASK;
      value |= (uint32_t)g_vram[y * VRAM_WIDTH + x] << (i * 16);

      if (++g_gpu.vram_transfer.col != g_gpu.vram_transfer.width)
         continue;
      g_gpu.vram_transfer.col = 0;
      if (++g_gpu.vram_transfer.row != g_gpu.vram_transfer.height)
         continue;

      /* That was all of it. Commands may have been written meanwhile. */
      memset(&g_gpu.vram_transfer, 0, sizeof(g_gpu.vram_transfer));
      g_gpu.blitter_state = BLITTER_IDLE;
      execute_commands();
      update_command_tick_event();
      break;
   }

   g_gpu.gpuread_latch = value;
   return value;
}

/* Up to count words of the image being read, but not its last one, which ends the transfer. */
static uint32_t read_image_words(uint32_t *words, uint32_t count)
{
   const uint32_t  start_x = g_gpu.vram_transfer.x;
   const uint32_t  start_y = g_gpu.vram_transfer.y;
   const uint32_t  width   = g_gpu.vram_transfer.width;
   uint32_t        col     = g_gpu.vram_transfer.col;
   uint32_t        row     = g_gpu.vram_transfer.row;
   const uint32_t  left    = (g_gpu.vram_transfer.height - row) * width - col;
   const uint16_t *line    = &g_vram[((start_y + row) & VRAM_HEIGHT_MASK) * VRAM_WIDTH];
   uint32_t        i;

   count = MIN_OF(count, (left - 1u) / 2u);
   if (count == 0)
      return 0;

#define NEXT_PIXEL() \
   do \
   { \
      if (++col == width) \
      { \
         col  = 0; \
         row++; \
         line = &g_vram[((start_y + row) & VRAM_HEIGHT_MASK) * VRAM_WIDTH]; \
      } \
   } while (0)
   for (i = 0; i < count; i++)
   {
      uint32_t value = line[(start_x + col) & VRAM_WIDTH_MASK];
      NEXT_PIXEL();
      value |= (uint32_t)line[(start_x + col) & VRAM_WIDTH_MASK] << 16;
      NEXT_PIXEL();
      words[i] = value;
   }
#undef NEXT_PIXEL

   g_gpu.vram_transfer.col = (uint16_t)col;
   g_gpu.vram_transfer.row = (uint16_t)row;
   g_gpu.gpuread_latch     = words[count - 1u];
   return count;
}

void gpu_dma_read(uint32_t *words, uint32_t word_count)
{
   uint32_t i = 0;

   if (DMA_DIRECTION() != DMA_DIRECTION_GPUREAD)
   {
      memset(words, 0xFF, word_count * sizeof(uint32_t));
      return;
   }

   if (g_gpu.blitter_state == BLITTER_READING_VRAM)
      i = read_image_words(words, word_count);
   for (; i < word_count; i++)
      words[i] = read_gpuread();
}

void gpu_dma_write_ram(uint32_t address, uint32_t increment, uint32_t mask, uint32_t word_count)
{
   if (DMA_DIRECTION() != DMA_DIRECTION_CPU_TO_GP0)
      return;

   /* The words of an image, when nothing waits, go from RAM to where the rest of it is. */
   if (g_gpu.blitter_state == BLITTER_WRITING_VRAM && !g_gpu.syncing && FIFO_IS_EMPTY(g_gpu.fifo) &&
         g_gpu.pending_command_ticks <= g_gpu.max_run_ahead && word_count <= GPU_FIFO_SIZE)
   {
      const uint32_t  count = MIN_OF(word_count, g_gpu.blit_remaining_words);
      uint32_t       *dst   = g_gpu.blit_buffer + g_gpu.blit_size;
      uint32_t        i;

      if (increment == sizeof(uint32_t) && address + count * sizeof(uint32_t) <= mask + 1u)
      {
         memcpy(dst, g_ram + address, count * sizeof(uint32_t));
         address = (address + count * sizeof(uint32_t)) & mask;
      }
      else
         for (i = 0; i < count; i++)
         {
            memcpy(&dst[i], g_ram + address, sizeof(uint32_t));
            address = (address + increment) & mask;
         }
      word_count      -= count;
      g_gpu.blit_size += count;

      g_gpu.syncing = true;
      TOOK_IMAGE_WORDS(count);
      g_gpu.syncing = false;
   }

   for (; word_count > 0; word_count--)
   {
      uint32_t value;
      /* Only a transfer far larger than any game's fills it. Past that the words are lost, as they would
       * otherwise go over ones that were not read. */
      if (FIFO_IS_FULL(g_gpu.fifo))
         break;
      memcpy(&value, g_ram + address, sizeof(value));
      FIFO_PUSH(g_gpu.fifo, ((uint64_t)address << 32) | value);
      address = (address + increment) & mask;
   }

   g_gpu.fifo_pushed = true;
   if (!g_gpu.syncing)
   {
      execute_commands();
      update_command_tick_event();
   }
   else
      update_dma_request();
}

/* GP1(00h) */
static void soft_reset(void)
{
   g_gpu.renderer->flush();
   if (g_gpu.blitter_state == BLITTER_WRITING_VRAM)
      finish_vram_write();

   g_gpu.stat = (g_gpu.stat & (GPUSTAT_DMA_REQUEST | GPUSTAT_IDLE |
            GPUSTAT_READY_TO_SEND_VRAM | GPUSTAT_READY_TO_RECEIVE_DMA | GPUSTAT_DISPLAY_LINE_LSB)) |
      GPUSTAT_DISPLAY_DISABLE | GPUSTAT_INTERLACED_FIELD | ((g_system.region == CONSOLE_REGION_PAL) ? GPUSTAT_PAL : 0);
   memset(&g_gpu.drawing_area, 0, sizeof(g_gpu.drawing_area));
   g_gpu.drawing_area_changed          = true;
   g_gpu.drawing_offset_x              = 0;
   g_gpu.drawing_offset_y              = 0;
   g_gpu.crtc.display_address_start    = 0;
   g_gpu.crtc.horizontal_display_range = 0xC60260;
   g_gpu.crtc.vertical_display_range   = 0x3FC10;
   g_gpu.blitter_state                 = BLITTER_IDLE;
   g_gpu.pending_command_ticks         = 0;
   g_gpu.command_total_words           = 0;
   memset(&g_gpu.vram_transfer, 0, sizeof(g_gpu.vram_transfer));
   FIFO_CLEAR(g_gpu.fifo);
   g_gpu.blit_size                      = 0;
   g_gpu.blit_remaining_words           = 0;
   g_gpu.draw_mode.texture_window_value = 0xFFFFFFFFu;
   g_gpu.loaded_palette                 = GPU_LOADED_PALETTE_NONE;
   set_draw_mode(0);
   set_texture_palette(0);
   set_texture_window(0);
   update_dma_request();
   update_crtc_config();
   update_command_tick_event();
   update_gpu_idle();
}

static void write_gp1(uint32_t value)
{
   const uint32_t param = value & 0x00FFFFFFu;

   switch ((value >> 24) & 0x3Fu)
   {
      case 0x00: /* reset */
         timing_event_invoke_early(&g_gpu.command_tick_event, false);
         gpu_synchronize_crtc();
         soft_reset();
         break;

      case 0x01: /* clear the FIFO */
         timing_event_invoke_early(&g_gpu.command_tick_event, false);
         gpu_synchronize_crtc();
         if (g_gpu.blitter_state == BLITTER_WRITING_VRAM)
            finish_vram_write();
         END_COMMAND();
         memset(&g_gpu.vram_transfer, 0, sizeof(g_gpu.vram_transfer));
         FIFO_CLEAR(g_gpu.fifo);
         g_gpu.blit_size             = 0;
         g_gpu.blit_remaining_words  = 0;
         g_gpu.pending_command_ticks = 0;
         timing_event_deactivate(&g_gpu.command_tick_event);
         update_dma_request();
         update_gpu_idle();
         break;

      case 0x02: /* acknowledge the interrupt */
         g_gpu.stat &= ~GPUSTAT_INTERRUPT;
         break;

      case 0x03: /* display off or on */
         gpu_synchronize_crtc();
         if (value & 1u)
         {
            if (!(g_gpu.stat & GPUSTAT_DISPLAY_DISABLE) && GPU_IS_INTERLACED_DISPLAY_ENABLED())
               g_gpu.renderer->clear_display();
            g_gpu.stat |= GPUSTAT_DISPLAY_DISABLE;
         }
         else
            g_gpu.stat &= ~GPUSTAT_DISPLAY_DISABLE;
         break;

      case 0x04: /* DMA direction */
         if (DMA_DIRECTION() != param)
         {
            g_gpu.stat = (g_gpu.stat & ~GPUSTAT_DMA_DIRECTION) | ((param & 3u) << GPUSTAT_DMA_DIRECTION_SHIFT);
            update_dma_request();
         }
         break;

      case 0x05: /* where the display starts in VRAM */
         if (g_gpu.crtc.display_address_start != (param & DISPLAY_ADDRESS_START_MASK))
         {
            gpu_synchronize_crtc();
            g_gpu.crtc.display_address_start = param & DISPLAY_ADDRESS_START_MASK;
            update_crtc_display_parameters();
         }
         break;

      case 0x06: /* the horizontal range on screen */
         if (g_gpu.crtc.horizontal_display_range != (param & HORIZONTAL_DISPLAY_RANGE_MASK))
         {
            gpu_synchronize_crtc();
            g_gpu.crtc.horizontal_display_range = param & HORIZONTAL_DISPLAY_RANGE_MASK;
            update_crtc_config();
         }
         break;

      case 0x07: /* the vertical range on screen */
         if (g_gpu.crtc.vertical_display_range != (param & VERTICAL_DISPLAY_RANGE_MASK))
         {
            gpu_synchronize_crtc();
            g_gpu.crtc.vertical_display_range = param & VERTICAL_DISPLAY_RANGE_MASK;
            update_crtc_config();
         }
         break;

      case 0x08: /* display mode */
      {
         const uint32_t mask = GPUSTAT_REVERSE | GPUSTAT_HORIZONTAL_RESOLUTION_2 | GPUSTAT_HORIZONTAL_RESOLUTION_1 |
            GPUSTAT_VERTICAL_RESOLUTION | GPUSTAT_PAL | GPUSTAT_DISPLAY_24BIT | GPUSTAT_VERTICAL_INTERLACE;
         const uint32_t mode = ((param & 0x3Fu) << 17) | ((param & 0x40u) << 10) | ((param & 0x80u) << 7);

         /* The other field should have the previous picture, but there may not be one. */
         if (!(g_gpu.stat & GPUSTAT_VERTICAL_INTERLACE) && (mode & GPUSTAT_VERTICAL_INTERLACE) &&
               !g_gpu.force_progressive_scan)
            g_gpu.renderer->clear_display();

         if ((g_gpu.stat & mask) != mode)
         {
            timing_event_invoke_early(&g_gpu.command_tick_event, false);
            gpu_synchronize_crtc();
            /* Both of them can change other bits. */
            if ((mode & ~g_gpu.stat) & GPUSTAT_VERTICAL_INTERLACE)
               g_gpu.crtc.interlaced_field = (g_gpu.stat & GPUSTAT_INTERLACED_FIELD) ? 0 : 1;
            g_gpu.stat = (g_gpu.stat & ~mask) | mode;
            update_crtc_config();
         }
         break;
      }

      case 0x09: /* allow the texture disable bit */
         g_gpu.texture_disable_allowed = (param & 1u) != 0;
         break;

      case 0x10: case 0x11: case 0x12: case 0x13:
      case 0x14: case 0x15: case 0x16: case 0x17:
      case 0x18: case 0x19: case 0x1A: case 0x1B:
      case 0x1C: case 0x1D: case 0x1E: case 0x1F:
         /* As the GPU of all but the first consoles answers. What an answer has no bits for is as it was, and so is
          * all of it for the rest. */
#define ANSWER(bits, value) (g_gpu.gpuread_latch = (g_gpu.gpuread_latch & ~((1u << (bits)) - 1u)) | (value))
         switch (value & 0xFu)
         {
            case 2:
               ANSWER(20, g_gpu.draw_mode.texture_window_value);
               break;
            case 3:
               ANSWER(20, (g_gpu.drawing_area.left & 0x3FFu) | ((g_gpu.drawing_area.top & 0x3FFu) << 10));
               break;
            case 4:
               ANSWER(20, (g_gpu.drawing_area.right & 0x3FFu) | ((g_gpu.drawing_area.bottom & 0x3FFu) << 10));
               break;
            case 5:
               ANSWER(22, ((uint32_t)g_gpu.drawing_offset_x & 0x7FFu) |
                     (((uint32_t)g_gpu.drawing_offset_y & 0x7FFu) << 11));
               break;
            case 7: /* its version */
               g_gpu.gpuread_latch = 2;
               break;
            case 8:
               g_gpu.gpuread_latch = 0;
               break;
            default:
               break;
         }
#undef ANSWER
         break;

      default:
         break;
   }
}

uint32_t gpu_read_register(uint32_t offset)
{
   switch (offset)
   {
      case 0x00:
         return read_gpuread();

      case 0x04:
         /* Games wait for the line bit and for commands to be done, but only a new line or an end changes them. */
         if (gpu_is_crtc_scanline_pending())
            gpu_synchronize_crtc();
         if (g_gpu.pending_command_ticks > 0 && g_gpu.command_tick_event.active &&
               SYSTEM_TO_GPU_TICKS(timing_event_ticks_since_last_execution(&g_gpu.command_tick_event)) >=
               g_gpu.pending_command_ticks)
            timing_event_invoke_early(&g_gpu.command_tick_event, false);
         return g_gpu.stat;

      default:
         return 0xFFFFFFFFu;
   }
}

void gpu_write_register(uint32_t offset, uint32_t value)
{
   switch (offset)
   {
      case 0x00:
         if (!FIFO_IS_FULL(g_gpu.fifo))
            FIFO_PUSH(g_gpu.fifo, (uint64_t)value);
         execute_commands();
         update_command_tick_event();
         break;

      case 0x04:
         write_gp1(value);
         break;

      default:
         break;
   }
}

/* The display */

float gpu_display_aspect_ratio(void)
{
   const gpu_crtc_t *crtc = &g_gpu.crtc;

   if (g_settings.display_force_4_3_for_24bit && (g_gpu.stat & GPUSTAT_DISPLAY_24BIT))
      return 4.0f / 3.0f;

   if (g_settings.display_aspect_ratio == DISPLAY_ASPECT_RATIO_NATIVE ||
         g_settings.display_aspect_ratio == DISPLAY_ASPECT_RATIO_AUTO ||
         g_settings.controller_types[0] == CONTROLLER_TYPE_NAMCO_GUNCON ||
         g_settings.controller_types[1] == CONTROLLER_TYPE_NAMCO_GUNCON)
   {
      const bool             pal    = (g_gpu.stat & GPUSTAT_PAL) != 0 &&
         g_settings.display_aspect_ratio == DISPLAY_ASPECT_RATIO_NATIVE;
      const active_region_t *region = pal ? &s_pal_region : &s_ntsc_region;
      float relative_width  = (float)(crtc->horizontal_visible_end - crtc->horizontal_visible_start);
      float relative_height = (float)(crtc->vertical_visible_end - crtc->vertical_visible_start);

      if (relative_width <= 0 || relative_height <= 0)
         return 4.0f / 3.0f;

      relative_width  /= (float)(region->horizontal_end - region->horizontal_start);
      relative_height /= (float)(region->vertical_end - region->vertical_start);
      return (relative_width / relative_height) * (4.0f / 3.0f);
   }

   if (g_settings.display_aspect_ratio == DISPLAY_ASPECT_RATIO_PAR1_1)
   {
      if (crtc->display_width == 0 || crtc->display_height == 0)
         return 4.0f / 3.0f;
      return (float)crtc->display_width / (float)crtc->display_height;
   }

   return settings_display_aspect_ratio_value();
}

bool gpu_convert_screen_coordinates_to_beam(int32_t window_x, int32_t window_y, float x_scale, float y_scale,
      uint32_t *tick, uint32_t *line)
{
   const float width  = (float)g_gpu.crtc.display_width;
   const float height = (float)g_gpu.crtc.display_height;
   float       x, y;

   host_display_window_to_picture(g_gpu.display, window_x, window_y, &x, &y);

   /* Around the middle. */
   if (x_scale != 1.0f)
   {
      x = ((x / width) * 2.0f) - 1.0f;
      x *= x_scale;
      x = ((x + 1.0f) * 0.5f) * width;
   }
   if (y_scale != 1.0f)
   {
      y = ((y / height) * 2.0f) - 1.0f;
      y *= y_scale;
      y = ((y + 1.0f) * 0.5f) * height;
   }

   if (x < 0 || (uint32_t)x >= g_gpu.crtc.display_width || y < 0 || (uint32_t)y >= g_gpu.crtc.display_height)
      return false;

   /* To the nearest. */
   *line = ((uint32_t)((double)y + 0.5) >> ((g_gpu.stat & GPUSTAT_VERTICAL_INTERLACE) ? 1 : 0)) +
      g_gpu.crtc.vertical_visible_start;
   *tick = (uint32_t)((double)(x * (float)g_gpu.crtc.dot_clock_divider) + 0.5) + g_gpu.crtc.horizontal_visible_start;
   return true;
}

/* The GPU as a whole */

bool gpu_create(GPURenderer renderer)
{
   gpu_destroy();

   memset(&g_gpu, 0, sizeof(g_gpu));
   memset(g_vram, 0, sizeof(g_vram));
   if (!(g_gpu.blit_buffer = (uint32_t*)malloc(GPU_BLIT_BUFFER_SIZE * sizeof(uint32_t))))
      return false;

   g_gpu.display                = g_host_display;
   g_gpu.drawing_area.right     = VRAM_WIDTH;
   g_gpu.drawing_area.bottom    = VRAM_HEIGHT;
   g_gpu.force_progressive_scan = g_settings.gpu_disable_interlacing;
   g_gpu.force_ntsc_timings     = g_settings.gpu_force_ntsc_timings;
   g_gpu.fifo_size              = g_settings.gpu_fifo_size;
   g_gpu.max_run_ahead          = g_settings.gpu_max_run_ahead;
   g_gpu.console_is_pal         = g_system.region == CONSOLE_REGION_PAL;
   timing_event_init(&g_gpu.crtc_tick_event, "GPU CRTC Tick", 1, 1, crtc_tick_event, NULL, true);
   timing_event_init(&g_gpu.command_tick_event, "GPU Command Tick", 1, 1, command_tick_event, NULL, true);
   update_crtc_config();

   g_gpu.renderer = gpu_hw_renderer(renderer);
   if (g_gpu.renderer->initialize())
      return true;

   gpu_destroy();
   return false;
}

void gpu_destroy(void)
{
   if (g_gpu.renderer)
      g_gpu.renderer->destroy();
   timing_event_shutdown(&g_gpu.crtc_tick_event);
   timing_event_shutdown(&g_gpu.command_tick_event);
   free(g_gpu.blit_buffer);
   g_gpu.blit_buffer = NULL;
   g_gpu.renderer    = NULL;
}

void gpu_update_settings(void)
{
   const bool pal = g_system.region == CONSOLE_REGION_PAL;

   g_gpu.force_progressive_scan = g_settings.gpu_disable_interlacing;
   g_gpu.fifo_size              = g_settings.gpu_fifo_size;
   g_gpu.max_run_ahead          = g_settings.gpu_max_run_ahead;
   if (g_gpu.force_ntsc_timings != g_settings.gpu_force_ntsc_timings || g_gpu.console_is_pal != pal)
   {
      g_gpu.force_ntsc_timings = g_settings.gpu_force_ntsc_timings;
      g_gpu.console_is_pal     = pal;
      update_crtc_config();
   }

   /* The crop mode may be another one. */
   update_crtc_display_parameters();
   g_gpu.renderer->update_settings();
}

void gpu_cpu_clock_changed(void)
{
   update_crtc_config();
}

static void reset(bool clear_vram)
{
   gpu_crtc_t *crtc = &g_gpu.crtc;

   g_gpu.stat                     = GPUSTAT_READY_TO_RECEIVE_DMA | GPUSTAT_IDLE | GPUSTAT_DISPLAY_DISABLE |
      GPUSTAT_INTERLACED_FIELD;
   g_gpu.texture_disable_allowed  = false;
   g_gpu.gpuread_latch            = 0;
   crtc->fractional_ticks         = 0;
   crtc->current_tick_in_scanline = 0;
   crtc->current_scanline         = 0;
   crtc->in_hblank                = false;
   crtc->in_vblank                = false;
   crtc->interlaced_field         = 0;
   crtc->interlaced_display_field = 0;
   soft_reset();
   g_gpu.renderer->update_display();
   g_gpu.renderer->reset(clear_vram);
}

void gpu_reset(void)
{
   reset(true);
}

/* Works out again what the registers in a state come to, so that a made up
 * one does not reach outside of VRAM, and says whether the rest makes sense. */
static bool validate_loaded_state(void)
{
   const gpu_crtc_t *crtc    = &g_gpu.crtc;
   const uint32_t    palette = g_gpu.draw_mode.palette & GPU_PALETTE_MASK;
   const uint32_t    window  = g_gpu.draw_mode.texture_window_value & TEXTURE_WINDOW_MASK;

   g_gpu.draw_mode.mode          &= GPU_DRAW_MODE_MASK;
   g_gpu.draw_mode.texture_page_x = GPU_DRAW_MODE_PAGE_X(g_gpu.draw_mode.mode);
   g_gpu.draw_mode.texture_page_y = GPU_DRAW_MODE_PAGE_Y(g_gpu.draw_mode.mode);
   /* Other values, so these do something. */
   g_gpu.draw_mode.palette              = (uint16_t)~palette;
   g_gpu.draw_mode.texture_window_value = ~window;
   set_texture_palette(palette);
   set_texture_window(window);
   g_gpu.drawing_area.left   &= VRAM_WIDTH_MASK;
   g_gpu.drawing_area.top    &= VRAM_HEIGHT_MASK;
   g_gpu.drawing_area.right  &= VRAM_WIDTH_MASK;
   g_gpu.drawing_area.bottom &= VRAM_HEIGHT_MASK;

   if (crtc->current_tick_in_scanline < 0 || crtc->fractional_ticks < 0 ||
         g_gpu.drawing_offset_x != GPU_TRUNCATE_POSITION(g_gpu.drawing_offset_x) ||
         g_gpu.drawing_offset_y != GPU_TRUNCATE_POSITION(g_gpu.drawing_offset_y))
      return false;

   switch (g_gpu.blitter_state)
   {
      case BLITTER_IDLE:
      case BLITTER_READING_VRAM:
         return g_gpu.blit_size == 0;

      case BLITTER_WRITING_VRAM:
      {
         const uint32_t width  = g_gpu.vram_transfer.width;
         const uint32_t height = g_gpu.vram_transfer.height;
         return g_gpu.vram_transfer.x <= VRAM_WIDTH_MASK && g_gpu.vram_transfer.y <= VRAM_HEIGHT_MASK &&
            width != 0 && width <= VRAM_WIDTH && height != 0 && height <= VRAM_HEIGHT &&
            g_gpu.blit_remaining_words <= GPU_BLIT_BUFFER_SIZE &&
            g_gpu.blit_size + g_gpu.blit_remaining_words == (width * height + 1u) / 2u;
      }

      case BLITTER_DRAWING_POLYLINE:
         /* It has its first vertex, and the word that ends it draws the saved command. */
         return GPU_RC_PRIMITIVE(g_gpu.render_command) == GPU_PRIMITIVE_LINE &&
            (g_gpu.render_command & GPU_RC_POLYLINE) != 0 && g_gpu.blit_size != 0 &&
            g_gpu.blit_size <= GPU_MAX_POLYLINE_VERTICES * 2u + GPU_FIFO_SIZE;

      default:
         return false;
   }
}

/* The palette that is loaded, with its colors if the software renderer has them: a hardware one goes by what is in
 * VRAM where it is from. */
static void do_state_palette(state_wrapper_t *sw)
{
   uint16_t colors[256];
   bool     has_colors = g_gpu.renderer == &g_gpu_sw_renderer || g_gpu.software_readbacks;
   const bool software = has_colors;

   STATE_DO_EX(sw, g_gpu.loaded_palette, 58, GPU_LOADED_PALETTE_NONE);
   if (sw->version < 58)
      return;
   if (sw->reading)
   {
      uint32_t first = GPU_LOADED_PALETTE_FIRST(g_gpu.loaded_palette);
      uint32_t rest  = GPU_LOADED_PALETTE_REST(g_gpu.loaded_palette);
      /* one palette with a bit for 256 colors, until version 59 */
      if (sw->version == 58 && g_gpu.loaded_palette != GPU_LOADED_PALETTE_NONE)
         rest = (g_gpu.loaded_palette & GPU_LOAD_PALETTE_256) ? first : 0xFFFFu;
      if (first != 0xFFFFu)
         first &= GPU_PALETTE_MASK;
      if (rest != 0xFFFFu)
         rest &= GPU_PALETTE_MASK;
      g_gpu.loaded_palette = (rest << 16) | first;
   }

   state_do_bool(sw, &has_colors);
   if (!has_colors)
   {
      if (sw->reading && software)
         gpu_load_loaded_palette();
      return;
   }
   if (!sw->reading)
      gpu_backend_get_palette(colors);
   state_do_bytes(sw, colors, sizeof(colors));
   if (sw->reading && !sw->error && software)
      gpu_backend_set_palette(colors);
}

bool gpu_do_state(state_wrapper_t *sw, host_display_texture_t **vram_texture, bool update_display)
{
   TickCount dot_ticks = 0;
   gpu_draw_mode_t *mode = &g_gpu.draw_mode;
   gpu_crtc_t      *crtc = &g_gpu.crtc;

   if (!g_gpu.renderer->do_vram_texture)
      vram_texture = NULL;
   /* What a hardware renderer has collected belongs in the picture that is saved. */
   if (!sw->reading)
      g_gpu.renderer->flush();
   if (vram_texture && !g_gpu.renderer->do_vram_texture(sw->reading, vram_texture))
      return false;

   /* Whatever still has to be drawn goes to what is there now. What the software renderer has in VRAM needs no
    * clearing, as all of it is about to be replaced. */
   if (sw->reading)
      reset(!vram_texture && g_gpu.renderer != &g_gpu_sw_renderer);

   STATE_DO(sw, g_gpu.stat);

   STATE_DO(sw, mode->mode);
   STATE_DO(sw, mode->palette);
   STATE_DO(sw, mode->texture_window_value);
   STATE_DO(sw, mode->texture_page_x);
   STATE_DO(sw, mode->texture_page_y);
   STATE_DO(sw, mode->texture_palette_x);
   STATE_DO(sw, mode->texture_palette_y);
   STATE_DO(sw, mode->texture_window);
   state_do_bool(sw, &mode->texture_x_flip);
   state_do_bool(sw, &mode->texture_y_flip);

   STATE_DO(sw, g_gpu.drawing_area);
   STATE_DO(sw, g_gpu.drawing_offset_x);
   STATE_DO(sw, g_gpu.drawing_offset_y);
   STATE_DO(sw, g_gpu.drawing_offset_x);

   state_do_bool(sw, &g_gpu.console_is_pal);
   state_do_bool(sw, &g_gpu.texture_disable_allowed);

   STATE_DO(sw, crtc->display_address_start);
   STATE_DO(sw, crtc->horizontal_display_range);
   STATE_DO(sw, crtc->vertical_display_range);
   STATE_DO(sw, crtc->dot_clock_divider);
   STATE_DO(sw, crtc->display_width);
   STATE_DO(sw, crtc->display_height);
   STATE_DO(sw, crtc->display_origin_left);
   STATE_DO(sw, crtc->display_origin_top);
   STATE_DO(sw, crtc->display_vram_left);
   STATE_DO(sw, crtc->display_vram_top);
   STATE_DO(sw, crtc->display_vram_width);
   STATE_DO(sw, crtc->display_vram_height);
   STATE_DO(sw, crtc->horizontal_total);
   STATE_DO(sw, crtc->horizontal_visible_start);
   STATE_DO(sw, crtc->horizontal_visible_end);
   STATE_DO(sw, crtc->horizontal_display_start);
   STATE_DO(sw, crtc->horizontal_display_end);
   STATE_DO(sw, crtc->vertical_total);
   STATE_DO(sw, crtc->vertical_visible_start);
   STATE_DO(sw, crtc->vertical_visible_end);
   STATE_DO(sw, crtc->vertical_display_start);
   STATE_DO(sw, crtc->vertical_display_end);
   STATE_DO(sw, crtc->fractional_ticks);
   STATE_DO(sw, crtc->current_tick_in_scanline);
   STATE_DO(sw, crtc->current_scanline);
   STATE_DO_EX(sw, dot_ticks, 46, 0); /* it was kept from one line to the next */
   state_do_bool(sw, &crtc->in_hblank);
   state_do_bool(sw, &crtc->in_vblank);
   STATE_DO(sw, crtc->interlaced_field);
   STATE_DO(sw, crtc->interlaced_display_field);
   STATE_DO(sw, crtc->active_line_lsb);

   STATE_DO(sw, g_gpu.blitter_state);
   STATE_DO(sw, g_gpu.pending_command_ticks);
   STATE_DO(sw, g_gpu.command_total_words);
   STATE_DO(sw, g_gpu.gpuread_latch);

   STATE_DO(sw, g_gpu.vram_transfer.x);
   STATE_DO(sw, g_gpu.vram_transfer.y);
   STATE_DO(sw, g_gpu.vram_transfer.width);
   STATE_DO(sw, g_gpu.vram_transfer.height);
   STATE_DO(sw, g_gpu.vram_transfer.col);
   STATE_DO(sw, g_gpu.vram_transfer.row);

   FIFO_DO_STATE(sw, g_gpu.fifo);
   STATE_DO(sw, g_gpu.blit_size);
   if (sw->reading && g_gpu.blit_size > GPU_BLIT_BUFFER_SIZE)
   {
      g_gpu.blit_size = 0;
      sw->error       = true;
   }
   STATE_DO_ARRAY(sw, g_gpu.blit_buffer, g_gpu.blit_size);
   STATE_DO(sw, g_gpu.blit_remaining_words);
   STATE_DO(sw, g_gpu.render_command);

   STATE_DO(sw, g_gpu.max_run_ahead);
   STATE_DO(sw, g_gpu.fifo_size);

   if (sw->reading)
   {
      if (!validate_loaded_state())
      {
         /* The next reset finishes a VRAM write that is not complete; do not leave it one of these sizes. */
         g_gpu.blitter_state        = BLITTER_IDLE;
         g_gpu.blit_size            = 0;
         g_gpu.blit_remaining_words = 0;
         memset(&g_gpu.vram_transfer, 0, sizeof(g_gpu.vram_transfer));
         return false;
      }

      mode->texture_page_changed   = true;
      mode->texture_window_changed = true;
      g_gpu.drawing_area_changed   = true;
      update_dma_request();
   }

   if (!vram_texture)
   {
      if (!state_do_marker(sw, "GPU-VRAM"))
         return false;

      if (!sw->reading)
         g_gpu.renderer->read_vram(0, GPU_XY(VRAM_WIDTH, VRAM_HEIGHT));
      state_do_bytes(sw, g_vram, sizeof(g_vram));
      if (sw->reading)
         g_gpu.renderer->update_vram(0, GPU_XY(VRAM_WIDTH, VRAM_HEIGHT), g_vram, false, false);
   }

   else
   {
      /* A texture does not have what the software renderer kept alongside. */
      bool has_vram = g_gpu.software_readbacks;
      state_do_bool(sw, &has_vram);
      if (has_vram)
      {
         if (!sw->reading)
            g_gpu.renderer->read_vram(0, GPU_XY(VRAM_WIDTH, VRAM_HEIGHT));
         state_do_bytes(sw, g_vram, sizeof(g_vram));
      }
   }

   do_state_palette(sw);

   if (sw->reading)
   {
      /* An image being read is in g_vram, as GP0(C0h) leaves it. */
      if (g_gpu.blitter_state == BLITTER_READING_VRAM)
         g_gpu.renderer->read_vram(0, GPU_XY(VRAM_WIDTH, VRAM_HEIGHT));

      update_crtc_config();
      if (update_display)
         g_gpu.renderer->update_display();

      update_command_tick_event();
      if (!sw->error && g_gpu.renderer->state_loaded)
         g_gpu.renderer->state_loaded();
   }

   return !sw->error;
}

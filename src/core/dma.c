#include "dma.h"

#include <stdlib.h>
#include <string.h>

#include "bus.h"
#include "cdrom.h"
#include "cpu_code_cache.h"
#include "cpu_core.h"
#include "gpu.h"
#include "interrupt_controller.h"
#include "mdec.h"
#include "pad.h"
#include "settings.h"
#include "spu.h"
#include "timing_event.h"

#define BASE_ADDRESS_MASK 0x00FFFFFFu

/* Channel control */
#define CHCR_COPY_TO_DEVICE       (1u << 0)
#define CHCR_ADDRESS_STEP_REVERSE (1u << 1)
#define CHCR_SYNC_MODE(bits)      (((bits) >> 9) & 3u)
#define CHCR_ENABLE_BUSY          (1u << 24)
#define CHCR_START_TRIGGER        (1u << 28)
#define CHCR_WRITE_MASK           0x71770703u

#define SYNC_MODE_MANUAL      0
#define SYNC_MODE_REQUEST     1
#define SYNC_MODE_LINKED_LIST 2

/* Interrupt register: enables from bit 16, flags from bit 24. */
#define DICR_WRITE_MASK    0x00FF803Fu
#define DICR_RESET_MASK    0x7F000000u
#define DICR_MASTER_ENABLE (1u << 23)
#define DICR_MASTER_FLAG   (1u << 31)

/* A count of 0 in a register stands for 0x10000. */
#define COUNT_OR_64K(count) (((count) == 0) ? 0x10000u : (count))

/* The cycles DMA takes from the CPU: about 17 for every 16 words, as it reads
 * rows of DRAM in hyper page mode. */
#define DMA_RAM_TICK_COUNT(word_count) ((TickCount)((word_count) + (((word_count) + 15) / 16)))

/* Plenty of games run a linked list while they poll the controller, and with
 * a slice that is too long the serial timing is off and they take the
 * controller for disconnected. While the pad is transferring the CPU and the
 * DMA get equal turns. */
#define SLICE_TICKS_WHEN_TRANSMITTING_PAD 100
#define HALT_TICKS_WHEN_TRANSMITTING_PAD  100

typedef struct dma_channel_state
{
   uint32_t base_address;
   uint32_t block_control;
   uint32_t channel_control;
   bool request;
} dma_channel_state_t;

static timing_event_t s_unhalt_event;
static dma_channel_state_t s_channels[DMA_CHANNEL_COUNT];

/* Words on their way to or from a device when the transfer wraps or runs
 * backwards in RAM. */
static uint32_t *s_transfer_buffer;
static uint32_t s_transfer_buffer_size;

static uint32_t s_DPCR;
static uint32_t s_DICR;

static TickCount s_max_slice_ticks = 1000;
static TickCount s_halt_ticks      = 100;
static TickCount s_halt_ticks_remaining;

/* A device can raise a request from inside a transfer; that transfer runs
 * after the current one. */
static bool s_transfer_in_progress;
static bool s_transfer_deferred;

static bool transfer_channel(uint32_t channel);

static uint32_t *transfer_buffer(uint32_t word_count)
{
   if (s_transfer_buffer_size < word_count)
   {
      free(s_transfer_buffer);
      /* No count in a register is above 0x10000 words. */
      s_transfer_buffer      = (uint32_t*)malloc((size_t)word_count * sizeof(uint32_t));
      s_transfer_buffer_size = s_transfer_buffer ? word_count : 0;
   }
   return s_transfer_buffer;
}

static void clear_state(void)
{
   uint32_t i;
   for (i = 0; i < DMA_CHANNEL_COUNT; i++)
   {
      dma_channel_state_t *cs = &s_channels[i];
      cs->base_address        = 0;
      cs->block_control       = 0;
      cs->channel_control     = 0;
      cs->request             = false;
   }

   s_DPCR = 0x07654321;
   s_DICR = 0;

   s_halt_ticks_remaining = 0;
}

static void update_master_flag(void)
{
   if ((s_DICR & DICR_MASTER_ENABLE) && (((s_DICR >> 16) & (s_DICR >> 24)) & 0x7Fu) != 0)
      s_DICR |= DICR_MASTER_FLAG;
   else
      s_DICR &= ~DICR_MASTER_FLAG;
}

/* Is everything enabled for the channel to run? */
static bool can_transfer_channel(uint32_t channel, bool ignore_halt)
{
   const dma_channel_state_t *cs = &s_channels[channel];

   if (!((s_DPCR >> (channel * 4 + 3)) & 1u))
      return false;
   if (!(cs->channel_control & CHCR_ENABLE_BUSY))
      return false;
   if (CHCR_SYNC_MODE(cs->channel_control) != SYNC_MODE_MANUAL && s_unhalt_event.active && !ignore_halt)
      return false;

   return cs->request;
}

static void halt_transfer(TickCount duration)
{
   s_halt_ticks_remaining += duration;
   if (!s_unhalt_event.active)
      timing_event_set_interval_and_schedule(&s_unhalt_event, s_halt_ticks_remaining);
}

static void unhalt_transfer(void *param, TickCount ticks, TickCount ticks_late)
{
   uint32_t i;

   (void)param;
   (void)ticks_late;

   /* The event can run late (a long block ran in between); a negative
    * remainder would arm it in the past. */
   s_halt_ticks_remaining = (s_halt_ticks_remaining > ticks) ? (s_halt_ticks_remaining - ticks) : 0;
   timing_event_deactivate(&s_unhalt_event);

   /* In ascending order rather than by priority: what matters is that OTC
    * runs after GPU, as it would wipe out the list otherwise. */
   for (i = 0; i < DMA_CHANNEL_COUNT; i++)
   {
      if (can_transfer_channel(i, false) && !transfer_channel(i))
         return;
   }

   /* Nothing ran for too long. */
   s_halt_ticks_remaining = 0;
}

/* From RAM to a device. */
static TickCount transfer_memory_to_device(uint32_t channel, uint32_t address, uint32_t increment,
      uint32_t word_count)
{
   /* Kept in a local: a store to RAM could otherwise be one to the pointer. */
   const uint8_t *ram          = g_ram;
   const uint32_t mask         = g_ram_mask & 0xFFFFFFFCu;
   const uint32_t *src_pointer = (const uint32_t*)(ram + address);

   if (channel == DMA_CHANNEL_GPU)
   {
      gpu_dma_write_ram(address, increment, mask, word_count);
      return DMA_RAM_TICK_COUNT(word_count);
   }

   if ((int32_t)increment < 0 || ((address + (increment * word_count)) & mask) <= address)
   {
      uint32_t *buffer = transfer_buffer(word_count);
      uint32_t i;

      if (!buffer)
         return DMA_RAM_TICK_COUNT(word_count);

      for (i = 0; i < word_count; i++)
      {
         memcpy(&buffer[i], &ram[address], sizeof(uint32_t));
         address = (address + increment) & mask;
      }
      src_pointer = buffer;
   }

   switch (channel)
   {
      case DMA_CHANNEL_SPU:
         spu_dma_write(src_pointer, word_count);
         break;
      case DMA_CHANNEL_MDEC_IN:
         mdec_dma_write(src_pointer, word_count);
         break;
      default:
         break;
   }

   return DMA_RAM_TICK_COUNT(word_count);
}

/* From a device to RAM. */
static TickCount transfer_device_to_memory(uint32_t channel, uint32_t address, uint32_t increment,
      uint32_t word_count)
{
   const uint32_t mask = g_ram_mask & 0xFFFFFFFCu;
   /* The lowest word the transfer writes, for code invalidation. */
   const uint32_t lowest_address = ((int32_t)increment < 0) ? ((address - (word_count - 1) * 4) & mask) : address;
   uint8_t *ram                  = g_ram;
   uint32_t *dest_pointer        = (uint32_t*)&ram[address];
   uint32_t *buffer              = NULL;
   uint32_t supplied             = word_count;
   uint32_t i;

   if (channel == DMA_CHANNEL_OTC)
   {
      /* An empty ordering table: each entry points at the one below it. */
      const uint32_t terminator = 0xFFFFFFu;
      for (i = 1; i < word_count; i++)
      {
         const uint32_t value = (address - 4) & mask;
         memcpy(&ram[address], &value, sizeof(value));
         address = value;
      }

      memcpy(&ram[address], &terminator, sizeof(terminator));
      cpu_code_cache_invalidate_code_pages(address, word_count);
      return DMA_RAM_TICK_COUNT(word_count);
   }

   if ((int32_t)increment < 0 || ((address + (increment * word_count)) & mask) <= address)
   {
      if (!(buffer = transfer_buffer(word_count)))
         return DMA_RAM_TICK_COUNT(word_count);
      dest_pointer = buffer;
   }

   switch (channel)
   {
      case DMA_CHANNEL_GPU:
         gpu_dma_read(dest_pointer, word_count);
         break;
      case DMA_CHANNEL_CDROM:
         cdrom_dma_read(dest_pointer, word_count);
         break;
      case DMA_CHANNEL_SPU:
         spu_dma_read(dest_pointer, word_count);
         break;
      case DMA_CHANNEL_MDEC_OUT:
         /* MDEC can have fewer words than it is asked for; the others keep
          * what RAM holds. */
         supplied = mdec_dma_read(dest_pointer, word_count);
         break;
      default:
         memset(dest_pointer, 0xFF, (size_t)word_count * sizeof(uint32_t));
         break;
   }

   if (buffer)
   {
      for (i = 0; i < supplied; i++)
      {
         memcpy(&ram[address], &buffer[i], sizeof(uint32_t));
         address = (address + increment) & mask;
      }
   }

   cpu_code_cache_invalidate_code_pages(lowest_address, word_count);
   return DMA_RAM_TICK_COUNT(word_count);
}

/* Returns false when the DMA is halted now. */
static bool do_transfer_channel(uint32_t channel)
{
   dma_channel_state_t *cs             = &s_channels[channel];
   const uint32_t mask                 = g_ram_mask & 0xFFFFFFFCu;
   const bool copy_to_device           = (cs->channel_control & CHCR_COPY_TO_DEVICE) != 0;
   const PhysicalMemoryAddress increment =
      (cs->channel_control & CHCR_ADDRESS_STEP_REVERSE) ? (uint32_t)-4 : 4u;
   const bool pad_transmitting         = PAD_IS_TRANSMITTING();
   const TickCount slice_ticks         = pad_transmitting ? SLICE_TICKS_WHEN_TRANSMITTING_PAD : s_max_slice_ticks;
   const TickCount halt_ticks          = pad_transmitting ? HALT_TICKS_WHEN_TRANSMITTING_PAD : s_halt_ticks;
   PhysicalMemoryAddress current_address = cs->base_address;

   /* The trigger bit clears when a transfer begins. */
   cs->channel_control &= ~CHCR_START_TRIGGER;

   switch (CHCR_SYNC_MODE(cs->channel_control))
   {
      case SYNC_MODE_MANUAL:
      {
         const uint32_t word_count = COUNT_OR_64K(cs->block_control & 0xFFFFu);
         if (copy_to_device)
            g_state.pending_ticks += transfer_memory_to_device(channel, current_address & mask, increment, word_count);
         else
            g_state.pending_ticks += transfer_device_to_memory(channel, current_address & mask, increment, word_count);
      }
      break;

      case SYNC_MODE_LINKED_LIST:
      {
         TickCount remaining_ticks = slice_ticks;

         if (!copy_to_device)
            return true;

         while (cs->request && remaining_ticks > 0)
         {
            uint32_t header, word_count;

            memcpy(&header, &g_ram[current_address & mask], sizeof(header));
            g_state.pending_ticks += 10;
            remaining_ticks       -= 10;

            word_count = header >> 24;
            if (word_count > 0)
            {
               TickCount block_ticks;

               /* Charged before the device sees the block: it may schedule
                * its own events from the time it gets it. */
               g_state.pending_ticks += 5;
               remaining_ticks       -= 5;

               block_ticks =
                  transfer_memory_to_device(channel, (current_address + sizeof(header)) & mask, 4, word_count);
               g_state.pending_ticks += block_ticks;
               remaining_ticks       -= block_ticks;
            }

            current_address = header & 0x00FFFFFFu;
            if (current_address & 0x800000u)
               break;
         }

         cs->base_address = current_address;

         if (current_address & 0x800000u)
            break;

         if (cs->request)
         {
            /* It ran for its slice: the CPU gets a turn. */
            halt_transfer(halt_ticks);
            return false;
         }
      }
      /* The list is not complete yet. */
      return true;

      case SYNC_MODE_REQUEST:
      {
         const uint32_t block_size  = COUNT_OR_64K(cs->block_control & 0xFFFFu);
         uint32_t blocks_remaining  = COUNT_OR_64K(cs->block_control >> 16);
         TickCount ticks_remaining  = slice_ticks;

         do
         {
            TickCount ticks;

            blocks_remaining--;

            if (copy_to_device)
               ticks = transfer_memory_to_device(channel, current_address & mask, increment, block_size);
            else
               ticks = transfer_device_to_memory(channel, current_address & mask, increment, block_size);
            g_state.pending_ticks += ticks;
            ticks_remaining       -= ticks;

            current_address += increment * block_size;
         } while (cs->request && blocks_remaining > 0 && ticks_remaining > 0);

         cs->base_address  = current_address & BASE_ADDRESS_MASK;
         cs->block_control = (cs->block_control & 0xFFFFu) | ((blocks_remaining & 0xFFFFu) << 16);

         /* The rest goes later if the request was dropped. */
         if (blocks_remaining > 0)
         {
            if (cs->request)
            {
               if (!s_unhalt_event.active)
                  halt_transfer(halt_ticks);
               return false;
            }
            return true;
         }
      }
      break;

      default:
         break;
   }

   /* The busy bit clears when a transfer ends. */
   cs->channel_control &= ~CHCR_ENABLE_BUSY;
   if ((s_DICR >> (channel + 16)) & 1u)
   {
      s_DICR |= 1u << (channel + 24);
      update_master_flag();
      if (s_DICR & DICR_MASTER_FLAG)
         interrupt_controller_request(INTERRUPT_DMA);
   }

   return true;
}

static bool transfer_channel(uint32_t channel)
{
   bool result;

   if (s_transfer_in_progress)
   {
      s_transfer_deferred = true;
      return true;
   }

   s_transfer_in_progress = true;
   result                 = do_transfer_channel(channel);
   s_transfer_in_progress = false;

   /* A request raised during a transfer has no later edge, so every
    * transferable channel runs again, including this one (MDEC in resumes
    * once MDEC out has drained the decoder). */
   while (result && s_transfer_deferred)
   {
      uint32_t i;
      s_transfer_deferred = false;
      for (i = 0; i < DMA_CHANNEL_COUNT && result; i++)
      {
         if (!can_transfer_channel(i, false))
            continue;

         s_transfer_in_progress = true;
         result                 = do_transfer_channel(i);
         s_transfer_in_progress = false;
      }
   }

   s_transfer_deferred = false;
   return result;
}

void dma_initialize(void)
{
   s_max_slice_ticks = g_settings.dma_max_slice_ticks;
   s_halt_ticks      = g_settings.dma_halt_ticks;

   timing_event_init(&s_unhalt_event, "DMA Transfer Unhalt", 1, s_max_slice_ticks, unhalt_transfer, NULL, false);

   dma_reset();
}

void dma_shutdown(void)
{
   clear_state();
   timing_event_shutdown(&s_unhalt_event);

   free(s_transfer_buffer);
   s_transfer_buffer      = NULL;
   s_transfer_buffer_size = 0;
}

void dma_reset(void)
{
   clear_state();
   timing_event_deactivate(&s_unhalt_event);
}

bool dma_do_state(state_wrapper_t *sw)
{
   uint32_t i;

   STATE_DO(sw, s_halt_ticks_remaining);

   for (i = 0; i < DMA_CHANNEL_COUNT; i++)
   {
      dma_channel_state_t *cs = &s_channels[i];
      STATE_DO(sw, cs->base_address);
      STATE_DO(sw, cs->block_control);
      STATE_DO(sw, cs->channel_control);
      state_do_bool(sw, &cs->request);
   }

   STATE_DO(sw, s_DPCR);
   STATE_DO(sw, s_DICR);

   if (sw->reading)
   {
      if (s_halt_ticks_remaining > 0)
         timing_event_set_interval_and_schedule(&s_unhalt_event, s_halt_ticks_remaining);
      else
         timing_event_deactivate(&s_unhalt_event);
   }

   return !sw->error;
}

uint32_t dma_read_register(uint32_t offset)
{
   const uint32_t channel_index = offset >> 4;
   if (channel_index < DMA_CHANNEL_COUNT)
   {
      switch (offset & 0x0Fu)
      {
         case 0x00:
            return s_channels[channel_index].base_address;
         case 0x04:
            return s_channels[channel_index].block_control;
         case 0x08:
            return s_channels[channel_index].channel_control;
         default:
            break;
      }
   }
   else if (offset == 0x70)
      return s_DPCR;
   else if (offset == 0x74)
      return s_DICR;

   return 0xFFFFFFFFu;
}

void dma_write_register(uint32_t offset, uint32_t value)
{
   const uint32_t channel_index = offset >> 4;
   uint32_t i;

   if (channel_index < DMA_CHANNEL_COUNT)
   {
      dma_channel_state_t *cs = &s_channels[channel_index];
      switch (offset & 0x0Fu)
      {
         case 0x00:
            cs->base_address = value & BASE_ADDRESS_MASK;
            break;

         case 0x04:
            cs->block_control = value;
            break;

         case 0x08:
         {
            /* As DMA runs in slices, the first block of a channel that is
             * just starting cannot wait for a halt to end: a game that kicks
             * an SPU transfer while a GPU one is under way would have it
             * delayed until the GPU one finishes, and miss its interrupt. */
            const bool ignore_halt = !(cs->channel_control & CHCR_ENABLE_BUSY) && (value & CHCR_ENABLE_BUSY);

            cs->channel_control = (cs->channel_control & ~CHCR_WRITE_MASK) | (value & CHCR_WRITE_MASK);

            /* OTC has no device: its trigger bit is its request. */
            if (channel_index == DMA_CHANNEL_OTC)
               dma_set_request(channel_index, (cs->channel_control & CHCR_START_TRIGGER) != 0);

            if (can_transfer_channel(channel_index, ignore_halt))
               transfer_channel(channel_index);
         }
         break;

         default:
            break;
      }
      return;
   }

   switch (offset)
   {
      case 0x70:
         s_DPCR = value;
         for (i = 0; i < DMA_CHANNEL_COUNT; i++)
         {
            if (can_transfer_channel(i, false) && !transfer_channel(i))
               break;
         }
         break;

      case 0x74:
         s_DICR = (s_DICR & ~DICR_WRITE_MASK) | (value & DICR_WRITE_MASK);
         s_DICR = s_DICR & ~(value & DICR_RESET_MASK);
         update_master_flag();
         break;

      default:
         break;
   }
}

void dma_set_request(uint32_t channel, bool request)
{
   dma_channel_state_t *cs = &s_channels[channel];
   if (cs->request == request)
      return;

   cs->request = request;
   if (can_transfer_channel(channel, false))
      transfer_channel(channel);
}

void dma_set_max_slice_ticks(TickCount ticks)
{
   s_max_slice_ticks = ticks;
}

void dma_set_halt_ticks(TickCount ticks)
{
   s_halt_ticks = ticks;
}

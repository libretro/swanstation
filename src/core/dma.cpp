#include "dma.h"
#include "bus.h"
#include "cdrom.h"
#include "common/state_wrapper.h"
#include "common/string_util.h"
#include "cpu_code_cache.h"
#include "cpu_core.h"
#include "gpu.h"
#include "interrupt_controller.h"
#include "mdec.h"
#include "pad.h"
#include "spu.h"
#include "system.h"

#include <cstring>
static uint32_t GetAddressMask()
{
  return Bus::g_ram_mask & 0xFFFFFFFCu;
}

DMA g_dma;

DMA::DMA() = default;

DMA::~DMA() = default;

void DMA::Initialize()
{
  m_max_slice_ticks = g_settings.dma_max_slice_ticks;
  m_halt_ticks = g_settings.dma_halt_ticks;

  m_transfer_buffer.resize(32);
  timing_event_init(&m_unhalt_event, "DMA Transfer Unhalt", 1, m_max_slice_ticks,
    [](void* param, TickCount ticks, TickCount ticks_late) { static_cast<DMA*>(param)->UnhaltTransfer(ticks); }, this,
    false);

  Reset();
}

void DMA::Shutdown()
{
  ClearState();
  timing_event_shutdown(&m_unhalt_event);
}

void DMA::Reset()
{
  ClearState();
  timing_event_deactivate(&m_unhalt_event);
}

void DMA::ClearState()
{
  for (uint32_t i = 0; i < NUM_CHANNELS; i++)
  {
    ChannelState& cs = m_state[i];
    cs.base_address = 0;
    cs.block_control.bits = 0;
    cs.channel_control.bits = 0;
    cs.request = false;
  }

  m_DPCR.bits = 0x07654321;
  m_DICR.bits = 0;

  m_halt_ticks_remaining = 0;
}

bool DMA::DoState(state_wrapper_t* sw)
{
  STATE_DO(sw, m_halt_ticks_remaining);

  for (uint32_t i = 0; i < NUM_CHANNELS; i++)
  {
    ChannelState& cs = m_state[i];
    STATE_DO(sw, cs.base_address);
    STATE_DO(sw, cs.block_control.bits);
    STATE_DO(sw, cs.channel_control.bits);
    state_do_bool(sw, &cs.request);
  }

  STATE_DO(sw, m_DPCR.bits);
  STATE_DO(sw, m_DICR.bits);

  if (sw->reading)
  {
    if (m_halt_ticks_remaining > 0)
      timing_event_set_interval_and_schedule(&m_unhalt_event, m_halt_ticks_remaining);
    else
      timing_event_deactivate(&m_unhalt_event);
  }

  return !sw->error;
}

uint32_t DMA::ReadRegister(uint32_t offset)
{
  const uint32_t channel_index = offset >> 4;
  if (channel_index < 7)
  {
    switch (offset & UINT32_C(0x0F))
    {
      case 0x00:
        return m_state[channel_index].base_address;
      case 0x04:
        return m_state[channel_index].block_control.bits;
      case 0x08:
        return m_state[channel_index].channel_control.bits;
      default:
        break;
    }
  }
  else
  {
    if (offset == 0x70)
      return m_DPCR.bits;
    else if (offset == 0x74)
      return m_DICR.bits;
  }

  return UINT32_C(0xFFFFFFFF);
}

void DMA::WriteRegister(uint32_t offset, uint32_t value)
{
  const uint32_t channel_index = offset >> 4;
  if (channel_index < 7)
  {
    ChannelState& state = m_state[channel_index];
    switch (offset & UINT32_C(0x0F))
    {
      case 0x00:
      {
        state.base_address = value & BASE_ADDRESS_MASK;
        return;
      }
      case 0x04:
      {
        state.block_control.bits = value;
        return;
      }

      case 0x08:
      {
        // HACK: Due to running DMA in slices, we can't wait for the current halt time to finish before running the
        // first block of a new channel. This affects games like FF8, where they kick a SPU transfer while a GPU
        // transfer is happening, and the SPU transfer gets delayed until the GPU transfer unhalts and finishes, and
        // breaks the interrupt.
        const bool ignore_halt = !state.channel_control.enable_busy && (value & (1u << 24));

        state.channel_control.bits = (state.channel_control.bits & ~ChannelState::ChannelControl::WRITE_MASK) |
                                     (value & ChannelState::ChannelControl::WRITE_MASK);

        // start/trigger bit must be enabled for OTC
        if (static_cast<Channel>(channel_index) == Channel::OTC)
          SetRequest(static_cast<Channel>(channel_index), state.channel_control.start_trigger);

        if (CanTransferChannel(static_cast<Channel>(channel_index), ignore_halt))
          TransferChannel(static_cast<Channel>(channel_index));
        return;
      }

      default:
        break;
    }
  }
  else
  {
    switch (offset)
    {
      case 0x70:
      {
        m_DPCR.bits = value;

        for (uint32_t i = 0; i < NUM_CHANNELS; i++)
        {
          if (CanTransferChannel(static_cast<Channel>(i), false))
          {
            if (!TransferChannel(static_cast<Channel>(i)))
              break;
          }
        }

        return;
      }

      case 0x74:
      {
        m_DICR.bits = (m_DICR.bits & ~DICR_WRITE_MASK) | (value & DICR_WRITE_MASK);
        m_DICR.bits = m_DICR.bits & ~(value & DICR_RESET_MASK);
        m_DICR.UpdateMasterFlag();
        return;
      }

      default:
        break;
    }
  }
}

void DMA::SetRequest(Channel channel, bool request)
{
  ChannelState& cs = m_state[static_cast<uint32_t>(channel)];
  if (cs.request == request)
    return;

  cs.request = request;
  if (CanTransferChannel(channel, false))
    TransferChannel(channel);
}

bool DMA::CanTransferChannel(Channel channel, bool ignore_halt) const
{
  if (!m_DPCR.GetMasterEnable(channel))
    return false;

  const ChannelState& cs = m_state[static_cast<uint32_t>(channel)];
  if (!cs.channel_control.enable_busy)
    return false;

  if (cs.channel_control.sync_mode != SyncMode::Manual && (IsTransferHalted() && !ignore_halt))
    return false;

  return cs.request;
}

bool DMA::IsTransferHalted() const
{
  return m_unhalt_event.active;
}

void DMA::UpdateIRQ()
{
  m_DICR.UpdateMasterFlag();
  if (m_DICR.master_flag)
    g_interrupt_controller.InterruptRequest(InterruptController::IRQ::DMA);
}

// Plenty of games seem to suffer from this issue where they have a linked list DMA going while polling the
// controller. Using a too-large slice size will result in the serial timing being off, and the game thinking
// the controller is disconnected. So we don't hurt performance too much for the general case, we reduce this
// to equal CPU and DMA time when the controller is transferring, but otherwise leave it at the higher size.
static constexpr TickCount SLICE_SIZE_WHEN_TRANSMITTING_PAD = 100, HALT_TICKS_WHEN_TRANSMITTING_PAD = 100;

TickCount DMA::GetTransferSliceTicks() const
{
  return g_pad.IsTransmitting() ? SLICE_SIZE_WHEN_TRANSMITTING_PAD : m_max_slice_ticks;
}

TickCount DMA::GetTransferHaltTicks() const
{
  return g_pad.IsTransmitting() ? HALT_TICKS_WHEN_TRANSMITTING_PAD : m_halt_ticks;
}

bool DMA::TransferChannel(Channel channel)
{
  if (m_transfer_in_progress)
  {
    m_transfer_deferred = true;
    return true;
  }

  m_transfer_in_progress = true;
  bool result = DoTransferChannel(channel);
  m_transfer_in_progress = false;

  /* A request raised during a transfer has no later edge, so every transferable channel runs again,
   * including this one (MDEC in resumes once MDEC out has drained the decoder). */
  while (result && m_transfer_deferred)
  {
    m_transfer_deferred = false;
    for (uint32_t i = 0; i < NUM_CHANNELS && result; i++)
    {
      if (!CanTransferChannel(static_cast<Channel>(i), false))
        continue;

      m_transfer_in_progress = true;
      result = DoTransferChannel(static_cast<Channel>(i));
      m_transfer_in_progress = false;
    }
  }

  m_transfer_deferred = false;
  return result;
}

bool DMA::DoTransferChannel(Channel channel)
{
  ChannelState& cs = m_state[static_cast<uint32_t>(channel)];
  const uint32_t mask = GetAddressMask();

  const bool copy_to_device = cs.channel_control.copy_to_device;

  // start/trigger bit is cleared on beginning of transfer
  cs.channel_control.start_trigger = false;

  PhysicalMemoryAddress current_address = cs.base_address;
  const PhysicalMemoryAddress increment = cs.channel_control.address_step_reverse ? static_cast<uint32_t>(-4) : UINT32_C(4);
  switch (cs.channel_control.sync_mode)
  {
    case SyncMode::Manual:
    {
      const uint32_t word_count = cs.block_control.manual.GetWordCount();
      TickCount used_ticks;
      if (copy_to_device)
        used_ticks = TransferMemoryToDevice(channel, current_address & mask, increment, word_count);
      else
        used_ticks = TransferDeviceToMemory(channel, current_address & mask, increment, word_count);

      CPU::AddPendingTicks(used_ticks);
    }
    break;

    case SyncMode::LinkedList:
    {
      if (!copy_to_device)
        return true;

      uint8_t* ram_pointer = Bus::g_ram;
      TickCount remaining_ticks = GetTransferSliceTicks();
      while (cs.request && remaining_ticks > 0)
      {
        uint32_t header;
        std::memcpy(&header, &ram_pointer[current_address & mask], sizeof(header));
        CPU::AddPendingTicks(10);
        remaining_ticks -= 10;

        const uint32_t word_count = header >> 24;
        const uint32_t next_address = header & UINT32_C(0x00FFFFFF);
        if (word_count > 0)
        {
          CPU::AddPendingTicks(5);
          remaining_ticks -= 5;

          const TickCount block_ticks =
            TransferMemoryToDevice(channel, (current_address + sizeof(header)) & mask, 4, word_count);
          CPU::AddPendingTicks(block_ticks);
          remaining_ticks -= block_ticks;
        }

        current_address = next_address;
        if (current_address & UINT32_C(0x800000))
          break;
      }

      cs.base_address = current_address;

      if (current_address & UINT32_C(0x800000))
        break;

      if (cs.request)
      {
        // stall the transfer for a bit if we ran for too long
        HaltTransfer(GetTransferHaltTicks());
        return false;
      }
      // linked list not yet complete
    }
    return true;

    case SyncMode::Request:
    {
      const uint32_t block_size = cs.block_control.request.GetBlockSize();
      uint32_t blocks_remaining = cs.block_control.request.GetBlockCount();
      TickCount ticks_remaining = GetTransferSliceTicks();

      if (copy_to_device)
      {
        do
        {
          blocks_remaining--;

          const TickCount ticks = TransferMemoryToDevice(channel, current_address & mask, increment, block_size);
          CPU::AddPendingTicks(ticks);
          ticks_remaining -= ticks;

          current_address = (current_address + (increment * block_size));
        } while (cs.request && blocks_remaining > 0 && ticks_remaining > 0);
      }
      else
      {
        do
        {
          blocks_remaining--;

          const TickCount ticks = TransferDeviceToMemory(channel, current_address & mask, increment, block_size);
          CPU::AddPendingTicks(ticks);
          ticks_remaining -= ticks;

          current_address = (current_address + (increment * block_size));
        } while (cs.request && blocks_remaining > 0 && ticks_remaining > 0);
      }

      cs.base_address = current_address & BASE_ADDRESS_MASK;
      cs.block_control.request.block_count = blocks_remaining;

      // finish transfer later if the request was cleared
      if (blocks_remaining > 0)
      {
        if (cs.request)
        {
          // we got halted
          if (!m_unhalt_event.active)
            HaltTransfer(GetTransferHaltTicks());

          return false;
        }

        return true;
      }
    }
    break;

    default:
      break;
  }

  // start/busy bit is cleared on end of transfer
  cs.channel_control.enable_busy = false;
  if (m_DICR.IsIRQEnabled(channel))
  {
    m_DICR.SetIRQFlag(channel);
    UpdateIRQ();
  }

  return true;
}

void DMA::HaltTransfer(TickCount duration)
{
  m_halt_ticks_remaining += duration;
  if (!m_unhalt_event.active)
    timing_event_set_interval_and_schedule(&m_unhalt_event, m_halt_ticks_remaining);
}

void DMA::UnhaltTransfer(TickCount ticks)
{
  /* The event can run late (a long block ran in between); a negative remainder would re-arm it in the past. */
  m_halt_ticks_remaining = std::max<TickCount>(m_halt_ticks_remaining - ticks, 0);
  timing_event_deactivate(&m_unhalt_event);

  // TODO: Use channel priority. But doing it in ascending order is probably good enough.
  // Main thing is that OTC happens after GPU, because otherwise it'll wipe out the LL.
  for (uint32_t i = 0; i < NUM_CHANNELS; i++)
  {
    if (CanTransferChannel(static_cast<Channel>(i), false))
    {
      if (!TransferChannel(static_cast<Channel>(i)))
        return;
    }
  }

  // We didn't run too long, so reset timer.
  m_halt_ticks_remaining = 0;
}

TickCount DMA::TransferMemoryToDevice(Channel channel, uint32_t address, uint32_t increment, uint32_t word_count)
{
  const uint32_t* src_pointer = reinterpret_cast<uint32_t*>(Bus::g_ram + address);
  const uint32_t mask = GetAddressMask();
  if (channel != Channel::GPU &&
      (static_cast<int32_t>(increment) < 0 || ((address + (increment * word_count)) & mask) <= address))
  {
    // Use temp buffer if it's wrapping around
    if (m_transfer_buffer.size() < word_count)
      m_transfer_buffer.resize(word_count);
    src_pointer = m_transfer_buffer.data();

    uint8_t* ram_pointer = Bus::g_ram;
    for (uint32_t i = 0; i < word_count; i++)
    {
      std::memcpy(&m_transfer_buffer[i], &ram_pointer[address], sizeof(uint32_t));
      address = (address + increment) & mask;
    }
  }

  switch (channel)
  {
    case Channel::GPU:
    {
      if (g_gpu->BeginDMAWrite())
      {
        uint8_t* ram_pointer = Bus::g_ram;
        for (uint32_t i = 0; i < word_count; i++)
        {
          uint32_t value;
          std::memcpy(&value, &ram_pointer[address], sizeof(uint32_t));
          g_gpu->DMAWrite(address, value);
          address = (address + increment) & mask;
        }
        g_gpu->EndDMAWrite();
      }
    }
    break;

    case Channel::SPU:
      g_spu.DMAWrite(src_pointer, word_count);
      break;

    case Channel::MDECin:
      g_mdec.DMAWrite(src_pointer, word_count);
      break;

    case Channel::CDROM:
    case Channel::MDECout:
    case Channel::PIO:
    default:
      break;
  }

  return Bus::GetDMARAMTickCount(word_count);
}

TickCount DMA::TransferDeviceToMemory(Channel channel, uint32_t address, uint32_t increment, uint32_t word_count)
{
  const uint32_t mask = GetAddressMask();
  /* Lowest word the transfer writes, for code invalidation. */
  const uint32_t lowest_address =
    (static_cast<int32_t>(increment) < 0) ? ((address - (word_count - 1) * 4) & mask) : address;

  if (channel == Channel::OTC)
  {
    // clear ordering table
    uint8_t* ram_pointer = Bus::g_ram;
    const uint32_t word_count_less_1 = word_count - 1;
    for (uint32_t i = 0; i < word_count_less_1; i++)
    {
      uint32_t value = ((address - 4) & mask);
      std::memcpy(&ram_pointer[address], &value, sizeof(value));
      address = (address - 4) & mask;
    }

    const uint32_t terminator = UINT32_C(0xFFFFFF);
    std::memcpy(&ram_pointer[address], &terminator, sizeof(terminator));
    CPU::CodeCache::InvalidateCodePages(address, word_count);
    return Bus::GetDMARAMTickCount(word_count);
  }

  uint32_t* dest_pointer = reinterpret_cast<uint32_t*>(&Bus::g_ram[address]);
  if (static_cast<int32_t>(increment) < 0 || ((address + (increment * word_count)) & mask) <= address)
  {
    // Use temp buffer if it's wrapping around
    if (m_transfer_buffer.size() < word_count)
      m_transfer_buffer.resize(word_count);
    dest_pointer = m_transfer_buffer.data();
  }

  // Read from device.
  switch (channel)
  {
    case Channel::GPU:
      g_gpu->DMARead(dest_pointer, word_count);
      break;

    case Channel::CDROM:
      g_cdrom.DMARead(dest_pointer, word_count);
      break;

    case Channel::SPU:
      g_spu.DMARead(dest_pointer, word_count);
      break;

    case Channel::MDECout:
      g_mdec.DMARead(dest_pointer, word_count);
      break;

    default:
      std::fill_n(dest_pointer, word_count, UINT32_C(0xFFFFFFFF));
      break;
  }

  if (dest_pointer == m_transfer_buffer.data())
  {
    uint8_t* ram_pointer = Bus::g_ram;
    for (uint32_t i = 0; i < word_count; i++)
    {
      std::memcpy(&ram_pointer[address], &m_transfer_buffer[i], sizeof(uint32_t));
      address = (address + increment) & mask;
    }
  }

  CPU::CodeCache::InvalidateCodePages(lowest_address, word_count);
  return Bus::GetDMARAMTickCount(word_count);
}

#include "pad.h"
#include "common/state_wrapper.h"
#include "controller.h"
#include "host_interface.h"
#include "interrupt_controller.h"
#include "memory_card.h"
#include "multitap.h"
#include "system.h"

Pad g_pad;

Pad::Pad() = default;

Pad::~Pad() = default;

void Pad::Initialize()
{
  timing_event_init(&m_transfer_event, "Pad Serial Transfer", 1, 1,
    [](void* param, TickCount ticks, TickCount ticks_late) { static_cast<Pad*>(param)->TransferEvent(ticks_late); },
    this, false);
  Reset();
}

void Pad::Shutdown()
{
  timing_event_shutdown(&m_transfer_event);

  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    m_controllers[i].reset();
    m_memory_cards[i].reset();
  }
}

void Pad::Reset()
{
  SoftReset();

  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    if (m_controllers[i])
      m_controllers[i]->Reset();

    if (m_memory_cards[i])
      m_memory_cards[i]->Reset();
  }

  for (uint32_t i = 0; i < NUM_MULTITAPS; i++)
    m_multitaps[i].Reset();
}

bool Pad::DoStateController(state_wrapper_t* sw, uint32_t i)
{
  ControllerType controller_type = m_controllers[i] ? m_controllers[i]->GetType() : ControllerType::None;
  ControllerType state_controller_type = controller_type;

  STATE_DO(sw, state_controller_type);

  if (controller_type != state_controller_type)
  {
    // mismatched controller states prevents us from loading the state into the user's preferred controller.
    // just doing a reset here is a little dodgy. If there's an active xfer on the state-saved controller
    // then who knows what might happen as the rest of the packet streams in. (possibly the SIO xfer will
    // timeout and the controller will just correct itself on the next frame's read attempt -- after all on
    // physical HW removing a controller is allowed and could happen in the middle of SIO comms)

    if (m_controllers[i])
      m_controllers[i]->Reset();
  }

  // we still need to read/write the save state controller state even if the controller does not exist.
  // the marker is only expected for valid controller types.
  if (state_controller_type == ControllerType::None)
    return true;

  if (!state_do_marker(sw, "Controller"))
    return false;

  if (auto& controller = m_controllers[i]; controller && controller->GetType() == state_controller_type)
    return controller->DoState(sw, false);
  else if (auto dummy = Controller::Create(state_controller_type, i); dummy)
    return dummy->DoState(sw, false);

  return true;
}

bool Pad::DoStateMemcard(state_wrapper_t* sw, uint32_t i)
{
  bool card_present_in_state = static_cast<bool>(m_memory_cards[i]);

  state_do_bool(sw, &card_present_in_state);

  if (card_present_in_state && !m_memory_cards[i])
  {
    m_memory_cards[i] = MemoryCard::Create();
  }

  MemoryCard* card_ptr = m_memory_cards[i].get();
  std::unique_ptr<MemoryCard> card_from_state;

  if (card_present_in_state)
  {
    if (!state_do_marker(sw, "MemoryCard") || !card_ptr->DoState(sw))
      return false;
  }

  if (!sw->reading)
    return true; // all done as far as writes concerned.

  if (card_from_state)
  {
    if (m_memory_cards[i])
    {
      if (m_memory_cards[i]->GetData() == card_from_state->GetData())
      {
        card_from_state->SetFilename(m_memory_cards[i]->GetFilename());
        m_memory_cards[i] = std::move(card_from_state);
      }
      else
      {
        // this is a potentially serious issue - some games cache info from memcards and jumping around
        // with savestates can lead to card corruption on the next save attempts (and may not be obvious
        // until much later). One workaround is to forcibly eject the card for 30+ frames, long enough
        // for the game to decide it was removed and purge its cache. Once implemented, this could be
        // described as deferred re-plugging in the log.
        m_memory_cards[i]->Reset();
      }
    }

    return true;
  }

  if (!card_present_in_state && m_memory_cards[i])
  {
    m_memory_cards[i].reset();
  }

  return true;
}

bool Pad::DoState(state_wrapper_t* sw)
{
  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    if ((sw->version < 50) && (i >= 2))
    {
      if (m_controllers[i])
      {
        m_controllers[i]->Reset();
      }

      if (m_memory_cards[i])
      {
        m_memory_cards[i].reset();
      }

      // ... and make sure to skip trying to read controller_type / card_present flags which don't exist in old states.
      continue;
    }

    if (!DoStateController(sw, i))
      return false;

    if (!DoStateMemcard(sw, i))
      return false;
  }

  if (sw->version >= 50)
  {
    for (uint32_t i = 0; i < NUM_MULTITAPS; i++)
    {
      if (!m_multitaps[i].DoState(sw))
        return false;
    }
  }

  STATE_DO(sw, m_state);
  STATE_DO(sw, m_JOY_CTRL.bits);
  STATE_DO(sw, m_JOY_STAT.bits);
  STATE_DO(sw, m_JOY_MODE.bits);
  STATE_DO(sw, m_JOY_BAUD);
  STATE_DO(sw, m_receive_buffer);
  STATE_DO(sw, m_transmit_buffer);
  state_do_bool(sw, &m_receive_buffer_full);
  state_do_bool(sw, &m_transmit_buffer_full);
  STATE_DO_EX(sw, m_active_device, 57, ActiveDevice::None);
  STATE_DO_EX(sw, m_transmit_value, 57, static_cast<uint8_t>(0));

  if (sw->reading && m_active_device > ActiveDevice::Multitap)
    return false;

  /* The transfer event is pending exactly while a byte is on the wire, whatever the system the state
   * is loaded into was doing. */
  if (sw->reading)
    timing_event_set_state(&m_transfer_event, IsTransmitting());

  return !sw->error;
}

void Pad::SetController(uint32_t slot, std::unique_ptr<Controller> dev)
{
  m_controllers[slot] = std::move(dev);
}

void Pad::SetMemoryCard(uint32_t slot, std::unique_ptr<MemoryCard> dev)
{
  m_memory_cards[slot] = std::move(dev);
}

uint32_t Pad::ReadRegister(uint32_t offset)
{
  switch (offset)
  {
    case 0x00: // JOY_DATA
    {
      if (IsTransmitting())
        timing_event_invoke_early(&m_transfer_event, false);

      const uint8_t value = m_receive_buffer_full ? m_receive_buffer : 0xFF;
      m_receive_buffer_full = false;
      UpdateJoyStat();

      return (static_cast<uint32_t>(value) | (static_cast<uint32_t>(value) << 8) | (static_cast<uint32_t>(value) << 16) |
              (static_cast<uint32_t>(value) << 24));
    }

    case 0x04: // JOY_STAT
    {
      if (IsTransmitting())
        timing_event_invoke_early(&m_transfer_event, false);

      const uint32_t bits = m_JOY_STAT.bits;
      m_JOY_STAT.ACKINPUT = false;
      return bits;
    }

    case 0x08: // JOY_MODE
      return static_cast<uint32_t>(m_JOY_MODE.bits);

    case 0x0A: // JOY_CTRL
      return static_cast<uint32_t>(m_JOY_CTRL.bits);

    case 0x0E: // JOY_BAUD
      return static_cast<uint32_t>(m_JOY_BAUD);

    default:
      break;
  }
  return UINT32_C(0xFFFFFFFF);
}

void Pad::WriteRegister(uint32_t offset, uint32_t value)
{
  switch (offset)
  {
    case 0x00: // JOY_DATA
    {
      m_transmit_buffer = static_cast<uint8_t>(value);
      m_transmit_buffer_full = true;

      if (!IsTransmitting() && CanTransfer())
        BeginTransfer();

      return;
    }

    case 0x0A: // JOY_CTRL
    {
      m_JOY_CTRL.bits = static_cast<uint16_t>(value);
      if (m_JOY_CTRL.RESET)
        SoftReset();

      if (m_JOY_CTRL.ACK)
      {
        // reset stat bits
        m_JOY_STAT.INTR = false;
      }

      if (!m_JOY_CTRL.SELECT)
        ResetDeviceTransferState();

      if (!m_JOY_CTRL.SELECT || !m_JOY_CTRL.TXEN)
      {
        if (IsTransmitting())
          EndTransfer();
      }
      else
      {
        if (!IsTransmitting() && CanTransfer())
          BeginTransfer();
      }

      UpdateJoyStat();
      return;
    }

    case 0x08: // JOY_MODE
    {
      m_JOY_MODE.bits = static_cast<uint16_t>(value);
      return;
    }

    case 0x0E:
    {
      m_JOY_BAUD = static_cast<uint16_t>(value);
      return;
    }

    default:
      break;
  }
}

void Pad::SoftReset()
{
  if (IsTransmitting())
    EndTransfer();

  m_JOY_CTRL.bits = 0;
  m_JOY_STAT.bits = 0;
  m_JOY_MODE.bits = 0;
  m_receive_buffer = 0;
  m_receive_buffer_full = false;
  m_transmit_buffer = 0;
  m_transmit_buffer_full = false;
  ResetDeviceTransferState();
  UpdateJoyStat();
}

void Pad::UpdateJoyStat()
{
  m_JOY_STAT.RXFIFONEMPTY = m_receive_buffer_full;
  m_JOY_STAT.TXDONE = !m_transmit_buffer_full && m_state != State::Transmitting;
  m_JOY_STAT.TXRDY = !m_transmit_buffer_full;
}

void Pad::TransferEvent(TickCount ticks_late)
{
  if (m_state == State::Transmitting)
    DoTransfer(ticks_late);
  else
    DoACK();
}

void Pad::BeginTransfer()
{
  m_JOY_CTRL.RXEN = true;
  m_transmit_value = m_transmit_buffer;
  m_transmit_buffer_full = false;

  // The transfer or the interrupt must be delayed, otherwise the BIOS thinks there's no device detected.
  // It seems to do something resembling the following:
  //  1) Sets the control register up for transmitting, interrupt on ACK.
  //  2) Writes 0x01 to the TX FIFO.
  //  3) Delays for a bit.
  //  4) Writes ACK to the control register, clearing the interrupt flag.
  //  5) Clears IRQ7 in the interrupt controller.
  //  6) Waits until the RX FIFO is not empty, reads the first byte to $zero.
  //  7) Checks if the interrupt status register had IRQ7 set. If not, no device connected.
  //
  // Performing the transfer immediately will result in both the INTR bit and the bit in the interrupt
  // controller being discarded in (4)/(5), but this bit was set by the *new* transfer. Therefore, the
  // test in (7) will fail, and it won't send any more data. So, the transfer/interrupt must be delayed
  // until after (4) and (5) have been completed.

  m_state = State::Transmitting;
  timing_event_set_period_and_schedule(&m_transfer_event, GetTransferTicks());
}

void Pad::DoTransfer(TickCount ticks_late)
{
  const uint8_t device_index = m_multitaps[0].IsEnabled() ? 4u : m_JOY_CTRL.SLOT;
  Controller* const controller = m_controllers[device_index].get();
  MemoryCard* const memory_card = m_memory_cards[device_index].get();

  // set rx?
  m_JOY_CTRL.RXEN = true;

  const uint8_t data_out = m_transmit_value;

  uint8_t data_in = 0xFF;
  bool ack = false;

  switch (m_active_device)
  {
    case ActiveDevice::None:
    {
      if (m_multitaps[m_JOY_CTRL.SLOT].IsEnabled())
      {
        if ((ack = m_multitaps[m_JOY_CTRL.SLOT].Transfer(data_out, &data_in)) == true)
          m_active_device = ActiveDevice::Multitap;
      }
      else
      {
        if (!controller || (ack = controller->Transfer(data_out, &data_in)) == false)
        {
          if (!memory_card || (ack = memory_card->Transfer(data_out, &data_in)) == false)
          {
            // nothing connected to this port
          }
          else
          {
            // memory card responded, make it the active device until non-ack
            m_active_device = ActiveDevice::MemoryCard;
          }
        }
        else
        {
          // controller responded, make it the active device until non-ack
          m_active_device = ActiveDevice::Controller;
        }
      }
    }
    break;

    case ActiveDevice::Controller:
    {
      if (controller)
        ack = controller->Transfer(data_out, &data_in);
    }
    break;

    case ActiveDevice::MemoryCard:
    {
      if (memory_card)
        ack = memory_card->Transfer(data_out, &data_in);
    }
    break;

    case ActiveDevice::Multitap:
    {
      if (m_multitaps[m_JOY_CTRL.SLOT].IsEnabled())
        ack = m_multitaps[m_JOY_CTRL.SLOT].Transfer(data_out, &data_in);
    }
    break;
  }

  m_receive_buffer = data_in;
  m_receive_buffer_full = true;

  // device no longer active?
  if (!ack)
  {
    m_active_device = ActiveDevice::None;
    EndTransfer();
  }
  else
  {
    const bool memcard_transfer =
      m_active_device == ActiveDevice::MemoryCard ||
      (m_active_device == ActiveDevice::Multitap && m_multitaps[m_JOY_CTRL.SLOT].IsReadingMemoryCard());

    const TickCount ack_timer = GetACKTicks(memcard_transfer);
    m_state = State::WaitingForACK;
    timing_event_set_period_and_schedule(&m_transfer_event, ack_timer);
  }

  UpdateJoyStat();
}

void Pad::DoACK()
{
  m_JOY_STAT.ACKINPUT = true;

  if (m_JOY_CTRL.ACKINTEN)
  {
    m_JOY_STAT.INTR = true;
    g_interrupt_controller.InterruptRequest(InterruptController::IRQ::IRQ7);
  }

  EndTransfer();
  UpdateJoyStat();

  if (CanTransfer())
    BeginTransfer();
}

void Pad::EndTransfer()
{
  m_state = State::Idle;
  timing_event_deactivate(&m_transfer_event);
}

void Pad::ResetDeviceTransferState()
{
  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    if (m_controllers[i])
      m_controllers[i]->ResetTransferState();
    if (m_memory_cards[i])
      m_memory_cards[i]->ResetTransferState();
  }

  for (uint32_t i = 0; i < NUM_MULTITAPS; i++)
    m_multitaps[i].ResetTransferState();

  m_active_device = ActiveDevice::None;
}

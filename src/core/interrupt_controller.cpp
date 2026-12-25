#include "interrupt_controller.h"
#include "common/state_wrapper.h"
#include "cpu_core.h"

InterruptController g_interrupt_controller;

InterruptController::InterruptController() = default;

InterruptController::~InterruptController() = default;

void InterruptController::Initialize()
{
  Reset();
}

void InterruptController::Shutdown() {}

void InterruptController::Reset()
{
  m_interrupt_status_register = 0;
  m_interrupt_mask_register = DEFAULT_INTERRUPT_MASK;
}

bool InterruptController::DoState(state_wrapper_t* sw)
{
  STATE_DO(sw, m_interrupt_status_register);
  STATE_DO(sw, m_interrupt_mask_register);

  return !sw->error;
}

void InterruptController::InterruptRequest(IRQ irq)
{
  const uint32_t bit = (uint32_t(1) << static_cast<uint32_t>(irq));
  m_interrupt_status_register |= bit;
  UpdateCPUInterruptRequest();
}

uint32_t InterruptController::ReadRegister(uint32_t offset)
{
  switch (offset)
  {
    case 0x00: // I_STATUS
      return m_interrupt_status_register;

    case 0x04: // I_MASK
      return m_interrupt_mask_register;

    default:
      break;
  }
  return UINT32_C(0xFFFFFFFF);
}

void InterruptController::WriteRegister(uint32_t offset, uint32_t value)
{
  switch (offset)
  {
    case 0x00: // I_STATUS
      m_interrupt_status_register = m_interrupt_status_register & (value & REGISTER_WRITE_MASK);
      UpdateCPUInterruptRequest();
    break;

    case 0x04: // I_MASK
      m_interrupt_mask_register = value & REGISTER_WRITE_MASK;
      UpdateCPUInterruptRequest();
    break;

    default:
      break;
  }
}

void InterruptController::UpdateCPUInterruptRequest()
{
  // external interrupts set bit 10 only?
  if ((m_interrupt_status_register & m_interrupt_mask_register) != 0)
    CPU::SetExternalInterrupt(2);
  else
    CPU::ClearExternalInterrupt(2);
}

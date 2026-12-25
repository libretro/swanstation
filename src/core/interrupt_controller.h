#pragma once
#include "types.h"

#include "common/state_wrapper.h"

class InterruptController final
{
public:
  static constexpr uint32_t NUM_IRQS = 11;

  enum class IRQ : uint32_t
  {
    VBLANK = 0, // IRQ0 - VBLANK
    GPU = 1,    // IRQ1 - GPU via GP0(1Fh)
    CDROM = 2,  // IRQ2 - CDROM
    DMA = 3,    // IRQ3 - DMA
    TMR0 = 4,   // IRQ4 - TMR0 - Sysclk or Dotclk
    TMR1 = 5,   // IRQ5 - TMR1 - Sysclk Hblank
    TMR2 = 6,   // IRQ6 - TMR2 - Sysclk or Sysclk / 8
    IRQ7 = 7,   // IRQ7 - Controller and Memory Card Byte Received
    SIO = 8,    // IRQ8 - SIO
    SPU = 9,    // IRQ9 - SPU
    IRQ10 = 10  // IRQ10 - Lightpen interrupt, PIO
  };


  InterruptController();
  ~InterruptController();

  void Initialize();
  void Shutdown();
  void Reset();
  bool DoState(state_wrapper_t* sw);

  // Interupts are edge-triggered, so if it is masked when TriggerInterrupt() is called, it will be lost.
  void InterruptRequest(IRQ irq);

  // I/O
  uint32_t ReadRegister(uint32_t offset);
  void WriteRegister(uint32_t offset, uint32_t value);

private:
  static constexpr uint32_t REGISTER_WRITE_MASK = (uint32_t(1) << NUM_IRQS) - 1;
  static constexpr uint32_t DEFAULT_INTERRUPT_MASK = 0; //(uint32_t(1) << NUM_IRQS) - 1;

  void UpdateCPUInterruptRequest();

  uint32_t m_interrupt_status_register = 0;
  uint32_t m_interrupt_mask_register = DEFAULT_INTERRUPT_MASK;
};

extern InterruptController g_interrupt_controller;
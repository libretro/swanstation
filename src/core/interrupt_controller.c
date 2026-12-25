#include "interrupt_controller.h"

#include "cpu_core.h"

#define REGISTER_WRITE_MASK ((1u << INTERRUPT_COUNT) - 1)

static uint32_t s_interrupt_status_register;
static uint32_t s_interrupt_mask_register;

/* Everything here goes to the CPU as its interrupt 2. */
static void update_cpu_interrupt_request(void)
{
   if ((s_interrupt_status_register & s_interrupt_mask_register) != 0)
      cpu_set_external_interrupt(2);
   else
      CPU_CLEAR_EXTERNAL_INTERRUPT(2);
}

void interrupt_controller_initialize(void)
{
   interrupt_controller_reset();
}

void interrupt_controller_reset(void)
{
   s_interrupt_status_register = 0;
   s_interrupt_mask_register   = 0;
}

bool interrupt_controller_do_state(state_wrapper_t *sw)
{
   STATE_DO(sw, s_interrupt_status_register);
   STATE_DO(sw, s_interrupt_mask_register);

   return !sw->error;
}

void interrupt_controller_request(uint32_t irq)
{
   s_interrupt_status_register |= 1u << irq;
   update_cpu_interrupt_request();
}

uint32_t interrupt_controller_read_register(uint32_t offset)
{
   switch (offset)
   {
      case 0x00: /* I_STATUS */
         return s_interrupt_status_register;
      case 0x04: /* I_MASK */
         return s_interrupt_mask_register;
      default:
         break;
   }
   return 0xFFFFFFFFu;
}

void interrupt_controller_write_register(uint32_t offset, uint32_t value)
{
   switch (offset)
   {
      case 0x00: /* I_STATUS: writing 0 acknowledges */
         s_interrupt_status_register &= value & REGISTER_WRITE_MASK;
         update_cpu_interrupt_request();
         break;
      case 0x04: /* I_MASK */
         s_interrupt_mask_register = value & REGISTER_WRITE_MASK;
         update_cpu_interrupt_request();
         break;
      default:
         break;
   }
}

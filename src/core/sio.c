#include "sio.h"

#define SIO_CTRL_RESET        (1u << 6)

#define SIO_STAT_TXRDY         (1u << 0)
#define SIO_STAT_TXDONE        (1u << 2)
#define SIO_STAT_DSRINPUTLEVEL (1u << 7)
#define SIO_STAT_CTSINPUTLEVEL (1u << 8)

static uint16_t s_SIO_CTRL;
static uint32_t s_SIO_STAT;
static uint16_t s_SIO_MODE;
static uint16_t s_SIO_BAUD;

static void soft_reset(void)
{
   s_SIO_CTRL = 0;
   s_SIO_STAT = SIO_STAT_TXRDY | SIO_STAT_TXDONE | SIO_STAT_DSRINPUTLEVEL | SIO_STAT_CTSINPUTLEVEL;
   s_SIO_MODE = 0;
   s_SIO_BAUD = 0xDC;
}

void sio_initialize(void)
{
   soft_reset();
}

void sio_reset(void)
{
   soft_reset();
}

bool sio_do_state(state_wrapper_t *sw)
{
   STATE_DO(sw, s_SIO_CTRL);
   STATE_DO(sw, s_SIO_STAT);
   STATE_DO(sw, s_SIO_MODE);
   STATE_DO(sw, s_SIO_BAUD);

   return !sw->error;
}

uint32_t sio_read_register(uint32_t offset)
{
   switch (offset)
   {
      case 0x04: /* SIO_STAT */
         return s_SIO_STAT;
      case 0x08: /* SIO_MODE */
         return s_SIO_MODE;
      case 0x0A: /* SIO_CTRL */
         return s_SIO_CTRL;
      case 0x0E: /* SIO_BAUD */
         return s_SIO_BAUD;
      case 0x00: /* SIO_DATA: nothing is ever received */
      default:
         break;
   }
   return 0xFFFFFFFFu;
}

void sio_write_register(uint32_t offset, uint32_t value)
{
   switch (offset)
   {
      case 0x0A: /* SIO_CTRL */
         s_SIO_CTRL = (uint16_t)value;
         if (s_SIO_CTRL & SIO_CTRL_RESET)
            soft_reset();
         break;
      case 0x08: /* SIO_MODE */
         s_SIO_MODE = (uint16_t)value;
         break;
      case 0x0E: /* SIO_BAUD */
         s_SIO_BAUD = (uint16_t)value;
         break;
      case 0x00: /* SIO_DATA */
      default:
         break;
   }
}

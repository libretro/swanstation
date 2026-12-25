/* Controller command test, run in place of the BIOS.
 *
 * Talks to both ports the way no game would: pseudo-random selections of a
 * controller, a slot of a multitap or a memory card, then the poll command
 * and the configuration commands 0x43 to 0x4D with pseudo-random parameters,
 * now and then an unknown command, or a transfer that is cut short. Every
 * reply byte and whether it was acknowledged goes into a checksum. For block
 * n of 64 transfers RAM[0x100 + n * 4] holds the checksum and
 * RAM[0x200 + n * 4] is zero; RAM[0] is 0xC0FFEE when all blocks ran. */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO8(a) (*(volatile u8*)(0xBF800000u + (a)))
#define IO16(a) (*(volatile u16*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))

#define JOY_DATA 0x1040
#define JOY_STAT 0x1044
#define JOY_MODE 0x1048
#define JOY_CTRL 0x104A
#define JOY_BAUD 0x104E

#define CTRL_TXEN 0x0001u
#define CTRL_SELECT 0x0002u
#define CTRL_ACK 0x0010u
#define CTRL_PORT2 0x2000u

#define STAT_RX_READY 0x0002u
#define STAT_ACK_LOW 0x0080u

#define NUM_BLOCKS 16
#define TRANSFERS_PER_BLOCK 64
#define MAX_BYTES 40

static u32 rng_state;
static u32 rng(void)
{
  rng_state = rng_state * 1103515245u + 12345u;
  return rng_state >> 8;
}

/* Sends one byte; returns the reply, plus 0x100 when the device acknowledged it. */
static u32 exchange(u32 out)
{
  u32 i, in;

  IO8(JOY_DATA) = (u8)out;
  for (i = 0; i < 20000u && !(IO16(JOY_STAT) & STAT_RX_READY); i++)
  {
  }
  in = IO8(JOY_DATA);

  for (i = 0; i < 200u; i++)
  {
    if (IO16(JOY_STAT) & STAT_ACK_LOW)
      return in | 0x100u;
  }
  return in;
}

static u32 parameter(void)
{
  const u32 r = rng();
  switch (r & 7u)
  {
    case 0:
      return 0xFFu;
    case 1:
      return (r >> 3) & 0xFFu;
    default:
      return (r >> 3) & 3u;
  }
}

static u32 transfer(u32 sum)
{
  static const u8 commands[] = {0x43, 0x44, 0x45, 0x46, 0x47, 0x4C, 0x4D, 0x43};
  const u32 r = rng();
  const u16 ctrl = (u16)(CTRL_TXEN | CTRL_SELECT | ((r & 1u) ? CTRL_PORT2 : 0u));
  const u32 select = (r >> 1) & 15u;
  /* One transfer in eight stops after a few bytes. */
  const u32 max_bytes = (((r >> 5) & 7u) == 0) ? ((r >> 8) & 7u) : MAX_BYTES;
  u32 i, reply, command;

  IO16(JOY_CTRL) = (u16)(ctrl | CTRL_ACK);
  for (i = 0; i < 20u; i++)
  {
    __asm__ volatile("nop");
  }

  /* Mostly a controller, else another slot of a multitap, else a memory card of one. */
  reply = exchange((select < 10u) ? 0x01u : (select < 14u) ? (select - 9u) : (0x81u + (select & 3u)));
  sum = sum * 31u + reply;

  command = rng();
  command = (command & 1u) ? 0x42u : ((command & 0x3Eu) == 0) ? ((command >> 8) & 0xFFu) : commands[(command >> 6) & 7u];
  for (i = 0; i < max_bytes && (reply & 0x100u); i++)
  {
    IO16(JOY_CTRL) = (u16)(ctrl | CTRL_ACK);
    reply = exchange((i == 0) ? command : parameter());
    sum = sum * 31u + reply;
  }

  IO16(JOY_CTRL) = 0;
  return sum;
}

void test_main(void)
{
  u32 block, i, sum;

  IO16(JOY_MODE) = 0x000D;
  IO16(JOY_BAUD) = 0x0088;
  rng_state = param_seed;

  /* A few frames, for the picture a light gun is aimed at to settle. */
  for (i = 0; i < 400000u; i++)
  {
    __asm__ volatile("nop");
  }

  for (block = 0; block < NUM_BLOCKS; block++)
  {
    sum = 0;
    for (i = 0; i < TRANSFERS_PER_BLOCK; i++)
      sum = transfer(sum);
    RAM32(0x100 + block * 4) = sum;
    RAM32(0x200 + block * 4) = 0;
  }

  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

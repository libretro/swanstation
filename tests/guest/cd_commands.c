/* CD-ROM command test, run in place of the BIOS.
 *
 * With param_mode 0 eight cases go through the drive's commands: what they
 * answer, which interrupts they raise and what the FIFOs then hold. Case n
 * leaves a checksum of all that in RAM[0x100 + n * 4], and in
 * RAM[0x200 + n * 4] what is said at the case. RAM[0] is 0xC0FFEE when all
 * of them ran. It needs the disc make_disc.py makes with "xa".
 *
 * With any other param_mode it sends pseudo-random commands from param_seed
 * for as long as it is run, acknowledging and reading most of what comes. */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define IO16(a) (*(volatile u16*)(0xBF800000u + (a)))
#define IO8(a) (*(volatile u8*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))

#define CD_INDEX   0x1800
#define CD_COMMAND 0x1801 /* read: the response FIFO */
#define CD_PARAM   0x1802 /* read: the data FIFO */
#define CD_REQUEST 0x1803

#define STATUS_RESPONSE 0x20u
#define STATUS_DATA     0x40u
#define STATUS_BUSY     0x80u

#define NUM_CASES 8
#define DMA_BUFFER 0x100000u

static u32 sum;
static u32 rng_state;

static u32 rng(void)
{
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 17;
  rng_state ^= rng_state << 5;
  return rng_state;
}

static void add(u32 v)
{
  sum = sum * 31u + v;
}

static u8 bcd(u32 v)
{
  return (u8)(((v / 10u) << 4) | (v % 10u));
}

/* Adds what the response FIFO holds, up to 32 bytes, and returns how much that was. */
static u32 read_response(void)
{
  u32 n;
  for (n = 0; n < 32u && (IO8(CD_INDEX) & STATUS_RESPONSE); n++)
    add(IO8(CD_COMMAND));
  add(n);
  return n;
}

/* The next interrupt, acknowledged; 0 if none came. */
static u32 wait_flags(void)
{
  u32 i, flags = 0;
  IO8(CD_INDEX) = 1;
  for (i = 0; i < 20000000u && !flags; i++)
    flags = IO8(CD_REQUEST) & 7u;
  IO8(CD_REQUEST) = 0x1Fu;
  add(flags);
  return flags;
}

static u32 wait_irq(void)
{
  const u32 flags = wait_flags();
  read_response();
  return flags;
}

static void send(u32 cmd, u32 count, u32 p0, u32 p1, u32 p2)
{
  u32 i;
  for (i = 0; i < 1000000u && (IO8(CD_INDEX) & STATUS_BUSY); i++)
  {
  }
  IO8(CD_INDEX) = 0;
  if (count > 0)
    IO8(CD_PARAM) = (u8)p0;
  if (count > 1)
    IO8(CD_PARAM) = (u8)p1;
  if (count > 2)
    IO8(CD_PARAM) = (u8)p2;
  IO8(CD_COMMAND) = (u8)cmd;
}

/* A command and its first answer, then a second one if there is to be one. */
static u32 command(u32 cmd, u32 count, u32 p0, u32 p1, u32 p2, u32 second)
{
  u32 flags;
  send(cmd, count, p0, p1, p2);
  flags = wait_irq();
  return second ? wait_irq() : flags;
}

static void setloc(u32 lba)
{
  const u32 pos = lba + 150u;
  command(0x02, 3, bcd(pos / 4500u), bcd((pos / 75u) % 60u), bcd(pos % 75u), 0);
}

/* Pause, past the interrupts of what was still being read. */
static void pause(void)
{
  u32 i, acknowledged = 0;
  const u32 before = sum;
  send(0x09, 0, 0, 0, 0);
  for (i = 0; i < 32u; i++)
  {
    const u32 flags = wait_irq();
    if (flags == 3u)
      acknowledged = 1;
    else if (flags == 0 || (flags == 2u && acknowledged))
      break;
  }
  sum = before;
}

static void read_data(u32 bytes)
{
  u32 i;
  IO8(CD_INDEX) = 0;
  IO8(CD_REQUEST) = 0x80u;
  for (i = 0; i < bytes; i++)
    add(IO8(CD_PARAM));
  add(IO8(CD_INDEX) & STATUS_DATA);
  IO8(CD_INDEX) = 0;
  IO8(CD_REQUEST) = 0;
}

static void dma_data(u32 words)
{
  u32 i;
  for (i = 0; i < words + 2u; i++)
    RAM32(DMA_BUFFER + i * 4) = 0xDEADBEEFu;
  IO8(CD_INDEX) = 0;
  IO8(CD_REQUEST) = 0x80u;
  IO32(0x10B0) = DMA_BUFFER;
  IO32(0x10B4) = 0x00010000u | words;
  IO32(0x10B8) = 0x11000000u;
  for (i = 0; i < 1000000u && (IO32(0x10B8) & 0x01000000u); i++)
  {
  }
  for (i = 0; i < words + 2u; i++)
    add(RAM32(DMA_BUFFER + i * 4));
  add(IO8(CD_INDEX) & STATUS_DATA);
  IO8(CD_INDEX) = 0;
  IO8(CD_REQUEST) = 0;
}

static void init_drive(void)
{
  IO8(CD_INDEX) = 1;
  IO8(CD_PARAM) = 0x1Fu;   /* every interrupt enabled */
  IO8(CD_REQUEST) = 0x5Fu; /* none pending, no parameters */
  command(0x0A, 0, 0, 0, 0, 1);
}

/* What the drive is and what is on the disc. */
static u32 case_identity(void)
{
  static const u8 tests[] = {0x04, 0x05, 0x20, 0x22, 0x60};
  static const u8 tracks[] = {0x00, 0x01, 0x02, 0x03, 0x99, 0x0F};
  static const u8 invalid[] = {0x00, 0x17, 0x18, 0x1F, 0x20, 0x50, 0xFF};
  u32 i;
  command(0x01, 0, 0, 0, 0, 0);
  command(0x1A, 0, 0, 0, 0, 1);
  for (i = 0; i < sizeof(tests); i++)
    command(0x19, 1, tests[i], 0, 0, 0);
  command(0x13, 0, 0, 0, 0, 0);
  for (i = 0; i < sizeof(tracks); i++)
    command(0x14, 1, tracks[i], 0, 0, 0);
  for (i = 0; i < sizeof(invalid); i++)
    command(invalid[i], 3, 1, 2, 3, 0);
  command(0x0D, 2, 3, 4, 0, 0);
  command(0x0F, 0, 0, 0, 0, 0);
  IO8(CD_INDEX) = 0;
  return IO8(CD_INDEX);
}

/* Commands short of parameters and with bad ones. Twelve errors of two
 * bytes that nobody reads fill the response FIFO: the result is how many
 * bytes it holds, which is no more than 16. */
static u32 case_errors(void)
{
  u32 i, n;
  command(0x02, 1, 0x02, 0, 0, 0);
  command(0x02, 3, 0x0A, 0x02, 0x03, 0);
  command(0x02, 3, 0x00, 0x60, 0x03, 0);
  command(0x02, 3, 0x00, 0x02, 0x75, 0);
  command(0x02, 3, 0x9A, 0x02, 0x03, 0);
  command(0x12, 1, 0, 0, 0, 0);
  for (i = 0; i < 12u; i++)
  {
    send(0x02, 2, 0, 0, 0);
    wait_flags();
  }
  n = read_response();
  command(0x01, 0, 0, 0, 0, 0);
  return n;
}

/* Seeks that work and that do not, sessions, the motor. */
static u32 case_seek(void)
{
  static const u16 to[] = {40, 41, 39, 580, 10, 640, 700, 100};
  u32 i;
  command(0x11, 0, 0, 0, 0, 0);
  command(0x10, 0, 0, 0, 0, 0);
  for (i = 0; i < 16u; i++)
  {
    setloc(to[i & 7u]);
    command((i < 8u) ? 0x15 : 0x16, 0, 0, 0, 0, 1);
    command(0x11, 0, 0, 0, 0, 0);
    command(0x01, 0, 0, 0, 0, 0);
  }
  setloc(20000);
  command(0x15, 0, 0, 0, 0, 1);
  command(0x12, 1, 1, 0, 0, 1);
  command(0x12, 1, 2, 0, 0, 1);
  command(0x1E, 0, 0, 0, 0, 1);
  command(0x08, 0, 0, 0, 0, 1);
  command(0x01, 0, 0, 0, 0, 0);
  command(0x07, 0, 0, 0, 0, 1);
  command(0x07, 0, 0, 0, 0, 0);
  command(0x01, 0, 0, 0, 0, 0);
  return 0;
}

/* Sectors whole and as 2048 bytes, one at a time and by DMA, at both speeds. */
static u32 case_data(void)
{
  static const u8 modes[] = {0xA0, 0x80, 0x20, 0x00};
  u32 i;
  for (i = 0; i < 4u; i++)
  {
    command(0x0E, 1, modes[i], 0, 0, 0);
    setloc(8u * i + 2u);
    command((i & 1u) ? 0x1B : 0x06, 0, 0, 0, 0, 1);
    read_data((modes[i] & 0x20u) ? 2340u : 2048u);
    wait_irq();
    dma_data((modes[i] & 0x20u) ? 585u : 512u);
    wait_irq();
    /* past the end of the sector */
    dma_data(600u);
    command(0x10, 0, 0, 0, 0, 0);
    pause();
    command(0x11, 0, 0, 0, 0, 0);
  }
  /* an empty data FIFO */
  IO8(CD_INDEX) = 0;
  IO8(CD_REQUEST) = 0;
  add(IO8(CD_PARAM));
  add(IO8(CD_INDEX) & STATUS_DATA);
  return 0;
}

/* The audio track with reports, faster in both directions and up to its end. */
static u32 case_play(void)
{
  u32 i;
  command(0x0E, 1, 0x04, 0, 0, 0);
  command(0x04, 0, 0, 0, 0, 0); /* not playing yet */
  command(0x03, 1, 0x02, 0, 0, 0);
  for (i = 0; i < 12u; i++)
    wait_irq();
  command(0x11, 0, 0, 0, 0, 0);
  command(0x04, 0, 0, 0, 0, 0);
  command(0x04, 0, 0, 0, 0, 0);
  for (i = 0; i < 6u; i++)
    wait_irq();
  command(0x05, 0, 0, 0, 0, 0);
  for (i = 0; i < 3u; i++)
    wait_irq();
  command(0x0B, 0, 0, 0, 0, 0);
  command(0x0C, 0, 0, 0, 0, 0);
  pause();
  /* auto pause at the end of the disc */
  command(0x0E, 1, 0x02, 0, 0, 0);
  setloc(860);
  command(0x03, 0, 0, 0, 0, 0);
  i = wait_irq();
  command(0x01, 0, 0, 0, 0, 0);
  return i;
}

/* Compressed audio between data sectors, with the channel chosen by the
 * filter and by the first sector: the result is how many data sectors came. */
static u32 case_xa(void)
{
  u32 i, c, n = 0;
  IO8(CD_INDEX) = 2;
  IO8(CD_PARAM) = 0x80u;
  IO8(CD_REQUEST) = 0x20u;
  IO8(CD_INDEX) = 3;
  IO8(CD_COMMAND) = 0x60u;
  IO8(CD_PARAM) = 0x10u;
  IO8(CD_REQUEST) = 0x20u;
  for (c = 0; c < 4u; c++)
  {
    command(0x0D, 2, 1, c, 0, 0);
    command(0x0E, 1, (c < 3u) ? 0xC8u : 0xC0u, 0, 0, 0);
    setloc(300);
    command(0x06, 0, 0, 0, 0, 0);
    for (i = 0; i < 30u; i++)
    {
      if (wait_irq() == 1u)
        n++;
    }
    command(0x10, 0, 0, 0, 0, 0);
    pause();
  }
  return n;
}

/* The speed changed during a seek, which makes it longer: the position
 * stays between where it started and where it goes. Then a track the disc
 * does not have, which starts over the one the drive is at. */
static u32 case_positions(void)
{
  u32 i;
  command(0x0E, 1, 0x00, 0, 0, 0);
  setloc(20);
  command(0x15, 0, 0, 0, 0, 1);
  setloc(560);
  command(0x15, 0, 0, 0, 0, 0);
  command(0x0E, 1, 0x80, 0, 0, 0);
  for (i = 0; i < 4u; i++)
    command(0x11, 0, 0, 0, 0, 0);
  wait_irq();
  command(0x11, 0, 0, 0, 0, 0);

  command(0x0E, 1, 0x04, 0, 0, 0);
  setloc(700);
  command(0x03, 0, 0, 0, 0, 0);
  for (i = 0; i < 3u; i++)
    wait_irq();
  command(0x03, 1, 0x09, 0, 0, 0);
  for (i = 0; i < 3u; i++)
    wait_irq();
  pause();

  /* so close to the end that what is read ahead is past it */
  setloc(890);
  command(0x03, 0, 0, 0, 0, 0);
  wait_irq();
  command(0x03, 1, 0x09, 0, 0, 0);
  for (i = 0; i < 3u; i++)
    wait_irq();
  pause();
  return 0;
}

/* Sectors asked for again and again while an interrupt is not acknowledged,
 * each time with another one waiting to be told: the result is how many
 * bytes the response FIFO holds in the end, which is no more than 16. */
static u32 case_requests(void)
{
  u32 i, n, before;
  command(0x0E, 1, 0x20, 0, 0, 0);
  setloc(50);
  command(0x06, 0, 0, 0, 0, 1);
  wait_irq();
  before = sum;
  send(0x01, 0, 0, 0, 0);
  /* a sector may be told first */
  for (i = 0; i < 20000000u; i++)
  {
    IO8(CD_INDEX) = 1;
    n = IO8(CD_REQUEST) & 7u;
    if (n == 3u)
      break;
    if (n)
      IO8(CD_REQUEST) = 0x1Fu;
  }
  /* time for the next one, which now has to wait */
  for (i = 0; i < 200000u; i++)
    (void)IO8(CD_INDEX);
  IO8(CD_INDEX) = 0;
  for (i = 0; i < 40u; i++)
  {
    IO8(CD_REQUEST) = 0x80u;
    IO8(CD_REQUEST) = 0;
  }
  read_response();
  wait_flags();
  wait_flags();
  n = read_response();
  pause();
  sum = before;
  return n;
}

static void random_commands(void)
{
  static const u8 common[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x09, 0x0A, 0x0E, 0x10, 0x11, 0x15, 0x16, 0x1A, 0x1B, 0x08};
  u32 i, op;
  for (;;)
  {
    op = rng() % 16u;
    if (op < 5u)
    {
      const u32 pos = 150u + rng() % 920u;
      IO8(CD_INDEX) = 0;
      IO8(CD_PARAM) = bcd(pos / 4500u);
      IO8(CD_PARAM) = bcd((pos / 75u) % 60u);
      IO8(CD_PARAM) = bcd(pos % 75u);
      IO8(CD_COMMAND) = 0x02;
    }
    else if (op < 7u)
    {
      IO8(CD_INDEX) = 0;
      IO8(CD_PARAM) = (u8)rng();
      IO8(CD_COMMAND) = 0x0E;
    }
    else if (op < 13u)
    {
      const u8 cmd = common[rng() & 15u];
      IO8(CD_INDEX) = 0;
      if (cmd == 0x03 && (rng() & 1u))
        IO8(CD_PARAM) = (u8)(rng() & 3u);
      IO8(CD_COMMAND) = cmd;
    }
    else if (op < 14u)
    {
      IO8(CD_INDEX) = 0;
      for (i = rng() & 7u; i > 0; i--)
        IO8(CD_PARAM) = (u8)rng();
      IO8(CD_COMMAND) = (u8)(rng() & 0x1Fu);
    }
    else
    {
      IO8(CD_INDEX) = 2u + (rng() & 1u);
      IO8(CD_COMMAND + (rng() % 3u)) = (u8)rng();
    }

    for (i = rng() % 6u; i > 0; i--)
    {
      u32 wait;
      for (wait = rng() & ((rng() & 7u) ? 0x3FFFu : 0x3FFFFu); wait > 0; wait--)
        (void)IO8(CD_INDEX);
      IO8(CD_INDEX) = 1;
      if (rng() & 7u)
      {
        IO8(CD_REQUEST) = 0x1Fu;
        if (rng() & 7u)
          read_response();
      }
      IO8(CD_INDEX) = 0;
      if ((rng() & 3u) == 0)
      {
        if (rng() & 1u)
          read_data(rng() & 0xFFu);
        else
          dma_data(1u + (rng() & 0xFFu));
      }
    }
  }
}

void test_main(void)
{
  static u32 (*const cases[NUM_CASES])(void) = {case_identity, case_errors, case_seek,      case_data,
                                                case_play,     case_xa,     case_positions, case_requests};
  u32 c;

  IO32(0x1074) = 0;
  IO32(0x10F0) = 0x0FFFFFFFu; /* DPCR: all channels on */
  IO16(0x1D80) = 0x3FFF;      /* main volume */
  IO16(0x1D82) = 0x3FFF;
  IO16(0x1DB0) = 0x7FFF;      /* CD audio volume */
  IO16(0x1DB2) = 0x7FFF;
  IO16(0x1DAA) = 0xC001;      /* SPU on, not muted, CD audio on */

  init_drive();
  if (param_mode)
  {
    rng_state = param_seed * 2654435761u + 1u;
    random_commands();
  }

  for (c = 0; c < NUM_CASES; c++)
  {
    u32 result;
    sum = 0;
    result = cases[c]();
    RAM32(0x100 + c * 4) = sum;
    RAM32(0x200 + c * 4) = result;
  }
  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

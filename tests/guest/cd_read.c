/* CD-ROM read test, run in place of the BIOS.
 *
 * Reads sectors of the disc's data track through the CD-ROM controller,
 * polling its interrupt flags, and sums the 2048 bytes each one gives.
 * For read n, RAM[0x100 + n * 4] holds the sum of the sector at
 * SECTOR_FIRST + n * SECTOR_STEP, so the reads cross from one part of
 * the image to another instead of following on. RAM[0] is 0xC0FFEE when
 * every read finished, 0xBAD00000 | step when the drive did not answer. */
typedef unsigned int u32;
typedef unsigned char u8;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO8(a) (*(volatile u8*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))

#define CD_INDEX   0x1800
#define CD_COMMAND 0x1801
#define CD_PARAM   0x1802
#define CD_REQUEST 0x1803

#define NUM_READS    16u
#define SECTOR_FIRST 3u
#define SECTOR_STEP  19u

static u32 bcd(u32 v)
{
  return ((v / 10u) << 4) | (v % 10u);
}

/* Waits for an interrupt from the drive and acknowledges it; 0 if none came. */
static u32 wait_irq(void)
{
  u32 i, flags = 0;
  IO8(CD_INDEX) = 1;
  for (i = 0; i < 40000000u; i++)
  {
    flags = IO8(CD_REQUEST) & 7u;
    if (flags)
      break;
  }
  IO8(CD_REQUEST) = 0x1Fu;
  /* empty the response FIFO */
  for (i = 0; i < 16u && (IO8(CD_INDEX) & 0x20u); i++)
    (void)IO8(CD_COMMAND);
  return flags;
}

static void command(u32 cmd, const u8* params, u32 count)
{
  u32 i;
  for (i = 0; i < 1000000u && (IO8(CD_INDEX) & 0x80u); i++)
  {
  }
  IO8(CD_INDEX) = 0;
  for (i = 0; i < count; i++)
    IO8(CD_PARAM) = params[i];
  IO8(CD_COMMAND) = (u8)cmd;
}

void test_main(void)
{
  u32 n, i, sum, step = 0;
  u8 p[3];

  IO8(CD_INDEX) = 1;
  IO8(CD_PARAM) = 0x1Fu;   /* every interrupt enabled */
  IO8(CD_REQUEST) = 0x1Fu; /* none pending */

  command(0x0Au, p, 0);    /* Init: acknowledged, then complete */
  if (wait_irq() != 3u)
    goto failed;
  for (i = 0; i < 4u; i++)
  {
    const u32 irq = wait_irq();
    if (irq == 2u)
      break;
    if (irq != 3u)
      goto failed;
  }
  if (i == 4u)
    goto failed;
  step++;

  p[0] = 0x80u;            /* double speed, 2048 bytes a sector */
  command(0x0Eu, p, 1);    /* Setmode */
  if (wait_irq() != 3u)
    goto failed;
  step++;

  for (n = 0; n < NUM_READS; n++)
  {
    const u32 pos = 150u + SECTOR_FIRST + n * SECTOR_STEP;

    p[0] = (u8)bcd(pos / 4500u);
    p[1] = (u8)bcd((pos / 75u) % 60u);
    p[2] = (u8)bcd(pos % 75u);
    command(0x02u, p, 3);  /* Setloc */
    if (wait_irq() != 3u)
      goto failed;

    command(0x06u, p, 0);  /* ReadN */
    if (wait_irq() != 3u || wait_irq() != 1u)
      goto failed;

    IO8(CD_INDEX) = 0;
    IO8(CD_REQUEST) = 0x80u; /* the sector to the data FIFO */
    sum = 0;
    for (i = 0; i < 2048u; i++)
      sum = sum * 31u + IO8(CD_PARAM);
    IO8(CD_REQUEST) = 0x00u;
    RAM32(0x100 + n * 4) = sum;

    /* Pause: acknowledged, then complete. The sectors that follow the
     * one taken keep coming until it is. */
    command(0x09u, p, 0);
    for (i = 0, sum = 0; i < 16u && sum != 2u; i++)
    {
      const u32 irq = wait_irq();
      if (irq == 3u && sum == 0)
        sum = 1u;
      else if (irq == 2u && sum == 1u)
        sum = 2u;
      else if (irq != 1u)
        goto failed;
    }
    if (sum != 2u)
      goto failed;
    step++;
  }

  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }

failed:
  RAM32(0) = 0xBAD00000u | step;
  for (;;)
  {
  }
}

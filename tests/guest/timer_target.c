/* Timer target test, run in place of the BIOS.
 *
 * Case 0 has timer 1 count hblanks for 1000 lines, with an interrupt at a
 * target that is moved 7 lines on each time. RAM[0x100] is how many came, and
 * RAM[0x200] at how many of them the count was not the target. The other
 * cases are with timer 2 on the system clock, and their results in
 * RAM[0x100 + n * 4]:
 *   1  an interrupt that comes once, that a write to the count arms again: how
 *      many come without and with it
 *   2  which of the sync modes stop it, a bit for each
 *   3  the mode after 0xFFFF and after 0 was written to it
 *   4  whether a count written above the target interrupts before it has been
 *      through FFFFh, and after that */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define COUNT(n) IO32(0x1100u + (n) * 16u)
#define MODE(n) IO32(0x1104u + (n) * 16u)
#define TARGET(n) IO32(0x1108u + (n) * 16u)
#define ISTAT IO32(0x1070)

/* How many interrupts of timer 2 there are in some time */
static u32 interrupts(u32 loops)
{
  u32 i, n = 0;
  for (i = 0; i < loops; i++)
  {
    if (ISTAT & 0x40u)
    {
      ISTAT = ~0x40u;
      n++;
    }
  }
  return n;
}

void test_main(void)
{
  u32 target = 7, came = 0, off = 0, i, v;

  IO32(0x1074) = 0;
  IO32(0x1814) = 0x08000001u;
  TARGET(1) = 0xFFFFu;
  MODE(1) = 0x0100u;
  MODE(1) = 0x0150u;
  TARGET(1) = target;
  ISTAT = 0;
  while (target < 1000u)
  {
    if (!(ISTAT & 0x20u))
    {
      if ((COUNT(1) & 0xFFFFu) > target + 3u)
        break;
      continue;
    }
    if ((COUNT(1) & 0xFFFFu) != target)
      off++;
    target += 7u;
    TARGET(1) = target;
    ISTAT = ~0x20u;
    came++;
  }
  RAM32(0x100) = came;
  RAM32(0x200) = off;

  TARGET(2) = 1000u;
  MODE(2) = 0x0018u;
  ISTAT = 0;
  v = interrupts(20000u) << 8;
  COUNT(2) = 0;
  RAM32(0x104) = v | interrupts(20000u);

  v = 0;
  for (i = 0; i < 4u; i++)
  {
    u32 before, k;
    MODE(2) = 1u | (i << 1);
    before = COUNT(2);
    for (k = 0; k < 10u && COUNT(2) == before; k++)
    {
    }
    v |= (k == 10u) << i;
  }
  RAM32(0x108) = v;

  TARGET(2) = 0x8000u;
  MODE(2) = 0xFFFFu;
  v = (MODE(2) & 0xE7FFu) << 16;
  MODE(2) = 0;
  RAM32(0x10C) = v | (MODE(2) & 0xE7FFu);

  TARGET(2) = 0x1000u;
  MODE(2) = 0x0058u;
  ISTAT = 0;
  COUNT(2) = 0x2000u;
  v = (ISTAT & 0x40u) << 8;
  while ((COUNT(2) & 0xFFFFu) >= 0x2000u)
  {
  }
  v |= (ISTAT & 0x40u) << 4;
  while (!(ISTAT & 0x40u))
  {
  }
  RAM32(0x110) = v | (ISTAT & 0x40u);

  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

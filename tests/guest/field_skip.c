/* Line skipping test, run in place of the BIOS, without DisableInterlacing.
 *
 * In 480 lines, unless GP0(E1h) allows drawing to the displayed area, what is
 * drawn leaves out the lines whose parity is that of GPUSTAT bit 31 at that
 * time, which in vblank is that of the display's first line. Each case draws
 * 16 lines a few times and has in RAM[0x100 + n * 4] which of them came out,
 * in the upper half those with the bit set, upside down, and in the lower
 * those without it: 0xAAAA is right for both, 0xFFFF where drawing is allowed
 * or there are 240 lines, and 0 is that it never was so.
 * RAM[0x200 + n * 4] is 1 if two drawings with the same bit differed. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP0(v) (IO32(0x1810) = (v))
#define GP1(v) (IO32(0x1814) = (v))
#define GPUSTAT() IO32(0x1814)

static void wait_stat(u32 bit)
{
  while (!(GPUSTAT() & bit))
  {
  }
}

static void rectangle(u32 color)
{
  wait_stat(1u << 26);
  GP0(0x60000000u | color);
  GP0((64u << 16) | 640u);
  GP0((16u << 16) | 2u);
  wait_stat(1u << 26);
}

static u32 rows(void)
{
  u32 i, mask = 0;
  GP1(0x04000000u);
  wait_stat(1u << 26);
  GP0(0xC0000000u);
  GP0((64u << 16) | 640u);
  GP0((16u << 16) | 2u);
  for (i = 0; i < 16u; i++)
  {
    wait_stat(1u << 27);
    if (IO32(0x1810) & 0xFFFFu)
      mask |= 1u << i;
  }
  return mask;
}

void test_main(void)
{
  u32 n, i;

  IO32(0x1074) = 0;
  IO32(0x1114) = 0x0100u; /* hblanks, round and round */
  GP1(0x00000000u);
  GP1(0x06000000u | (0xC60u << 12) | 0x260u);
  GP1(0x07000000u | (0x100u << 10) | 0x10u);
  GP1(0x03000000u);
  GP0(0xE3000000u);
  GP0(0xE4000000u | (511u << 10) | 1023u);
  GP0(0xE5000000u);

  /* bit 0 the display's first line, bit 1 while displaying, 4 and up: drawing is allowed, 240 lines */
  for (n = 0; n < 6u; n++)
  {
    u32 seen[2] = {0, 0}, had[2] = {0, 0}, flags = 0;

    GP1(0x05000000u | ((n & 1u) << 10));
    GP1(0x08000000u | ((n == 5u) ? 0x01u : 0x27u));

    for (i = 0; i < 10u; i++)
    {
      u32 bit, mask, start;
      IO32(0x1070) = ~1u;
      while (!(IO32(0x1070) & 1u))
      {
      }
      start = IO32(0x1110);
      while (((IO32(0x1110) - start) & 0xFFFFu) < ((n & 2u) ? 100u : 4u))
      {
      }
      GP0(0xE1000400u);
      rectangle(0u);
      GP0(0xE1000000u | ((n == 4u) ? 0x400u : 0u));
      bit = (n == 5u) ? 0u : GPUSTAT() >> 31; /* with 240 lines it is the scanline's */
      rectangle(0xFFFFFFu);
      mask = rows();
      if (bit)
        mask ^= 0xFFFFu;
      if (i < 2u) /* the mode has only just changed */
        continue;
      if (had[bit] && seen[bit] != mask)
        flags |= 1u;
      had[bit]  = 1u;
      seen[bit] = mask;
    }
    RAM32(0x100u + n * 4u) = (seen[1] << 16) | seen[0];
    RAM32(0x200u + n * 4u) = flags;
  }
  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

/* Field length test, run in place of the BIOS.
 *
 * Counts the lines from one vblank to the next in each video mode, with timer
 * 1 on hblanks. With GPUSTAT bit 13 set at the first of the two it is the
 * longer one when interlaced: 263 lines and 262, or 313 and 312 in PAL. Without
 * interlacing they all have 263, or 314, whatever that bit was left as.
 * RAM[0x100 + n * 4] has the lines counted with the bit set in its upper
 * half and those without it in the lower, 0 for none, and
 * RAM[0x200 + n * 4] what was not the same each time: 1 the lines, 2 the bit,
 * that is whether it changed when it should not have or the other way round,
 * 4 the line in bit 31, which is 0 all through vblank.
 *
 * RAM[0x124 + n * 4] has the dots that timer 0 counts in a line for each width:
 * whole ones, of 256, 320, 512, 640 and 368 pixels, in NTSC and then in PAL. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP1(v) (IO32(0x1814) = (v))
#define GPUSTAT() IO32(0x1814)

static const u32 modes[] =
{
  0x01u, 0x27u, 0x21u, 0x05u, 0x27u, /* NTSC: 240 lines, 480, interlaced only, tall only, 480 again */
  0x09u, 0x2Fu, 0x29u, 0x0Du         /* PAL */
};

/* The lines since timer 1 last said it was *start, which this moves on */
static u32 next_vblank(u32 *start)
{
  u32 now, lines;
  IO32(0x1070) = ~1u;
  while (!(IO32(0x1070) & 1u))
  {
  }
  now    = IO32(0x1110) & 0xFFFFu;
  lines  = (now - *start) & 0xFFFFu;
  *start = now;
  return lines;
}

void test_main(void)
{
  u32 n, i;

  IO32(0x1074) = 0;
  IO32(0x1114) = 0x0100u; /* hblanks, round and round */
  GP1(0x00000000u);
  GP1(0x05000000u);
  GP1(0x06000000u | (0xC60u << 12) | 0x260u);
  GP1(0x03000000u);

  for (n = 0; n < sizeof(modes) / sizeof(modes[0]); n++)
  {
    u32 start = 0, flags = 0, bit, last_bit;
    u32 seen[2] = {0, 0};

    GP1(0x07000000u | (((modes[n] & 8u) ? 0x123u : 0x100u) << 10) | ((modes[n] & 8u) ? 0x23u : 0x10u));
    GP1(0x08000000u | modes[n]);
    for (i = 0; i < 3u; i++)
      next_vblank(&start);
    last_bit = (GPUSTAT() >> 13) & 1u;

    for (i = 0; i < 6u; i++)
    {
      u32 lines = next_vblank(&start);
      u32 stat  = GPUSTAT();
      bit = (stat >> 13) & 1u;
      if (seen[last_bit] && seen[last_bit] != lines)
        flags |= 1u;
      seen[last_bit] = lines;
      if ((bit != last_bit) != ((modes[n] & 0x20u) != 0))
        flags |= 2u;
      if (stat >> 31)
        flags |= 4u;
      last_bit = bit;
    }
    RAM32(0x100u + n * 4u) = (seen[1] << 16) | seen[0];
    RAM32(0x200u + n * 4u) = flags;
  }

  IO32(0x1104) = 0x0100u; /* dots */
  for (n = 0; n < 10u; n++)
  {
    static const unsigned char widths[] = {0x00u, 0x01u, 0x02u, 0x03u, 0x40u};
    u32 line, dots;
    GP1(0x08000000u | widths[(n < 5u) ? n : (n - 5u)] | ((n < 5u) ? 0u : 8u));
    line = IO32(0x1110);
    while (IO32(0x1110) == line)
    {
    }
    dots = IO32(0x1100);
    line = IO32(0x1110);
    while (((IO32(0x1110) - line) & 0xFFFFu) < 64u)
    {
    }
    dots = (IO32(0x1100) - dots) & 0xFFFFu;
    RAM32(0x124u + n * 4u) = (dots + 32u) / 64u;
  }
  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

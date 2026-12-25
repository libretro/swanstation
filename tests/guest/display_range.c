/* GPU display range test, run in place of the BIOS.
 *
 * Shows one picture through display ranges that start and end inside the
 * screen, moving it every few frames, so it has a border on each side that
 * changes place while the screen stays the same size. RAM[0] is 0xC0FFEE
 * once every range has been shown; RAM[4] counts them. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP0(v) (IO32(0x1810) = (v))
#define GP1(v) (IO32(0x1814) = (v))
#define XY(x, y) ((((u32)(y) & 0xFFFFu) << 16) | ((u32)(x) & 0xFFFFu))

static const struct { u32 left, right, top, bottom; } ranges[] = {
  {0x260u, 0xC60u, 0x10u, 0x100u}, {0x360u, 0xB60u, 0x30u, 0xD0u}, {0x360u, 0xB60u, 0x10u, 0xB0u},
  {0x260u, 0x960u, 0x60u, 0x100u}, {0x560u, 0xC60u, 0x40u, 0xA0u}, {0x460u, 0xA60u, 0x20u, 0x70u},
};

static void wait_frames(u32 n)
{
  while (n--)
  {
    /* GPUSTAT bit 31 flips every field. */
    const u32 field = IO32(0x1814) & 0x80000000u;
    u32 i;
    for (i = 0; i < 400000u && (IO32(0x1814) & 0x80000000u) == field; i++)
    {
    }
  }
}

void test_main(void)
{
  u32 i, pass = 0, k;

  GP1(0x00000000u);                           /* reset */
  GP1(0x08000001u);                           /* 320x240, NTSC, 15-bit */
  GP0(0xE3000000u);
  GP0(0xE4000000u | (511u << 10) | 1023u);
  GP0(0xE5000000u);
  GP0(0xE6000000u);
  GP0(0x02FFFFFFu);                           /* nothing in it is black */
  GP0(XY(0, 0));
  GP0(XY(320, 240));
  for (i = 0; i < 20u; i++)
  {
    GP0(0x60000000u | 0x404040u | (i * 0x0A060Bu));
    GP0(XY(i * 16u, i * 12u));
    GP0(XY(40, 20));
  }
  GP1(0x03000000u);                           /* display on */

  for (;;)
  {
    for (k = 0; k < sizeof(ranges) / sizeof(ranges[0]); k++)
    {
      /* 24-bit colour every other time round */
      GP1(0x08000001u | ((pass & 1u) << 4));
      GP1(0x06000000u | (ranges[k].right << 12) | ranges[k].left);
      GP1(0x07000000u | (ranges[k].bottom << 10) | ranges[k].top);
      wait_frames(4);
      RAM32(4) = RAM32(4) + 1u;
    }
    pass++;
    RAM32(0) = 0xC0FFEEu;
  }
}

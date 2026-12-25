/* 24-bit display test, run in place of the BIOS.
 *
 * Shows the same 640x240 picture from different places in VRAM. The lines of
 * a 24-bit one are 960 halfwords long, so it runs over the right edge and
 * comes back in on the left from every place but the first. The mode is the
 * place; the picture must not depend on it. RAM[0] is 0xC0FFEE once it is on. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP0(v) (IO32(0x1810) = (v))
#define GP1(v) (IO32(0x1814) = (v))
#define XY(x, y) ((((u32)(y) & 0xFFFFu) << 16) | ((u32)(x) & 0xFFFFu))

static const struct { u32 x, y; } places[] = {{0, 0}, {512, 0}, {512, 272}, {1020, 0}, {300, 400}};

void test_main(void)
{
  const u32 x = places[param_mode].x, y = places[param_mode].y;
  u32 i, state = param_seed;

  GP1(0x00000000u);
  GP0(0xE6000000u);
  /* A write goes around the edges by itself. */
  GP0(0xA0000000u);
  GP0(XY(x, y));
  GP0(XY(960, 240));
  for (i = 0; i < 480u * 240u; i++)
  {
    state = state * 1664525u + 1013904223u;
    while (!(IO32(0x1814) & 0x10000000u))
    {
    }
    GP0(state);
  }
  GP1(0x05000000u | (y << 10) | x);
  /* It starts five pixels before what is shown of a line. */
  GP1(0x06000000u | ((588u + 2560u) << 12) | 588u);
  GP1(0x07000000u | (256u << 10) | 16u);
  GP1(0x08000013u); /* 640x240, NTSC, 24-bit */
  GP1(0x03000000u);
  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

/* Read back test for the hardware renderers, run in place of the BIOS.
 *
 * In 640x480 interlaced, fills and rectangles go to the right of the
 * picture, are read back through GPUREAD and written to the left of it. With
 * the two halves on screen, the picture says whether the words read were the
 * ones drawn. RAM[0] is 0xC0FFEE once it stays as it is.
 *
 * Mode 1 goes on to read a square back every frame and to write it one
 * brighter, so that it says how many frames there were.
 *
 * Mode 2 draws every line. The others leave out those of the field that is on
 * screen at the time, and which one that is depends on when they get there. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP0(v) (IO32(0x1810) = (v))
#define GP1(v) (IO32(0x1814) = (v))
#define XY(x, y) ((((u32)(y) & 0xFFFFu) << 16) | ((u32)(x) & 0xFFFFu))

static void wait_status(u32 bit)
{
  u32 i;
  for (i = 0; i < 1000000u && !(IO32(0x1814) & bit); i++)
  {
  }
}

void test_main(void)
{
  volatile u32* const words = (volatile u32*)0xA0020000u;
  u32 i, y;

  GP1(0x00000000u);
  GP1(0x08000027u); /* 640x480, NTSC, interlaced */
  GP1(0x05000000u);
  GP1(0x06000000u | ((608u + 2560u) << 12) | 608u);
  GP1(0x07000000u | (256u << 10) | 16u);
  GP1(0x03000000u);
  GP0(0xE1000000u | ((param_mode == 2u) ? 0x400u : 0u));
  GP0(0xE3000000u);
  GP0(0xE4000000u | (511u << 10) | 1023u);
  GP0(0xE5000000u);
  GP0(0xE6000000u);
  GP0(0x02000000u);
  GP0(XY(0, 0));
  GP0(XY(640, 480));
  /* The colours are ones that five bits a channel hold. */
  for (i = 0; i < 16u; i++)
  {
    wait_status(0x04000000u);
    GP0(0x02000000u | ((i * 0x080810u) + 0x404000u));
    GP0(XY(320u + (i & 3u) * 64u, 32u + (i >> 2) * 64u));
    GP0(XY(48u, 40u));
    GP0(0x60000000u | ((i * 0x100808u) + 0x004040u));
    GP0(XY(332u + (i & 3u) * 64u, 48u + (i >> 2) * 64u));
    GP0(XY(29u, 33u));
  }
  for (y = 32u; y < 288u; y += 64u)
  {
    wait_status(0x04000000u);
    GP0(0xC0000000u);
    GP0(XY(320, y));
    GP0(XY(256, 64));
    wait_status(0x08000000u);
    for (i = 0; i < 256u * 32u; i++)
      words[i] = IO32(0x1810);
    wait_status(0x04000000u);
    GP0(0xA0000000u);
    GP0(XY(32, y));
    GP0(XY(256, 64));
    for (i = 0; i < 256u * 32u; i++)
      GP0(words[i]);
  }
  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
    if (param_mode != 1u)
      continue;
    IO32(0x1070) = 0;
    while (!(IO32(0x1070) & 1u))
    {
    }
    wait_status(0x04000000u);
    GP0(0xC0000000u);
    GP0(XY(400, 400));
    GP0(XY(32, 32));
    wait_status(0x08000000u);
    for (i = 0; i < 32u * 16u; i++)
      words[i] = IO32(0x1810);
    wait_status(0x04000000u);
    GP0(0xA0000000u);
    GP0(XY(400, 400));
    GP0(XY(32, 32));
    for (i = 0; i < 32u * 16u; i++)
      GP0(words[i] + 0x00010001u);
  }
}

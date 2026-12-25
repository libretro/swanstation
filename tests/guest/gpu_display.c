/* GPU display test, run in place of the BIOS.
 *
 * Turns the display on and then draws without end, so a hardware renderer
 * has a frame to present every frame and each kind of GPU work to do:
 * a fill, an image written to VRAM, a VRAM to VRAM copy, flat, shaded and
 * textured polygons with and without semi-transparency and dithering,
 * rectangles, lines, and a read back through GPUREAD. RAM[0] is 0xC0FFEE
 * once the first pass is done; RAM[4] counts passes. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP0(v) (IO32(0x1810) = (v))
#define GP1(v) (IO32(0x1814) = (v))
#define XY(x, y) ((((u32)(y) & 0xFFFFu) << 16) | ((u32)(x) & 0xFFFFu))

static u32 rng_state;
static u32 rng(void)
{
  rng_state = rng_state * 1103515245u + 12345u;
  return rng_state >> 8;
}

static void wait_gpu_idle(void)
{
  u32 i;
  /* GPUSTAT bit 26: ready for a command. */
  for (i = 0; i < 1000000u && !(IO32(0x1814) & 0x04000000u); i++)
  {
  }
}

void test_main(void)
{
  u32 i, pass = 0, sum;

  rng_state = param_seed;

  GP1(0x00000000u);                           /* reset */
  GP1(0x08000001u);                           /* 320x240, NTSC, 15-bit */
  GP1(0x05000000u);                           /* display area starts at 0,0 */
  GP1(0x06000000u | (0xC60u << 12) | 0x260u); /* horizontal range */
  GP1(0x07000000u | (0x100u << 10) | 0x10u);  /* vertical range */
  GP1(0x03000000u);                           /* display on */

  GP0(0xE3000000u);                           /* drawing area top-left 0,0 */
  GP0(0xE4000000u | (239u << 10) | 319u);
  GP0(0xE5000000u);                           /* no offset */
  GP0(0xE6000000u);                           /* no mask */

  /* A 64x64 texture at 640,0, 15-bit. */
  GP0(0xA0000000u);
  GP0(XY(640, 0));
  GP0(XY(64, 64));
  for (i = 0; i < 64u * 64u / 2u; i++)
    GP0((rng() & 0x7FFF7FFFu) | 0x80000000u);
  wait_gpu_idle();

  for (;;)
  {
    const u32 dither = (pass & 1u) << 9;
    const u32 semi_mode = (pass & 3u) << 5;

    /* texture page at 640,0, 15-bit; drawing to the display area allowed */
    GP0(0xE1000400u | dither | semi_mode | (2u << 7) | 10u);

    GP0(0x02000000u | (rng() & 0x3F3F3Fu));   /* fill */
    GP0(XY(0, 0));
    GP0(XY(320, 240));

    GP0(0x20000000u | (rng() & 0xFFFFFFu));   /* flat triangle */
    GP0(XY(10, 10));
    GP0(XY(150, 20));
    GP0(XY(40, 110));

    GP0(0x32000000u | (rng() & 0xFFFFFFu));   /* shaded triangle, semi-transparent */
    GP0(XY(160, 10));
    GP0(rng() & 0xFFFFFFu);
    GP0(XY(310, 30));
    GP0(rng() & 0xFFFFFFu);
    GP0(XY(200, 120));

    GP0(0x2C808080u);                         /* textured quad */
    GP0(XY(20, 130));
    GP0(0x00000000u);
    GP0(XY(120, 130));
    GP0(0x000A003Fu | ((semi_mode | (2u << 7)) << 16));
    GP0(XY(20, 230));
    GP0(0x00003F00u);
    GP0(XY(120, 230));
    GP0(0x00003F3Fu);

    GP0(0x3E000000u | (rng() & 0xFFFFFFu));   /* shaded textured quad, semi-transparent */
    GP0(XY(140, 130));
    GP0(0x00000000u);
    GP0(rng() & 0xFFFFFFu);
    GP0(XY(240, 140));
    GP0(0x000A003Fu | ((semi_mode | (2u << 7)) << 16));
    GP0(rng() & 0xFFFFFFu);
    GP0(XY(150, 220));
    GP0(0x00003F00u);
    GP0(rng() & 0xFFFFFFu);
    GP0(XY(250, 230));
    GP0(0x00003F3Fu);

    GP0(0x60000000u | (rng() & 0xFFFFFFu));   /* rectangle */
    GP0(XY(260, 150));
    GP0(XY(40, 30));

    GP0(0x66808080u);                         /* textured rectangle, semi-transparent */
    GP0(XY(260, 190));
    GP0(0x00000000u);
    GP0(XY(48, 40));

    GP0(0x50000000u | (rng() & 0xFFFFFFu));   /* shaded line */
    GP0(XY(0, 239));
    GP0(rng() & 0xFFFFFFu);
    GP0(XY(319, 0));
    wait_gpu_idle();

    GP0(0x80000000u);                         /* VRAM to VRAM copy */
    GP0(XY(10, 10));
    GP0(XY(700, 300));
    GP0(XY(64, 48));
    wait_gpu_idle();

    GP0(0xC0000000u);                         /* read back */
    GP0(XY(0, 0));
    GP0(XY(64, 16));
    sum = 0;
    for (i = 0; i < 64u * 16u / 2u; i++)
      sum = sum * 31u + IO32(0x1810);
    RAM32(8) = sum;

    RAM32(4) = ++pass;
    RAM32(0) = 0xC0FFEEu;

    /* Wait out the rest of the frame: GPUSTAT bit 31 flips every field. */
    {
      const u32 field = IO32(0x1814) & 0x80000000u;
      for (i = 0; i < 400000u && (IO32(0x1814) & 0x80000000u) == field; i++)
      {
      }
    }
  }
}

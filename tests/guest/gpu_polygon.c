/* GPU polygon and rectangle test, run in place of the BIOS.
 *
 * Each case draws a run of random triangles, quads and rectangles over a
 * 256x256 area, copies parts of it over other parts, and then reads the
 * area back through GPUREAD: flat and
 * shaded, untextured and textured from a 4-bit, 8-bit or 15-bit page with
 * and without modulation, opaque and in each semi-transparency mode, with
 * and without dithering, a texture window, the mask bit set and tested,
 * and a drawing area that clips. Vertices fall outside the area as well
 * as inside it. For case n, RAM[0x100 + n * 4] holds a checksum of the
 * area. RAM[0] is 0xC0FFEE when all cases ran. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP0(v) (IO32(0x1810) = (v))
#define GP1(v) (IO32(0x1814) = (v))
#define XY(x, y) ((((u32)(y) & 0xFFFFu) << 16) | ((u32)(x) & 0xFFFFu))

#define NUM_CASES      24u
#define NUM_PRIMITIVES 48u
#define NUM_COPIES     12u

/* the texture page at 640,0 and the palette at 0,480 */
#define TPAGE_X 10u
#define CLUT    ((480u << 6) | 0u)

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

/* A position from 64 outside the area to 64 past it. */
static u32 position(void)
{
  const u32 r = rng();
  const u32 x = (r % 384u) - 64u;
  const u32 y = ((r >> 12) % 384u) - 64u;
  return XY(x, y);
}

static void polygon(u32 tpage)
{
  const u32 r = rng();
  const u32 raw = r & 1u, semi = (r >> 1) & 1u, textured = (r >> 2) & 1u;
  const u32 quad = (r >> 3) & 1u, shaded = (r >> 4) & 1u;
  const u32 count = quad ? 4u : 3u;
  u32 i;

  GP0(((0x20u | (shaded << 4) | (quad << 3) | (textured << 2) | (semi << 1) | raw) << 24) | (rng() & 0xFFFFFFu));
  for (i = 0; i < count; i++)
  {
    if (i > 0 && shaded)
      GP0(rng() & 0xFFFFFFu);
    GP0(position());
    if (textured)
      GP0((rng() & 0xFFFFu) | (i == 0 ? CLUT << 16 : (i == 1 ? tpage << 16 : 0u)));
  }
  wait_gpu_idle();
}

static void rectangle(void)
{
  const u32 r = rng();
  const u32 raw = r & 1u, semi = (r >> 1) & 1u, textured = (r >> 2) & 1u;
  const u32 size = (r >> 3) & 3u;

  GP0(((0x60u | (size << 3) | (textured << 2) | (semi << 1) | raw) << 24) | (rng() & 0xFFFFFFu));
  GP0(position());
  if (textured)
    GP0((rng() & 0xFFFFu) | (CLUT << 16));
  if (size == 0)
    GP0(XY(1u + (rng() % 96u), 1u + ((rng() >> 8) % 96u)));
  wait_gpu_idle();
}

void test_main(void)
{
  u32 c, i, sum;

  GP1(0x00000000u); /* reset */
  GP0(0xE1000400u); /* draw to the display area allowed */
  GP0(0xE3000000u);
  GP0(0xE4000000u | (511u << 10) | 1023u);
  GP0(0xE5000000u);
  GP0(0xE6000000u);

  /* The texture page, 256x256, and a palette of 256 entries. */
  rng_state = param_seed ^ 0x5EEDu;
  GP0(0xA0000000u);
  GP0(XY(640, 0));
  GP0(XY(256, 256));
  for (i = 0; i < 256u * 256u / 2u; i++)
    GP0(rng() | (rng() << 16));
  wait_gpu_idle();
  GP0(0xA0000000u);
  GP0(XY(0, 480));
  GP0(XY(256, 1));
  for (i = 0; i < 128u; i++)
    GP0(rng() | (rng() << 16));
  wait_gpu_idle();

  for (c = 0; c < NUM_CASES; c++)
  {
    const u32 texture_mode = c % 3u;        /* 4-bit, 8-bit, 15-bit */
    const u32 semi_mode = (c / 3u) % 4u;
    const u32 dither = (c >> 1) & 1u;
    const u32 tpage = TPAGE_X | (semi_mode << 5) | (texture_mode << 7);

    rng_state = param_seed + c;

    GP0(0xE3000000u); /* the whole of VRAM for the fill and the background */
    GP0(0xE4000000u | (511u << 10) | 1023u);
    GP0(0xE6000000u);
    GP0(0xE2000000u);
    GP0(0x02000000u | (rng() & 0xFFFFFFu));
    GP0(XY(0, 0));
    GP0(XY(256, 256));
    wait_gpu_idle();

    GP0(0xE1000400u | (dither << 9) | tpage);
    /* every fourth case: a texture window */
    if ((c & 3u) == 3u)
      GP0(0xE2000000u | (rng() & 0xFFFFFu));
    /* cases 8 and up: set the mask bit, then also test it */
    if (c >= 8u)
      GP0(0xE6000000u | ((c >= 16u) ? 3u : 1u));
    /* every third case: a drawing area inside the one read back */
    if ((c % 3u) == 2u)
    {
      GP0(0xE3000000u | (24u << 10) | 16u);
      GP0(0xE4000000u | (231u << 10) | 239u);
    }
    else
    {
      GP0(0xE3000000u);
      GP0(0xE4000000u | (255u << 10) | 255u);
    }

    for (i = 0; i < NUM_PRIMITIVES; i++)
    {
      if ((rng() & 3u) == 0)
        rectangle();
      else
        polygon(tpage);
    }

    /* VRAM to VRAM copies inside the area, most of them overlapping
     * their source to either side, above and below. */
    for (i = 0; i < NUM_COPIES; i++)
    {
      const u32 r = rng();
      const u32 w = 1u + (r % 64u), h = 1u + ((r >> 8) % 64u);
      const u32 sx = rng() % 192u, sy = (rng() >> 4) % 192u;
      const u32 dx = (i & 1u) ? (sx + (rng() % 48u)) % 192u : rng() % 192u;
      const u32 dy = (i & 2u) ? (sy + (rng() % 48u)) % 192u : (rng() >> 4) % 192u;

      GP0(0x80000000u);
      GP0(XY(sx, sy));
      GP0(XY(dx, dy));
      GP0(XY(w, h));
      wait_gpu_idle();
    }

    /* Read the 256x256 area back: 2 pixels per word. */
    GP0(0xC0000000u);
    GP0(0x00000000u);
    GP0((256u << 16) | 256u);
    sum = 0;
    for (i = 0; i < 256u * 256u / 2u; i++)
      sum = sum * 31u + IO32(0x1810);
    RAM32(0x100 + c * 4) = sum;
  }

  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

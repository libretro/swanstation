/* VRAM write test, run in place of the BIOS.
 *
 * Writes images over pixels of which some have the mask bit, with the mask
 * check and the forced mask bit on and off, inside VRAM and around its
 * edges, and reads each area back. A protected pixel stays, and the word it
 * was sent for is spent on it: what follows must not move. RAM[0] is
 * 0xC0FFEE at the end, RAM[4] the number of wrong pixels and RAM[8] the first
 * case with one, plus one. */
typedef unsigned int u32;
typedef unsigned short u16;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP0(v) (IO32(0x1810) = (v))
#define GP1(v) (IO32(0x1814) = (v))
#define XY(x, y) ((((u32)(y) & 0xFFFFu) << 16) | ((u32)(x) & 0xFFFFu))

static const struct { u32 x, y, w, h; } areas[] = {
  {64, 32, 24, 10}, {101, 40, 7, 5}, {1010, 60, 40, 6}, {200, 506, 16, 12}, {1019, 509, 13, 7}, {0, 100, 1, 9},
};

static u32 rng_state;
static u32 rng(void)
{
  rng_state = rng_state * 1103515245u + 12345u;
  return rng_state >> 8;
}

/* Bit 31 says there is something in GPUREAD, bit 28 that words are taken. */
static void wait_status(u32 bit)
{
  u32 i;
  for (i = 0; i < 100000u && !(IO32(0x1814) & bit); i++)
  {
  }
}

static void send(u32 x, u32 y, u32 w, u32 h, const u16* pixels)
{
  const u32 words = (w * h + 1u) / 2u;
  u32 i;
  wait_status(0x04000000u);
  GP0(0xA0000000u);
  GP0(XY(x, y));
  GP0(XY(w, h));
  for (i = 0; i < words; i++)
    GP0((u32)pixels[i * 2u] | ((u32)pixels[i * 2u + 1u] << 16));
}

static void receive(u32 x, u32 y, u32 w, u32 h, u16* pixels)
{
  const u32 words = (w * h + 1u) / 2u;
  u32 i;
  wait_status(0x04000000u);
  GP0(0xC0000000u);
  GP0(XY(x, y));
  GP0(XY(w, h));
  wait_status(0x08000000u);
  for (i = 0; i < words; i++)
  {
    const u32 v = IO32(0x1810);
    pixels[i * 2u] = (u16)v;
    pixels[i * 2u + 1u] = (u16)(v >> 16);
  }
}

void test_main(void)
{
  u16* const old = (u16*)0x80020000u;
  u16* const image = (u16*)0x80030000u;
  u16* const got = (u16*)0x80040000u;
  u32 area, mask, i, wrong = 0, first = 0;

  rng_state = param_seed;
  GP1(0x00000000u);
  GP0(0xE1000000u);
  for (area = 0; area < sizeof(areas) / sizeof(areas[0]); area++)
  {
    const u32 count = areas[area].w * areas[area].h;
    for (mask = 0; mask < 4u; mask++)
    {
      for (i = 0; i < count + 1u; i++)
      {
        old[i] = (u16)rng();
        image[i] = (u16)rng();
      }
      GP0(0xE6000000u);
      send(areas[area].x, areas[area].y, areas[area].w, areas[area].h, old);
      wait_status(0x04000000u);
      GP0(0xE6000000u | mask); /* bit 0: set it, bit 1: check it */
      send(areas[area].x, areas[area].y, areas[area].w, areas[area].h, image);
      wait_status(0x04000000u);
      GP0(0xE6000000u);
      receive(areas[area].x, areas[area].y, areas[area].w, areas[area].h, got);
      for (i = 0; i < count; i++)
      {
        const u16 want = ((mask & 2u) && (old[i] & 0x8000u)) ? old[i] : (u16)(image[i] | ((mask & 1u) << 15));
        if (got[i] != want)
        {
          if (!wrong)
            first = area * 4u + mask + 1u;
          wrong++;
        }
      }
    }
  }
  RAM32(4) = wrong;
  RAM32(8) = first;
  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

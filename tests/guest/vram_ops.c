/* VRAM operation test, run in place of the BIOS.
 *
 * Fills, copies and image writes of random sizes at random places, many of
 * them over the edges of VRAM, with the mask bit set and checked or not.
 * Every other image is cut short by a reset of the command buffer. All
 * of VRAM is read back after each and its checksum goes to RAM[4 + 4 * n],
 * so every renderer has to end up with the same words. The areas of a copy
 * do not overlap. RAM[0] is 0xC0FFEE at the end.
 *
 * Mode 1 draws more small rectangles with the mask bit checked than a depth
 * buffer that stands for it has steps, over an image with masked pixels, and
 * mode 2 over one without. RAM[4] is the checksum after them.
 *
 * Mode 3 is the random operations again, all in one small area, so each finds
 * the mask bits that others left.
 *
 * Mode 4 draws textured rectangles with their texture running either way in
 * either direction, from every depth, many over the edges of the page and of
 * the drawing area. RAM[4 + 4 * n] is the checksum after 64 of them.
 *
 * Mode 5 draws dithered triangles of one colour each, of any slope, whose
 * edges go through the middle of many pixels: those on the left and at the
 * top are in, and the others are not. RAM[4 + 4 * n] is the checksum after
 * 32 of them.
 *
 * Mode 6 draws lines of any slope, many over the edges of the drawing area,
 * of one colour or shaded, dithered or not, on their own and in lines of many
 * points. RAM[4 + 4 * n] is the checksum after 32 of them.
 *
 * Mode 7 draws shaded triangles and quads, dithered or not, whose colours the
 * console steps through in 1/4096ths. None is so thin, or so far from the
 * corner of VRAM, that a GPU's own precision counts. RAM[4 + 4 * n] is the
 * checksum after 32 of them.
 *
 * Mode 8 draws the same ones textured, from every depth, raw or shaded, with
 * the texture running any way.
 *
 * Mode 9 blends. Tiles of one colour get another averaged over them, and then
 * textured quads, some of whose texels are opaque, add, subtract or add a
 * quarter on top of each other. The corners of some are out of order, so that
 * their two triangles are on top of each other as well.
 *
 * Mode 10 draws triangles with edges of 45 degrees. A pixel's first texel is
 * within one at any resolution if the pixel is, but not all of its texels.
 *
 * Mode 11 is of what is on top of itself: quads whose two triangles are, and
 * lines of many points that cross themselves, with the mask bit set and
 * checked, copies onto a part of where they are from, some of them in the
 * page that is drawn from next at another depth, and quads with two corners
 * that are both the leftmost. Some have the bit that says raw and no texture.
 * RAM[4 + 4 * n] is the checksum after 16 of them.
 *
 * Mode 12 writes over the palette that is in use, by upload, copy, fill and
 * drawing, and draws on. The console has loaded it, and goes on with what it
 * has until a primitive has another, or the cache is cleared; the first 16
 * colours are on their own, and one of 256 loads no more than those again if
 * another of 16 was there in between. Primitives without a palette, from
 * another page, leave it as it is. RAM[4 + 4 * n] is the checksum after 32
 * times. (The hardware renderers have no place for it once such a one is from
 * the page that it is in, nor for the rest of 256 colours beside another 16.)
 * Mode 14 is the same for these: it clears the cache before it goes back to
 * one of 256 after another of 16.
 *
 * Mode 13 draws over the texture that is read, 0 to 40 halfwords to the right
 * of it. Later consoles hold up to 32 pixels back, or 16 where VRAM is read
 * for each, and read ahead, so what a primitive finds of itself depends on how
 * far it goes. RAM[4 + 4 * n] is the checksum after 8 of them. (The hardware
 * renderers read VRAM as it was before.) */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define NUM_OPS 24u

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

static void wait_status(u32 bit)
{
  u32 i;
  for (i = 0; i < 1000000u && !(IO32(0x1814) & bit); i++)
  {
  }
}

/* Whether two spans that go around at size have a point in common. */
static int meet(u32 a, u32 b, u32 length, u32 size)
{
  return ((a - b) & (size - 1u)) < length || ((b - a) & (size - 1u)) < length;
}

static u32 checksum(void)
{
  volatile u32* const gpuread = &IO32(0x1810);
  u32 i, sum = 0;
  wait_status(0x04000000u);
  GP0(0xC0000000u);
  GP0(XY(0, 0));
  GP0(XY(0, 512)); /* a console's answer to a read of 0 lines is not always the same */
  wait_status(0x08000000u);
  for (i = 0; i < 1024u * 512u / 2u; i++)
    sum = (sum << 5) + sum + *gpuread;
  return sum;
}

static void many_rectangles(u32 mask)
{
  u32 i;

  GP0(0xE6000000u);
  GP0(0xA0000000u);
  GP0(XY(64, 64));
  GP0(XY(64, 64));
  for (i = 0; i < 64u * 64u / 2u; i++)
    GP0(((rng() << 16) ^ rng()) & mask);
  GP0(0xE6000002u);
  GP0(0xE1000020u); /* B + F */
  for (i = 0; i < 70000u; i++)
  {
    const u32 r = rng();
    /* two of them fill half of the 16 words that the console has room for */
    if (!(i & 1u))
      wait_status(0x04000000u);
    /* Once or twice and a sum is at its limit, so that its rounding does not show. */
    GP0(((r & 0x10000u) ? 0x68000000u : 0x6A000000u) | 0x808080u | ((r & 0x20000u) ? 0x780000u : 0u) |
        ((r & 0x40000u) ? 0x7800u : 0u) | ((r & 0x80000u) ? 0x78u : 0u));
    GP0(XY(64u + (r & 63u), 64u + ((r >> 6) & 63u)));
  }
  RAM32(4) = checksum();
}

static void flipped_rectangles(void)
{
  u32 op, i;

  /* a page of noise, whose texels are never 0, and a palette in it */
  GP0(0xA0000000u);
  GP0(XY(512, 0));
  GP0(XY(256, 256));
  for (i = 0; i < 256u * 256u / 2u; i++)
    GP0((((rng() << 16) ^ rng()) & 0x7FFF7FFFu) | 0x00010001u);
  GP0(0xE3000000u | (20u << 10) | 30u);
  GP0(0xE4000000u | (400u << 10) | 480u);
  for (op = 0; op < 8u; op++)
  {
    for (i = 0; i < 64u; i++)
    {
      static const u32 commands[4] = {0x65000000u, 0x6D000000u, 0x75000000u, 0x7D000000u};
      const u32 depth = rng() % 3u;
      const u32 size = rng() & 3u;
      wait_status(0x04000000u);
      GP0(0xE1000400u | ((rng() & 3u) << 12) | (depth << 7) | 8u);
      GP0(commands[size]);
      GP0(XY(rng() % 500u, rng() % 420u));
      /* the CLUT is a row of the page */
      GP0((((rng() & 255u) << 6 | (512u / 16u)) << 16) | (rng() & 0xFFFFu));
      if (size == 0)
        GP0(XY(1u + rng() % 300u, 1u + rng() % 280u));
    }
    RAM32(4u + op * 4u) = checksum();
  }
}

static void dithered_triangles(void)
{
  u32 op, i, k;

  GP0(0xE1000600u);
  for (op = 0; op < NUM_OPS; op++)
  {
    /* Smaller ones have more of their pixels on an edge. */
    const u32 mask = (op & 1u) ? 255u : 31u;
    for (i = 0; i < 32u; i++)
    {
      const u32 colour = rng() & 0xFFFFFFu;
      const u32 x = rng() % 700u, y = rng() & 255u;
      wait_status(0x04000000u);
      GP0(0x30000000u | colour);
      for (k = 0; k < 3u; k++)
      {
        if (k)
          GP0(colour);
        GP0(XY(x + (rng() & mask), y + (rng() & mask)));
      }
    }
    RAM32(4u + op * 4u) = checksum();
  }
}

static void shaded_polygons(u32 textured)
{
  u32 op, i, k;

  if (textured)
  {
    /* a page of noise, whose texels are never 0, and a palette in it */
    GP0(0xA0000000u);
    GP0(XY(512, 0));
    GP0(XY(256, 256));
    for (i = 0; i < 256u * 256u / 2u; i++)
      GP0((((rng() << 16) ^ rng()) & 0x7FFF7FFFu) | 0x00010001u);
  }

  for (op = 0; op < NUM_OPS; op++)
  {
    for (i = 0; i < 32u; i++)
    {
      const u32 quad = rng() & 1u;
      const u32 start = rng() & 1u; /* which corner is the first */
      const u32 x = rng() & 127u, y = rng() & 127u;
      wait_status(0x04000000u);
      GP0(0xE1000400u | ((rng() & 1u) << 9));
      GP0(0x30000000u | (quad << 27) | (textured ? 0x04000000u | ((rng() & 1u) << 24) : 0u) | (rng() & 0xFFFFFFu));
      for (k = 0; k < 3u + quad; k++)
      {
        const u32 corner = (k == 3u) ? 3u : (start ? 2u - k : k);
        if (k)
          GP0(rng() & 0xFFFFFFu);
        GP0(XY(x + ((corner & 1u) ? 120u : 0u) + (rng() & 63u), y + ((corner & 2u) ? 120u : 0u) + (rng() & 63u)));
        if (textured)
        {
          /* the first has the palette, a row of the page, and the second the page and its depth */
          u32 high = 0;
          if (k == 0)
            high = ((rng() & 255u) << 6) | (512u / 16u);
          else if (k == 1)
            high = ((rng() % 3u) << 7) | 8u;
          GP0((high << 16) | (rng() & 0xFFFFu));
        }
      }
    }
    RAM32(4u + op * 4u) = checksum();
  }
}

static void blends(void)
{
  u32 op, i, k;

  /* a page of noise, whose texels are never 0, and a palette in it */
  GP0(0xA0000000u);
  GP0(XY(512, 0));
  GP0(XY(256, 256));
  for (i = 0; i < 256u * 256u / 2u; i++)
    GP0(((rng() << 16) ^ rng()) | 0x00010001u);

  for (op = 0; op < NUM_OPS; op++)
  {
    for (i = 0; i < 64u; i++)
    {
      const u32 at = XY((i & 15u) * 16u, 256u + (i >> 4) * 16u);
      wait_status(0x04000000u);
      GP0(0xE1000400u);
      GP0(0x78000000u | (rng() & 0xFFFFFFu)); /* 16x16 */
      GP0(at);
      GP0(0x7A000000u | (rng() & 0xFFFFFFu) | 0x080808u); /* never black: 0 has nothing to round by */
      GP0(at);
    }
    for (i = 0; i < 32u; i++)
    {
      const u32 mode = 1u + rng() % 3u;
      const u32 x = rng() & 127u, y = rng() & 127u, swap = rng() & 1u;
      wait_status(0x04000000u);
      GP0(0x2F000000u); /* a raw textured quad that blends */
      for (k = 0; k < 4u; k++)
      {
        const u32 corner = (swap && k >= 2u) ? 5u - k : k;
        u32 high = 0;
        GP0(XY(x + ((corner & 1u) ? 60u : 0u) + (rng() & 31u), y + ((corner & 2u) ? 60u : 0u) + (rng() & 31u)));
        if (k == 0)
          high = ((rng() & 255u) << 6) | (512u / 16u);
        else if (k == 1)
          high = ((rng() % 3u) << 7) | (mode << 5) | 8u;
        /* a texel a pixel or so, for a GPU's precision not to count */
        GP0((high << 16) | (((corner & 1u) * 64u + ((corner & 2u) << 13)) + (rng() & 0x0F0Fu)));
      }
    }
    RAM32(4u + op * 4u) = checksum();
  }
}

static void half_squares(void)
{
  u32 op, i, k;
  for (op = 0; op < NUM_OPS; op++)
  {
    for (i = 0; i < 32u; i++)
    {
      const u32 size = 8u + (rng() & 127u);
      const u32 x = rng() & 511u, y = rng() & 255u;
      const u32 out = rng() & 3u; /* the corner of the square that is left out */
      wait_status(0x04000000u);
      GP0(0x20000000u | (rng() & 0xFFFFFFu));
      for (k = 0; k < 4u; k++)
        if (k != out)
          GP0(XY(x + ((k & 1u) ? size : 0u), y + ((k & 2u) ? size : 0u)));
    }
    RAM32(4u + op * 4u) = checksum();
  }
}

static void on_top_of_itself(void)
{
  u32 op, i, k;

  /* a page of noise, whose texels are never 0, and a palette in it */
  GP0(0xA0000000u);
  GP0(XY(512, 0));
  GP0(XY(256, 256));
  for (i = 0; i < 256u * 256u / 2u; i++)
    GP0(((rng() << 16) ^ rng()) | 0x00010001u);

  for (op = 0; op < NUM_OPS; op++)
  {
    for (i = 0; i < 16u; i++)
    {
      const u32 kind = rng() & 3u;
      const u32 x = rng() & 127u, y = rng() & 127u;
      wait_status(0x04000000u);
      GP0(0xE1000600u);
      GP0(0xE6000000u | (rng() & 3u));
      if (kind == 0)
      {
        /* a quad, its corners in any of three orders: as they should be, folded, and from right to left */
        static const u32 orders[4] = {0x3210u, 0x2310u, 0x2301u, 0x2301u};
        const u32 order = orders[rng() & 3u];
        const u32 textured = rng() & 1u;
        const u32 depth = rng() % 3u;
        const u32 right = 40u + (rng() & 63u), down = 40u + (rng() & 63u);
        const u32 aside = rng() & 15u;
        GP0(0x38000000u | (textured << 26) | ((rng() & 1u) << 24) | (rng() & 0xFFFFFFu));
        for (k = 0; k < 4u; k++)
        {
          const u32 corner = (order >> (k * 4u)) & 3u;
          if (k)
            GP0(rng() & 0xFFFFFFu);
          GP0(XY(x + ((corner & 1u) ? right + ((corner & 2u) ? aside : 0u) : 0u), y + ((corner & 2u) ? down : 0u)));
          if (textured)
          {
            u32 high = 0;
            if (k == 0)
              high = ((192u + (rng() & 63u)) << 6) | (512u / 16u);
            else if (k == 1)
              high = (depth << 7) | 8u;
            GP0((high << 16) | (((corner & 1u) * 64u + ((corner & 2u) << 13)) + (rng() & 0x0F0Fu)));
          }
        }
      }
      else if (kind == 1)
      {
        GP0(0x48000000u | (rng() & 0xFFFFFFu));
        for (k = 0; k < 5u; k++)
        {
          u32 n;
          for (n = 0; n < 200u; n++)
            (void)IO32(0x1814);
          GP0(XY(x + (rng() & 63u), y + (rng() & 63u)));
        }
        GP0(0x55555555u);
      }
      else
      {
        /* In the page only what is above the palettes is copied. */
        const u32 from = (rng() & 1u) ? 512u : 0u;
        const u32 w = 20u + (rng() & 63u), h = 20u + (rng() & 31u);
        GP0(0x80000000u);
        GP0(XY(from + 20u + x, y >> 1));
        GP0(XY(from + 20u + x + (rng() & 31u) - 16u, (y >> 1) + (rng() & 31u)));
        GP0(XY(w, h));
        if (kind == 3)
        {
          /* one of 4 bits a texel, and one of 16 from further right in the same page */
          GP0(0xE1000408u);
          GP0(0x65808080u);
          GP0(XY(300u + x, y));
          GP0((((192u + (rng() & 63u)) << 6 | (512u / 16u)) << 16) | (rng() & 0x7F3Fu));
          GP0(XY(16u, 16u));
          GP0(0xE1000508u);
          GP0(0x65808080u);
          GP0(XY(300u + x, 200u + y));
          GP0(XY(20u + x, y >> 1));
          GP0(XY(60u, 40u));
        }
      }
    }
    wait_status(0x04000000u);
    GP0(0xE6000000u);
    RAM32(4u + op * 4u) = checksum();
  }
}

static void held_palettes(u32 no_return)
{
  u32 op, i, k;
  u32 whole = 4, other = 0; /* which was loaded with 256 colours, 4 for none, and if another of 16 was since */

  /* a page of noise with four palettes in it, whose texels are never 0, and a piece of one below the picture */
  GP0(0xA0000000u);
  GP0(XY(512, 0));
  GP0(XY(256, 256));
  for (i = 0; i < 256u * 256u / 2u; i++)
    GP0((((rng() << 16) ^ rng()) & 0x7FFF7FFFu) | 0x00010001u);
  GP0(0xA0000000u);
  GP0(XY(0, 256));
  GP0(XY(32, 16));
  for (i = 0; i < 32u * 16u / 2u; i++)
    GP0((((rng() << 16) ^ rng()) & 0x7FFF7FFFu) | 0x00010001u);

  for (op = 0; op < NUM_OPS; op++)
  {
    for (i = 0; i < 32u; i++)
    {
      const u32 kind = rng() & 7u;
      const u32 at = rng() & 3u; /* which of the palettes */
      const u32 x = 512u + (at & 1u) * 16u, y = 250u + (at & 2u);
      const u32 to = XY((i & 7u) * 40u, (i >> 3) * 40u);
      wait_status(0x04000000u);
      if (kind == 0)
      {
        GP0(0xA0000000u);
        GP0(XY(x, y));
        GP0(XY(16, 1));
        for (k = 0; k < 8u; k++)
          GP0((((rng() << 16) ^ rng()) & 0x7FFF7FFFu) | 0x00010001u);
      }
      else if (kind == 1)
      {
        GP0(0x80000000u);
        GP0(XY(520u + (rng() & 127u), rng() & 127u));
        GP0(XY(x, y));
        GP0(XY(16, 1));
      }
      else if (kind == 2)
      {
        GP0(0x02000000u | (rng() & 0xFFFFFFu) | 0x080808u);
        GP0(XY(x, y));
        GP0(XY(16, 1));
      }
      else if (kind == 3)
      {
        GP0(0x60000000u | (rng() & 0xFFFFFFu) | 0x080808u);
        GP0(XY(x + (rng() & 7u), y));
        GP0(XY(5, 1));
      }
      else if (kind == 4)
      {
        GP0(0x01000000u);
        whole = 4;
      }
      wait_status(0x04000000u);
      /* 4 bits a texel mostly, else 8, or none */
      k = rng() & 7u;
      if (no_return && k == 0 && whole == at && other)
        GP0(0x01000000u);
      if (k == 0)
      {
        whole = at;
        other = 0;
      }
      else if (k != 1 && whole != at)
        other = 1;
      GP0((k == 1) ? 0xE1000510u : (0xE1000408u | ((k == 0) ? 0x80u : 0u)));
      GP0(0x65808080u);
      GP0(to);
      GP0(((((250u + (at & 2u)) << 6) | ((512u + (at & 1u) * 16u) / 16u)) << 16) |
          ((k == 1) ? 0u : (rng() & 0x7F3Fu)));
      GP0((k == 1) ? XY(32, 16) : XY(36, 36));
    }
    RAM32(4u + op * 4u) = checksum();
  }
}

static void lines(void)
{
  u32 op, i, k;

  GP0(0xE3000000u | (9u << 10) | 17u);
  GP0(0xE4000000u | (301u << 10) | 800u);
  for (op = 0; op < NUM_OPS; op++)
  {
    /* The last are of so many points that they do not fit in anything. */
    const u32 points = (op & 1u) ? ((op == NUM_OPS - 1u) ? 200u : 2u + (rng() & 7u)) : 2u;
    for (i = 0; i < 32u; i++)
    {
      const u32 shaded = rng() & 1u;
      const u32 mask = (rng() & 1u) ? 255u : 15u;
      wait_status(0x04000000u);
      GP0(0xE1000400u | ((rng() & 1u) << 9));
      GP0(0x40000000u | (shaded << 28) | ((op & 1u) << 27) | (rng() & 0xFFFFFFu));
      for (k = 0; k < points; k++)
      {
        const u32 x = 20u + (op & 3u) * 180u, y = (i & 3u) * 60u;
        /* nothing says that there is room for the next point, so the one before gets the time to be drawn */
        if (k > 1u)
        {
          u32 n;
          for (n = 0; n < 200u; n++)
            (void)IO32(0x1814);
        }
        if (k && shaded)
          GP0(rng() & 0xFFFFFFu);
        GP0(XY(x + (rng() & mask), y + (rng() & mask)));
      }
      if (op & 1u)
        GP0(0x55555555u);
    }
    RAM32(4u + op * 4u) = checksum();
  }
}

static void own_texture(void)
{
  u32 op, i, k;

  /* A palette, one entry of which is transparent. */
  GP0(0xA0000000u);
  GP0(XY(0, 490));
  GP0(XY(256, 1));
  for (k = 0; k < 128u; k++)
    GP0(k ? ((rng() << 16) ^ rng()) : 0u);

  for (op = 0; op < NUM_OPS; op++)
  {
    const u32 depth = op % 3u;
    for (i = 0; i < 8u; i++)
    {
      const u32 y = 16u + i * 16u;
      const u32 semi = rng() & 1u, raw = rng() & 1u, shape = rng() % 3u;
      const u32 to = 640u + (rng() % 11u) * 4u;
      const u32 page = 0x400u | (depth << 7) | ((rng() & 3u) << 5) | 10u;
      const u32 width = 1u + (rng() & 127u);

      wait_status(0x04000000u);
      GP0(0xE6000000u);
      GP0(0xA0000000u);
      GP0(XY(640, y));
      GP0(XY(176, 8));
      for (k = 0; k < 176u * 8u / 2u; k++)
        GP0((rng() << 16) ^ rng());
      wait_status(0x04000000u);
      GP0(0xE1000000u | page);
      GP0(0xE6000000u | ((rng() & 1u) << 1));
      GP0(0x01000000u);
      GP0(((shape == 0) ? 0x64000000u : (shape == 1) ? 0x24000000u : 0x2C000000u) | (semi << 25) | (raw << 24) |
        (rng() & 0xFFFFFFu));
      GP0(XY(to, y));
      GP0((490u << 22) | (y << 8));
      if (shape == 0)
        GP0(XY(width, 8));
      else
      {
        GP0(XY(to + width, y));
        GP0((page << 16) | (y << 8) | width);
        GP0(XY(to, y + 8u));
        GP0((y + 8u) << 8);
        if (shape == 2)
        {
          GP0(XY(to + width, y + 8u));
          GP0(((y + 8u) << 8) | width);
        }
      }
    }
    wait_status(0x04000000u);
    RAM32(4u + op * 4u) = checksum();
  }
}

void test_main(void)
{
  u32 op, i;

  rng_state = param_seed * 2654435761u;
  GP1(0x00000000u);
  GP0(0xE1000000u);
  GP0(0xE3000000u);
  GP0(0xE4000000u | (511u << 10) | 1023u);
  GP0(0x02000000u);
  GP0(XY(0, 0));
  GP0(XY(1023, 511));
  /* what does not fit in the 16 words the console has room for is lost */
  wait_status(0x04000000u);
  if (param_mode == 1 || param_mode == 2)
  {
    many_rectangles((param_mode == 1) ? 0x80008000u : 0u);
    RAM32(0) = 0xC0FFEEu;
    for (;;)
    {
    }
  }
  if (param_mode >= 4)
  {
    if (param_mode == 4)
      flipped_rectangles();
    else if (param_mode == 5)
      dithered_triangles();
    else if (param_mode == 6)
      lines();
    else if (param_mode == 9)
      blends();
    else if (param_mode == 10)
      half_squares();
    else if (param_mode == 11)
      on_top_of_itself();
    else if (param_mode == 12)
      held_palettes(0);
    else if (param_mode == 13)
      own_texture();
    else if (param_mode == 14)
      held_palettes(1);
    else
      shaded_polygons(param_mode == 8);
    RAM32(0) = 0xC0FFEEu;
    for (;;)
    {
    }
  }
  for (op = 0; op < NUM_OPS; op++)
  {
    const u32 kind = op % 3u;
    /* Every other one starts close to an edge. */
    u32 x = (op & 1u) ? (1023u - rng() % 40u) : (rng() & 1023u);
    u32 y = (op & 2u) ? (511u - rng() % 30u) : (rng() & 511u);
    const u32 w = 1u + rng() % 120u;
    const u32 h = 1u + rng() % 80u;

    if (param_mode == 3)
    {
      x &= 127u;
      y &= 63u;
    }

    wait_status(0x04000000u);
    GP0(0xE6000000u | (rng() & 3u));
    if (kind == 0)
    {
      const u32 words = (w * h + 1u) / 2u;
      /* No division by a variable: the compiler checks for zero with an instruction the console lacks. */
      const u32 sent = (op & 1u) ? ((words * (rng() & 255u)) >> 8) : words;
      GP0(0xA0000000u);
      GP0(XY(x, y));
      GP0(XY(w, h));
      for (i = 0; i < sent; i++)
        GP0((rng() << 16) ^ rng());
      if (sent != words)
        GP1(0x01000000u);
    }
    else if (kind == 1)
    {
      GP0(0x02000000u | (rng() & 0x00FFFFFFu));
      GP0(XY(x, y));
      GP0(XY(w, h));
    }
    else
    {
      u32 dx, dy;
      do
      {
        dx = (op & 4u) ? (1023u - rng() % 40u) : (rng() & 1023u);
        dy = rng() & 511u;
        if (param_mode == 3)
        {
          dx = (dx & 127u) + ((op & 8u) ? 120u : 0u);
          dy = (dy & 63u) + ((op & 8u) ? 0u : 80u);
        }
      } while (meet(x, dx, w, 1024u) && meet(y, dy, h, 512u));
      GP0(0x80000000u);
      GP0(XY(x, y));
      GP0(XY(dx, dy));
      GP0(XY(w, h));
    }
    RAM32(4u + op * 4u) = checksum();
  }
  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

/* A still picture of all that the GPU does, run in place of the BIOS, for
 * comparing the pictures of the renderers.
 *
 * Draws textured quads from 4-bit, 8-bit and 15-bit pages, plain and shaded
 * and with their texels as they are, opaque and in every semi-transparency
 * mode, with texels that are transparent and some that are semi-transparent
 * only; under them shaded and flat polygons, rectangles, lines and a texture
 * window; images, copies and fills, some round the edges of VRAM and some
 * under the mask bit; and a part read back and written elsewhere. RAM[0] is
 * 0xC0FFEE once it stays as it is.
 *
 * The mode is what is shown: 0 a 320x240 picture; 1 the same from where it
 * runs over VRAM's edges; 2 640x480, interlaced; 3 a room in perspective,
 * its corners from the GTE, for PGXP, drawn without end. */
typedef unsigned int u32;
typedef signed int s32;
typedef unsigned short u16;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP0(v) (IO32(0x1810) = (v))
#define GP1(v) (IO32(0x1814) = (v))
#define XY(x, y) ((((u32)(y) & 0xFFFFu) << 16) | ((u32)(x) & 0xFFFFu))
#define RGB(r, g, b) ((u32)(r) | ((u32)(g) << 8) | ((u32)(b) << 16))

static u32 origin_x, origin_y;

static void wait_gpu_idle(void)
{
  u32 i;
  for (i = 0; i < 1000000u && !(IO32(0x1814) & 0x04000000u); i++)
  {
  }
}

/* A texel of the 32x32 image: a ball on nothing, with a hole that is
 * semi-transparent and a dark rim. 0 to 15, and 0 is no texel. */
static u32 image(u32 x, u32 y)
{
  const s32 dx = (s32)(x * 2u) - 31, dy = (s32)(y * 2u) - 31;
  const s32 d = dx * dx + dy * dy;
  if (d > 30 * 30)
    return 0;
  if (d > 25 * 25)
    return 1;
  if (dx > -14 && dx < 2 && dy > -14 && dy < 2)
    return 2u + ((x ^ y) & 1u);
  return 4u + (((u32)(dx + 31) * 3u + (u32)(dy + 31) * 5u) >> 6) + ((x >> 3) & 1u) * 4u;
}

static u32 colour(u32 texel)
{
  if (texel == 0)
    return 0;
  if (texel == 1)
    return 0x0C63u;
  if (texel < 4)
    return 0x8000u | (texel == 2 ? 0x7C1Fu : 0x03FFu);
  return ((texel * 2u) & 31u) | (((37u - texel * 2u) & 31u) << 5) | (((texel * 5u) & 31u) << 10);
}

#define TEX_4BIT_X  640u
#define TEX_8BIT_X  704u
#define TEX_15BIT_X 768u
#define CLUT_Y      500u

static void textures(void)
{
  u32 x, y;
  GP0(0xA0000000u);
  GP0(XY(TEX_4BIT_X, 0));
  GP0(XY(8, 32));
  for (y = 0; y < 32u; y++)
  {
    for (x = 0; x < 32u; x += 8u)
    {
      u32 word = 0, i;
      for (i = 0; i < 8u; i++)
        word |= image(x + i, y) << (i * 4u);
      GP0(word);
    }
  }
  GP0(0xA0000000u);
  GP0(XY(TEX_8BIT_X, 0));
  GP0(XY(16, 32));
  for (y = 0; y < 32u; y++)
  {
    for (x = 0; x < 32u; x += 4u)
      GP0(image(x, y) * 16u | (image(x + 1u, y) * 16u) << 8 | (image(x + 2u, y) * 16u) << 16 |
          (image(x + 3u, y) * 16u) << 24);
  }
  GP0(0xA0000000u);
  GP0(XY(TEX_15BIT_X, 0));
  GP0(XY(32, 32));
  for (y = 0; y < 32u; y++)
  {
    for (x = 0; x < 32u; x += 2u)
      GP0(colour(image(x, y)) | colour(image(x + 1u, y)) << 16);
  }
  GP0(0xA0000000u);
  GP0(XY(0, CLUT_Y));
  GP0(XY(16, 1));
  for (x = 0; x < 16u; x += 2u)
    GP0(colour(x) | colour(x + 1u) << 16);
  GP0(0xA0000000u);
  GP0(XY(0, CLUT_Y + 1u));
  GP0(XY(256, 1));
  for (x = 0; x < 256u; x += 2u)
    GP0(colour(x >> 4) | colour((x + 1u) >> 4) << 16);
  wait_gpu_idle();
}

static void drawing_area(u32 x0, u32 y0, u32 x1, u32 y1)
{
  GP0(0xE3000000u | (y0 << 10) | x0);
  GP0(0xE4000000u | (y1 << 10) | x1);
}

/* A quad of the image, a little turned; semi 4 is opaque. */
static void ball(u32 x, u32 y, u32 size, u32 depth, u32 semi, u32 shaded, u32 raw)
{
  const u32 page = (depth == 0 ? TEX_4BIT_X : depth == 1 ? TEX_8BIT_X : TEX_15BIT_X) / 64u;
  const u32 tpage = (page | ((semi & 3u) << 5) | (depth << 7)) << 16;
  const u32 clut = ((CLUT_Y + (depth == 1 ? 1u : 0u)) << 6) << 16;
  const u32 command = (0x2Cu | (shaded << 4) | ((semi < 4u) << 1) | raw) << 24;
  GP0(command | RGB(0x90, 0x80, 0x70));
  GP0(XY(x + 2u, y));
  GP0(clut);
  if (shaded)
    GP0(RGB(0x20, 0xFF, 0x40));
  GP0(XY(x + size, y + 3u));
  GP0(tpage | 31u);
  if (shaded)
    GP0(RGB(0xFF, 0x30, 0x20));
  GP0(XY(x, y + size - 3u));
  GP0(31u << 8);
  if (shaded)
    GP0(RGB(0x40, 0x40, 0xFF));
  GP0(XY(x + size - 2u, y + size));
  GP0(31u << 8 | 31u);
}

static void scene(void)
{
  u32 i, k;

  /* the picture's ground: shaded, dithered */
  GP0(0xE1000600u);
  GP0(0x38000000u | RGB(0x10, 0x20, 0x60));
  GP0(XY(0, 0));
  GP0(RGB(0x80, 0x90, 0x20));
  GP0(XY(320, 0));
  GP0(RGB(0x20, 0x80, 0x80));
  GP0(XY(0, 240));
  GP0(RGB(0xE0, 0xC0, 0xB0));
  GP0(XY(320, 240));
  for (i = 0; i < 5u; i++)
  {
    GP0(0x28000000u | RGB(0x30 + i * 40u, 0xC0 - i * 30u, 0x50));
    GP0(XY(6 + i * 60u, 4));
    GP0(XY(38 + i * 60u, 10));
    GP0(XY(12 + i * 60u, 160));
    GP0(XY(30 + i * 60u, 150));
  }

  /* every depth, opaque and in the four modes, over it */
  for (i = 0; i < 5u; i++)
  {
    for (k = 0; k < 3u; k++)
      ball(4u + i * 62u, 4u + k * 36u, 30, k, (i + 4u) % 5u, (i + k) & 1u, 0);
    ball(36u + i * 62u, 8u + i * 20u, 26, i % 3u, (i + 4u) % 5u, 0, 1);
  }
  /* one that is large, one through a window onto a part of the page */
  ball(4, 112, 84, 0, 4, 0, 0);
  GP0(0xE2000000u | 0x1Eu | (0x1Eu << 5) | (1u << 10) | (1u << 15));
  ball(92, 112, 60, 2, 0, 1, 0);
  GP0(0xE2000000u);

  /* rectangles of every kind, and lines */
  GP0(0xE1000400u | (TEX_4BIT_X / 64u) | (1u << 5));
  for (i = 0; i < 4u; i++)
  {
    GP0(((0x60u | ((i & 1u) << 1)) << 24) | RGB(0xF0 - i * 50u, 0x40 + i * 40u, 0x90));
    GP0(XY(160 + i * 18u, 116));
    GP0(XY(14, 20));
    GP0(((0x64u | ((i & 1u) << 1) | (i >> 1)) << 24) | RGB(0x80, 0xA0, 0x60));
    GP0(XY(160 + i * 36u, 140));
    GP0((CLUT_Y << 22) | (i * 3u));
    GP0(XY(32 - i * 3u, 24));
  }
  GP0(0x7C808080u);
  GP0(XY(240, 118));
  GP0((CLUT_Y << 22) | 0x0808u);
  GP0(0x74808080u);
  GP0(XY(262, 122));
  GP0((CLUT_Y << 22) | 0x0808u);
  GP0(0x68FFFFFFu);
  GP0(XY(276, 126));
  GP0(0x40FFFFFFu);
  GP0(XY(160, 170));
  GP0(XY(300, 178));
  GP0(0x58000000u | RGB(0xFF, 0, 0));
  GP0(XY(300, 182));
  GP0(RGB(0, 0xFF, 0));
  GP0(XY(280, 200));
  GP0(RGB(0, 0, 0xFF));
  GP0(XY(240, 186));
  GP0(RGB(0xFF, 0xFF, 0));
  GP0(XY(170, 200));
  GP0(0x55555555u);

  /* The mask bit: a patch that sets it, and then things that leave it be. */
  GP0(0xE6000001u);
  GP0(0x60000000u | RGB(0x20, 0xE0, 0xE0));
  GP0(XY(100, 180));
  GP0(XY(24, 24));
  GP0(0xE6000002u);
  ball(92, 172, 44, 1, 4, 0, 0);
  GP0(0x22000000u | RGB(0xFF, 0xFF, 0xFF));
  GP0(XY(88, 176));
  GP0(XY(140, 200));
  GP0(XY(96, 214));
  wait_gpu_idle();
}

/* The operations on VRAM itself, whose coordinates know of no origin */
static void transfers(void)
{
  u32 i;
  /* an image over the masked patch, then the mask off */
  GP0(0xA0000000u);
  GP0(XY(origin_x + 108u, origin_y + 190u));
  GP0(XY(33, 9));
  for (i = 0; i < (33u * 9u + 1u) / 2u; i++)
    GP0(0x03E0001Fu);
  /* a copy of a part with it, over another */
  GP0(0x80000000u);
  GP0(XY(origin_x + 96u, origin_y + 176u));
  GP0(XY(origin_x + 200u, origin_y + 204u));
  GP0(XY(50, 30));
  GP0(0xE6000000u);
  /* one that overlaps where it comes from */
  GP0(0x80000000u);
  GP0(XY(origin_x + 4u, origin_y + 112u));
  GP0(XY(origin_x + 12u, origin_y + 142u));
  GP0(XY(60, 60));
  /* round the edges: an image written there, and copied into the picture */
  GP0(0xA0000000u);
  GP0(XY(1008, 496));
  GP0(XY(32, 32));
  for (i = 0; i < 32u * 32u / 2u; i++)
    GP0(((i * 0x0421u) & 0x7FFFu) | (((i * 0x0843u) & 0x7FFFu) << 16));
  GP0(0x80000000u);
  GP0(XY(1008, 496));
  GP0(XY(origin_x + 260u, origin_y + 204u));
  GP0(XY(32, 32));
  /* fills */
  GP0(0x02000000u | RGB(0xF8, 0x80, 0x08));
  GP0(XY(origin_x + 304u, origin_y + 210u));
  GP0(XY(16, 20));
  wait_gpu_idle();
  /* a part read back, and written upside down */
  GP0(0xC0000000u);
  GP0(XY(origin_x + 160u, origin_y + 140u));
  GP0(XY(64, 24));
  for (i = 0; i < 64u * 24u / 2u; i++)
    RAM32(0x1000 + i * 4u) = IO32(0x1810);
  GP0(0xA0000000u);
  GP0(XY(origin_x + 140u, origin_y + 214u));
  GP0(XY(64, 24));
  for (i = 64u * 24u / 2u; i-- > 0;)
  {
    const u32 v = RAM32(0x1000 + i * 4u);
    GP0(v << 16 | v >> 16);
  }
  wait_gpu_idle();
}

/* ---- the room ---- */

#define MTC2(reg, v) __asm__ volatile("mtc2 %0, $" #reg "\n\tnop\n\tnop" : : "r"(v))
/* ctc2 $8, $reg: clang's assembler has none for this CPU */
#define CTC2(reg, v) \
  __asm__ volatile("move $8, %0\n\t.word 0x48C80000 | (" #reg " << 11)\n\tnop\n\tnop" : : "r"(v) : "$8")
/* rtps, and its screen coordinates to memory, by the instruction games use */
#define RTPS() __asm__ volatile("nop\n\tnop\n\t.word 0x4A180001\n\tnop\n\tnop")
#define STORE_SXY2(p) __asm__ volatile("swc2 $14, 0(%0)\n\tnop" : : "r"(p) : "memory")

static u32* packet;

static void corner(s32 x, s32 y, s32 z)
{
  MTC2(0, ((u32)y << 16) | ((u32)x & 0xFFFFu));
  MTC2(1, (u32)z);
  RTPS();
  STORE_SXY2(packet);
  packet++;
}

/* A quad of a wall, from (x0, y0, z0) on, by two steps */
static void wall(s32 x0, s32 y0, s32 z0, s32 ax, s32 ay, s32 az, s32 bx, s32 by, s32 bz, u32 depth, u32 semi)
{
  const u32 page = (depth == 0 ? TEX_4BIT_X : depth == 1 ? TEX_8BIT_X : TEX_15BIT_X) / 64u;
  const u32 clut = ((CLUT_Y + (depth == 1 ? 1u : 0u)) << 6) << 16;
  *packet++ = 12u << 24; /* length; linked below */
  *packet++ = ((0x3Cu | (semi << 1)) << 24) | RGB(0xC0, 0x80, 0x60);
  corner(x0, y0, z0);
  *packet++ = clut;
  *packet++ = RGB(0x40, 0xF0, 0x80);
  corner(x0 + ax, y0 + ay, z0 + az);
  *packet++ = ((page | (depth << 7)) << 16) | 31u;
  *packet++ = RGB(0x80, 0x60, 0xF0);
  corner(x0 + bx, y0 + by, z0 + bz);
  *packet++ = 31u << 8;
  *packet++ = RGB(0xF0, 0xE0, 0x30);
  corner(x0 + ax + bx, y0 + ay + by, z0 + az + bz);
  *packet++ = 31u << 8 | 31u;
}

static void room(void)
{
  u32* const list = (u32*)0x80010000u;
  u32 i, frame = 0;

  /* the identity, a move back, and the screen's middle */
  __asm__ volatile("mfc0 $8, $12\n\tnop\n\tlui $9, 0x4000\n\tor $8, $8, $9\n\tmtc0 $8, $12\n\tnop\n\tnop\n\tnop"
                   : : : "$8", "$9");
  CTC2(0, 0x1000u);
  CTC2(1, 0u);
  CTC2(2, 0x1000u);
  CTC2(3, 0u);
  CTC2(4, 0x1000u);
  CTC2(5, 0u);
  CTC2(6, 0u);
  CTC2(7, 600u);
  CTC2(24, 160u << 16);
  CTC2(25, 120u << 16);
  CTC2(26, 200u);
  CTC2(27, 0u);
  CTC2(28, 0u);

  for (;;)
  {
    /* drawn where it is not shown */
    const u32 top = (frame & 1u) * 256u;
    u32* quad;
    GP0(0x02000000u | RGB(8, 8, 24));
    GP0(XY(0, top));
    GP0(XY(320, 240));
    GP0(0xE1000400u);
    drawing_area(0, top, 319, top + 239u);
    GP0(0xE5000000u | (top << 11));

    packet = list;
    for (i = 0; i < 4u; i++)
    {
      const s32 z = (s32)(3u - i) * 300 - 280;
      wall(-300, 200, z, 600, 0, 0, 0, 0, 300, 0, 0); /* floor */
      wall(-300, -200, z, 0, 400, 0, 0, 0, 300, 1, 0); /* sides */
      wall(300, -200, z, 0, 400, 0, 0, 0, 300, 2, 0);
    }
    wall(-120, -90, 300, 240, 60, -300, 0, 180, 60, 0, 0);
    wall(-150, -40, 60, 300, -20, 300, 10, 160, -30, 2, 1);
    for (quad = list; quad + 13 < packet; quad += 13)
      *quad = (12u << 24) | ((u32)(quad + 13) & 0xFFFFFFu);
    *quad = (12u << 24) | 0xFFFFFFu;

    wait_gpu_idle();
    GP1(0x04000002u);
    IO32(0x10F0) = 0x07654321u | 0x800u;
    IO32(0x10A0) = (u32)list & 0xFFFFFFu;
    IO32(0x10A4) = 0;
    IO32(0x10A8) = 0x01000401u;
    for (i = 0; i < 1000000u && (IO32(0x10A8) & 0x01000000u); i++)
    {
    }
    wait_gpu_idle();
    GP1(0x05000000u | (top << 10));
    if (++frame == 4u)
      RAM32(0) = 0xC0FFEEu;
    {
      const u32 field = IO32(0x1814) & 0x80000000u;
      for (i = 0; i < 400000u && (IO32(0x1814) & 0x80000000u) == field; i++)
      {
      }
    }
  }
}

void test_main(void)
{
  const u32 mode = param_mode;

  GP1(0x00000000u);
  GP1(0x08000000u | (mode == 2u ? 0x27u : 0x01u));
  GP1(0x06000000u | (0xC60u << 12) | 0x260u);
  GP1(0x07000000u | (0x100u << 10) | 0x10u);

  if (mode == 1u)
  {
    origin_x = 832u;
    origin_y = 400u;
  }
  GP1(0x05000000u | (origin_y << 10) | origin_x);

  GP0(0xE6000000u);
  GP0(0x02000000u);
  GP0(XY(0, 0));
  GP0(XY(1024, 511));
  textures();
  GP1(0x03000000u);

  if (mode == 3u)
    room();

  GP0(0xE5000000u);
  if (mode == 2u)
  {
    /* both fields of four pictures */
    u32 pass, i;
    for (pass = 0; pass < 8u; pass++)
    {
      const u32 at = pass & 3u;
      const u32 field = IO32(0x1814) & 0x80000000u;
      origin_x = (at & 1u) * 320u;
      origin_y = (at >> 1) * 240u;
      drawing_area(origin_x, origin_y, origin_x + 319u, origin_y + 239u);
      GP0(0xE5000000u | (origin_y << 11) | origin_x);
      scene();
      if (at == 0)
        transfers();
      for (i = 0; at == 3u && i < 400000u && (IO32(0x1814) & 0x80000000u) == field; i++)
      {
      }
    }
  }
  else if (mode == 1u)
  {
    /* The parts of the picture on either side of the edges: drawn each with
     * an origin of its own, or copied there. */
    const u32 to_x = origin_x, to_y = origin_y;
    origin_x = 0;
    origin_y = 0;
    drawing_area(0, 0, 319, 239);
    scene();
    transfers();
    origin_x = to_x;
    origin_y = to_y;
    /* the copy goes round, over nothing the picture needs any more */
    GP0(0x80000000u);
    GP0(XY(0, 0));
    GP0(XY(384, 128));
    GP0(XY(320, 240));
    GP0(0x80000000u);
    GP0(XY(384, 128));
    GP0(XY(to_x, to_y));
    GP0(XY(320, 240));
    wait_gpu_idle();
  }
  else
  {
    drawing_area(0, 0, 319, 239);
    scene();
    transfers();
  }

  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

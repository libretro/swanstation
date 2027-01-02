/* MDEC against a console, run in place of the BIOS.
 *
 * Decodes what a PlayStation decoded (mdec_console.h) and counts the values
 * that are not what it made of them, which have to be none. RAM[0x100] has
 * the count for 8 bits a pixel, [0x104] for 4, [0x108] for 15; [0x10C],
 * [0x110] and [0x114] those for the same, signed: the highest bit of each
 * value the other way round. RAM[0] is 0xC0FFEE when all have run. */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

#include "mdec_console.h"

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))

static void decode(u32 command, const u16* in, u32 count, u32 out_words)
{
  u32 i;
  IO32(0x1820) = 0x20000000u | command | (count / 2u);
  for (i = 0; i < count; i += 2)
    IO32(0x1820) = in[i] | ((u32)in[i + 1] << 16);
  for (i = 0; i < out_words; i++)
    RAM32(0x1000 + i * 4) = IO32(0x1820);
}

void test_main(void)
{
  u32 i, is_signed;

  IO32(0x1824) = 0x80000000u;
  IO32(0x1820) = 0x40000001u;
  for (i = 0; i < 128; i += 4)
    IO32(0x1820) = console_quant[i] | ((u32)console_quant[i + 1] << 8) | ((u32)console_quant[i + 2] << 16) |
                   ((u32)console_quant[i + 3] << 24);
  IO32(0x1820) = 0x60000000u;
  for (i = 0; i < 64; i += 2)
    IO32(0x1820) = console_scale[i] | ((u32)console_scale[i + 1] << 16);

  for (is_signed = 0; is_signed < 2; is_signed++)
  {
    const u32 flag = is_signed << 26;
    u32 wrong = 0;

    decode(0x08000000u | flag, console_mono_in, sizeof(console_mono_in) / 2, 16);
    for (i = 0; i < 64; i++)
      wrong += (((RAM32(0x1000 + (i & ~3u)) >> ((i & 3u) * 8)) ^ (is_signed << 7)) & 0xFFu) != console_mono_out[i];
    RAM32(0x100 + is_signed * 12) = wrong;

    /* What the console has for 4 bits are these, rounded */
    decode(flag, console_mono_in, sizeof(console_mono_in) / 2, 8);
    wrong = 0;
    for (i = 0; i < 64; i++)
    {
      u32 want = (console_mono_out[i] + 8u) >> 4;
      if (want > 15)
        want = 15;
      wrong += (((RAM32(0x1000 + (i >> 3) * 4) >> ((i & 7u) * 4)) ^ (is_signed << 3)) & 0xFu) != want;
    }
    RAM32(0x104 + is_signed * 12) = wrong;

    decode(0x18000000u | flag, console_colour_in, sizeof(console_colour_in) / 2, 128);
    wrong = 0;
    for (i = 0; i < 256; i++)
      wrong += (((RAM32(0x1000 + (i >> 1) * 4) >> ((i & 1u) * 16)) ^ (is_signed ? 0x4210u : 0)) & 0xFFFFu) !=
               console_colour_out[i];
    RAM32(0x108 + is_signed * 12) = wrong;
  }

  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

/* DMA from a device that has fewer words than the transfer asks for, run in
 * place of the BIOS.
 *
 * MDEC decodes one 8-bit macroblock, which is 16 words of output, and DMA
 * then takes 32 words from MDEC out in one manual transfer: in case 0 with
 * the address stepping forwards, in case 1 backwards. The 16 words MDEC does
 * not have must leave RAM as it was. RAM[0x100 + n * 4] holds a checksum of
 * the 32 words in the order they were transferred, which is the same for
 * both cases, and RAM[0x200 + n * 4] how many of the last 16 changed, which
 * must be none. RAM[0] is 0xC0FFEE when both cases ran. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))

#define NUM_CASES 2
#define OUT_ADDR 0x140000u
#define WORDS 32u
#define PATTERN(i) (0xA5000000u + (i) * 0x01010101u)

void test_main(void)
{
  u32 c, i, j;

  IO32(0x10F0) = 0x0FFFFFFFu; /* DPCR: all channels on */
  IO32(0x1824) = 0x80000000u; /* MDEC reset */

  IO32(0x1820) = 0x40000001u; /* set luma and chroma quant tables */
  for (i = 0; i < 32; i++)
    IO32(0x1820) = 0x01010101u * (1u + (i & 7u));
  IO32(0x1820) = 0x60000000u; /* set scale table */
  for (i = 0; i < 32; i++)
    IO32(0x1820) = 0x5A825A82u;

  for (c = 0; c < NUM_CASES; c++)
  {
    const u32 backwards = c & 1u;
    u32 sum = 0, changed = 0;

    /* Word i of the transfer goes to slot i, counted from the far end when stepping backwards. */
#define SLOT(i) (OUT_ADDR + (backwards ? (WORDS - 1u - (i)) : (i)) * 4u)
    for (i = 0; i < WORDS; i++)
      RAM32(SLOT(i)) = PATTERN(i);

    /* One 8-bit macroblock: a DC coefficient and the end of the block. */
    IO32(0x1824) = 0;
    IO32(0x1820) = 0x20000000u | (1u << 27) | 1u;
    IO32(0x1820) = 0xFE000000u | (4u << 10) | (0x40u + param_seed);
    for (j = 0; j < 3000000u && (IO32(0x1824) & 0x80000000u); j++)
    {
    }

    IO32(0x1090) = SLOT(0);
    IO32(0x1094) = WORDS;
    IO32(0x1824) = 0x20000000u; /* DMA out */
    IO32(0x1098) = 0x01000000u | (backwards ? 2u : 0u);
    for (j = 0; j < 3000000u && (IO32(0x1098) & 0x01000000u); j++)
    {
    }

    for (i = 0; i < WORDS; i++)
    {
      sum = sum * 31u + RAM32(SLOT(i));
      if (i >= 16u && RAM32(SLOT(i)) != PATTERN(i))
        changed++;
    }
#undef SLOT
    RAM32(0x100 + c * 4) = sum;
    RAM32(0x200 + c * 4) = changed;
  }

  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

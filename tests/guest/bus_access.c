/* Memory bus test, run in place of the BIOS.
 *
 * With param_mode 0 each case leaves a checksum in RAM[0x100 + n * 4] and
 * what is said at it in RAM[0x200 + n * 4]. RAM[0] is 0xC0FFEE when all of
 * them ran; the ROM then goes on comparing the mirrors of RAM with it and
 * counts what is wrong in RAM[0x300], which must be none, also after a save
 * state was loaded.
 *
 * With any other param_mode it reads and writes bytes, halfwords and words
 * all over the address space from param_seed on for as long as it is run,
 * aligned or not. */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define MEM32(a) (*(volatile u32*)(a))
#define MEM16(a) (*(volatile u16*)(a))
#define MEM8(a) (*(volatile u8*)(a))
#define RAM32(a) MEM32(0xA0000000u + (a))

#define NUM_CASES 5
#define EXC_CAUSE 0x40u
#define EXC_EPC 0x44u

static u32 rng_state;

static u32 rng(void)
{
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 17;
  rng_state ^= rng_state << 5;
  return rng_state;
}

/* The memory control registers written and read in every width. */
static u32 case_memory_control(u32* sum)
{
  u32 i, saved[9];
  for (i = 0; i < 9u; i++)
    saved[i] = MEM32(0x1F801000u + i * 4u);
  for (i = 0; i < 9u; i++)
  {
    MEM32(0x1F801000u + i * 4u) = 0x89ABCDEFu * (i + 1u);
    *sum = *sum * 31u + MEM32(0x1F801000u + i * 4u);
    *sum = *sum * 31u + MEM16(0x1F801002u + i * 4u);
    *sum = *sum * 31u + MEM8(0x1F801001u + i * 4u);
  }
  for (i = 0; i < 9u; i++)
    MEM32(0x1F801000u + i * 4u) = saved[i];
  return 0;
}

/* What is between them and the pads: it reads as ones and writing to it
 * changes nothing. The result is how many words were anything else. */
static u32 case_memory_control_gap(u32* sum)
{
  const u32 ram_size = MEM32(0x1F801060u);
  u32 a, wrong = 0;
  for (a = 0x1F801024u; a < 0x1F801040u; a += 4u)
  {
    MEM32(a) = 0x12345678u;
    if (MEM32(a) != 0xFFFFFFFFu)
      wrong++;
  }
  if (MEM32(0x1F801060u) != ram_size)
    wrong++;
  *sum = ram_size;
  return wrong;
}

/* Running code from where there is none. The exception is a bus error
 * (cause 6 << 2) at that address, which is what the checksum is made of. */
static u32 case_instruction_bus_error(u32* sum)
{
  static const u32 handler[] = {
    0x401A6800u, /* mfc0 k0, cause */
    0x00000000u, 0x3C1BA000u, /* lui k1, 0xA000 */
    0xAF7A0040u, /* sw k0, 0x40(k1) */
    0x401A7000u, /* mfc0 k0, epc */
    0x00000000u, 0xAF7A0044u, /* sw k0, 0x44(k1) */
    0x03E00008u, /* jr ra */
    0x42000010u, /* rfe */
  };
  u32 i, sr;
  for (i = 0; i < sizeof(handler) / 4u; i++)
    RAM32(0x80u + i * 4u) = handler[i];
  RAM32(EXC_CAUSE) = 0;
  RAM32(EXC_EPC) = 0;
  __asm__ volatile("mfc0 %0, $12\n nop\n" : "=r"(sr));
  __asm__ volatile("mtc0 %0, $12\n nop\n nop\n" : : "r"(sr & ~0x00400000u)); /* vectors in RAM */
  ((void (*)(void))0xBF000000u)();
  __asm__ volatile("mtc0 %0, $12\n nop\n nop\n" : : "r"(sr));
  *sum = RAM32(EXC_EPC);
  return RAM32(EXC_CAUSE) & 0x7Cu;
}

/* Text for the debug port that never ends its line. */
static u32 case_tty(u32* sum)
{
  u32 i;
  for (i = 0; i < 200000u; i++)
    MEM8(0x1F802023u) = (u8)('A' + (i & 15u));
  *sum = 0;
  return 0;
}

/* Bytes, halfwords and words in RAM, in the scratchpad and from the ROM. */
static u32 case_widths(u32* sum)
{
  static const u32 bases[] = {0x80004000u, 0xA0204000u, 0x1F800100u, 0x00604000u};
  u32 b, i;
  for (b = 0; b < 4u; b++)
  {
    for (i = 0; i < 16u; i++)
      MEM8(bases[b] + i) = (u8)(i * 17u + b);
    for (i = 16u; i < 32u; i += 2u)
      MEM16(bases[b] + i) = (u16)(i * 0x1111u + b);
    MEM32(bases[b] + 32u) = 0xC001D00Du;
    for (i = 0; i < 36u; i++)
      *sum = *sum * 31u + MEM8(bases[b] + i);
    for (i = 0; i < 36u; i += 2u)
      *sum = *sum * 31u + MEM16(bases[b] + i);
    for (i = 0; i < 36u; i += 4u)
      *sum = *sum * 31u + MEM32(bases[b] + i);
  }
  *sum = *sum * 31u + MEM8(0xBFC00079u);
  *sum = *sum * 31u + MEM16(0xBFC0007Au);
  *sum = *sum * 31u + MEM32(0x9FC0007Cu);
  return 0;
}

static u32 random_address(void)
{
  static const u32 segments[] = {0x00000000u, 0x80000000u, 0xA0000000u, 0x00000000u};
  /* first address, bytes: what they do when they are read or written is part of the test */
  static const u32 regions[][2] = {
    {0x00010000u, 0x00001000u}, {0x00210000u, 0x00001000u}, {0x00410000u, 0x00001000u}, {0x00610000u, 0x00001000u},
    {0x1F800100u, 0x00000100u}, {0x1FC00000u, 0x00001000u}, {0x1F000000u, 0x00030000u}, {0x1F801000u, 0x00000080u},
    {0x1F801040u, 0x00000030u}, {0x1F801070u, 0x00000010u}, {0x1F801100u, 0x00000040u}, {0x1F801810u, 0x00000008u},
    {0x1F801820u, 0x00000008u}, {0x1F801C00u, 0x00000400u}, {0x1F802000u, 0x00000090u}, {0x1FA00000u, 0x00000008u},
    {0x1F801140u, 0x00000040u}, {0x00810000u, 0x00001000u}, {0x1F803F00u, 0x00000200u}, {0x1F801800u, 0x00000004u},
  };
  const u32* region = regions[rng() % (sizeof(regions) / sizeof(regions[0]))];
  const u32 r = rng();
  if ((r & 0x3Fu) == 0)
    return 0xFFFE0130u;
  if ((r & 0x3Fu) == 1u)
    return 0x40000000u + (rng() & 0xFFFFu);
  return segments[(r >> 8) & 3u] + region[0] + rng() % region[1];
}

static void random_accesses(void)
{
  u32 sum = 0, n = 0;
  for (;;)
  {
    const u32 r = rng();
    u32 a = random_address();
    const u32 v = rng();
    if (r & 0x70u) /* mostly aligned */
      a &= ~3u | ((r & 0x700u) ? 0u : 3u);
    if ((a & 0x1FFFFFFFu) == 0x1F801814u && (r & 1u))
      a = 0x1F801810u;
    switch (r & 7u)
    {
      case 0:
        MEM8(a) = (u8)v;
        break;
      case 1:
        MEM16(a) = (u16)v;
        break;
      case 2:
        if (a == 0xFFFE0130u)
          MEM32(a) = 0x1E988u;
        else
          MEM32(a) = v;
        break;
      case 3:
      case 4:
        sum = sum * 31u + MEM8(a);
        break;
      case 5:
        sum = sum * 31u + MEM16(a);
        break;
      default:
        sum = sum * 31u + MEM32(a);
        break;
    }
    RAM32(0x100) = sum;
    RAM32(0x104) = ++n;
  }
}

void test_main(void)
{
  static u32 (*const cases[NUM_CASES])(u32*) = {case_memory_control, case_memory_control_gap,
                                                case_instruction_bus_error, case_tty, case_widths};
  static const u32 mirrors[] = {0x80200000u, 0x00400000u, 0xA0600000u, 0x00200000u, 0xA0400000u, 0x80600000u};
  u32 c, wrong = 0;

  MEM32(0x1F801074u) = 0;
  if (param_mode)
  {
    rng_state = param_seed * 2654435761u + 1u;
    random_accesses();
  }

  for (c = 0; c < NUM_CASES; c++)
  {
    u32 sum = 0;
    const u32 result = cases[c](&sum);
    RAM32(0x100 + c * 4) = sum;
    RAM32(0x200 + c * 4) = result;
  }
  RAM32(0) = 0xC0FFEEu;

  for (c = 0;; c++)
  {
    u32 m;
    RAM32(0x310) = c;
    for (m = 0; m < sizeof(mirrors) / 4u; m++)
    {
      if (MEM32(mirrors[m] + 0x310u) != c || MEM32(mirrors[m]) != 0xC0FFEEu)
        wrong++;
    }
    RAM32(0x300) = wrong;
  }
}

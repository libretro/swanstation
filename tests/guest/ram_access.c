/* Loads and stores from recompiled code, run in place of the BIOS.
 *
 * With param_mode 0 each case leaves a checksum in RAM[0x100 + n * 4] and
 * how long it took in cycles in RAM[0x200 + n * 4], and RAM[0] is 0xC0FFEE
 * when all of them ran:
 *   0, 1  accesses of every width at addresses that are somewhere else each
 *         time: RAM in every segment and in its mirrors, the scratchpad, the
 *         ROM, a register; from code in the ROM and in RAM
 *   2     code in RAM that is written over again and again, and stores to
 *         what is around it
 *   3     stores with the cache isolated, which RAM must see nothing of
 *
 * With param_mode 1 it copies RAM for as long as it is run, with 2 a part of
 * the scratchpad, and counts how often in RAM[0x300]. */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define MEM32(a) (*(volatile u32*)(a))
#define MEM16(a) (*(volatile u16*)(a))
#define MEM8(a) (*(volatile u8*)(a))
#define RAM32(a) MEM32(0xA0000000u + (a))
#define ROTATE(v, n) (((v) << (n)) | ((v) >> (32 - (n))))

#define NUM_CASES 4
#define NOINLINE __attribute__((noinline))

#define DATA 0x00020000u /* 8 KB that are read and written */
#define CODE 0x00030000u /* code that was copied to RAM */

static NOINLINE u32 step(u32* state)
{
  u32 v = *state;
  v ^= v << 13;
  v ^= v >> 17;
  v ^= v << 5;
  *state = v;
  return v;
}

/* u32 access_words(const u32* list, u32 count, u32 sum)
 * Every access is made by the same few instructions. A word says how: bit 0
 * stores, bit 1 a byte, bit 2 a halfword, bit 3 with its sign. It has no jumps
 * to an address, so that a copy of it runs as well. */
__asm__(".set push\n .set noreorder\n .set noat\n .globl access_words\n .globl access_words_end\n"
        "access_words:\n"
        "  lui $t9, 0x9E37\n"
        "  ori $t9, $t9, 0x79B9\n"
        "1: lw $t0, 0($a0)\n"
        "  lw $t1, 4($a0)\n"
        "  addiu $a0, $a0, 8\n"
        "  andi $t2, $t1, 1\n"
        "  andi $t3, $t1, 2\n"
        "  bnez $t2, 5f\n"
        "  andi $t4, $t1, 4\n"
        "  andi $t5, $t1, 8\n"
        "  bnez $t3, 2f\n"
        "  nop\n"
        "  bnez $t4, 3f\n"
        "  nop\n"
        "  b 4f\n"
        "  lw $t6, 0($t0)\n"
        "2: bnez $t5, 4f\n"
        "  lb $t6, 0($t0)\n"
        "  b 4f\n"
        "  lbu $t6, 0($t0)\n"
        "3: bnez $t5, 4f\n"
        "  lh $t6, 0($t0)\n"
        "  lhu $t6, 0($t0)\n"
        "4: sll $t7, $a2, 5\n"
        "  srl $t8, $a2, 27\n"
        "  or $a2, $t7, $t8\n"
        "  b 8f\n"
        "  xor $a2, $a2, $t6\n"
        "5: bnez $t3, 6f\n"
        "  nop\n"
        "  bnez $t4, 7f\n"
        "  nop\n"
        "  sw $a2, 0($t0)\n"
        "  b 8f\n"
        "  addu $a2, $a2, $t9\n"
        "6: sb $a2, 0($t0)\n"
        "  b 8f\n"
        "  addu $a2, $a2, $t9\n"
        "7: b 8f\n"
        "  sh $a2, 0($t0)\n"
        "8: addiu $a1, $a1, -1\n"
        "  bnez $a1, 1b\n"
        "  nop\n"
        "  jr $ra\n"
        "  move $v0, $a2\n"
        "access_words_end:\n"
        ".set pop\n");
u32 access_words(const u32* list, u32 count, u32 sum);
void access_words_end(void);

typedef u32 (*access_t)(const u32*, u32, u32);

static NOINLINE u32 case_accesses(access_t run, u32 seed)
{
  static const u32 segments[4] = {0x00000000u, 0x80000000u, 0xA0000000u, 0x80000000u};
  u32 list[2 * 24];
  u32 pass, sum = seed;
  for (pass = 0; pass < 400u; pass++)
  {
    u32 i;
    for (i = 0; i < 24u; i++)
    {
      const u32 r = step(&seed);
      u32 how = (r >> 4) & 15u;
      const u32 align = (how & 2u) ? 0u : (how & 4u) ? 1u : 3u;
      const u32 at = (r >> 8) & 0x1FFFu;
      u32 address;
      switch (r & 15u)
      {
        case 0:
        case 1:
          address = 0x1F800100u + (at & 0xFFu);
          break;
        case 2:
          address = 0xBFC00200u + (at & 0xFFFu);
          how &= ~1u;
          break;
        case 3:
          address = 0x1F8010F0u; /* DPCR */
          how &= ~7u;
          break;
        default:
          address = segments[(r >> 22) & 3u] + ((r >> 24) & 3u) * 0x200000u + DATA + at;
          break;
      }
      list[i * 2] = address & ~align;
      list[i * 2 + 1] = how;
    }
    sum = run(list, 24u, sum);
  }
  for (pass = 0; pass < 0x2000u; pass += 4u)
    sum = ROTATE(sum, 3) + RAM32(DATA + pass);
  return sum;
}

/* Stores a word every 16 bytes with SR given, which isolates the cache with ISOLATED. There is no
 * stack then. */
#define ISOLATED 0x00010000u
static NOINLINE void store_words_with(u32 sr, u32 address, u32 count, u32 value)
{
  __asm__ volatile(".set push\n .set noreorder\n"
                   "  mtc0 %3, $12\n"
                   "  nop\n"
                   "  nop\n"
                   "1: sw %2, 0(%0)\n"
                   "  addiu %1, %1, -1\n"
                   "  bnez %1, 1b\n"
                   "  addiu %0, %0, 16\n"
                   "  mtc0 $zero, $12\n"
                   "  nop\n"
                   "  nop\n"
                   ".set pop\n"
                   : "+r"(address), "+r"(count)
                   : "r"(value), "r"(sr)
                   : "memory");
}

static void flush_icache(void)
{
  store_words_with(ISOLATED, 0, 256, 0);
}

static NOINLINE u32 copy_code(u32 to)
{
  const u32* from = (const u32*)access_words;
  const u32 size = (u32)access_words_end - (u32)access_words;
  u32 i;
  for (i = 0; i < size; i += 4u)
    MEM32(to + i) = from[i / 4u];
  return to;
}

/* addiu $v0, $a0, n; jr $ra; with the page around it written to in between */
static NOINLINE u32 case_written_code(void)
{
  u32 i, sum = 0;
  for (i = 0; i < 3000u; i++)
  {
    const u32 at = 0x80000000u + CODE + 0x1000u + (i & 7u) * 64u;
    if ((i % 3u) == 0)
    {
      MEM32(at) = 0x24820000u | (i & 0x7FFFu);
      MEM32(at + 4u) = 0x03E00008u;
      MEM32(at + 8u) = 0;
      flush_icache();
    }
    MEM32(at + 0x800u) = sum;
    if (MEM32(at))
      sum = ((u32(*)(u32))at)(ROTATE(sum, 1));
    sum ^= MEM32(0xA0000000u + CODE + 0x1800u + (i & 7u) * 64u);
  }
  return sum;
}

/* Stores whose code was compiled while the cache was not isolated: the first
 * bytes of RAM's and of the scratchpad's copy of it are at another address, so
 * that each is recompiled for what it stores to first. */
extern u32 store_loop[], store_loop_end[];
__asm__(".set push\n .set noreorder\n .globl store_loop\n .globl store_loop_end\n"
        "store_loop:\n"
        "  mtc0 $a0, $12\n"
        "  nop\n"
        "  nop\n"
        "1: sw $a3, 0($a1)\n"
        "  addiu $a2, $a2, -1\n"
        "  bnez $a2, 1b\n"
        "  addiu $a1, $a1, 4\n"
        "  mtc0 $zero, $12\n"
        "  nop\n"
        "  jr $ra\n"
        "  nop\n"
        "store_loop_end:\n"
        ".set pop\n");

static NOINLINE u32 case_isolated(void)
{
  static const u32 places[2] = {0x80000000u + DATA, 0x1F800100u};
  u32 i, k, n, wrong = 0;
  for (k = 0; k < 2u; k++)
  {
    const u32 code = 0x80000000u + CODE + 0x2000u + k * 0x100u;
    void (*const store)(u32, u32, u32, u32) = (void (*)(u32, u32, u32, u32))code;
    for (n = 0; n < (u32)(store_loop_end - store_loop); n++)
      MEM32(code + n * 4u) = store_loop[n];
    flush_icache();
    for (i = 0; i < 64u; i++)
    {
      store(0, places[k], 40, i + 1u);
      store(ISOLATED, places[k], 40, 0xBAD);
      for (n = 0; n < 40u; n++)
      {
        if (MEM32(places[k] + n * 4u) != i + 1u)
          wrong++;
      }
    }
  }
  return wrong;
}

static NOINLINE void copy_memory(u32* to, const u32* from, u32 count)
{
  do
  {
    const u32 a = from[0], b = from[1], c = from[2], d = from[3];
    from += 4;
    to[0] = a;
    to[1] = b;
    to[2] = c;
    to[3] = d;
    to += 4;
  } while (--count);
}

void test_main(void)
{
  u32 c, i;

  MEM32(0x1F801074u) = 0;
  MEM32(0x1F801060u) = 0x00000B88u;
  for (i = 0; i < 0x2000u; i += 4u)
    RAM32(DATA + i) = i * 0x01010101u;

  if (param_mode)
  {
    for (c = 0;; c++)
    {
      if (param_mode == 1)
        copy_memory((u32*)(0x80000000u + DATA), (const u32*)(0x80000000u + DATA + 0x8000u), 1024u);
      else
      {
        u32 k;
        for (k = 0; k < 64u; k++)
          copy_memory((u32*)0x1F800100u, (const u32*)0x9F800200u, 16u);
      }
      RAM32(0x300) = c;
    }
  }

  copy_code(0x80000000u + CODE);
  flush_icache();
  for (c = 0; c < NUM_CASES; c++)
  {
    u32 sum, cycles;
    MEM16(0x1F801124u) = 0x0200u; /* timer 2, an eighth of the clock */
    MEM16(0x1F801120u) = 0;
    if (c == 0)
      sum = case_accesses(access_words, param_seed * 2654435761u + 1u);
    else if (c == 1)
      sum = case_accesses((access_t)(0x80000000u + CODE), param_seed * 2654435761u + 7u);
    else if (c == 2)
      sum = case_written_code();
    else
      sum = case_isolated();
    cycles = MEM16(0x1F801120u);
    RAM32(0x100 + c * 4) = sum;
    RAM32(0x200 + c * 4) = cycles;
  }
  RAM32(0) = 0xC0FFEEu;
  for (;;)
    ;
}

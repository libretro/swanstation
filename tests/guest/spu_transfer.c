/* SPU RAM transfer test, run in place of the BIOS.
 *
 * Case 0 writes 32 words with DMA in blocks of 16 and reads them back the
 * same way. Case 1 reads them in one block of 32 words, twice what the
 * SPU's queue holds: as on the console the first 16 words are right and the
 * rest repeat the last halfword. Case 2 reads them in a block of 24, which
 * is longer than the queue too, though its number of words is not above the
 * queue's number of halfwords. Case 3 writes with DMA, stops the transfer at
 * once and starts another one at a different address, which nothing of the
 * first one may end up in. Case 4 writes through the data register. For case
 * n RAM[0x100 + n * 4] holds a checksum of what was read and
 * RAM[0x200 + n * 4] how many halfwords were wrong, which must be none.
 * RAM[0] is 0xC0FFEE when all cases ran. */
typedef unsigned int u32;
typedef unsigned short u16;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define IO16(a) (*(volatile u16*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define RAM16(a) (*(volatile u16*)(0xA0000000u + (a)))

#define SPU_ADDRESS 0x1DA6
#define SPU_DATA 0x1DA8
#define SPUCNT 0x1DAA
#define SPU_CONTROL 0x1DAC
#define SPUSTAT 0x1DAE

#define MODE_STOP 0x8000u
#define MODE_MANUAL 0x8010u
#define MODE_DMA_WRITE 0x8020u
#define MODE_DMA_READ 0x8030u

#define NUM_CASES 5
#define SRC 0x100000u
#define DST 0x110000u
#define HALFWORDS 64u
#define PATTERN(c, i) ((u16)(0x1357u * (c + 1u) + (i) * 0x0601u + param_seed))

static void set_mode(u32 mode)
{
  u32 i;
  IO16(SPUCNT) = (u16)mode;
  for (i = 0; i < 100000u && ((IO16(SPUSTAT) ^ mode) & 0x30u); i++)
  {
  }
}

static void wait_idle(void)
{
  u32 i;
  for (i = 0; i < 100000u && (IO16(SPUSTAT) & 0x0400u); i++)
  {
  }
}

static void dma(u32 address, u32 block_words, u32 blocks, u32 to_spu)
{
  u32 i;
  IO32(0x10C0) = address;
  IO32(0x10C4) = (blocks << 16) | block_words;
  IO32(0x10C8) = 0x01000200u | to_spu;
  for (i = 0; i < 1000000u && (IO32(0x10C8) & 0x01000000u); i++)
  {
  }
}

static void write_spu(u32 spu_address, u32 c)
{
  u32 i;
  for (i = 0; i < HALFWORDS; i++)
    RAM16(SRC + i * 2) = PATTERN(c, i);
  set_mode(MODE_STOP);
  IO16(SPU_ADDRESS) = (u16)(spu_address / 8u);
  set_mode(MODE_DMA_WRITE);
  dma(SRC, 16, HALFWORDS / 32u, 1);
}

static void read_spu(u32 spu_address, u32 block_words, u32 blocks)
{
  u32 i;
  for (i = 0; i < HALFWORDS; i++)
    RAM16(DST + i * 2) = 0xDEAD;
  set_mode(MODE_STOP);
  IO16(SPU_ADDRESS) = (u16)(spu_address / 8u);
  set_mode(MODE_DMA_READ);
  dma(DST, block_words, blocks, 0);
}

static void check(u32 c, u32 pattern, u32 count, u32 repeat_from)
{
  u32 i, sum = 0, wrong = 0;
  for (i = 0; i < count; i++)
  {
    const u16 got = RAM16(DST + i * 2);
    const u16 want = PATTERN(pattern, (i < repeat_from) ? i : (repeat_from - 1u));
    sum = sum * 31u + got;
    if (got != want)
      wrong++;
  }
  RAM32(0x100 + c * 4) = sum;
  RAM32(0x200 + c * 4) = wrong;
}

void test_main(void)
{
  u32 i;

  IO32(0x10F0) = 0x0FFFFFFFu; /* DPCR: all channels on */
  IO16(SPU_CONTROL) = 0x0004;

  write_spu(0x2000, 0);
  wait_idle();
  read_spu(0x2000, 16, 2);
  check(0, 0, HALFWORDS, HALFWORDS);

  read_spu(0x2000, 32, 1);
  check(1, 0, HALFWORDS, 32);

  read_spu(0x2000, 24, 1);
  check(2, 0, 48, 32);

  /* The last block is still in the queue when the transfer is stopped. */
  for (i = 0; i < HALFWORDS; i++)
  {
    RAM16(SRC + i * 2) = PATTERN(1, i);
    RAM16(SRC + 0x1000 + i * 2) = PATTERN(2, i);
  }
  set_mode(MODE_STOP);
  IO16(SPU_ADDRESS) = 0x3000 / 8;
  set_mode(MODE_DMA_WRITE);
  IO32(0x10C0) = SRC;
  IO32(0x10C4) = ((HALFWORDS / 32u) << 16) | 16u;
  IO32(0x10C8) = 0x01000201u;
  while (IO32(0x10C8) & 0x01000000u)
  {
  }
  IO16(SPUCNT) = MODE_STOP;
  IO16(SPU_ADDRESS) = 0x4000 / 8;
  set_mode(MODE_DMA_WRITE);
  dma(SRC + 0x1000, 16, HALFWORDS / 32u, 1);
  wait_idle();
  read_spu(0x3000, 16, 2);
  check(3, 1, HALFWORDS, HALFWORDS);
  i = RAM32(0x200 + 3 * 4);
  read_spu(0x4000, 16, 2);
  check(3, 2, HALFWORDS, HALFWORDS);
  RAM32(0x200 + 3 * 4) += i;

  set_mode(MODE_STOP);
  IO16(SPU_ADDRESS) = 0x5000 / 8;
  for (i = 0; i < 32; i++)
    IO16(SPU_DATA) = PATTERN(3, i);
  set_mode(MODE_MANUAL);
  wait_idle();
  read_spu(0x5000, 16, 1);
  check(4, 3, 32, 32);

  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

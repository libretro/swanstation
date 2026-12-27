/* SPU voice test, run in place of the BIOS.
 *
 * What voice 1 plays goes to a buffer in SPU RAM, 512 samples round and round.
 * Cases 0 to 5 play blocks of pseudo-random data and leave a checksum of the
 * first 300 samples in RAM[0x100 + n * 4]: the filters and shifts there are,
 * loud ones, the reserved filters, the reserved shifts, and the first two at
 * a pitch that goes through the interpolation table.
 * Cases 6 to 10 have a volume sweep's levels each time the other half of the
 * buffer is reached, only the upper bits of them: rising exponentially, and
 * with the phase inverted rising and falling, linearly and exponentially.
 * Case 11 has those of an envelope that rises exponentially.
 * RAM[0] is 0xC0FFEE when all cases ran. */
typedef unsigned int u32;
typedef unsigned short u16;
typedef short s16;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO16(a) (*(volatile u16*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define VOICE(r) IO16(0x1C10u + (r) * 2u)
#define SPUCNT IO16(0x1DAA)
#define SPUSTAT IO16(0x1DAE)

#define NUM_BLOCKS 20u
#define SAMPLE 0x2000u
#define NUM_LEVELS 12u

static u32 s_state;

static u32 next(void)
{
  s_state ^= s_state << 13;
  s_state ^= s_state >> 17;
  s_state ^= s_state << 5;
  return s_state >> 11;
}

static void delay(u32 n)
{
  while (n--)
    (void)SPUSTAT;
}

static void set_mode(u32 mode)
{
  SPUCNT = (u16)(0xC000u | mode);
  while ((SPUSTAT & 0x30u) != mode)
  {
  }
}

/* Halfwords a queue's length at a time */
static void write_spu(u32 address, const u16* data, u32 count)
{
  u32 i;
  set_mode(0);
  IO16(0x1DA6) = (u16)(address >> 3);
  while (count > 0)
  {
    for (i = 0; i < 32u && count > 0; i++, count--)
      IO16(0x1DA8) = *data++;
    set_mode(0x10u);
    while (SPUSTAT & 0x0400u)
    {
    }
    set_mode(0);
  }
}

static void read_spu(u32 address, u32 to, u32 blocks)
{
  set_mode(0);
  IO16(0x1DA6) = (u16)(address >> 3);
  set_mode(0x30u);
  *(volatile u32*)0xBF8010C0u = to;
  *(volatile u32*)0xBF8010C4u = (blocks << 16) | 16u;
  *(volatile u32*)0xBF8010C8u = 0x01000200u;
  while (*(volatile u32*)0xBF8010C8u & 0x01000000u)
  {
  }
  set_mode(0);
}

static void wait_half(u32 half)
{
  while (((SPUSTAT >> 11) & 1u) != half)
  {
  }
}

static void key_off(void)
{
  VOICE(5) = 0;
  IO16(0x1D8C) = 2u;
  delay(4000);
  IO16(0x1D8C) = 0;
}

static u32 play(u32 c)
{
  static const unsigned char headers[4][8] = {
    {0x00, 0x15, 0x26, 0x37, 0x48, 0x0C, 0x19, 0x2B},
    {0x10, 0x21, 0x32, 0x40, 0x31, 0x22, 0x11, 0x41},
    {0x53, 0x64, 0x75, 0x86, 0x97, 0xA3, 0xC2, 0xF1},
    {0x0D, 0x1E, 0x2F, 0x3D, 0x4E, 0x0F, 0x2D, 0x1F}};
  static u16 data[NUM_BLOCKS * 8u];
  volatile s16* const got = (volatile s16*)0xA0020000u;
  const u32 set = (c < 4u) ? c : (c - 4u);
  u32 i, k, first, sum = 0;

  s_state = 0x1234567u * (c + 1u);
  for (i = 0; i < NUM_BLOCKS; i++)
  {
    data[i * 8u] = headers[set][i & 7u] | ((i == NUM_BLOCKS - 1u) ? 0x0300u : 0u);
    for (k = 1; k < 8u; k++)
      data[i * 8u + k] = (u16)next();
  }
  key_off();
  write_spu(SAMPLE, data, NUM_BLOCKS * 8u);
  VOICE(0) = VOICE(1) = 0;
  VOICE(2) = (c < 4u) ? 0x1000u : 0x1300u;
  VOICE(3) = SAMPLE >> 3;
  VOICE(4) = 0x000Fu;
  VOICE(5) = 0x1FC0u;

  /* From the start of the buffer, each half read while the other is written */
  wait_half(1);
  wait_half(0);
  IO16(0x1D88) = 2u;
  wait_half(1);
  read_spu(0x800u, 0x20000u, 8u);
  wait_half(0);
  read_spu(0xA00u, 0x20200u, 8u);

  for (first = 0; first < 100u && got[first] == 0; first++)
  {
  }
  for (i = 0; i < 300u; i++)
    sum = ((sum << 5) | (sum >> 27)) ^ (u16)got[first + i];
  return sum;
}

void test_main(void)
{
  static const u16 sweeps[5][2] = {
    {0x0000u, 0xC030u}, {0x0000u, 0x9030u}, {0x4000u, 0xB030u}, {0x0000u, 0xD030u}, {0x4000u, 0xF030u}};
  u32 n, i;

  *(volatile u32*)0xBF801014u = 0x200931E1u;
  *(volatile u32*)0xBF8010F0u = 0x000B0000u;
  SPUCNT = 0;
  IO16(0x1D80) = IO16(0x1D82) = IO16(0x1D84) = IO16(0x1D86) = 0;
  IO16(0x1D90) = IO16(0x1D92) = IO16(0x1D94) = IO16(0x1D96) = IO16(0x1D98) = IO16(0x1D9A) = 0;
  IO16(0x1DAC) = 4u;
  set_mode(0);

  for (n = 0; n < 6u; n++)
    RAM32(0x100u + n * 4u) = play(n);

  for (; n < 12u; n++)
  {
    u32 sum = 0, level = 0;
    if (n < 11u)
    {
      VOICE(0) = sweeps[n - 6u][0];
      delay(2000);
    }
    else
    {
      key_off();
      VOICE(4) = 0xB00Fu; /* rate 48, exponential */
      VOICE(5) = 0x1FC0u;
    }
    wait_half(1);
    wait_half(0);
    if (n < 11u)
      VOICE(0) = sweeps[n - 6u][1];
    else
      IO16(0x1D88) = 2u;
    for (i = 0; i < NUM_LEVELS; i++)
    {
      wait_half(1);
      wait_half(0);
      wait_half(1);
      wait_half(0);
      level = (n < 11u) ? IO16(0x1E04) : VOICE(6);
      sum   = sum * 31u + ((level + 0x100u) >> 9);
    }
    RAM32(0x100u + n * 4u) = sum;
    RAM32(0x200u + n * 4u) = level >> 9;
  }
  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

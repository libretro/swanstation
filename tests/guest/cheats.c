/* What cheat codes are tested on, run in place of the BIOS: words at
 * RAM[0x1000 + n * 4] that count up from 0x11223300, more pseudo-random
 * ones from RAM[0x2000] on if param_mode is set, and 0xC0FFEE in RAM[0]. The
 * codes leave their results at RAM[0x100] (see tests/cheats.txt). */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))

void test_main(void)
{
  u32 i, r = param_seed * 2654435761u + 1u;
  for (i = 0; i < 0x400u; i++)
    RAM32(0x1000u + i * 4u) = 0x11223300u + i;
  for (i = 0; param_mode && i < 0x400u; i++)
  {
    r ^= r << 13;
    r ^= r >> 17;
    r ^= r << 5;
    /* few different values, so that comparisons are true often enough */
    RAM32(0x2000u + i * 4u) = r & 0x81018181u;
  }
  RAM32(0) = 0xC0FFEEu;
  for (;;)
  {
  }
}

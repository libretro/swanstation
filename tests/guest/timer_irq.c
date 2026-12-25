/* Timer interrupt test, run in place of the BIOS.
 *
 * Has timer 2 reach its target after 1 to 8 ticks, over and over, with the
 * interrupt at the target on, and reads it as it goes. RAM[0] counts the
 * times round, which only goes up as long as the CPU gets to run. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))

void test_main(void)
{
  u32 i, n = 0, sum = 0;

  for (;;)
  {
    IO32(0x1128) = 1u + (n & 7u);  /* target */
    IO32(0x1124) = 0x0058u;        /* back to 0 at the target, interrupt there, every time */
    for (i = 0; i < 100u; i++)
      sum += IO32(0x1120);
    IO32(0x1070) = 0;              /* acknowledged */
    RAM32(4) = sum;
    RAM32(0) = ++n;
  }
}

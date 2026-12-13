/* GPU save state test, run in place of the BIOS.
 *
 * Mode 1 starts a flat poly-line and leaves it waiting for its terminator;
 * mode 0 leaves the GPU idle. Either way the GPU FIFO is then empty, so the
 * GPU section has a fixed layout for a test to patch. When RAM[0x200] becomes
 * nonzero (a patched state sets it) a terminator is written, which draws
 * whatever poly-line the loaded state holds. RAM[0x204] marks the RAM image;
 * RAM[0] counts loops. */
typedef unsigned int u32;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define IO32(a) (*(volatile u32*)(0xBF800000u + (a)))
#define RAM32(a) (*(volatile u32*)(0xA0000000u + (a)))
#define GP0(v) (IO32(0x1810) = (v))
#define GP1(v) (IO32(0x1814) = (v))

void test_main(void)
{
  GP1(0x00000000u);
  GP0(0xE3000000u);
  GP0(0xE4077FFFu);
  RAM32(0) = 0;
  RAM32(0x200) = 0;
  RAM32(0x204) = 0x47505553u;

  if (param_mode == 1)
  {
    GP0(0x48FFFFFFu);
    GP0(0x00100010u);
    GP0(0x00200040u);
    GP0(0x00400020u);
  }

  while (RAM32(0x200) == 0)
    RAM32(0)++;

  GP0(0x55555555u);
  for (;;)
    RAM32(0)++;
}

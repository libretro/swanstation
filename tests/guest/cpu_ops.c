/* Pseudo-random programs for the CPU, run in place of the BIOS.
 *
 * Every program is put somewhere else in RAM, runs once with pseudo-random
 * registers, and is followed by a look at every register, at HI and LO, the
 * memory it wrote to and the exceptions it raised. Each case leaves a checksum
 * of all its programs in RAM[0x100 + n * 4], and RAM[0] is 0xC0FFEE when all
 * of them ran:
 *   0  arithmetic, shifts, multiplication and division
 *   1  loads and stores with it, what is loaded being used too early or
 *      written over before it arrives, and words that are not aligned
 *   2  branches and jumps, with and without a link
 *   3  branches in the delay slots of others
 *   4  exceptions: overflows, SYSCALL, BREAK and instructions there are none
 *      of, in delay slots as well
 *   5  coprocessor 0's registers, the GTE's and its commands
 *   6  commands the GTE does not have
 *   7  all of it
 *   8  isolating the cache in code that does not use memory, and code that
 *      writes over itself, in delay slots as well
 *   9  branches on registers that a load just before them or their delay slot
 *      changes, which they do not see
 *  10  coprocessor 0's breakpoint on an instruction: it is raised before the
 *      instruction, which then runs once
 *  11  code outside of the instruction cache that writes over what is right
 *      ahead of it: all but the next instruction is new */
typedef unsigned int u32;
typedef unsigned char u8;

__attribute__((section(".params"))) const volatile u32 param_seed = 1;
__attribute__((section(".params"))) const volatile u32 param_mode = 0;

#define MEM32(a) (*(volatile u32*)(a))
#define RAM32(a) MEM32(0xA0000000u + (a))

#define NUM_CASES 12
#define PROGRAMS 220
#define LENGTH 48
#define NOINLINE __attribute__((noinline))

#define EXCEPTION_SUM 0x400u /* what the exception handler makes of all exceptions */
#define SAVED 0x420u         /* the caller's registers */
#define REGS 0x500u          /* the program's 32 registers, then HI and LO */
#define DATA 0x600u          /* 256 bytes it reads and writes */
#define CODE 0x10000u
#define CODE_SIZE 0x200u

/* Exceptions go to RAM. Breakpoints have a vector of their own, 0x40 before the others'. The taken
 * branch in CAUSE is left out: compiled code does not say. */
__asm__(".set push\n .set noreorder\n .set noat\n .globl vectors\n .globl vectors_end\n .globl run_program\n"
        "vectors:\n"
        "  lui $k0, 0xA000\n"
        "  mfc0 $k1, $14\n"
        "  nop\n"
        "  sw $k1, 0x408($k0)\n"
        "  lw $k1, 0x40C($k0)\n"
        "  mtc0 $zero, $7\n"
        "  addiu $k1, $k1, 1\n"
        "  sw $k1, 0x40C($k0)\n"
        "  lw $k0, 0x408($k0)\n"
        "  nop\n"
        "  jr $k0\n"
        "  .word 0x42000010\n"
        "  .space 0x80 - 0x40 - 48\n"
        "  lui $k0, 0xA000\n"
        "  sw $t0, 0x404($k0)\n"
        "  lw $k1, 0x400($k0)\n"
        "  mfc0 $t0, $13\n"
        "  sll $k1, $k1, 1\n"
        "  sll $t0, $t0, 2\n"
        "  xor $k1, $k1, $t0\n"
        "  mfc0 $t0, $14\n"
        "  nop\n"
        "  addu $k1, $k1, $t0\n"
        "  sw $k1, 0x400($k0)\n"
        "  mfc0 $k1, $14\n"
        "  lw $t0, 0x404($k0)\n"
        "  addiu $k1, $k1, 4\n"
        "  jr $k1\n"
        "  .word 0x42000010\n"
        "vectors_end:\n"
        /* void run_program(u32 code): every register comes from RAM[REGS] and goes back there. The
         * program ends with a jump to k1, which is not its own. */
        "run_program:\n"
        "  lui $k0, 0xA000\n"
        "  sw $s0, 0x420($k0)\n"
        "  sw $s1, 0x424($k0)\n"
        "  sw $s2, 0x428($k0)\n"
        "  sw $s3, 0x42C($k0)\n"
        "  sw $s4, 0x430($k0)\n"
        "  sw $s5, 0x434($k0)\n"
        "  sw $s6, 0x438($k0)\n"
        "  sw $s7, 0x43C($k0)\n"
        "  sw $gp, 0x440($k0)\n"
        "  sw $sp, 0x444($k0)\n"
        "  sw $fp, 0x448($k0)\n"
        "  sw $ra, 0x44C($k0)\n"
        "  move $k1, $a0\n"
        "  lw $t0, 0x580($k0)\n"
        "  lw $t1, 0x584($k0)\n"
        "  mthi $t0\n"
        "  mtlo $t1\n"
        "  .irp r, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,28,29,30,31\n"
        "  lw $\\r, 0x500 + 4 * \\r($k0)\n"
        "  .endr\n"
        "  jr $k1\n"
        "  nop\n"
        ".globl program_done\n"
        "program_done:\n"
        "  lui $k0, 0xA000\n"
        "  .irp r, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,28,29,30,31\n"
        "  sw $\\r, 0x500 + 4 * \\r($k0)\n"
        "  .endr\n"
        "  mfhi $t0\n"
        "  mflo $t1\n"
        "  sw $t0, 0x580($k0)\n"
        "  sw $t1, 0x584($k0)\n"
        "  sw $zero, 0x500($k0)\n"
        "  lw $s0, 0x420($k0)\n"
        "  lw $s1, 0x424($k0)\n"
        "  lw $s2, 0x428($k0)\n"
        "  lw $s3, 0x42C($k0)\n"
        "  lw $s4, 0x430($k0)\n"
        "  lw $s5, 0x434($k0)\n"
        "  lw $s6, 0x438($k0)\n"
        "  lw $s7, 0x43C($k0)\n"
        "  lw $gp, 0x440($k0)\n"
        "  lw $sp, 0x444($k0)\n"
        "  lw $fp, 0x448($k0)\n"
        "  lw $ra, 0x44C($k0)\n"
        "  nop\n"
        "  jr $ra\n"
        "  nop\n"
        ".set pop\n");
extern const u32 vectors[], vectors_end[];
void run_program(u32 code);
void program_done(void);

static NOINLINE u32 step(u32* state)
{
  u32 v = *state;
  v ^= v << 13;
  v ^= v >> 17;
  v ^= v << 5;
  *state = v;
  return v;
}

#define R_TYPE(funct, rs, rt, rd, sa) (((rs) << 21) | ((rt) << 16) | ((rd) << 11) | ((sa) << 6) | (funct))
#define I_TYPE(op, rs, rt, imm) (((u32)(op) << 26) | ((rs) << 21) | ((rt) << 16) | ((imm) & 0xFFFFu))

/* A register the program may use. k0 and k1 are not, $25 is where its memory is, and $24 where it ends. */
static NOINLINE u32 any_reg(u32* seed)
{
  const u32 r = (step(seed) >> 7) & 31u;
  return (r >= 24u && r <= 27u) ? 0u : r;
}

static NOINLINE u32 arithmetic(u32* seed)
{
  static const u8 functs[22] = {0, 2, 3, 4, 6, 7, 16, 17, 18, 19, 24, 25, 26, 27, 33, 35, 36, 37, 38, 39, 42, 43};
  static const u8 ops[7] = {9, 10, 11, 12, 13, 14, 15};
  const u32 rs = any_reg(seed), rt = any_reg(seed), rd = any_reg(seed), r = step(seed);
  if (r & 0x10000000u)
    return I_TYPE(ops[(r >> 16) % 7u], rs, rd, r);
  return R_TYPE(functs[(r >> 16) % 22u], rs, rt, rd, r & 31u);
}

static NOINLINE u32 memory(u32* seed)
{
  static const u8 ops[12] = {32, 33, 34, 35, 36, 37, 38, 40, 41, 42, 43, 46};
  static const u8 masks[12] = {3, 2, 3, 0, 3, 2, 3, 3, 2, 3, 0, 3};
  const u32 rt = any_reg(seed), r = step(seed), n = (r >> 16) % 12u;
  return I_TYPE(ops[n], 25u, rt, r & (0xFCu | masks[n]));
}

static NOINLINE u32 exception(u32* seed)
{
  const u32 rs = any_reg(seed), rt = any_reg(seed), rd = any_reg(seed), r = step(seed);
  switch ((r >> 16) & 7u)
  {
    case 0:
      return R_TYPE(12, 0, 0, 0, r & 31u); /* SYSCALL */
    case 1:
      return R_TYPE(13, 0, 0, 0, r & 31u); /* BREAK */
    case 2:
      return R_TYPE(1, rs, rt, rd, 0);
    case 3:
      return I_TYPE(20, rs, rt, r);
    case 4:
      return I_TYPE(8, rs, rd, r);
    case 5:
      return R_TYPE(34, rs, rt, rd, 0);
    default:
      return R_TYPE(32, rs, rt, rd, 0);
  }
}

static NOINLINE u32 coprocessor(u32* seed, u32 all_commands)
{
  static const u8 commands[22] = {0x01, 0x06, 0x0C, 0x10, 0x11, 0x12, 0x13, 0x14, 0x16, 0x1B, 0x1C,
                                  0x1E, 0x20, 0x28, 0x29, 0x2A, 0x2D, 0x2E, 0x30, 0x3D, 0x3E, 0x3F};
  static const u8 cop0_regs[4] = {3, 5, 9, 11};
  const u32 rt = any_reg(seed), r = step(seed);
  const u32 reg = (r >> 16) & 31u;
  switch ((r >> 24) & 15u)
  {
    case 0:
    case 1:
    case 2:
      return 0x48000000u | (rt << 16) | (reg << 11); /* MFC2 */
    case 3:
      return 0x48400000u | (rt << 16) | (reg << 11); /* CFC2 */
    case 4:
    case 5:
    case 6:
      return 0x48800000u | (rt << 16) | (reg << 11); /* MTC2 */
    case 7:
      return 0x48C00000u | (rt << 16) | (reg << 11); /* CTC2 */
    case 8:
      return I_TYPE(50, 25u, reg, r & 0xFCu); /* LWC2 */
    case 9:
      return I_TYPE(58, 25u, reg, r & 0xFCu); /* SWC2 */
    case 10:
      return 0x40000000u | (rt << 16) | (cop0_regs[reg & 3u] << 11); /* MFC0 */
    case 11:
      return 0x40800000u | (rt << 16) | (cop0_regs[reg & 3u] << 11); /* MTC0 */
    case 12:
      return 0x40000000u | (rt << 16) | (((reg & 1u) ? 12u : 15u) << 11); /* SR and PRID */
    default:
      return 0x4A000000u | (r & 0x01FFFFC0u) | (all_commands ? (r & 0x3Fu) : commands[reg % 22u]);
  }
}

/* None of them goes back. */
static NOINLINE u32 branch(u32* seed, u32 address)
{
  const u32 rs = any_reg(seed), rt = any_reg(seed), r = step(seed);
  const u32 ahead = 1u + ((r >> 8) & 3u);
  switch ((r >> 16) & 15u)
  {
    case 0:
      return 0x08000000u | (((address >> 2) + ahead + 1u) & 0x03FFFFFFu);
    case 1:
      return 0x0C000000u | (((address >> 2) + ahead + 1u) & 0x03FFFFFFu);
    case 2:
    case 3:
      return I_TYPE(4, rs, rt, ahead);
    case 4:
    case 5:
      return I_TYPE(5, rs, rt, ahead);
    case 6:
      return I_TYPE(6, rs, 0, ahead);
    case 7:
      return I_TYPE(7, rs, 0, ahead);
    case 8:
      return I_TYPE(4, 0, 0, ahead);
    case 9:
      return I_TYPE(1, 0, 1, ahead);
    default:
      /* BLTZ, BGEZ and the same with a link; what else is in the field does not count */
      return I_TYPE(1, rs, ((r >> 20) & 1u) | ((r & 1u) ? 16u : 0u), ahead);
  }
}

static NOINLINE u32 plain(u32* seed, u32 kind)
{
  const u32 r = step(seed) >> 9;
  switch (kind)
  {
    case 1:
      return (r & 1u) ? memory(seed) : arithmetic(seed);
    case 4:
      return (r & 3u) ? arithmetic(seed) : exception(seed);
    case 5:
    case 6:
      return (r & 3u) ? coprocessor(seed, kind == 6u) : arithmetic(seed);
    case 7:
      switch (r & 7u)
      {
        case 0:
          return exception(seed);
        case 1:
        case 2:
          return coprocessor(seed, 1);
        case 3:
        case 4:
          return memory(seed);
        default:
          return arithmetic(seed);
      }
    default:
      return arithmetic(seed);
  }
}

/* Gives where it ends. */
static NOINLINE u32 write_program(u32* seed, u32 kind, u32 address)
{
  const u32 done = (u32)&program_done;
  const u32 branches = kind == 2u || kind == 3u || kind == 4u || kind == 7u;
  u32 i, end;
  for (i = 0; i < LENGTH; i++)
  {
    const u32 r = step(seed) >> 11;
    u32 word;
    if (branches && (r & 3u) == 0)
    {
      if (r & 0x7Cu)
        word = branch(seed, address);
      else /* JR or JALR to any register */
        word = (r & 0x80u) ? R_TYPE(8, 24, 0, 0, 0) : R_TYPE(9, 24, 0, any_reg(seed), 0);
      if (kind != 3u)
      {
        MEM32(address | 0xA0000000u) = word;
        address += 4u;
        word = plain(seed, kind);
        i++;
      }
    }
    else
      word = plain(seed, kind);
    MEM32(address | 0xA0000000u) = word;
    address += 4u;
  }
  /* as far as branches can go */
  end = address;
  for (i = 0; i < 12u; i++, address += 4u)
    MEM32(address | 0xA0000000u) = 0;
  MEM32(address | 0xA0000000u) = I_TYPE(15, 0, 27, done >> 16);
  MEM32((address + 4u) | 0xA0000000u) = I_TYPE(13, 27, 27, done);
  MEM32((address + 8u) | 0xA0000000u) = R_TYPE(8, 27, 0, 0, 0);
  MEM32((address + 12u) | 0xA0000000u) = 0;
  return end;
}

static NOINLINE u32 case_programs(u32 kind, u32 seed, u32* code)
{
  u32 pass, i, end, sum = kind;
  for (pass = 0; pass < PROGRAMS; pass++)
  {
    const u32 address = 0x80000000u | *code;
    *code += CODE_SIZE;
    end = write_program(&seed, kind, address);
    for (i = 0; i < 34u; i++)
    {
      const u32 r = step(&seed);
      const u32 how = step(&seed) & 7u;
      RAM32(REGS + i * 4u) = (how == 0) ? 0u : (how == 1u) ? 0x80000000u : (how == 2u) ? 0xFFFFFFFFu :
                             (how < 5u) ? (r & 0xFFu) : r;
    }
    RAM32(REGS + 24u * 4u) = end;
    RAM32(REGS + 25u * 4u) = 0x80000000u + DATA;
    if ((pass & 15u) == 0)
    {
      for (i = 0; i < 64u; i++)
        RAM32(DATA + i * 4u) = step(&seed);
    }
    RAM32(EXCEPTION_SUM) = 0;
    run_program(address);
    for (i = 0; i < 34u; i++)
      sum = ((sum << 5) | (sum >> 27)) + RAM32(REGS + i * 4u);
    for (i = 0; i < 64u; i++)
      sum = ((sum << 5) | (sum >> 27)) + RAM32(DATA + i * 4u);
    sum = ((sum << 5) | (sum >> 27)) + RAM32(EXCEPTION_SUM);
    if (param_mode)
      RAM32(0x700u + ((kind * PROGRAMS + pass) & 0x1FFFu) * 4u) = sum;
  }
  return sum;
}

static NOINLINE u32 case_changes(u32 address)
{
  /* a0 comes back as the sum of what it was turned into in seven registers before the cache was isolated */
  static const u32 isolate[] = {
    I_TYPE(9, 4, 8, 1),  I_TYPE(9, 8, 9, 2),      I_TYPE(9, 9, 10, 3),       I_TYPE(9, 10, 11, 4),
    I_TYPE(9, 11, 12, 5), I_TYPE(9, 12, 13, 6),   I_TYPE(9, 13, 14, 7),      I_TYPE(15, 0, 3, 0x4001),
    0x40836000u,          I_TYPE(15, 0, 3, 0x4000), R_TYPE(33, 8, 9, 2, 0),  R_TYPE(33, 2, 10, 2, 0),
    0x40836000u,          R_TYPE(33, 2, 11, 2, 0), R_TYPE(33, 2, 12, 2, 0),  R_TYPE(33, 2, 13, 2, 0),
    R_TYPE(8, 31, 0, 0, 0), R_TYPE(33, 2, 14, 2, 0)};
  /* a1 is written over the instruction at a2, which is the first one here */
  static const u32 in_return[] = {I_TYPE(9, 4, 2, 1), R_TYPE(8, 31, 0, 0, 0), I_TYPE(43, 6, 5, 0)};
  static const u32 in_branch[] = {I_TYPE(9, 4, 2, 1), I_TYPE(5, 4, 0, 2), I_TYPE(43, 6, 5, 0),
                                  I_TYPE(9, 2, 2, 0x100), R_TYPE(8, 31, 0, 0, 0), 0};
  static const u32 in_jump[] = {I_TYPE(9, 4, 2, 1), I_TYPE(4, 0, 0, 2), I_TYPE(43, 6, 5, 0),
                                I_TYPE(9, 2, 2, 0x100), R_TYPE(8, 31, 0, 0, 0), 0};
  static const u32* const codes[4] = {isolate, in_return, in_branch, in_jump};
  static const u8 sizes[4] = {18, 3, 6, 6};
  u32 i, j, sum = 0;

  for (i = 0; i < 4u; i++)
  {
    /* not through the instruction cache, which would still have what was there before */
    const u32 where = 0xA0000000u | (address + i * 0x100u);
    u32 (*const run)(u32, u32, u32) = (u32(*)(u32, u32, u32))where;
    for (j = 0; j < sizes[i]; j++)
      MEM32(where + j * 4u) = codes[i][j];
    for (j = 0; j < 12u; j++)
      sum = sum * 0x1000193u + run((j & 3u) * 0x10u, I_TYPE(9, 4, 2, j * 7u), where);
  }
  return sum;
}

static NOINLINE u32 case_compared(u32 address)
{
  static const u32 branches[6] = {I_TYPE(4, 4, 5, 2), I_TYPE(5, 4, 5, 2), I_TYPE(6, 4, 0, 2),
                                  I_TYPE(7, 4, 0, 2), I_TYPE(1, 4, 0, 2), I_TYPE(1, 4, 1, 2)};
  static const int values[5][3] = {{5, 5, 6}, {5, 6, 5}, {6, 5, 5}, {-3, 0, 4}, {1, 1, -1}};
  u32 i, j, sum = 0;
  for (i = 0; i < 6u * 7u; i++, address += 0x40u)
  {
    /* 1 and 2 change one of them in the delay slot, 3 and 4 load it before, 5 and 6 in the delay slot
     * of a jump to the branch */
    const u32 how = i / 6u;
    const u32 reg = (how & 1u) ? 4u : 5u;
    u32 (*const run)(u32, u32, u32) = (u32(*)(u32, u32, u32))(0x80000000u | address);
    RAM32(address)       = I_TYPE(15, 0, 8, 0xA000);
    RAM32(address + 4u)  = I_TYPE(9, 0, 2, 1);
    RAM32(address + 8u)  = (how >= 5u) ? I_TYPE(4, 0, 0, 1) : 0;
    RAM32(address + 12u) = (how >= 3u) ? I_TYPE(35, 8, reg, DATA) : 0;
    RAM32(address + 16u) = branches[i % 6u];
    RAM32(address + 20u) = (how == 1u || how == 2u) ? I_TYPE(9, 6, reg, 0) : 0;
    RAM32(address + 24u) = I_TYPE(9, 2, 2, 0x10);
    RAM32(address + 28u) = R_TYPE(8, 31, 0, 0, 0);
    RAM32(address + 32u) = R_TYPE(33, 2, 4, 2, 0);
    for (j = 0; j < 5u; j++)
    {
      RAM32(DATA) = (u32)values[j][2];
      sum         = sum * 0x1000193u + run((u32)values[j][0], (u32)values[j][1], (u32)values[j][2]);
    }
  }
  return sum;
}

/* A loop whose instructions each add something else to v0, with the breakpoint on one of them. */
static NOINLINE u32 case_breakpoint(u32 address)
{
  static const u32 loop[8] = {
    I_TYPE(9, 0, 2, 0),    /* li v0, 0 */
    I_TYPE(9, 2, 2, 1),    /* addiu v0, v0, 1 */
    I_TYPE(9, 2, 2, 0x10), /* addiu v0, v0, 0x10 */
    I_TYPE(9, 4, 4, -1),   /* addiu a0, a0, -1 */
    I_TYPE(5, 4, 0, -4),   /* bnez a0, back to the first addition */
    I_TYPE(9, 2, 2, 0x100),
    R_TYPE(8, 31, 0, 0, 0),
    0};
  u32 (*const run)(u32) = (u32(*)(u32))(0x80000000u | address);
  u32 i, sum = 0;
  for (i = 0; i < 8u; i++)
    RAM32(address + i * 4u) = loop[i];
  for (i = 1; i < 6u; i++)
  {
    RAM32(0x408) = 0;
    RAM32(0x40C) = 0;
    __asm__ volatile("mtc0 %0, $3\n mtc0 %1, $11\n mtc0 %2, $7\n nop\n"
                     : : "r"(0x80000000u | (address + i * 4u)), "r"(0xFFFFFFFFu), "r"(0x81800000u | 0x40000000u));
    sum = sum * 0x1000193u + run(5);
    __asm__ volatile("mtc0 $0, $7\n nop\n");
    /* once, because the handler turns it off; in a delay slot, EPC is the branch */
    sum = sum * 0x1000193u + RAM32(0x408) - address;
    sum = sum * 0x1000193u + RAM32(0x40C);
  }
  return sum;
}

static NOINLINE u32 case_ahead(u32 address)
{
  u32 i, j, sum = 0;
  for (i = 1; i < 7u; i++, address += 0x40u)
  {
    /* sw a1, i * 4(a0), then six additions with one of them written over */
    u32 (*const run)(u32, u32) = (u32(*)(u32, u32))(0xA0000000u | address);
    for (j = 0; j < 4u; j++)
    {
      u32 k;
      RAM32(address)      = I_TYPE(9, 0, 2, 0);
      RAM32(address + 4u) = I_TYPE(43, 4, 5, i * 4u);
      for (k = 0; k < 6u; k++)
        RAM32(address + 8u + k * 4u) = I_TYPE(9, 2, 2, 1u << k);
      RAM32(address + 32u) = R_TYPE(8, 31, 0, 0, 0);
      RAM32(address + 36u) = I_TYPE(9, 2, 2, 0x40);
      sum = sum * 0x1000193u + run(0xA0000004u + address, I_TYPE(9, 2, 2, 0x100u * (j + 1u)));
      sum = sum * 0x1000193u + run(0xA0000004u + address, I_TYPE(9, 2, 2, 0x100u * (j + 2u)));
    }
  }
  return sum;
}

void test_main(void)
{
  const u32 seed = param_seed * 0x9E3779B9u;
  u32 code = CODE;
  u32 i;

  __asm__ volatile("mtc0 %0, $12\n nop\n nop\n" : : "r"(0x40000000u));
  for (i = 0; i < (u32)(vectors_end - vectors); i++)
    RAM32(0x40u + i * 4u) = vectors[i];
  /* the first look at every register of the GTE is not the first write */
  for (i = 0; i < NUM_CASES; i++)
    RAM32(0x100u + i * 4u) = 0;

  for (i = 0; i < 8u; i++)
    RAM32(0x100u + i * 4u) = case_programs(i, seed + i * 0x01000193u, &code);
  RAM32(0x100u + 8u * 4u) = case_changes(code);
  RAM32(0x100u + 9u * 4u) = case_compared(code + 0x800u);
  RAM32(0x100u + 10u * 4u) = case_breakpoint(code + 0x400u);
  RAM32(0x100u + 11u * 4u) = case_ahead(code + 0x1400u);
  RAM32(0) = 0xC0FFEE;
  for (;;)
    ;
}

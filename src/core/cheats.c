#include "cheats.h"

#include <stdlib.h>
#include <string.h>

#include "bus.h"
#include "c_bridge.h"
#include "system.h"
#include "common/log.h"
#include "controller.h"
#include "cpu_core.h"
#include "pad.h"

/* An instruction is the code, 24 bits of address and 32 of value. The values
 * of most are for the width in their name. */
#define CODE_NOP                      0x00
#define CODE_INCREMENT16              0x10
#define CODE_DECREMENT16              0x11
#define CODE_SCRATCHPAD_WRITE16       0x1F
#define CODE_INCREMENT8               0x20
#define CODE_DECREMENT8               0x21
#define CODE_WRITE8                   0x30
#define CODE_BIT_SET8                 0x31
#define CODE_BIT_CLEAR8               0x32
#define CODE_SLIDE                    0x50
#define CODE_REGISTERS                0x51
#define CODE_REGISTERS_COMPARE        0x52
#define CODE_IMPROVED_SLIDE           0x53
#define CODE_INCREMENT32              0x60
#define CODE_DECREMENT32              0x61
#define CODE_WRITE16                  0x80
#define CODE_BIT_SET16                0x81
#define CODE_BIT_CLEAR16              0x82
#define CODE_WRITE32                  0x90
#define CODE_BIT_SET32                0x91
#define CODE_BIT_CLEAR32              0x92
#define CODE_EQUAL32                  0xA0
#define CODE_NOT_EQUAL32              0xA1
#define CODE_LESS32                   0xA2
#define CODE_GREATER32                0xA3
#define CODE_SKIP_IF_NOT_EQUAL32      0xA4
#define CODE_SCRATCHPAD_WRITE32       0xA5
#define CODE_WRITE_IF_MATCH16         0xA6
#define CODE_WRITE_IF_MATCH_RESTORE16 0xA7
#define CODE_SKIP_IF_NOT_EQUAL16      0xC0
#define CODE_DELAY_ACTIVATION         0xC1
#define CODE_MEMORY_COPY              0xC2
#define CODE_SKIP_IF_NOT_LESS8        0xC3
#define CODE_SKIP_IF_NOT_GREATER8     0xC4
#define CODE_SKIP_IF_NOT_LESS16       0xC5
#define CODE_SKIP_IF_NOT_GREATER16    0xC6
#define CODE_EQUAL16                  0xD0
#define CODE_NOT_EQUAL16              0xD1
#define CODE_LESS16                   0xD2
#define CODE_GREATER16                0xD3
#define CODE_COMPARE_BUTTONS          0xD4
#define CODE_SKIP_IF_BUTTONS_NOT_EQUAL 0xD5
#define CODE_SKIP_IF_BUTTONS_EQUAL    0xD6
#define CODE_BIT_COMPARE_BUTTONS      0xD7
#define CODE_EQUAL8                   0xE0
#define CODE_NOT_EQUAL8               0xE1
#define CODE_LESS8                    0xE2
#define CODE_GREATER8                 0xE3
#define CODE_BITS_SET8                0xE4 /* these two only as conditions of F6 */
#define CODE_BITS_CLEAR8              0xE5
#define CODE_FORCE_RANGE8             0xF0
#define CODE_FORCE_RANGE_LIMITS16     0xF1
#define CODE_FORCE_RANGE_ROLL16       0xF2
#define CODE_FORCE_RANGE16            0xF3
#define CODE_FIND_AND_REPLACE         0xF4
#define CODE_SWAP16                   0xF5
#define CODE_MULTI_CONDITIONALS       0xF6

/* The value of F6 says what it is. The low byte of the first two is the number
 * of conditions that follow. */
#define MULTI_IS_IF(value)            (((value) & 0xFFFFFF00u) == 0x1F000000u)
#define MULTI_IS_ELSE_IF(value)       (((value) & 0xFFFFFF00u) == 0xE15E1F00u)
#define MULTI_ELSE                    0xE15E0000u

#define CODE(inst)    ((uint8_t)((inst)->first >> 24))
#define ADDRESS(inst) ((inst)->first & 0x00FFFFFFu)
/* The end of what a condition is for. */
#define IS_SEPARATOR(inst) ((inst)->first == 0 && (inst)->value == 0xFFFFu)

typedef struct cheat_instruction
{
   uint32_t first;
   uint32_t value;
} cheat_instruction_t;

typedef struct cheat
{
   cheat_instruction_t *instructions;
   uint32_t count;
   bool enabled;
} cheat_t;

static const char s_channel[] = "Cheats";

static cheat_t *s_cheats;
static unsigned s_num_cheats;

/* What 51, 52 and D7 keep things in from one frame to the next. */
static uint32_t s_registers[256];

/*
 * The list
 */

void cheats_clear(void)
{
   unsigned i;
   for (i = 0; i < s_num_cheats; i++)
      free(s_cheats[i].instructions);
   free(s_cheats);
   s_cheats     = NULL;
   s_num_cheats = 0;
   memset(s_registers, 0, sizeof(s_registers));
}

static bool is_separator(char ch)
{
   return ch == ' ' || ch == '-' || ch == ':' || ch == '+';
}

/* What is malformed ends it, and what came before that is kept. */
static void parse_cheat(cheat_t *cheat, const char *text)
{
   const char *p = text;
   char *end;

   /* Each takes up two separators at least, but for the last one. */
   cheat->count        = 0;
   cheat->instructions = (cheat_instruction_t*)malloc((strlen(text) / 2 + 1) * sizeof(*cheat->instructions));
   if (!cheat->instructions)
      return;

   for (;;)
   {
      cheat_instruction_t *inst = &cheat->instructions[cheat->count];

      inst->first = (uint32_t)strtoul(p, &end, 16);
      if (!is_separator(*end))
         break;
      inst->value = (uint32_t)strtoul(end + 1, &end, 16);
      if (*end == '\0')
      {
         cheat->count++;
         return;
      }
      if (!is_separator(*end))
         break;
      cheat->count++;
      p = end + 1;
   }

   Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Malformed code '%s'", text);
}

void cheats_set(unsigned index, bool enabled, const char *text)
{
   cheat_t *cheat;

   if (index > s_num_cheats)
      return;

   if (index == s_num_cheats)
   {
      cheat = (cheat_t*)realloc(s_cheats, (s_num_cheats + 1) * sizeof(*s_cheats));
      if (!cheat)
         return;
      s_cheats = cheat;
      s_num_cheats++;
   }
   else
      free(s_cheats[index].instructions);

   cheat          = &s_cheats[index];
   cheat->enabled = enabled;
   parse_cheat(cheat, text);
}

/*
 * What instructions are made of
 */

/* 0 where there is no memory. */
static uint32_t read8(uint32_t address)
{
   uint8_t value;
   return cpu_safe_read_memory_byte(address, &value) ? value : 0;
}

static uint32_t read16(uint32_t address)
{
   uint16_t value;
   return cpu_safe_read_memory_halfword(address, &value) ? value : 0;
}

static uint32_t read32(uint32_t address)
{
   uint32_t value;
   return cpu_safe_read_memory_word(address, &value) ? value : 0;
}

#define WRITE8(address, value)  cpu_safe_write_memory_byte((address), (uint8_t)(value))
#define WRITE16(address, value) cpu_safe_write_memory_halfword((address), (uint16_t)(value))
#define WRITE32(address, value) cpu_safe_write_memory_word((address), (uint32_t)(value))

/* For the instructions that come in all widths: log2 of the bytes. */
static uint32_t read_width(uint32_t address, unsigned width)
{
   switch (width)
   {
      case 0:
         return read8(address);
      case 1:
         return read16(address);
      default:
         return read32(address);
   }
}

static void write_width(uint32_t address, uint32_t value, unsigned width)
{
   switch (width)
   {
      case 0:
         WRITE8(address, value);
         break;
      case 1:
         WRITE16(address, value);
         break;
      default:
         WRITE32(address, value);
         break;
   }
}

#define WIDTH_MASK(width) (0xFFFFFFFFu >> (32 - (8u << (width))))

/* What is held on any controller, in the order the codes have it: L2, R2, L1,
 * R1, triangle, circle, cross, square, select, L3, R3, start, up, right, down,
 * left. The controllers have the last eight first. */
static uint32_t button_bits(void)
{
   uint32_t bits = 0;
   unsigned i;
   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      const controller_t *controller = pad_get_controller(i);
      if (controller)
         bits |= controller_button_bits(controller);
   }
   return ((bits & 0xFF) << 8) | ((bits >> 8) & 0xFF);
}

/* Where the sticks are, from bit 16 on: right stick up, right, down, left,
 * and the same for the left one. */
static uint32_t stick_bits(void)
{
   uint32_t bits = 0;
   unsigned i;
   for (i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
   {
      const controller_t *controller = pad_get_controller(i);
      uint32_t analog; /* left y, left x, right y, right x */
      unsigned stick;

      if (!controller || !controller_analog_input_bytes(controller, &analog))
         continue;
      for (stick = 0; stick < 2; stick++)
      {
         const uint32_t x     = (analog >> (stick * 16)) & 0xFF;
         const uint32_t y     = (analog >> (stick * 16 + 8)) & 0xFF;
         const unsigned shift = 16 + stick * 4;

         if (y < 0x50)
            bits |= 1u << shift;
         else if (y > 0xA0)
            bits |= 4u << shift;
         if (x < 0x50)
            bits |= 8u << shift;
         else if (x > 0xA0)
            bits |= 2u << shift;
      }
   }
   return bits;
}

/* D7: buttons held, or not held, and for how many frames; the count is in a
 * register. */
static bool compare_button_bits(const cheat_instruction_t *inst)
{
   const uint32_t frames  = inst->first & 0xFFFFu;
   const uint32_t wanted  = inst->value & 0xFFFFFFu;
   const bool want_clear  = (inst->first & 0x100000u) != 0;
   const bool all_held    = ((button_bits() | stick_bits()) & wanted) == wanted;
   uint32_t *count        = &s_registers[inst->value >> 24];

   if (all_held == want_clear)
   {
      *count = 0;
      return false;
   }

   (*count)++;
   switch ((inst->first >> 16) & 0xF)
   {
      case 0:
         return true;
      case 1:
         return *count == frames;
      case 2:
         return *count < frames;
      case 3:
         return *count > frames;
      case 4:
         return *count != frames;
      default:
         return false;
   }
}

/* The conditions of the D, E and A codes: 1 or 0, or -1 if it is none. */
static int compare_memory(const cheat_instruction_t *inst)
{
   const uint32_t address = ADDRESS(inst);
   uint32_t value, with;

   switch (CODE(inst) & 0xF0)
   {
      case 0xD0:
         value = read16(address);
         with  = inst->value & 0xFFFF;
         break;
      case 0xE0:
         value = read8(address);
         with  = inst->value & 0xFF;
         break;
      case 0xA0:
         value = read32(address);
         with  = inst->value;
         break;
      default:
         return -1;
   }

   switch (CODE(inst) & 0x0F)
   {
      case 0:
         return value == with;
      case 1:
         return value != with;
      case 2:
         return value < with;
      case 3:
         return value > with;
      default:
         return -1;
   }
}

/* As compare_memory(), for the ones F6 takes. */
static int multi_condition(const cheat_instruction_t *inst)
{
   const uint32_t bits = inst->value & 0xFF;

   switch (CODE(inst))
   {
      case CODE_BITS_SET8:
         return (read8(ADDRESS(inst)) & bits) == bits;
      case CODE_BITS_CLEAR8:
         return (read8(ADDRESS(inst)) & bits) == 0;
      case CODE_BIT_COMPARE_BUTTONS:
         return compare_button_bits(inst);
      default:
         return compare_memory(inst);
   }
}

/* 52. The high digit of the type is what is compared (a with b), four of them
 * for each width; the low one is how. */
static bool compare_registers(const cheat_instruction_t *inst)
{
   const unsigned type   = (inst->first >> 16) & 0xFF;
   const unsigned how    = type & 0x0F;
   const unsigned width  = type >> 6;
   const uint32_t reg1   = s_registers[inst->first & 0xFF];
   const uint32_t reg2   = s_registers[(inst->first >> 8) & 0xFF];
   uint32_t mask, a, b, high;

   if (width > 2)
      return false;
   mask = WIDTH_MASK(width);
   high = (inst->value >> 16) & mask; /* for the ranges, 8 and 9 */

   switch ((type >> 4) & 3)
   {
      case 0: /* two registers */
         a = reg2 & mask;
         b = reg1 & mask;
         if (how == 8 || how == 9)
            return false;
         break;
      case 1: /* a register and the value */
         a = reg1 & mask;
         b = inst->value & mask;
         if (how == 0xA) /* This one looks at another register. */
            return (reg2 & b) == a;
         if (width == 2 && (how == 8 || how == 9))
            return false;
         break;
      case 2: /* where two registers point to, or where one does and the value */
         a = read_width((how < 6) ? reg2 : reg1, width);
         b = (how < 6) ? read_width(reg1, width) : (inst->value & mask);
         if (width == 2 && (how == 8 || how == 9))
            return false;
         break;
      default: /* a register and what is at the address in value */
         a = reg1 & mask;
         b = read_width(inst->value, width);
         if (how == 5 || how == 8 || how == 9)
            return false;
         break;
   }

   switch (how)
   {
      case 0x0:
         return a == b;
      case 0x1:
         return a != b;
      case 0x2:
         return a > b;
      case 0x3:
         return a >= b;
      case 0x4:
         return a < b;
      case 0x5:
         return a <= b;
      case 0x6:
         return (a & b) == b;
      case 0x7:
         return (a & b) != b;
      case 0x8:
         return a > b && a < high;
      case 0x9:
         return a >= b && a <= high;
      case 0xA:
         return (a & b) == a;
      case 0xB:
         return (a & b) != a;
      default:
         return false;
   }
}

/* 51. Types below C0 move a value of one of three widths, the others compute
 * the third register from the first two. */
static void run_registers(const cheat_instruction_t *inst)
{
   const unsigned type  = (inst->first >> 16) & 0xFF;
   const uint32_t value = inst->value;
   uint32_t *reg1       = &s_registers[inst->first & 0xFF];
   const uint32_t two   = s_registers[(inst->first >> 8) & 0xFF];
   const unsigned shift = (inst->first >> 8) & 0xFF;
   uint32_t *reg3       = &s_registers[value & 0xFF];

   if (type < 0xC0)
   {
      const unsigned width = type >> 6;
      const uint32_t mask  = WIDTH_MASK(width);

      switch (type & 0x3F)
      {
         case 0:
            write_width(value, *reg1, width);
            break;
         case 1:
            *reg1 = read_width(value, width);
            break;
         case 2:
            write_width(*reg1, value, width);
            break;
         case 3: /* The sum is not cut to the width. */
            *reg1 = (two & mask) + (value & mask);
            break;
         case 4:
            write_width(*reg1, two + value, width);
            break;
         case 5:
            *reg1 = value & mask;
            break;
         case 6:
            *reg1 = read_width(two + value, width);
            break;
         default:
            break;
      }
      return;
   }

   switch (type)
   {
      case 0xC0:
         *reg3 = two + *reg1;
         break;
      case 0xC1:
         *reg3 = two - *reg1;
         break;
      case 0xC2:
         *reg3 = two * *reg1;
         break;
      case 0xC3:
         *reg3 = (*reg1 == 0) ? 0 : (two / *reg1);
         break;
      case 0xC4:
         *reg3 = (*reg1 == 0) ? two : (two % *reg1);
         break;
      case 0xC5:
         *reg3 = two & *reg1;
         break;
      case 0xC6:
         *reg3 = two | *reg1;
         break;
      case 0xC7:
         *reg3 = two ^ *reg1;
         break;
      case 0xC8:
         *reg3 = ~*reg1;
         break;
      case 0xC9:
         *reg3 = *reg1 << (shift & 31);
         break;
      case 0xCA:
         *reg3 = *reg1 >> (shift & 31);
         break;
      default:
         break;
   }
}

/* F4: 16 bytes looked for within a distance of the address, and 16 to put
 * there. One value stands for any byte, or for leaving it. */
static void find_and_replace(const cheat_instruction_t *inst)
{
   const uint32_t distance = (inst->value & 0xFFFFu) << 1;
   const uint32_t last     = ADDRESS(inst) + distance;
   const uint8_t wildcard  = (uint8_t)(inst->value >> 16);
   uint8_t bytes[32];
   uint32_t address;
   unsigned i;

   for (i = 0; i < sizeof(bytes); i++)
   {
      const cheat_instruction_t *from = &inst[1 + i / 8];
      const uint32_t word             = (i & 4) ? from->value : from->first;
      bytes[i] = (uint8_t)(word >> (24 - (i & 3) * 8));
   }

   for (address = ADDRESS(inst) - distance; address <= last; address += 2)
   {
      for (i = 0; i < 16; i++)
      {
         if (bytes[i] != wildcard && read8(address + i) != bytes[i])
            break;
      }
      if (i < 16)
         continue;

      for (i = 0; i < 16; i++)
      {
         if (bytes[16 + i] != wildcard)
            WRITE8(address + i, bytes[16 + i]);
      }
      address += 15;
   }
}

/* 50 and 53: the write in the next instruction a number of times. */
static void slide(const cheat_instruction_t *write, uint32_t count, uint32_t address_step, uint32_t value_step,
      uint32_t value)
{
   uint32_t address = ADDRESS(write);
   unsigned width;
   uint32_t i;

   switch (CODE(write))
   {
      case CODE_WRITE8:
         width = 0;
         break;
      case CODE_WRITE16:
         width = 1;
         break;
      default:
         width = 2;
         break;
   }

   for (i = 0; i < count; i++)
   {
      write_width(address, value, width);
      address += address_step;
      value   += value_step;
   }
}

/*
 * Running them
 */

/* Past the next separator. */
static uint32_t skip_to_separator(const cheat_t *cheat, uint32_t index)
{
   while (index < cheat->count && !IS_SEPARATOR(&cheat->instructions[index]))
      index++;
   return (index < cheat->count) ? (index + 1) : index;
}

/* Past what a condition is for if that is one instruction; more conditions
 * before it belong to it. */
static uint32_t skip_conditional(const cheat_t *cheat, uint32_t index)
{
   for (; index < cheat->count; index++)
   {
      const cheat_instruction_t *inst = &cheat->instructions[index];
      const uint8_t code              = CODE(inst);
      const uint8_t kind              = code & 0xF0;

      if ((code & 0x0F) > 3 || (kind != 0xA0 && kind != 0xD0 && kind != 0xE0))
      {
         if (code != CODE_COMPARE_BUTTONS)
            return index + 1;
      }
   }
   return index;
}

/* F6 at index: where to go on, or the end of the cheat if it is wrong. */
static uint32_t run_multi_conditionals(const cheat_t *cheat, uint32_t index)
{
   const cheat_instruction_t *instructions = cheat->instructions;
   const uint32_t count                    = cheat->count;

   /* An else reached from the codes before it is not for us. */
   if (!MULTI_IS_IF(instructions[index].value))
      return skip_to_separator(cheat, index + 1);

   for (;;)
   {
      const uint32_t type           = instructions[index].first & 0xFF;
      const uint32_t num_conditions = instructions[index].value & 0xFF;
      bool result                   = (type == 0); /* 0: all of them, 1: any */
      uint32_t i;

      index++;
      if (type > 1 || num_conditions == 0 || num_conditions > count - index)
      {
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Incomplete multi conditional instruction");
         return count;
      }

      for (i = 0; i < num_conditions; i++, index++)
      {
         const int condition = multi_condition(&instructions[index]);
         if (condition < 0)
         {
            Log_Write(s_channel, s_channel, LOGLEVEL_ERROR,
                  "Incorrect conditional instruction (see chtdb.txt for supported instructions)");
            return count;
         }
         if (type == 0)
            result = result && condition;
         else
            result = result || condition;
      }

      if (result)
         return index;

      /* On to its else, which may come after a separator. */
      for (;;)
      {
         bool after_separator = false;

         if (index >= count)
            return count;
         if (IS_SEPARATOR(&instructions[index]))
         {
            index++;
            after_separator = true;
            if (index >= count)
               return count;
         }

         if (MULTI_IS_ELSE_IF(instructions[index].value))
            break;
         if (instructions[index].value == MULTI_ELSE ||
               (after_separator && (instructions[index].value & 0xFFFF0000u) == MULTI_ELSE))
            return index + 1;
         if (after_separator)
            return index;
         index++;
      }
   }
}

static void run_cheat(const cheat_t *cheat)
{
   const cheat_instruction_t *instructions = cheat->instructions;
   const uint32_t count                    = cheat->count;
   uint32_t index                          = 0;

   while (index < count)
   {
      const cheat_instruction_t *inst = &instructions[index];
      const uint8_t code              = CODE(inst);
      const uint32_t address          = ADDRESS(inst);
      const uint32_t value            = inst->value;
      const uint32_t low              = value & 0xFFFF;
      const uint32_t high             = value >> 16;
      uint32_t length                 = 1; /* with what belongs to it */
      uint32_t i, now;

      switch (code)
      {
         case CODE_FORCE_RANGE16:
         case CODE_SLIDE:
         case CODE_IMPROVED_SLIDE:
         case CODE_MEMORY_COPY:
            length = 2;
            break;
         case CODE_FIND_AND_REPLACE:
            length = 5;
            break;
         default:
            break;
      }
      if (length > count - index)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Incomplete instruction code 0x%02X", (unsigned)code);
         return;
      }

      switch (code)
      {
         case CODE_NOP:
            break;

         case CODE_WRITE8:
            WRITE8(address, value);
            break;
         case CODE_WRITE16:
            WRITE16(address, value);
            break;
         case CODE_WRITE32:
            WRITE32(address, value);
            break;
         case CODE_SCRATCHPAD_WRITE16:
            WRITE16(CPU_DCACHE_LOCATION | (address & CPU_DCACHE_OFFSET_MASK), value);
            break;
         case CODE_SCRATCHPAD_WRITE32:
            WRITE32(CPU_DCACHE_LOCATION | (address & CPU_DCACHE_OFFSET_MASK), value);
            break;

         case CODE_BIT_SET8:
            WRITE8(address, read8(address) | value);
            break;
         case CODE_BIT_SET16:
            WRITE16(address, read16(address) | value);
            break;
         case CODE_BIT_SET32:
            WRITE32(address, read32(address) | value);
            break;
         case CODE_BIT_CLEAR8:
            WRITE8(address, read8(address) & ~value);
            break;
         case CODE_BIT_CLEAR16:
            WRITE16(address, read16(address) & ~value);
            break;
         case CODE_BIT_CLEAR32:
            WRITE32(address, read32(address) & ~value);
            break;

         case CODE_INCREMENT8:
            WRITE8(address, read8(address) + value);
            break;
         case CODE_INCREMENT16:
            WRITE16(address, read16(address) + value);
            break;
         case CODE_INCREMENT32:
            WRITE32(address, read32(address) + value);
            break;
         case CODE_DECREMENT8:
            WRITE8(address, read8(address) - value);
            break;
         case CODE_DECREMENT16:
            WRITE16(address, read16(address) - value);
            break;
         case CODE_DECREMENT32:
            WRITE32(address, read32(address) - value);
            break;

         case CODE_WRITE_IF_MATCH16:
         case CODE_WRITE_IF_MATCH_RESTORE16:
            if (read16(address) == high)
               WRITE16(address, low);
            break;
         case CODE_SWAP16:
            now = read16(address);
            if (now == low)
               WRITE16(address, high);
            else if (now == high)
               WRITE16(address, low);
            break;

         /* Below the low half or above the high one. */
         case CODE_FORCE_RANGE8: /* bytes: low, high, what to put for either */
            now = read8(address);
            if (now < (value & 0xFF))
               WRITE8(address, value >> 16);
            else if (now > ((value >> 8) & 0xFF))
               WRITE8(address, value >> 24);
            break;
         case CODE_FORCE_RANGE_LIMITS16:
            now = read16(address);
            if (now < low)
               WRITE16(address, low);
            else if (now > high)
               WRITE16(address, high);
            break;
         case CODE_FORCE_RANGE_ROLL16:
            now = read16(address);
            if (now < low)
               WRITE16(address, high);
            else if (now > high)
               WRITE16(address, low);
            break;
         case CODE_FORCE_RANGE16:
            now = read16(address);
            if (now < low)
               WRITE16(address, inst[1].value);
            else if (now > high)
               WRITE16(address, inst[1].value >> 16);
            break;

         case CODE_FIND_AND_REPLACE:
            find_and_replace(inst);
            break;
         case CODE_MEMORY_COPY:
            for (i = 0; i < low; i++)
               WRITE8(ADDRESS(&inst[1]) + i, read8(address + i));
            break;
         case CODE_SLIDE:
            if (CODE(&inst[1]) == CODE_WRITE8 || CODE(&inst[1]) == CODE_WRITE16)
               slide(&inst[1], (address >> 8) & 0xFF, address & 0xFF, low, inst[1].value);
            else
               Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR,
                     "Invalid command in second slide parameter 0x%02X", (unsigned)CODE(&inst[1]));
            break;
         case CODE_IMPROVED_SLIDE:
            if (CODE(&inst[1]) == CODE_WRITE8 || CODE(&inst[1]) == CODE_WRITE16 || CODE(&inst[1]) == CODE_WRITE32)
               slide(&inst[1], address & 0xFFFF, (address & 0x100000) ? (0 - high) : high,
                     (address & 0x10000) ? (0 - low) : low, inst[1].value);
            else
               Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR,
                     "Invalid command in second slide parameter 0x%02X", (unsigned)CODE(&inst[1]));
            break;
         case CODE_REGISTERS:
            run_registers(inst);
            break;

         case CODE_DELAY_ACTIVATION:
            /* 4000 to 5000 is 20 to 30 seconds from the start. */
            if ((g_system.frame_number * 10) / 3 < low)
               return;
            break;

         /* These are for the next instruction. */
         case CODE_EQUAL16:
         case CODE_NOT_EQUAL16:
         case CODE_LESS16:
         case CODE_GREATER16:
         case CODE_EQUAL8:
         case CODE_NOT_EQUAL8:
         case CODE_LESS8:
         case CODE_GREATER8:
         case CODE_EQUAL32:
         case CODE_NOT_EQUAL32:
         case CODE_LESS32:
         case CODE_GREATER32:
            if (!compare_memory(inst))
            {
               index = skip_conditional(cheat, index);
               continue;
            }
            break;
         case CODE_COMPARE_BUTTONS:
            if (button_bits() != low)
            {
               index = skip_conditional(cheat, index);
               continue;
            }
            break;

         /* And these for all of them up to a separator. */
         case CODE_SKIP_IF_NOT_EQUAL16:
         case CODE_SKIP_IF_NOT_EQUAL32:
         case CODE_SKIP_IF_NOT_LESS8:
         case CODE_SKIP_IF_NOT_GREATER8:
         case CODE_SKIP_IF_NOT_LESS16:
         case CODE_SKIP_IF_NOT_GREATER16:
         case CODE_SKIP_IF_BUTTONS_NOT_EQUAL:
         case CODE_SKIP_IF_BUTTONS_EQUAL:
         case CODE_BIT_COMPARE_BUTTONS:
         case CODE_REGISTERS_COMPARE:
         {
            bool run;
            switch (code)
            {
               case CODE_SKIP_IF_NOT_EQUAL16:
                  run = read16(address) == low;
                  break;
               case CODE_SKIP_IF_NOT_EQUAL32:
                  run = read32(address) == value;
                  break;
               case CODE_SKIP_IF_NOT_LESS8:
                  run = read8(address) < (value & 0xFF);
                  break;
               case CODE_SKIP_IF_NOT_GREATER8:
                  run = read8(address) > (value & 0xFF);
                  break;
               case CODE_SKIP_IF_NOT_LESS16:
                  run = read16(address) < low;
                  break;
               case CODE_SKIP_IF_NOT_GREATER16:
                  run = read16(address) > low;
                  break;
               case CODE_SKIP_IF_BUTTONS_NOT_EQUAL:
                  run = button_bits() == low;
                  break;
               case CODE_SKIP_IF_BUTTONS_EQUAL:
                  run = button_bits() != low;
                  break;
               case CODE_BIT_COMPARE_BUTTONS:
                  run = compare_button_bits(inst);
                  break;
               default:
                  run = compare_registers(inst);
                  break;
            }
            if (!run)
            {
               index = skip_to_separator(cheat, index + 1);
               continue;
            }
            break;
         }
         case CODE_MULTI_CONDITIONALS:
            index = run_multi_conditionals(cheat, index);
            continue;

         default:
            Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unhandled instruction code 0x%02X (%08X %08X)",
                  (unsigned)code, (unsigned)inst->first, (unsigned)value);
            break;
      }

      index += length;
   }
}

void cheats_apply(void)
{
   unsigned i;
   for (i = 0; i < s_num_cheats; i++)
   {
      if (s_cheats[i].enabled)
         run_cheat(&s_cheats[i]);
   }
}

#include "bus.h"

#include <stdlib.h>
#include <string.h>

#include "cpu_code_cache.h"
#include "host_interface.h"
#include "cdrom.h"
#include "common/memory_arena.h"
#include "cpu_core.h"
#include "dma.h"
#include "gpu.h"
#include "interrupt_controller.h"
#include "mdec.h"
#include "pad.h"
#include "settings.h"
#include "sio.h"
#include "spu.h"
#include "timers.h"

/* The memory map, in the order things are in it. */
#define EXP1_BASE                 0x1F000000u
#define EXP1_END                  0x1F800000u
#define MEMCTRL_BASE              0x1F801000u
#define PAD_BASE                  0x1F801040u
#define SIO_BASE                  0x1F801050u
#define MEMCTRL2_BASE             0x1F801060u
#define INTERRUPT_CONTROLLER_BASE 0x1F801070u
#define DMA_BASE                  0x1F801080u
#define TIMERS_BASE               0x1F801100u
#define TIMERS_END                0x1F801140u
#define CDROM_BASE                0x1F801800u
#define GPU_BASE                  0x1F801810u
#define MDEC_BASE                 0x1F801820u
#define MDEC_END                  0x1F801830u
#define SPU_BASE                  0x1F801C00u
#define EXP2_BASE                 0x1F802000u
#define EXP2_END                  0x1F804000u
#define EXP3_BASE                 0x1FA00000u
#define EXP3_END                  0x1FA00001u
#define CACHE_CONTROL_ADDRESS     0xFFFE0130u

/* The segment an address is in: 0 and 4 are cached, 5 is not, 1 to 3 are
 * past the end of KUSEG, and of 6 and 7 only the cache control is there. */
#define SEGMENT(address)          ((address) >> 29)
#define IS_MEMORY_SEGMENT(s)      ((s) == 0 || (s) == 4 || (s) == 5)
#define PHYSICAL(address)         ((address) & CPU_PHYSICAL_MEMORY_ADDRESS_MASK)
#define IS_BIOS_ADDRESS(physical) ((physical) - BIOS_BASE < BIOS_SIZE)
#define IS_SCRATCHPAD_ADDRESS(physical) (((physical) & CPU_DCACHE_LOCATION_MASK) == CPU_DCACHE_LOCATION)

#define BUS_ERROR                 (-1)
#define IO_READ_TICKS             2

/* The memory control registers: how each device is read. */
#define MEMCTRL_EXP1_BASE         0
#define MEMCTRL_EXP2_BASE         1
#define MEMCTRL_EXP1_DELAY        2
#define MEMCTRL_EXP3_DELAY        3
#define MEMCTRL_BIOS_DELAY        4
#define MEMCTRL_SPU_DELAY         5
#define MEMCTRL_CDROM_DELAY       6
#define MEMCTRL_EXP2_DELAY        7
#define MEMCTRL_COMMON_DELAY      8
#define MEMCTRL_REG_COUNT         9

#define DELAY_WRITE_MASK          0xAF1FFFFFu
#define DELAY_ACCESS_TIME(b)      ((int32_t)(((b) >> 4) & 0xFu))
#define DELAY_USE_COM0            (1u << 8)
#define DELAY_USE_COM2            (1u << 10)
#define DELAY_USE_COM3            (1u << 11)
#define DELAY_DATA_BUS_16BIT      (1u << 12)
#define COMMON_DELAY_WRITE_MASK   0x0003FFFFu
#define COMMON_DELAY_COM0(b)      ((int32_t)((b) & 0xFu))
#define COMMON_DELAY_COM2(b)      ((int32_t)(((b) >> 8) & 0xFu))
#define COMMON_DELAY_COM3(b)      ((int32_t)(((b) >> 12) & 0xFu))

/* The most ticks a word can take with any of them. */
#define MAX_ACCESS_TICKS          183

#define MAX(a, b) (((a) > (b)) ? (a) : (b))

/* What is rare is kept out of what is not. */
#if defined(_MSC_VER)
#define NOINLINE __declspec(noinline)
#elif defined(__GNUC__)
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

/* RAM is mapped once per segment (KUSEG, KSEG0, KSEG1), with the rest of each
 * segment reserved. */
#define FASTMEM_NUM_SEGMENTS      3
#define FASTMEM_LUT_PAGE(address) ((address) >> 12)
#define RAM_NUM_PAGES()           (g_ram_size / HOST_PAGE_SIZE)

/* Ticks to read a byte, a halfword and a word, by MemoryAccessSize. */
typedef TickCount access_time_t[3];

uint8_t *g_ram;
uint32_t g_ram_size;
uint32_t g_ram_mask;
uint8_t g_bios[BIOS_SIZE];
uint8_t g_ram_code_pages[RAM_MAX_NUM_PAGES];

static access_time_t s_exp1_access_time;
static access_time_t s_exp2_access_time;
static access_time_t s_bios_access_time;
static access_time_t s_cdrom_access_time;
static access_time_t s_spu_access_time;

static uint32_t s_memctrl[MEMCTRL_REG_COUNT];
static uint32_t s_ram_size_register;

static const uint8_t *s_exp1_rom;
static size_t s_exp1_rom_size;

static CPUFastmemMode s_fastmem_mode = CPU_FASTMEM_MODE_DISABLED;
/* The table, and as much again with nothing in it. */
static uintptr_t *s_fastmem_lut;
static const uint32_t s_fastmem_ram_mirrors[12] = {
   0x00000000u, 0x00200000u, 0x00400000u, 0x00600000u,
   0x80000000u, 0x80200000u, 0x80400000u, 0x80600000u,
   0xA0000000u, 0xA0200000u, 0xA0400000u, 0xA0600000u
};

#ifdef WITH_MMAP_FASTMEM
/* RAM, to be mapped for the fastmem as well. */
static memory_arena_t s_memory_arena = MEMORY_ARENA_INIT;
static uint8_t *s_fastmem_base;
static uint8_t *s_fastmem_ram_views[FASTMEM_NUM_SEGMENTS];
static uint32_t s_fastmem_ram_view_size;
static uint32_t s_fastmem_num_ram_views;
static struct
{
   void  *base;
   size_t size;
} s_fastmem_reserved_views[FASTMEM_NUM_SEGMENTS];
static uint32_t s_fastmem_num_reserved_views;
#endif

/*
 * Timing
 */

/* After the nocash specification. */
static void calculate_access_time(access_time_t out, uint32_t delay)
{
   const uint32_t common = s_memctrl[MEMCTRL_COMMON_DELAY];
   int32_t first         = 0;
   int32_t sequential    = 0;
   int32_t minimum       = 0;

   if (delay & DELAY_USE_COM0)
   {
      first      += COMMON_DELAY_COM0(common) - 1;
      sequential += COMMON_DELAY_COM0(common) - 1;
   }
   if (delay & DELAY_USE_COM2)
   {
      first      += COMMON_DELAY_COM2(common);
      sequential += COMMON_DELAY_COM2(common);
   }
   if (delay & DELAY_USE_COM3)
      minimum     = COMMON_DELAY_COM3(common);
   if (first < 6)
      first++;

   first      = MAX(first + DELAY_ACCESS_TIME(delay) + 2, minimum + 6);
   sequential = MAX(sequential + DELAY_ACCESS_TIME(delay) + 2, minimum + 2);

   out[MEMORY_ACCESS_SIZE_BYTE] = MAX(first - 1, 0);
   if (delay & DELAY_DATA_BUS_16BIT)
   {
      out[MEMORY_ACCESS_SIZE_HALFWORD] = MAX(first - 1, 0);
      out[MEMORY_ACCESS_SIZE_WORD]     = MAX(first + sequential - 1, 0);
   }
   else
   {
      out[MEMORY_ACCESS_SIZE_HALFWORD] = MAX(first + sequential - 1, 0);
      out[MEMORY_ACCESS_SIZE_WORD]     = MAX(first + 3 * sequential - 1, 0);
   }
}

static void recalculate_access_times(void)
{
   calculate_access_time(s_bios_access_time, s_memctrl[MEMCTRL_BIOS_DELAY]);
   calculate_access_time(s_cdrom_access_time, s_memctrl[MEMCTRL_CDROM_DELAY]);
   calculate_access_time(s_spu_access_time, s_memctrl[MEMCTRL_SPU_DELAY]);
}

/*
 * RAM and how generated code reaches it
 */

static bool allocate_memory(bool enable_8mb_ram)
{
   const uint32_t size = enable_8mb_ram ? RAM_8MB_SIZE : RAM_2MB_SIZE;

#ifdef WITH_MMAP_FASTMEM
   if (!memory_arena_create(&s_memory_arena, RAM_8MB_SIZE, true, false))
      return false;

   g_ram = (uint8_t*)memory_arena_map(&s_memory_arena, 0, size, true, false, NULL);
#else
   /* What is behind it is for a word that starts in its last bytes. */
   g_ram = (uint8_t*)calloc(1, size + sizeof(uint32_t));
#endif
   if (!g_ram)
      return false;

   g_ram_size = size;
   g_ram_mask = size - 1;
   return true;
}

static void release_memory(void)
{
   if (g_ram)
   {
#ifdef WITH_MMAP_FASTMEM
      memory_arena_unmap(g_ram, g_ram_size);
#else
      free(g_ram);
#endif
      g_ram      = NULL;
      g_ram_size = 0;
      g_ram_mask = 0;
   }

#ifdef WITH_MMAP_FASTMEM
   memory_arena_destroy(&s_memory_arena);
#endif
}

static void set_lut_page(uint32_t address, const uint8_t *page, bool writable)
{
   const uintptr_t distance = (uintptr_t)page - address;
   s_fastmem_lut[FASTMEM_LUT_PAGE(address)]                         = distance;
   s_fastmem_lut[FASTMEM_LUT_NUM_PAGES + FASTMEM_LUT_PAGE(address)] = writable ? distance : 0;
}

/* A page of RAM, everywhere it repeats. */
static void set_lut_ram_page(uint32_t index, bool writable)
{
   const uint32_t offset = index * HOST_PAGE_SIZE;
   unsigned i;
   for (i = 0; i < sizeof(s_fastmem_ram_mirrors) / sizeof(s_fastmem_ram_mirrors[0]); i++)
   {
      /* With 8 MB the mirrors are parts of it. */
      if ((s_fastmem_ram_mirrors[i] & g_ram_mask) == 0)
         set_lut_page(s_fastmem_ram_mirrors[i] + offset, g_ram + offset, writable);
   }
}

static void free_lut(void)
{
   free(s_fastmem_lut);
   s_fastmem_lut = NULL;
}

#ifdef WITH_MMAP_FASTMEM
static void release_fastmem_views(void)
{
   uint32_t i;

   for (i = 0; i < s_fastmem_num_ram_views; i++)
   {
      memory_arena_flush(s_fastmem_ram_views[i], s_fastmem_ram_view_size);
      memory_arena_unmap(s_fastmem_ram_views[i], s_fastmem_ram_view_size);
   }
   s_fastmem_num_ram_views = 0;

   for (i = 0; i < s_fastmem_num_reserved_views; i++)
      memory_arena_unreserve(s_fastmem_reserved_views[i].base, s_fastmem_reserved_views[i].size);
   s_fastmem_num_reserved_views = 0;
}

/* RAM at the start of a segment, and nothing after it up to last_address. */
static void map_segment(uint32_t address, uint32_t last_address)
{
   uint8_t *base = s_fastmem_base + address;
   uint32_t i;

   if (memory_arena_map(&s_memory_arena, 0, g_ram_size, true, false, base))
   {
      s_fastmem_ram_view_size                        = g_ram_size;
      s_fastmem_ram_views[s_fastmem_num_ram_views++] = base;

      for (i = 0; i < RAM_NUM_PAGES(); i++)
      {
         if (g_ram_code_pages[i] &&
               !memory_arena_protect(base + i * HOST_PAGE_SIZE, HOST_PAGE_SIZE, true, false, false))
            break;
      }
   }

   /* An app on Android may not have that much address space to take. */
#ifndef __ANDROID__
   {
      const size_t size = (size_t)(last_address - address) + 1 - g_ram_size;
      base += g_ram_size;
      if (memory_arena_reserve(size, base))
      {
         s_fastmem_reserved_views[s_fastmem_num_reserved_views].base = base;
         s_fastmem_reserved_views[s_fastmem_num_reserved_views].size = size;
         s_fastmem_num_reserved_views++;
      }
   }
#endif
}
#endif

uint8_t *bus_fastmem_base(bool cache_isolated)
{
#ifdef WITH_MMAP_FASTMEM
   if (s_fastmem_mode == CPU_FASTMEM_MODE_MMAP)
      return cache_isolated ? NULL : s_fastmem_base;
#endif
   if (s_fastmem_mode == CPU_FASTMEM_MODE_LUT)
      return (uint8_t*)(cache_isolated ? s_fastmem_lut + FASTMEM_LUT_NUM_PAGES * 2 : s_fastmem_lut);
   return NULL;
}

void bus_update_fastmem_views(CPUFastmemMode mode)
{
   uint32_t i;

#ifdef WITH_MMAP_FASTMEM
   release_fastmem_views();
#endif

   s_fastmem_mode = mode;

#ifdef WITH_MMAP_FASTMEM
   if (mode == CPU_FASTMEM_MODE_MMAP)
   {
      free_lut();
      if (!s_fastmem_base)
      {
         s_fastmem_base = (uint8_t*)memory_arena_find_base_address((size_t)FASTMEM_REGION_SIZE);
         if (!s_fastmem_base)
            return;
      }

      map_segment(0x00000000u, 0x7FFFFFFFu);
      map_segment(0x80000000u, 0x9FFFFFFFu);
      map_segment(0xA0000000u, 0xFFFFFFFFu);
      return;
   }
   s_fastmem_base = NULL;
#endif

   if (mode == CPU_FASTMEM_MODE_DISABLED)
   {
      free_lut();
      return;
   }

   if (!s_fastmem_lut)
   {
      s_fastmem_lut = (uintptr_t*)calloc(FASTMEM_LUT_NUM_PAGES * 4, sizeof(*s_fastmem_lut));
      if (!s_fastmem_lut)
      {
         s_fastmem_mode = CPU_FASTMEM_MODE_DISABLED;
         return;
      }
   }

   for (i = 0; i < RAM_NUM_PAGES(); i++)
      set_lut_ram_page(i, !g_ram_code_pages[i]);
}

bool bus_can_use_fastmem_for_address(VirtualMemoryAddress address)
{
   return s_fastmem_mode != CPU_FASTMEM_MODE_DISABLED && PHYSICAL(address) < RAM_MIRROR_END;
}

/* Whether writing to it is let through, or found out about. */
static void set_ram_page_writable(uint32_t index, bool writable)
{
#ifdef WITH_MMAP_FASTMEM
   if (s_fastmem_mode == CPU_FASTMEM_MODE_MMAP)
   {
      uint32_t i;
      for (i = 0; i < s_fastmem_num_ram_views; i++)
         memory_arena_protect(s_fastmem_ram_views[i] + index * HOST_PAGE_SIZE, HOST_PAGE_SIZE, true, writable, false);
      return;
   }
#endif

   if (s_fastmem_mode == CPU_FASTMEM_MODE_LUT)
      set_lut_ram_page(index, writable);
}

void bus_set_ram_code_page(uint32_t index)
{
   if (!g_ram_code_pages[index])
   {
      g_ram_code_pages[index] = 1;
      set_ram_page_writable(index, false);
   }
}

void bus_clear_ram_code_page(uint32_t index)
{
   if (g_ram_code_pages[index])
   {
      g_ram_code_pages[index] = 0;
      set_ram_page_writable(index, true);
   }
}

void bus_clear_ram_code_pages(void)
{
   uint32_t i;

   memset(g_ram_code_pages, 0, sizeof(g_ram_code_pages));

#ifdef WITH_MMAP_FASTMEM
   if (s_fastmem_mode == CPU_FASTMEM_MODE_MMAP)
   {
      for (i = 0; i < s_fastmem_num_ram_views; i++)
         memory_arena_protect(s_fastmem_ram_views[i], s_fastmem_ram_view_size, true, true, false);
   }
#endif

   if (s_fastmem_mode == CPU_FASTMEM_MODE_LUT)
   {
      for (i = 0; i < RAM_NUM_PAGES(); i++)
         set_lut_ram_page(i, true);
   }
}

/*
 * Set-up and save states
 */

bool bus_initialize(void)
{
   if (!allocate_memory(g_settings.enable_8mb_ram))
   {
      host_report_error("Failed to allocate memory");
      return false;
   }

   bus_reset();
   return true;
}

void bus_shutdown(void)
{
   free_lut();
#ifdef WITH_MMAP_FASTMEM
   s_fastmem_base = NULL;
   release_fastmem_views();
#endif
   g_state.fastmem_base = NULL;
   s_fastmem_mode       = CPU_FASTMEM_MODE_DISABLED;

   release_memory();
}

void bus_reset(void)
{
   memset(g_ram, 0, g_ram_size);
   memset(g_ram_code_pages, 0, sizeof(g_ram_code_pages));

   s_memctrl[MEMCTRL_EXP1_BASE]    = EXP1_BASE;
   s_memctrl[MEMCTRL_EXP2_BASE]    = EXP2_BASE;
   s_memctrl[MEMCTRL_EXP1_DELAY]   = 0x0013243F;
   s_memctrl[MEMCTRL_EXP3_DELAY]   = 0x00003022;
   s_memctrl[MEMCTRL_BIOS_DELAY]   = 0x0013243F;
   s_memctrl[MEMCTRL_SPU_DELAY]    = 0x200931E1;
   s_memctrl[MEMCTRL_CDROM_DELAY]  = 0x00020843;
   s_memctrl[MEMCTRL_EXP2_DELAY]   = 0x00070777;
   s_memctrl[MEMCTRL_COMMON_DELAY] = 0x00031125;
   s_ram_size_register             = 0x00000B88;
   recalculate_access_times();
}

bool bus_do_state(state_wrapper_t *sw)
{
   access_time_t times[5];
   uint32_t ram_size = g_ram_size;
   uint32_t length   = 0;
   unsigned i;

   STATE_DO_EX(sw, ram_size, 52, RAM_2MB_SIZE);
   if (ram_size != g_ram_size)
   {
      release_memory();
      if (!allocate_memory(ram_size == RAM_8MB_SIZE))
         return false;

      bus_update_fastmem_views(s_fastmem_mode);
      cpu_update_fastmem_base();
   }

   memcpy(times[0], s_exp1_access_time, sizeof(times[0]));
   memcpy(times[1], s_exp2_access_time, sizeof(times[1]));
   memcpy(times[2], s_bios_access_time, sizeof(times[2]));
   memcpy(times[3], s_cdrom_access_time, sizeof(times[3]));
   memcpy(times[4], s_spu_access_time, sizeof(times[4]));
   STATE_DO(sw, times);
   if (sw->reading)
   {
      if (sw->error)
         return false;
      for (i = 0; i < 15; i++)
      {
         const TickCount ticks = times[i / 3][i % 3];
         if (ticks < 0 || ticks > MAX_ACCESS_TICKS)
            return false;
      }
      memcpy(s_exp1_access_time, times[0], sizeof(times[0]));
      memcpy(s_exp2_access_time, times[1], sizeof(times[1]));
      memcpy(s_bios_access_time, times[2], sizeof(times[2]));
      memcpy(s_cdrom_access_time, times[3], sizeof(times[3]));
      memcpy(s_spu_access_time, times[4], sizeof(times[4]));
   }

   state_do_bytes(sw, g_ram, g_ram_size);
   state_do_bytes(sw, g_bios, BIOS_SIZE);
   STATE_DO(sw, s_memctrl);
   STATE_DO(sw, s_ram_size_register);

   /* States used to hold the line being written to the debug port, which nothing
    * shows: a length, then that many characters. */
   STATE_DO(sw, length);
   if (sw->reading && state_check_read_count(sw, length))
      state_stream_seek(sw->stream, sw->stream->position + length);

   return !sw->error;
}

void bus_set_expansion_rom(const uint8_t *data, size_t size)
{
   s_exp1_rom      = data;
   s_exp1_rom_size = data ? size : 0;
}

/*
 * Memory and registers
 */

static INLINE uint32_t load(const uint8_t *from, MemoryAccessSize size)
{
   uint32_t word;
   uint16_t halfword;

   switch (size)
   {
      case MEMORY_ACCESS_SIZE_BYTE:
         return *from;
      case MEMORY_ACCESS_SIZE_HALFWORD:
         memcpy(&halfword, from, sizeof(halfword));
         return halfword;
      default:
         memcpy(&word, from, sizeof(word));
         return word;
   }
}

static INLINE void store(uint8_t *to, uint32_t value, MemoryAccessSize size)
{
   const uint16_t halfword = (uint16_t)value;

   switch (size)
   {
      case MEMORY_ACCESS_SIZE_BYTE:
         *to = (uint8_t)value;
         break;
      case MEMORY_ACCESS_SIZE_HALFWORD:
         memcpy(to, &halfword, sizeof(halfword));
         break;
      default:
         memcpy(to, &value, sizeof(value));
         break;
   }
}

/* Registers that are only there as words are accessed whole, and what is not
 * a word is taken from or put to its place in them. The same for halfwords. */
#define WORD_OFFSET(offset)          ((size == MEMORY_ACCESS_SIZE_WORD) ? (offset) : ((offset) & ~3u))
#define WORD_SHIFT(offset)           ((size == MEMORY_ACCESS_SIZE_WORD) ? 0 : (((offset) & 3u) * 8))
#define HALFWORD_OFFSET(offset)      ((size == MEMORY_ACCESS_SIZE_BYTE) ? ((offset) & ~1u) : (offset))
#define HALFWORD_SHIFT(offset)       ((size == MEMORY_ACCESS_SIZE_BYTE) ? (((offset) & 1u) * 8) : 0)
#define READ_WORD(function, offset)  (*value = function(WORD_OFFSET(offset)) >> WORD_SHIFT(offset))
#define WRITE_WORD(function, offset) function(WORD_OFFSET(offset), value << WORD_SHIFT(offset))
#define READ_HALFWORD(function, offset) \
   (*value = (uint32_t)function(HALFWORD_OFFSET(offset)) >> HALFWORD_SHIFT(offset))
#define WRITE_HALFWORD(function, offset) \
   function(HALFWORD_OFFSET(offset), value << HALFWORD_SHIFT(offset))

/* Everything but RAM, the BIOS and the scratchpad. */
static NOINLINE TickCount read_io(PhysicalMemoryAddress address, uint32_t *value, MemoryAccessSize size)
{
   const uint32_t bytes = 1u << size;
   uint32_t offset, i;

   *value = 0xFFFFFFFFu;

   if (address < MEMCTRL_BASE)
   {
      if (address < EXP1_BASE || address >= EXP1_END)
         return 1;

      offset = address - EXP1_BASE;
      if (s_exp1_rom)
      {
         if (offset == 0x20018) /* the switch of an Action Replay */
            *value = 1;
         else
            *value = (offset + bytes > s_exp1_rom_size) ? 0 : load(s_exp1_rom + offset, size);
      }
      return s_exp1_access_time[size];
   }

   if (address < PAD_BASE)
   {
      offset = address - MEMCTRL_BASE;
      if (offset >= sizeof(s_memctrl))
         return 1;
      *value = s_memctrl[offset / 4] >> WORD_SHIFT(offset);
      return IO_READ_TICKS;
   }

   if (address < TIMERS_END)
   {
      if (address < SIO_BASE)
         READ_HALFWORD(pad_read_register, address - PAD_BASE);
      else if (address < MEMCTRL2_BASE)
         READ_HALFWORD(sio_read_register, address - SIO_BASE);
      else if (address < INTERRUPT_CONTROLLER_BASE)
      {
         if (address != MEMCTRL2_BASE)
            return 1;
         *value = s_ram_size_register;
      }
      else if (address < DMA_BASE)
         READ_WORD(interrupt_controller_read_register, address - INTERRUPT_CONTROLLER_BASE);
      else if (address < TIMERS_BASE)
         READ_WORD(dma_read_register, address - DMA_BASE);
      else
         READ_WORD(timers_read_register, address - TIMERS_BASE);
      return IO_READ_TICKS;
   }

   if (address < CDROM_BASE)
      return 1;

   if (address < GPU_BASE)
   {
      offset = address - CDROM_BASE;
      *value = 0;
      for (i = 0; i < bytes; i++)
         *value |= (uint32_t)cdrom_read_register(offset + i) << (i * 8);
      return s_cdrom_access_time[size];
   }

   if (address < MDEC_END)
   {
      if (address < MDEC_BASE)
         READ_WORD(gpu_read_register, address - GPU_BASE);
      else
         READ_WORD(mdec_read_register, address - MDEC_BASE);
      return IO_READ_TICKS;
   }

   if (address < SPU_BASE)
      return 1;

   if (address < EXP2_BASE)
   {
      offset = address - SPU_BASE;
      READ_HALFWORD(spu_read_register, offset);
      if (size == MEMORY_ACCESS_SIZE_WORD)
         *value |= (uint32_t)spu_read_register(offset + 2) << 16;
      return s_spu_access_time[size];
   }

   if (address < EXP2_END)
   {
      if (address == EXP2_BASE + 0x21) /* a serial port with nothing to read or to send */
         *value = 0x04 | 0x08;
      return s_exp2_access_time[size];
   }

   if (address < EXP3_BASE)
      return BUS_ERROR;
   return (address < EXP3_END) ? 0 : 1;
}

static NOINLINE void write_io(PhysicalMemoryAddress address, uint32_t value, MemoryAccessSize size)
{
   const uint32_t bytes = 1u << size;
   uint32_t offset, i;

   if (address < MEMCTRL_BASE)
      return;

   if (address < PAD_BASE)
   {
      offset = address - MEMCTRL_BASE;
      if (offset < sizeof(s_memctrl))
      {
         uint32_t *reg       = &s_memctrl[offset / 4];
         const uint32_t mask = (offset / 4 == MEMCTRL_COMMON_DELAY) ? COMMON_DELAY_WRITE_MASK : DELAY_WRITE_MASK;

         value = (*reg & ~mask) | ((value << WORD_SHIFT(offset)) & mask);
         if (*reg != value)
         {
            *reg = value;
            recalculate_access_times();
         }
      }
   }
   else if (address < SIO_BASE)
      WRITE_HALFWORD(pad_write_register, address - PAD_BASE);
   else if (address < MEMCTRL2_BASE)
      WRITE_HALFWORD(sio_write_register, address - SIO_BASE);
   else if (address < INTERRUPT_CONTROLLER_BASE)
   {
      if (address == MEMCTRL2_BASE)
         s_ram_size_register = value;
   }
   else if (address < DMA_BASE)
      WRITE_WORD(interrupt_controller_write_register, address - INTERRUPT_CONTROLLER_BASE);
   else if (address < TIMERS_BASE)
      WRITE_WORD(dma_write_register, address - DMA_BASE);
   else if (address < TIMERS_END)
      WRITE_WORD(timers_write_register, address - TIMERS_BASE);
   else if (address < CDROM_BASE)
      return;
   else if (address < GPU_BASE)
   {
      offset = address - CDROM_BASE;
      for (i = 0; i < bytes; i++)
         cdrom_write_register(offset + i, (uint8_t)(value >> (i * 8)));
   }
   else if (address < MDEC_BASE)
      WRITE_WORD(gpu_write_register, address - GPU_BASE);
   else if (address < MDEC_END)
      WRITE_WORD(mdec_write_register, address - MDEC_BASE);
   else if (address >= SPU_BASE && address < EXP2_BASE)
   {
      offset = address - SPU_BASE;
      if (size == MEMORY_ACCESS_SIZE_BYTE)
         spu_write_register(offset & ~1u, (uint16_t)(value >> HALFWORD_SHIFT(offset)));
      else
      {
         spu_write_register(offset, (uint16_t)value);
         if (size == MEMORY_ACCESS_SIZE_WORD)
            spu_write_register(offset + 2, (uint16_t)(value >> 16));
      }
   }
}

/*
 * The CPU's side
 */

#define ICACHE_LINE_DATA(address) (&g_state.icache_data[CPU_ICACHE_LINE(address) * CPU_ICACHE_LINE_SIZE])

/* Ticks, or BUS_ERROR. */
static INLINE TickCount read_memory(VirtualMemoryAddress address, uint32_t *value, MemoryAccessSize size)
{
   const uint32_t segment               = SEGMENT(address);
   const PhysicalMemoryAddress physical = PHYSICAL(address);

   if (!IS_MEMORY_SEGMENT(segment))
   {
      if (address == CACHE_CONTROL_ADDRESS)
      {
         *value = g_state.cache_control.bits;
         return 0;
      }
      *value = 0xFFFFFFFFu;
      return BUS_ERROR;
   }

   if (physical < RAM_MIRROR_END)
   {
      *value = load(g_ram + (physical & g_ram_mask), size);
      return RAM_READ_TICKS;
   }
   if (IS_SCRATCHPAD_ADDRESS(physical) && segment != 5)
   {
      *value = load(g_state.dcache + (physical & CPU_DCACHE_OFFSET_MASK), size);
      return 0;
   }
   if (IS_BIOS_ADDRESS(physical))
   {
      *value = load(g_bios + (physical & BIOS_MASK), size);
      return s_bios_access_time[size];
   }
   return read_io(physical, value, size);
}

static INLINE TickCount write_memory(VirtualMemoryAddress address, uint32_t value, MemoryAccessSize size)
{
   const uint32_t segment               = SEGMENT(address);
   const PhysicalMemoryAddress physical = PHYSICAL(address);

   if (!IS_MEMORY_SEGMENT(segment))
   {
      if (address != CACHE_CONTROL_ADDRESS)
         return BUS_ERROR;
      g_state.cache_control.bits = value;
      return 0;
   }

   /* With the cache isolated, writing goes to the instruction cache. */
   if (segment != 5 && g_state.cop0_regs.sr.Isc)
   {
      memcpy(ICACHE_LINE_DATA(address) + (address & (CPU_ICACHE_LINE_SIZE - 1)), &value, sizeof(value));
      g_state.icache_tags[CPU_ICACHE_LINE(address)] =
         (address & CPU_ICACHE_TAG_ADDRESS_MASK) | CPU_ICACHE_INVALID_BITS;
      return 0;
   }

   if (physical < RAM_MIRROR_END)
   {
      const uint32_t offset = physical & g_ram_mask;
      if (g_ram_code_pages[offset / HOST_PAGE_SIZE])
         cpu_code_cache_invalidate_page(offset / HOST_PAGE_SIZE);
      store(g_ram + offset, value, size);
      return 0;
   }
   if (IS_SCRATCHPAD_ADDRESS(physical) && segment != 5)
   {
      store(g_state.dcache + (physical & CPU_DCACHE_OFFSET_MASK), value, size);
      return 0;
   }
   if (IS_BIOS_ADDRESS(physical))
      return s_bios_access_time[size];
   write_io(physical, value, size);
   return 0;
}

static INLINE bool check_alignment(VirtualMemoryAddress address, uint32_t bytes, uint32_t exception)
{
   if ((address & (bytes - 1)) == 0)
      return true;
   g_state.cop0_regs.BadVaddr = address;
   cpu_raise_exception(exception);
   return false;
}

static INLINE bool finish_access(TickCount ticks)
{
   if (ticks < 0)
   {
      cpu_raise_exception(CPU_EXCEPTION_DBE);
      return false;
   }
   return true;
}

bool cpu_read_memory_byte(VirtualMemoryAddress address, uint8_t *value)
{
   uint32_t word;
   const TickCount ticks = read_memory(address, &word, MEMORY_ACCESS_SIZE_BYTE);
   *value = (uint8_t)word;
   if (!finish_access(ticks))
      return false;
   g_state.pending_ticks += ticks;
   return true;
}

bool cpu_read_memory_halfword(VirtualMemoryAddress address, uint16_t *value)
{
   uint32_t word;
   TickCount ticks;
   if (!check_alignment(address, 2, CPU_EXCEPTION_ADEL))
      return false;
   ticks  = read_memory(address, &word, MEMORY_ACCESS_SIZE_HALFWORD);
   *value = (uint16_t)word;
   if (!finish_access(ticks))
      return false;
   g_state.pending_ticks += ticks;
   return true;
}

bool cpu_read_memory_word(VirtualMemoryAddress address, uint32_t *value)
{
   TickCount ticks;
   if (!check_alignment(address, 4, CPU_EXCEPTION_ADEL))
      return false;
   ticks = read_memory(address, value, MEMORY_ACCESS_SIZE_WORD);
   if (!finish_access(ticks))
      return false;
   g_state.pending_ticks += ticks;
   return true;
}

bool cpu_write_memory_byte(VirtualMemoryAddress address, uint32_t value)
{
   return finish_access(write_memory(address, value, MEMORY_ACCESS_SIZE_BYTE));
}

bool cpu_write_memory_halfword(VirtualMemoryAddress address, uint32_t value)
{
   return check_alignment(address, 2, CPU_EXCEPTION_ADES) &&
      finish_access(write_memory(address, value, MEMORY_ACCESS_SIZE_HALFWORD));
}

bool cpu_write_memory_word(VirtualMemoryAddress address, uint32_t value)
{
   return check_alignment(address, 4, CPU_EXCEPTION_ADES) &&
      finish_access(write_memory(address, value, MEMORY_ACCESS_SIZE_WORD));
}

/* Generated code */

#define READ_EXCEPTION(excode) ((uint64_t)-(int64_t)(excode))

static INLINE uint64_t thunk_read(uint32_t address, MemoryAccessSize size)
{
   uint32_t value;
   TickCount ticks;

   if (address & ((1u << size) - 1))
   {
      g_state.cop0_regs.BadVaddr = address;
      return READ_EXCEPTION(CPU_EXCEPTION_ADEL);
   }

   ticks = read_memory(address, &value, size);
   if (ticks < 0)
      return READ_EXCEPTION(CPU_EXCEPTION_DBE);
   g_state.pending_ticks += ticks;
   return value;
}

static INLINE uint32_t thunk_write(uint32_t address, uint32_t value, MemoryAccessSize size)
{
   if (address & ((1u << size) - 1))
   {
      g_state.cop0_regs.BadVaddr = address;
      return CPU_EXCEPTION_ADES;
   }
   return (write_memory(address, value, size) < 0) ? CPU_EXCEPTION_DBE : 0;
}

static INLINE uint32_t thunk_unchecked_read(uint32_t address, MemoryAccessSize size)
{
   uint32_t value;
   const TickCount ticks = read_memory(address, &value, size);
   g_state.pending_ticks += ticks;
   return value;
}

static INLINE void thunk_unchecked_write(uint32_t address, uint32_t value, MemoryAccessSize size)
{
   const TickCount ticks = write_memory(address, value, size);
   g_state.pending_ticks += ticks;
}

uint64_t cpu_thunk_read_memory_byte(uint32_t address)
{
   return thunk_read(address, MEMORY_ACCESS_SIZE_BYTE);
}

uint64_t cpu_thunk_read_memory_halfword(uint32_t address)
{
   return thunk_read(address, MEMORY_ACCESS_SIZE_HALFWORD);
}

uint64_t cpu_thunk_read_memory_word(uint32_t address)
{
   return thunk_read(address, MEMORY_ACCESS_SIZE_WORD);
}

uint32_t cpu_thunk_write_memory_byte(uint32_t address, uint32_t value)
{
   return thunk_write(address, value, MEMORY_ACCESS_SIZE_BYTE);
}

uint32_t cpu_thunk_write_memory_halfword(uint32_t address, uint32_t value)
{
   return thunk_write(address, value, MEMORY_ACCESS_SIZE_HALFWORD);
}

uint32_t cpu_thunk_write_memory_word(uint32_t address, uint32_t value)
{
   return thunk_write(address, value, MEMORY_ACCESS_SIZE_WORD);
}

uint32_t cpu_thunk_unchecked_read_memory_byte(uint32_t address)
{
   return thunk_unchecked_read(address, MEMORY_ACCESS_SIZE_BYTE);
}

uint32_t cpu_thunk_unchecked_read_memory_halfword(uint32_t address)
{
   return thunk_unchecked_read(address, MEMORY_ACCESS_SIZE_HALFWORD);
}

uint32_t cpu_thunk_unchecked_read_memory_word(uint32_t address)
{
   return thunk_unchecked_read(address, MEMORY_ACCESS_SIZE_WORD);
}

void cpu_thunk_unchecked_write_memory_byte(uint32_t address, uint32_t value)
{
   thunk_unchecked_write(address, value, MEMORY_ACCESS_SIZE_BYTE);
}

void cpu_thunk_unchecked_write_memory_halfword(uint32_t address, uint32_t value)
{
   thunk_unchecked_write(address, value, MEMORY_ACCESS_SIZE_HALFWORD);
}

void cpu_thunk_unchecked_write_memory_word(uint32_t address, uint32_t value)
{
   thunk_unchecked_write(address, value, MEMORY_ACCESS_SIZE_WORD);
}

/*
 * Instructions
 */

/* word_count words of code, zeros and false where there can be none. */
static INLINE bool read_code(VirtualMemoryAddress address, void *data, uint32_t word_count)
{
   const PhysicalMemoryAddress physical = PHYSICAL(address);

   if (physical < RAM_MIRROR_END)
      memcpy(data, g_ram + (physical & g_ram_mask), word_count * sizeof(uint32_t));
   else if (IS_BIOS_ADDRESS(physical))
      memcpy(data, g_bios + (physical & BIOS_MASK), word_count * sizeof(uint32_t));
   else
   {
      memset(data, 0, word_count * sizeof(uint32_t));
      return false;
   }
   return true;
}

TickCount cpu_instruction_read_ticks(VirtualMemoryAddress address)
{
   const PhysicalMemoryAddress physical = PHYSICAL(address);
   if (physical < RAM_MIRROR_END)
      return RAM_READ_TICKS;
   return IS_BIOS_ADDRESS(physical) ? s_bios_access_time[MEMORY_ACCESS_SIZE_WORD] : 0;
}

/* From that address to the end of its line. */
TickCount cpu_icache_fill_ticks(VirtualMemoryAddress address)
{
   const PhysicalMemoryAddress physical = PHYSICAL(address);
   const TickCount words =
      (TickCount)((CPU_ICACHE_LINE_SIZE - (address & (CPU_ICACHE_LINE_SIZE - 1))) / sizeof(uint32_t));
   if (physical < RAM_MIRROR_END)
      return words;
   return IS_BIOS_ADDRESS(physical) ? (s_bios_access_time[MEMORY_ACCESS_SIZE_WORD] * words) : 0;
}

void cpu_check_icache_tags(uint32_t line_count, TickCount uncached_ticks)
{
   VirtualMemoryAddress pc = g_state.regs.pc & CPU_ICACHE_TAG_ADDRESS_MASK;
   TickCount ticks         = uncached_ticks;

   if (CPU_IS_CACHED_ADDRESS(pc))
   {
      const TickCount ticks_per_line = cpu_icache_fill_ticks(pc);
      uint32_t i;

      ticks = 0;
      for (i = 0; i < line_count; i++, pc += CPU_ICACHE_LINE_SIZE)
      {
         uint32_t *tag = &g_state.icache_tags[CPU_ICACHE_LINE(pc)];
         if (*tag != pc)
         {
            *tag   = pc;
            ticks += ticks_per_line;
         }
      }
   }
   g_state.pending_ticks += ticks;
}

void cpu_clear_icache(void)
{
   uint32_t i;
   memset(g_state.icache_data, 0, sizeof(g_state.icache_data));
   for (i = 0; i < CPU_ICACHE_LINES; i++)
      g_state.icache_tags[i] = CPU_ICACHE_INVALID_BITS;
}

/* From one word of a line to its end. The tag has a bit for each word before
 * that, which is not valid. */
static INLINE void fill_icache_from(VirtualMemoryAddress address, uint32_t word)
{
   const VirtualMemoryAddress line      = address & CPU_ICACHE_TAG_ADDRESS_MASK;
   const PhysicalMemoryAddress physical = PHYSICAL(line);

   read_code(line + word * 4, ICACHE_LINE_DATA(line) + word * 4, 4 - word);
   if (physical < RAM_MIRROR_END)
      g_state.pending_ticks += (TickCount)(4 - word);
   else if (IS_BIOS_ADDRESS(physical))
      g_state.pending_ticks += s_bios_access_time[MEMORY_ACCESS_SIZE_WORD] * (TickCount)(4 - word);
   g_state.icache_tags[CPU_ICACHE_LINE(line)] = line | ((1u << word) - 1);
}

static INLINE void fill_icache(VirtualMemoryAddress address)
{
   switch ((address >> 2) & 3u)
   {
      case 0:
         fill_icache_from(address, 0);
         break;
      case 1:
         fill_icache_from(address, 1);
         break;
      case 2:
         fill_icache_from(address, 2);
         break;
      default:
         fill_icache_from(address, 3);
         break;
   }
}

static bool raise_instruction_bus_error(uint32_t cause, VirtualMemoryAddress address)
{
   cpu_raise_exception_at(cause, address);
   return false;
}

/* This leaves next_instruction alone if it fails: the exception has put the
 * first instruction of its handler there. */
static INLINE bool fetch_uncached(VirtualMemoryAddress address, bool add_ticks)
{
   uint32_t instruction;

   if (!read_code(address, &instruction, 1))
      return raise_instruction_bus_error(CPU_COP0_CAUSE_FOR_EXCEPTION(CPU_EXCEPTION_IBE, false, false, 0), address);

   if (add_ticks)
      g_state.pending_ticks += cpu_instruction_read_ticks(address);
   g_state.next_instruction.bits = instruction;
   return true;
}

static NOINLINE bool fetch_from_nowhere(VirtualMemoryAddress address)
{
   return raise_instruction_bus_error(CPU_COP0_CAUSE_FOR_EXCEPTION(CPU_EXCEPTION_IBE,
            g_state.current_instruction_in_branch_delay_slot, g_state.current_instruction_was_branch_taken, 0),
         address);
}

static INLINE bool finish_fetch(VirtualMemoryAddress address)
{
   g_state.regs.pc  = address;
   g_state.regs.npc = address + sizeof(uint32_t);
   return true;
}

static INLINE bool fetch_from_icache(VirtualMemoryAddress address)
{
   memcpy(&g_state.next_instruction.bits, ICACHE_LINE_DATA(address) + (address & (CPU_ICACHE_LINE_SIZE - 1)),
         sizeof(uint32_t));
   return finish_fetch(address);
}

/* What is not in the cache. */
static NOINLINE bool fetch_slow(VirtualMemoryAddress address)
{
   const uint32_t segment = SEGMENT(address);

   if (segment == 0 || segment == 4)
   {
      fill_icache(address);
      return fetch_from_icache(address);
   }
   if (segment != 5)
      return fetch_from_nowhere(address);
   return fetch_uncached(address, true) && finish_fetch(address);
}

bool cpu_fetch_instruction(void)
{
   /* The word has to be in the line, and the line to be the right one. */
   static const uint32_t masks[4] = {
      CPU_ICACHE_TAG_ADDRESS_MASK | 1, CPU_ICACHE_TAG_ADDRESS_MASK | 2,
      CPU_ICACHE_TAG_ADDRESS_MASK | 4, CPU_ICACHE_TAG_ADDRESS_MASK | 8
   };
   const VirtualMemoryAddress address = g_state.regs.npc;

   if ((address & 0x60000000u) == 0 && /* segment 0 or 4 */
         (g_state.icache_tags[CPU_ICACHE_LINE(address)] & masks[(address >> 2) & 3u]) ==
         (address & CPU_ICACHE_TAG_ADDRESS_MASK))
      return fetch_from_icache(address);
   return fetch_slow(address);
}

bool cpu_fetch_instruction_uncached(void)
{
   const VirtualMemoryAddress address = g_state.regs.npc;

   if (!IS_MEMORY_SEGMENT(SEGMENT(address)))
      return fetch_from_nowhere(address);
   return fetch_uncached(address, false) && finish_fetch(address);
}

/*
 * With no side effects
 */

bool cpu_safe_read_instruction(VirtualMemoryAddress address, uint32_t *value)
{
   return IS_MEMORY_SEGMENT(SEGMENT(address)) && read_code(address, value, 1);
}

/* An aligned access to it is one to this memory of the host, if at all. */
static INLINE uint8_t *safe_pointer(VirtualMemoryAddress address, bool writing)
{
   const uint32_t segment               = SEGMENT(address);
   const PhysicalMemoryAddress physical = PHYSICAL(address);

   if (!IS_MEMORY_SEGMENT(segment))
      return NULL;
   if (physical < RAM_MIRROR_END)
      return g_ram + (physical & g_ram_mask);
   if (IS_SCRATCHPAD_ADDRESS(physical) && segment != 5)
      return g_state.dcache + (physical & CPU_DCACHE_OFFSET_MASK);
   if (!writing && IS_BIOS_ADDRESS(physical))
      return g_bios + (physical & BIOS_MASK);
   return NULL;
}

/* Code is only compiled again if it changed. */
static INLINE bool safe_write(VirtualMemoryAddress address, uint32_t value, MemoryAccessSize size)
{
   const PhysicalMemoryAddress physical = PHYSICAL(address);
   uint8_t *pointer                     = safe_pointer(address, true);

   if (!pointer)
      return false;

   if (load(pointer, size) != value)
   {
      store(pointer, value, size);
      if (physical < RAM_MIRROR_END && g_ram_code_pages[BUS_RAM_PAGE_INDEX(physical)])
         cpu_code_cache_invalidate_page(BUS_RAM_PAGE_INDEX(physical));
   }
   return true;
}

bool cpu_safe_read_memory_byte(VirtualMemoryAddress address, uint8_t *value)
{
   const uint8_t *pointer = safe_pointer(address, false);
   if (!pointer)
      return false;
   *value = *pointer;
   return true;
}

bool cpu_safe_read_memory_halfword(VirtualMemoryAddress address, uint16_t *value)
{
   uint8_t low, high;

   if ((address & 1) == 0)
   {
      const uint8_t *pointer = safe_pointer(address, false);
      if (!pointer)
         return false;
      *value = (uint16_t)load(pointer, MEMORY_ACCESS_SIZE_HALFWORD);
      return true;
   }

   if (!cpu_safe_read_memory_byte(address, &low) || !cpu_safe_read_memory_byte(address + 1, &high))
      return false;
   *value = (uint16_t)(low | (high << 8));
   return true;
}

bool cpu_safe_read_memory_word(VirtualMemoryAddress address, uint32_t *value)
{
   uint16_t low, high;

   if ((address & 3) == 0)
   {
      const uint8_t *pointer = safe_pointer(address, false);
      if (!pointer)
         return false;
      *value = load(pointer, MEMORY_ACCESS_SIZE_WORD);
      return true;
   }

   if (!cpu_safe_read_memory_halfword(address, &low) || !cpu_safe_read_memory_halfword(address + 2, &high))
      return false;
   *value = low | ((uint32_t)high << 16);
   return true;
}

bool cpu_safe_write_memory_byte(VirtualMemoryAddress address, uint8_t value)
{
   return safe_write(address, value, MEMORY_ACCESS_SIZE_BYTE);
}

bool cpu_safe_write_memory_halfword(VirtualMemoryAddress address, uint16_t value)
{
   if ((address & 1) == 0)
      return safe_write(address, value, MEMORY_ACCESS_SIZE_HALFWORD);
   return cpu_safe_write_memory_byte(address, (uint8_t)value) &&
      cpu_safe_write_memory_byte(address + 1, (uint8_t)(value >> 8));
}

bool cpu_safe_write_memory_word(VirtualMemoryAddress address, uint32_t value)
{
   if ((address & 3) == 0)
      return safe_write(address, value, MEMORY_ACCESS_SIZE_WORD);
   return cpu_safe_write_memory_halfword(address, (uint16_t)value) &&
      cpu_safe_write_memory_halfword(address + 2, (uint16_t)(value >> 16));
}

void *cpu_direct_read_pointer(VirtualMemoryAddress address, MemoryAccessSize size, TickCount *read_ticks)
{
   const PhysicalMemoryAddress physical = PHYSICAL(address);
   TickCount ticks;
   void *pointer;

   if (!IS_MEMORY_SEGMENT(SEGMENT(address)))
      return NULL;

   if (physical < RAM_MIRROR_END)
   {
      pointer = g_ram + (physical & g_ram_mask);
      ticks   = RAM_READ_TICKS;
   }
   else if (IS_SCRATCHPAD_ADDRESS(physical))
   {
      pointer = g_state.dcache + (physical & CPU_DCACHE_OFFSET_MASK);
      ticks   = 0;
   }
   else if (IS_BIOS_ADDRESS(physical))
   {
      pointer = g_bios + (physical & BIOS_MASK);
      ticks   = s_bios_access_time[size];
   }
   else
      return NULL;

   if (read_ticks)
      *read_ticks = ticks;
   return pointer;
}

void *cpu_direct_write_pointer(VirtualMemoryAddress address)
{
   const PhysicalMemoryAddress physical = PHYSICAL(address);
   if (!IS_MEMORY_SEGMENT(SEGMENT(address)) || !IS_SCRATCHPAD_ADDRESS(physical))
      return NULL;
   return g_state.dcache + (physical & CPU_DCACHE_OFFSET_MASK);
}

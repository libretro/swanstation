#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>

#include "common/log.h"

#include "bus.h"
#include "cpu_code_block.h"
#include "cpu_code_cache.h"
#include "cpu_core.h"
#include "settings.h"
#include "system.h"
#include "timing_event.h"

#ifdef WITH_RECOMPILER
#include "common/jit_code_buffer.h"
#include "common/page_fault_handler.h"
#include "cpu_recompiler_code_generator.h"
#endif

static const char s_channel[] = "CPU::CodeCache";

/* A block that is recompiled this often within so many frames is interpreted from then on. */
#define RECOMPILE_FRAMES_TO_FALL_BACK_TO_INTERPRETER 100
#define RECOMPILE_COUNT_TO_FALL_BACK_TO_INTERPRETER  20
/* One that is invalidated again within so many frames is not linked any more. */
#define INVALIDATE_THRESHOLD_TO_DISABLE_LINKING      10

/* Code without branches has to end somewhere: a jump into zero-filled RAM runs megabytes of NOPs, more than the code
 * buffer holds. The next block carries on from there. */
#define MAX_BLOCK_INSTRUCTIONS 1024

#define BLOCK_MAP_SIZE           16384u
#define BLOCK_MAP_INDEX(key)     ((((key) >> 2) ^ ((key) >> 16)) & (BLOCK_MAP_SIZE - 1u))

typedef struct block_list
{
   cpu_code_block_t **items;
   uint32_t           count;
   uint32_t           capacity;
} block_list_t;

static cpu_code_block_t *s_blocks[BLOCK_MAP_SIZE];
/* those with code in each page of RAM */
static block_list_t s_page_blocks[RAM_MAX_NUM_PAGES];

/* What a block is read into. The last one can be a branch, with its delay slot after it. */
static cpu_block_instruction_t s_instructions[MAX_BLOCK_INSTRUCTIONS + 1];

static cpu_code_block_t *lookup_block(uint32_t key, bool allow_flush);
static bool revalidate_block(cpu_code_block_t *block, bool allow_flush);

#ifdef WITH_RECOMPILER

/* --- the recompiler's code --- */

/* The code buffer cannot be made executable where it is on macOS or Haiku. The Switch's system gives the memory. */
#if !defined(__HAIKU__) && !defined(__APPLE__) && !defined(HOST_SWITCH)
#define USE_STATIC_CODE_BUFFER 1
#endif

#if defined(CPU_AARCH32) || defined(HOST_SWITCH)
/* A smaller one is more likely to be within reach on 32-bit ARM, and the Switch 2 needs all of it twice. */
#define RECOMPILER_CODE_CACHE_SIZE     (16 * 1024 * 1024)
#define RECOMPILER_FAR_CODE_CACHE_SIZE (8 * 1024 * 1024)
#else
#define RECOMPILER_CODE_CACHE_SIZE     (32 * 1024 * 1024)
#define RECOMPILER_FAR_CODE_CACHE_SIZE (16 * 1024 * 1024)
#endif

/* An instruction that writes to pages with code in them more often than this calls the core instead. */
#define CODE_WRITE_FAULT_THRESHOLD_FOR_SLOWMEM 10

#ifdef USE_STATIC_CODE_BUFFER
#define RECOMPILER_GUARD_SIZE 4096
#ifdef _MSC_VER
__declspec(align(CODE_STORAGE_ALIGNMENT))
#else
__attribute__((aligned(CODE_STORAGE_ALIGNMENT)))
#endif
static uint8_t s_code_storage[RECOMPILER_CODE_CACHE_SIZE + RECOMPILER_FAR_CODE_CACHE_SIZE];
#endif

static jit_code_buffer_t s_code_buffer;
static code_generator_t s_code_generator;

static cpu_host_code_t s_dispatcher;
static cpu_single_block_dispatcher_t s_single_block_dispatcher;

/* Where the code of each block starts. That only goes up until it is all thrown away, so this is in order. An entry
 * whose block has other code by now has none. */
typedef struct host_code_entry
{
   uintptr_t         start;
   cpu_code_block_t *block;
} host_code_entry_t;
static host_code_entry_t *s_host_code_map;
static uint32_t s_host_code_map_count;
static uint32_t s_host_code_map_capacity;

/* --- the map from the PC to code --- */

#define FAST_MAP_TABLE_COUNT 0x10000u
#define FAST_MAP_TABLE_SIZE  0x4000u /* instructions in 64 KB */
#define FAST_MAP_TABLE_SHIFT 16

cpu_host_code_t *g_cpu_code_fast_map[FAST_MAP_TABLE_COUNT];

/* Where there cannot be code, and where there is none yet. A slot gets a table of its own with its first block. */
static cpu_host_code_t s_invalid_code_table[FAST_MAP_TABLE_SIZE];
static cpu_host_code_t s_compile_block_table[FAST_MAP_TABLE_SIZE];

typedef struct fast_map_table
{
   struct fast_map_table *next;
   uint32_t               slot;
   cpu_host_code_t        entries[FAST_MAP_TABLE_SIZE];
} fast_map_table_t;
static fast_map_table_t *s_fast_map_tables;
static fast_map_table_t *s_free_fast_map_tables;

/* How far the PC, of which the dispatcher does not take the upper half off, goes into a table. */
#define FAST_MAP_OFFSET(pc) ((uintptr_t)(pc) * (sizeof(cpu_host_code_t) / CPU_INSTRUCTION_SIZE))
#define FAST_MAP_ENCODE(slot, table) \
   ((cpu_host_code_t*)((uintptr_t)(table) - FAST_MAP_OFFSET((slot) << FAST_MAP_TABLE_SHIFT)))
#define FAST_MAP_ENTRY(pc) \
   ((cpu_host_code_t*)((uintptr_t)g_cpu_code_fast_map[(pc) >> FAST_MAP_TABLE_SHIFT] + FAST_MAP_OFFSET(pc)))

static void compile_current_block(void);
static void run_invalid_code(void);

static void initialize_fast_map(void)
{
   static const uint32_t ranges[][2] = {
      { 0x00000000u, RAM_MIRROR_END },
      { 0x1F000000u, 0x00800000u }, /* EXP1 */
      { BIOS_BASE, BIOS_SIZE }
   };
   static const uint32_t segments[] = { 0x00000000u, 0x80000000u, 0xA0000000u };
   uint32_t i, j, slot;

   for (i = 0; i < FAST_MAP_TABLE_SIZE; i++)
   {
      s_invalid_code_table[i]  = run_invalid_code;
      s_compile_block_table[i] = compile_current_block;
   }

   for (slot = 0; slot < FAST_MAP_TABLE_COUNT; slot++)
      g_cpu_code_fast_map[slot] = FAST_MAP_ENCODE(slot, s_invalid_code_table);
   for (i = 0; i < 3; i++)
   {
      for (j = 0; j < 3; j++)
      {
         const uint32_t first = (segments[i] + ranges[j][0]) >> FAST_MAP_TABLE_SHIFT;
         /* and what comes after each, which code without an end runs into */
         for (slot = first; slot <= first + (ranges[j][1] >> FAST_MAP_TABLE_SHIFT); slot++)
            g_cpu_code_fast_map[slot] = FAST_MAP_ENCODE(slot, s_compile_block_table);
      }
   }
}

/* Nothing is compiled any more. */
static void reset_fast_map(void)
{
   while (s_fast_map_tables)
   {
      fast_map_table_t *table = s_fast_map_tables;
      s_fast_map_tables       = table->next;
      table->next             = s_free_fast_map_tables;
      s_free_fast_map_tables  = table;
      g_cpu_code_fast_map[table->slot] = FAST_MAP_ENCODE(table->slot, s_compile_block_table);
   }
}

static void free_fast_map(void)
{
   reset_fast_map();
   while (s_free_fast_map_tables)
   {
      fast_map_table_t *table = s_free_fast_map_tables;
      s_free_fast_map_tables  = table->next;
      free(table);
   }
}

static void set_fast_map(uint32_t pc, cpu_host_code_t code)
{
   const uint32_t slot = pc >> FAST_MAP_TABLE_SHIFT;

   if (g_cpu_code_fast_map[slot] == FAST_MAP_ENCODE(slot, s_compile_block_table))
   {
      fast_map_table_t *table;
      if (code == compile_current_block)
         return;

      table = s_free_fast_map_tables;
      if (table)
         s_free_fast_map_tables = table->next;
      else
      {
         /* Without one the block is looked up each time. */
         table = (fast_map_table_t*)malloc(sizeof(*table));
         if (!table)
            return;
      }
      memcpy(table->entries, s_compile_block_table, sizeof(table->entries));
      table->slot               = slot;
      table->next               = s_fast_map_tables;
      s_fast_map_tables         = table;
      g_cpu_code_fast_map[slot] = FAST_MAP_ENCODE(slot, table->entries);
   }
   else if (!g_cpu_code_fast_map[slot] || g_cpu_code_fast_map[slot] == FAST_MAP_ENCODE(slot, s_invalid_code_table))
      return;

   *FAST_MAP_ENTRY(pc) = code;
}

/* --- set-up of the recompiler --- */

static bool compile_dispatchers(void)
{
   jit_code_buffer_write_protect(false);
   code_generator_initialize(&s_code_generator, &s_code_buffer);
   s_dispatcher = code_generator_compile_dispatcher(&s_code_generator);
   code_generator_initialize(&s_code_generator, &s_code_buffer);
   s_single_block_dispatcher = code_generator_compile_single_block_dispatcher(&s_code_generator);
   jit_code_buffer_write_protect(true);
   return (s_dispatcher && s_single_block_dispatcher);
}

#ifdef WITH_MMAP_FASTMEM
static bool handle_page_fault(void *exception_pc, void *fault_address, bool is_write)
{
   const uintptr_t fastmem_address = (uintptr_t)fault_address - (uintptr_t)g_state.fastmem_base;
   uint32_t first = 0;
   uint32_t count = s_host_code_map_count;
   uint32_t i;
   cpu_code_block_t *block;

   if (fastmem_address >= FASTMEM_REGION_SIZE)
      return false;

   /* the last block that starts before it */
   while (count > 0)
   {
      const uint32_t half = count / 2;
      if (s_host_code_map[first + half].start <= (uintptr_t)exception_pc)
      {
         first += half + 1;
         count -= half + 1;
      }
      else
         count = half;
   }
   block = (first > 0) ? s_host_code_map[first - 1].block : NULL;
   if (!block)
      return false;

   for (i = 0; i < block->num_backpatches; i++)
   {
      jit_backpatch_t *backpatch = &block->backpatches[i];
      if (backpatch->host_pc != (uint8_t*)exception_pc)
         continue;

      if (is_write && !g_state.cop0_regs.sr.Isc && BUS_IS_RAM_ADDRESS(CPU_VIRTUAL_TO_PHYSICAL((uint32_t)fastmem_address)))
      {
         /* RAM can be written unless there is code in the page. */
         const uint32_t page = BUS_RAM_PAGE_INDEX((uint32_t)fastmem_address);
         if (g_ram_code_pages[page] && ++backpatch->fault_count < CODE_WRITE_FAULT_THRESHOLD_FOR_SLOWMEM)
         {
            cpu_code_cache_invalidate_page(page);
            return true;
         }
      }

      jit_code_buffer_write_protect(false);
      code_generator_backpatch_load_store(backpatch);
      jit_code_buffer_write_protect(true);

      /* It does not come back here. */
      *backpatch = block->backpatches[--block->num_backpatches];
      return true;
   }

   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Access to memory at %p not found in block 0x%08X",
         exception_pc, CPU_BLOCK_KEY_PC(block->key));
   return false;
}
#endif

static void shutdown_fastmem(void)
{
#ifdef WITH_MMAP_FASTMEM
   page_fault_handler_remove();
#endif
   bus_update_fastmem_views(CPU_FASTMEM_MODE_DISABLED);
   cpu_update_fastmem_base();
}

static bool initialize_fastmem(void)
{
   const CPUFastmemMode mode = g_settings.cpu_fastmem_mode;

#ifdef WITH_MMAP_FASTMEM
   if (mode == CPU_FASTMEM_MODE_MMAP && !page_fault_handler_install(handle_page_fault))
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to install page fault handler");
      return false;
   }
#endif

   bus_update_fastmem_views(mode);
   cpu_update_fastmem_base();
   if (bus_fastmem_base(false))
      return true;

   shutdown_fastmem();
   return false;
}

/* Without memory for code the cached interpreter runs. Where RAM cannot be mapped, or there are no page faults to be
 * had, there is still the lookup table. */
static void initialize_recompiler(void)
{
   bool has_buffer = false;

   if (!SETTINGS_USING_RECOMPILER())
      return;

#ifdef USE_STATIC_CODE_BUFFER
   has_buffer = jit_code_buffer_initialize(&s_code_buffer, s_code_storage, sizeof(s_code_storage),
         RECOMPILER_FAR_CODE_CACHE_SIZE, RECOMPILER_GUARD_SIZE);
#endif
   if (!has_buffer)
      has_buffer = jit_code_buffer_allocate(&s_code_buffer, RECOMPILER_CODE_CACHE_SIZE, RECOMPILER_FAR_CODE_CACHE_SIZE);
   if (!has_buffer || !compile_dispatchers())
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR,
            "No memory for the recompiler's code, using the cached interpreter");
      if (has_buffer)
         jit_code_buffer_destroy(&s_code_buffer);
      g_settings.cpu_execution_mode = CPU_EXECUTION_MODE_CACHED_INTERPRETER;
      return;
   }

   initialize_fast_map();

   if (SETTINGS_USING_FASTMEM() && !initialize_fastmem())
   {
      g_settings.cpu_fastmem_mode = CPU_FASTMEM_MODE_LUT;
      if (!initialize_fastmem())
         g_settings.cpu_fastmem_mode = CPU_FASTMEM_MODE_DISABLED;
   }
}

static bool add_block_to_host_code_map(cpu_code_block_t *block)
{
   if (s_host_code_map_count == s_host_code_map_capacity)
   {
      const uint32_t capacity = s_host_code_map_capacity ? (s_host_code_map_capacity * 2) : 4096;
      host_code_entry_t *map  = (host_code_entry_t*)realloc(s_host_code_map, capacity * sizeof(*map));
      if (!map)
         return false;
      s_host_code_map          = map;
      s_host_code_map_capacity = capacity;
   }
   s_host_code_map[s_host_code_map_count].start = (uintptr_t)block->host_code;
   s_host_code_map[s_host_code_map_count].block = block;
   block->host_code_index = s_host_code_map_count++;
   return true;
}

static void remove_block_from_host_code_map(cpu_code_block_t *block)
{
   if (block->host_code)
      s_host_code_map[block->host_code_index].block = NULL;
   block->host_code = NULL;
}
#endif

/* --- links between blocks --- */

static bool reserve_link(cpu_block_link_list_t *list)
{
   if (list->count == list->capacity)
   {
      const uint32_t capacity = list->capacity ? (list->capacity * 2) : 4;
      cpu_block_link_t *items = (cpu_block_link_t*)realloc(list->items, capacity * sizeof(*items));
      if (!items)
         return false;
      list->items    = items;
      list->capacity = capacity;
   }
   return true;
}

static void remove_link(cpu_block_link_list_t *list, const cpu_code_block_t *block)
{
   uint32_t i;
   for (i = 0; i < list->count; i++)
   {
      if (list->items[i].block == block)
      {
         list->items[i] = list->items[--list->count];
         return;
      }
   }
}

/* host_pc is the jump, or NULL when interpreting. */
static void link_block(cpu_code_block_t *from, cpu_code_block_t *to, uint8_t *host_pc, uint8_t *host_resolve_pc,
      uint32_t host_pc_size)
{
   cpu_block_link_t link;

   if (!reserve_link(&from->link_successors) || !reserve_link(&to->link_predecessors))
      return;

   link.block           = to;
   link.host_pc         = host_pc;
   link.host_resolve_pc = host_resolve_pc;
   link.host_pc_size    = host_pc_size;
   from->link_successors.items[from->link_successors.count++] = link;
   link.block           = from;
   to->link_predecessors.items[to->link_predecessors.count++] = link;

#ifdef WITH_RECOMPILER
   if (host_pc)
   {
      jit_code_buffer_write_protect(false);
      code_generator_backpatch_branch(host_pc, host_pc_size, (const uint8_t*)(uintptr_t)to->host_code);
      jit_code_buffer_write_protect(true);
   }
#endif
}

/* Has the jump ask where to go again. */
static void restore_link(const cpu_block_link_t *link)
{
#ifdef WITH_RECOMPILER
   if (link->host_pc)
      code_generator_backpatch_branch(link->host_pc, link->host_pc_size, link->host_resolve_pc);
#endif
}

/* Those to the block and those from it. */
static void unlink_block(cpu_code_block_t *block)
{
   uint32_t i;

   if (block->link_predecessors.count == 0 && block->link_successors.count == 0)
      return;

#ifdef WITH_RECOMPILER
   if (SETTINGS_USING_RECOMPILER())
      jit_code_buffer_write_protect(false);
#endif

   for (i = 0; i < block->link_predecessors.count; i++)
   {
      const cpu_block_link_t *link = &block->link_predecessors.items[i];
      restore_link(link);
      remove_link(&link->block->link_successors, block);
   }
   block->link_predecessors.count = 0;

   /* The other end of these would not know that it is linked when it changes. */
   for (i = 0; i < block->link_successors.count; i++)
   {
      const cpu_block_link_t *link = &block->link_successors.items[i];
      restore_link(link);
      remove_link(&link->block->link_predecessors, block);
   }
   block->link_successors.count = 0;

#ifdef WITH_RECOMPILER
   if (SETTINGS_USING_RECOMPILER())
      jit_code_buffer_write_protect(true);
#endif
}

/* --- blocks --- */

static uint32_t get_next_block_key(void)
{
   return CPU_BLOCK_KEY_PC(g_state.regs.pc) | (g_state.cop0_regs.sr.KUc ? CPU_BLOCK_KEY_USER_MODE : 0u);
}

static cpu_code_block_t **find_block(uint32_t key)
{
   cpu_code_block_t **link = &s_blocks[BLOCK_MAP_INDEX(key)];
   while (*link && (*link)->key != key)
      link = &(*link)->next;
   return link;
}

static void insert_block(cpu_code_block_t *block)
{
   cpu_code_block_t **link = &s_blocks[BLOCK_MAP_INDEX(block->key)];
   block->next = *link;
   *link       = block;
}

static void free_block(cpu_code_block_t *block)
{
   free(block->instructions);
   free(block->link_predecessors.items);
   free(block->link_successors.items);
#ifdef WITH_RECOMPILER
   free(block->backpatches);
#endif
   free(block);
}

/* The pages of RAM that it is in: a block with 1025 instructions can be in two. */
static uint32_t get_block_pages(const cpu_code_block_t *block, uint32_t *pages)
{
   const uint32_t first = CPU_BLOCK_KEY_PHYSICAL_PC(block->key);
   const uint32_t last  = first + (block->num_instructions - 1u) * CPU_INSTRUCTION_SIZE;
   uint32_t count       = 0;

   if (!BUS_IS_RAM_ADDRESS(first))
      return 0;
   pages[count++] = BUS_RAM_PAGE_INDEX(first);
   if (first / HOST_PAGE_SIZE != last / HOST_PAGE_SIZE && BUS_IS_RAM_ADDRESS(last))
      pages[count++] = BUS_RAM_PAGE_INDEX(last);
   return count;
}

static bool add_block_to_page_map(cpu_code_block_t *block)
{
   uint32_t i;
   uint32_t pages[2];
   const uint32_t num_pages = get_block_pages(block, pages);

   for (i = 0; i < num_pages; i++)
   {
      block_list_t *list = &s_page_blocks[pages[i]];
      if (list->count == list->capacity)
      {
         const uint32_t capacity  = list->capacity ? (list->capacity * 2) : 16;
         cpu_code_block_t **items = (cpu_code_block_t**)realloc(list->items, capacity * sizeof(*items));
         if (!items)
            return false;
         list->items    = items;
         list->capacity = capacity;
      }
      list->items[list->count++] = block;
      bus_set_ram_code_page(pages[i]);
   }
   return true;
}

static void remove_block_from_page(uint32_t page, const cpu_code_block_t *block)
{
   uint32_t i;
   block_list_t *list = &s_page_blocks[page];
   for (i = 0; i < list->count; i++)
   {
      if (list->items[i] == block)
      {
         list->items[i] = list->items[--list->count];
         return;
      }
   }
}

/* Reads the instructions of a block to s_instructions. Their number, or 0 if there can be no block. */
static uint32_t read_block(cpu_code_block_t *block)
{
   uint32_t pc                 = CPU_BLOCK_KEY_PC(block->key);
   uint32_t count              = 0;
   uint32_t last_cache_line    = CPU_ICACHE_LINES;
   bool is_branch_delay_slot   = false;

   block->icache_line_count              = 0;
   block->uncached_fetch_ticks           = 0;
   block->contains_loadstore_instructions = false;

   for (;;)
   {
      cpu_block_instruction_t *cbi = &s_instructions[count];
      uint32_t flags;

      if (!cpu_safe_read_instruction(pc, &cbi->instruction.bits))
         break;

      flags                             = cpu_instruction_flags(cbi->instruction);
      cbi->pc                           = pc;
      cbi->is_branch_delay_slot         = is_branch_delay_slot;
      cbi->is_branch_instruction        = (flags & CPU_INSTRUCTION_BRANCH) != 0;
      cbi->is_direct_branch_instruction = (flags & CPU_INSTRUCTION_DIRECT_BRANCH) != 0;
      cbi->is_load_instruction          = (flags & CPU_INSTRUCTION_LOAD) != 0;
      cbi->is_store_instruction         = (flags & CPU_INSTRUCTION_STORE) != 0;
      cbi->has_load_delay               = (flags & CPU_INSTRUCTION_LOAD_DELAY) != 0;

      /* What the second branch is relative to is where the first one goes, and only then does it go anywhere itself.
       * The interpreter knows how. */
      if (is_branch_delay_slot && cbi->is_branch_instruction)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Branch in a delay slot at %08X, skipping block", pc);
         return 0;
      }

      if (g_settings.cpu_recompiler_icache)
      {
         const uint32_t cache_line = CPU_ICACHE_LINE(pc);
         if (cache_line != last_cache_line)
         {
            block->icache_line_count++;
            last_cache_line = cache_line;
         }
         block->uncached_fetch_ticks += cpu_instruction_read_ticks(pc);
      }

      if (flags & (CPU_INSTRUCTION_LOAD | CPU_INSTRUCTION_STORE))
         block->contains_loadstore_instructions = true;

      pc += CPU_INSTRUCTION_SIZE;
      count++;

      if (is_branch_delay_slot || (flags & CPU_INSTRUCTION_EXIT_BLOCK))
         break;
      is_branch_delay_slot = cbi->is_branch_instruction;
      if (!is_branch_delay_slot && count >= MAX_BLOCK_INSTRUCTIONS)
         break;
   }

   return count;
}

#ifdef WITH_RECOMPILER
/* With allow_flush the block must not be in the map. */
static bool compile_host_code(cpu_code_block_t *block, bool allow_flush)
{
   bool result;

   if (JIT_CODE_BUFFER_FREE_CODE_SPACE(&s_code_buffer) < block->num_instructions * MAX_NEAR_HOST_BYTES_PER_INSTRUCTION
         || JIT_CODE_BUFFER_FREE_FAR_CODE_SPACE(&s_code_buffer)
            < block->num_instructions * MAX_FAR_HOST_BYTES_PER_INSTRUCTION)
   {
      if (!allow_flush)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Out of code space and cannot flush while compiling %08X.",
               CPU_BLOCK_KEY_PC(block->key));
         return false;
      }
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING, "Out of code space, flushing all blocks.");
      cpu_code_cache_flush();
   }

   jit_code_buffer_write_protect(false);
   code_generator_initialize(&s_code_generator, &s_code_buffer);
   result = code_generator_compile_block(&s_code_generator, block);
   jit_code_buffer_write_protect(true);

   if (result && !add_block_to_host_code_map(block))
   {
      block->host_code = NULL;
      result           = false;
   }
   return result;
}
#endif

static bool compile_block(cpu_code_block_t *block, bool allow_flush)
{
   const uint32_t count = read_block(block);

   if (count > block->instructions_capacity)
   {
      free(block->instructions);
      block->instructions          = (cpu_block_instruction_t*)malloc(count * sizeof(*block->instructions));
      block->instructions_capacity = block->instructions ? count : 0;
   }
   if (count == 0 || !block->instructions)
      return false;
   memcpy(block->instructions, s_instructions, count * sizeof(*block->instructions));
   block->num_instructions = count;

#ifdef WITH_RECOMPILER
   if (SETTINGS_USING_RECOMPILER() && !compile_host_code(block, allow_flush))
      return false;
#endif

   return true;
}

/* It has been compiled, or found to be what is in RAM. */
static void activate_block(cpu_code_block_t *block)
{
   /* Not to know when it is written to is worse than to check the block each time. */
   block->invalidated = !add_block_to_page_map(block);
#ifdef WITH_RECOMPILER
   if (block->host_code)
      set_fast_map(CPU_BLOCK_KEY_PC(block->key), block->invalidated ? compile_current_block : block->host_code);
#endif
}

/* The block if it can be run, compiling it if there is none. Only with allow_flush can all others be thrown away to make
 * space. */
static cpu_code_block_t *lookup_block(uint32_t key, bool allow_flush)
{
   cpu_code_block_t *block = *find_block(key);
   bool compiled;

   if (block)
   {
      if (block->interpret || (block->invalidated && !revalidate_block(block, allow_flush)))
         return NULL;
      return block;
   }

   block = (cpu_code_block_t*)calloc(1, sizeof(*block));
   if (!block)
      return NULL;
   block->key                    = key;
   block->can_link               = true;
   block->recompile_frame_number = g_system.frame_number;

   /* Without the instruction cache between them, a program sees what it writes over itself from the second instruction
    * on. That is fetched one by one. */
   if (!SETTINGS_USING_RECOMPILER() && CPU_SEGMENT_FOR_ADDRESS(CPU_BLOCK_KEY_PC(key)) == CPU_SEGMENT_KSEG1
         && BUS_IS_RAM_ADDRESS(CPU_BLOCK_KEY_PHYSICAL_PC(key)))
   {
      block->interpret = true;
      insert_block(block);
      return NULL;
   }

   compiled = compile_block(block, allow_flush);
   if (!compiled)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to compile block at PC=0x%08X", CPU_BLOCK_KEY_PC(key));
      if (!allow_flush)
      {
         /* It may be possible when there is space. */
         free_block(block);
         return NULL;
      }
      block->interpret = true;
   }

   insert_block(block);
   if (!compiled)
      return NULL;
   activate_block(block);
   return block;
}

/* Whether the block, which was invalidated, can still be run, or again after having been recompiled. */
static bool revalidate_block(cpu_code_block_t *block, bool allow_flush)
{
   uint32_t i;
   uint32_t frame_number;

   for (i = 0; i < block->num_instructions; i++)
   {
      uint32_t bits = 0;
      cpu_safe_read_instruction(block->instructions[i].pc, &bits);
      if (block->instructions[i].instruction.bits != bits)
         break;
   }
   if (i > 0 && i == block->num_instructions)
   {
      activate_block(block);
      return true;
   }

   /* Everything may be thrown away to make space for it, but not the block itself. Invalidating it took it out of
    * everything else but the links that were made since. */
   *find_block(block->key) = block->next;
   unlink_block(block);
#ifdef WITH_RECOMPILER
   if (SETTINGS_USING_RECOMPILER())
   {
      set_fast_map(CPU_BLOCK_KEY_PC(block->key), compile_current_block);
      remove_block_from_host_code_map(block);
   }
#endif

   frame_number = g_system.frame_number;
   if (frame_number - block->recompile_frame_number <= RECOMPILE_FRAMES_TO_FALL_BACK_TO_INTERPRETER)
      block->recompile_count++;
   else
   {
      block->recompile_frame_number = frame_number;
      block->recompile_count        = 0;
   }

   if (block->recompile_count >= RECOMPILE_COUNT_TO_FALL_BACK_TO_INTERPRETER || !compile_block(block, allow_flush))
   {
      /* Without instructions it is compiled the next time. */
      block->num_instructions = 0;
      block->interpret        = (allow_flush || block->recompile_count >= RECOMPILE_COUNT_TO_FALL_BACK_TO_INTERPRETER);
      insert_block(block);
      return false;
   }

   insert_block(block);
   activate_block(block);
   return true;
}

/* allow_frame_invalidation if it is because of what the game does. */
static void invalidate_block(cpu_code_block_t *block, bool allow_frame_invalidation)
{
   block->invalidated = true;

   if (block->can_link)
   {
      const uint32_t frame_number = g_system.frame_number;
      if (!allow_frame_invalidation)
         block->invalidate_frame_number = frame_number - INVALIDATE_THRESHOLD_TO_DISABLE_LINKING - 1;
      else if (frame_number - block->invalidate_frame_number <= INVALIDATE_THRESHOLD_TO_DISABLE_LINKING)
         block->can_link = false;
      else
         block->invalidate_frame_number = frame_number;
   }

   unlink_block(block);

#ifdef WITH_RECOMPILER
   if (SETTINGS_USING_RECOMPILER())
      set_fast_map(CPU_BLOCK_KEY_PC(block->key), compile_current_block);
#endif
}

void cpu_code_cache_invalidate_page(uint32_t page_index)
{
   uint32_t i;
   block_list_t *list = &s_page_blocks[page_index];

   for (i = 0; i < list->count; i++)
   {
      uint32_t j;
      uint32_t pages[2];
      cpu_code_block_t *block  = list->items[i];
      const uint32_t num_pages = get_block_pages(block, pages);
      invalidate_block(block, true);
      for (j = 0; j < num_pages; j++)
      {
         if (pages[j] != page_index)
            remove_block_from_page(pages[j], block);
      }
   }

   /* They are added again when they are run. */
   list->count = 0;
   bus_clear_ram_code_page(page_index);
}

static void clear_page_map(void)
{
   uint32_t i;
   bus_clear_ram_code_pages();
   for (i = 0; i < RAM_MAX_NUM_PAGES; i++)
      s_page_blocks[i].count = 0;
}

void cpu_code_cache_invalidate_all(void)
{
   uint32_t i;
   for (i = 0; i < BLOCK_MAP_SIZE; i++)
   {
      cpu_code_block_t *block;
      for (block = s_blocks[i]; block; block = block->next)
      {
         if (!block->interpret && !block->invalidated)
            invalidate_block(block, false);
      }
   }
   clear_page_map();
}

void cpu_code_cache_invalidate_code_pages(PhysicalMemoryAddress address, uint32_t word_count)
{
   /* address is the lowest word written; the range may wrap at the end of RAM. */
   const uint32_t page_mask  = g_ram_mask / HOST_PAGE_SIZE;
   const uint32_t start_page = BUS_RAM_PAGE_INDEX(address);
   uint32_t num_pages = ((address & HOST_PAGE_OFFSET_MASK) + word_count * 4u + HOST_PAGE_OFFSET_MASK) / HOST_PAGE_SIZE;
   uint32_t i;

   if (num_pages > page_mask + 1)
      num_pages = page_mask + 1;
   for (i = 0; i < num_pages; i++)
   {
      const uint32_t page = (start_page + i) & page_mask;
      if (g_ram_code_pages[page])
         cpu_code_cache_invalidate_page(page);
   }
}

/* --- all of it --- */

static void clear_blocks(void)
{
   uint32_t i;

   clear_page_map();
   for (i = 0; i < BLOCK_MAP_SIZE; i++)
   {
      while (s_blocks[i])
      {
         cpu_code_block_t *block = s_blocks[i];
         s_blocks[i]             = block->next;
         free_block(block);
      }
   }

#ifdef WITH_RECOMPILER
   s_host_code_map_count = 0;
   jit_code_buffer_reset(&s_code_buffer);
   reset_fast_map();
#endif
}

void cpu_code_cache_initialize(void)
{
#ifdef WITH_RECOMPILER
   initialize_recompiler();
#endif
}

void cpu_code_cache_shutdown(void)
{
   uint32_t i;

   clear_blocks();
   for (i = 0; i < RAM_MAX_NUM_PAGES; i++)
      free(s_page_blocks[i].items);
   memset(s_page_blocks, 0, sizeof(s_page_blocks));

#ifdef WITH_RECOMPILER
   shutdown_fastmem();
   free_fast_map();
   free(s_host_code_map);
   s_host_code_map          = NULL;
   s_host_code_map_capacity = 0;
   jit_code_buffer_destroy(&s_code_buffer);
#endif
}

void cpu_code_cache_reinitialize(void)
{
   clear_blocks();
#ifdef WITH_RECOMPILER
   shutdown_fastmem();
   jit_code_buffer_destroy(&s_code_buffer);
   initialize_recompiler();
#endif
}

void cpu_code_cache_flush(void)
{
   clear_blocks();
#ifdef WITH_RECOMPILER
   /* The same code in the same place: a dispatcher may be what called this. */
   if (SETTINGS_USING_RECOMPILER())
      compile_dispatchers();
#endif
}

/* --- running blocks --- */

/* The block after this one, if it can go straight on there. */
static cpu_code_block_t *get_next_block(cpu_code_block_t *block, uint32_t key)
{
   cpu_code_block_t *next = NULL;
   uint32_t i;

   if (key == block->key)
      return (!block->invalidated || revalidate_block(block, true)) ? block : NULL;
   if (block->invalidated)
      return NULL;

   for (i = 0; i < block->link_successors.count; i++)
   {
      next = block->link_successors.items[i].block;
      if (next->key == key)
         return (!next->invalidated || revalidate_block(next, true)) ? next : NULL;
   }

   /* Without a flush, since the block is still needed. */
   next = lookup_block(key, false);
   if (next)
      link_block(block, next, NULL, NULL, 0);
   return next;
}

void cpu_code_cache_execute(void)
{
   const cpu_interpret_cached_block_t interpret_cached_block     = g_cpu_interpret_cached_block[SETTINGS_PGXP_MODE()];
   const cpu_interpret_uncached_block_t interpret_uncached_block = g_cpu_interpret_uncached_block[SETTINGS_PGXP_MODE()];

   g_using_interpreter = false;
   g_state.frame_done  = false;

   while (!g_state.frame_done)
   {
      cpu_code_block_t *block = NULL;

      if (CPU_HAS_PENDING_INTERRUPT())
      {
         cpu_safe_read_instruction(g_state.regs.pc, &g_state.next_instruction.bits);
         cpu_dispatch_interrupt();
      }

      timing_events_update_cpu_downcount();

      while (g_state.pending_ticks < g_state.downcount)
      {
         if (!block)
            block = lookup_block(get_next_block_key(), true);
         if (!block)
         {
            interpret_uncached_block();
            continue;
         }

         if (g_settings.cpu_recompiler_icache)
            cpu_check_icache_tags(block->icache_line_count, block->uncached_fetch_ticks);
         interpret_cached_block(block->instructions, block->instructions + block->num_instructions);

         if (g_state.pending_ticks < g_state.downcount)
            block = get_next_block(block, get_next_block_key());
      }

      timing_events_run();
   }
}

#ifdef WITH_RECOMPILER

void cpu_code_cache_execute_recompiler(void)
{
   g_using_interpreter = false;
   g_state.frame_done  = false;
   s_dispatcher();
}

/* The dispatcher calls it where there is no code for the PC. */
static void compile_current_block(void)
{
   const cpu_code_block_t *block = lookup_block(get_next_block_key(), true);
   if (block)
      s_single_block_dispatcher(block->host_code);
   else
      g_cpu_interpret_uncached_block[SETTINGS_PGXP_MODE()]();
}

static void run_invalid_code(void)
{
   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Trying to execute invalid code at 0x%08X", g_state.regs.pc);
   g_cpu_interpret_uncached_block[SETTINGS_PGXP_MODE()]();
}

void cpu_code_cache_resolve_branch(cpu_code_block_t *block, uint8_t *host_pc, uint8_t *host_resolve_pc,
      uint32_t host_pc_size)
{
   cpu_code_block_t *successor = lookup_block(get_next_block_key(), false);
   if (successor && block->can_link && successor->can_link)
   {
      link_block(block, successor, host_pc, host_resolve_pc, host_pc_size);
      return;
   }

   /* Makes it leave to the dispatcher instead. */
   jit_code_buffer_write_protect(false);
   code_generator_backpatch_return(host_pc, host_pc_size);
   jit_code_buffer_write_protect(true);
}

#endif

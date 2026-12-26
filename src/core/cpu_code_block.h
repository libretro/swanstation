#ifndef SWANSTATION_CORE_CPU_CODE_BLOCK_H
#define SWANSTATION_CORE_CPU_CODE_BLOCK_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "cpu_types.h"

#ifdef WITH_RECOMPILER
#include "cpu_recompiler_types.h"
#endif

/* Between the code cache and the recompiler. */

typedef void (*cpu_host_code_t)(void);

typedef struct cpu_code_block cpu_code_block_t;

/* A block that goes on in another one without looking it up. */
typedef struct cpu_block_link
{
   cpu_code_block_t *block;
   uint8_t          *host_pc;         /* the jump, or NULL when interpreting */
   uint8_t          *host_resolve_pc; /* what it goes to without the link */
   uint32_t          host_pc_size;
} cpu_block_link_t;

typedef struct cpu_block_link_list
{
   cpu_block_link_t *items;
   uint32_t          count;
   uint32_t          capacity;
} cpu_block_link_list_t;

/* The address of the first instruction, with a bit set for user mode. */
#define CPU_BLOCK_KEY_USER_MODE        1u
#define CPU_BLOCK_KEY_PC(key)          ((key) & ~3u)
#define CPU_BLOCK_KEY_PHYSICAL_PC(key) (CPU_BLOCK_KEY_PC(key) & CPU_PHYSICAL_MEMORY_ADDRESS_MASK)

struct cpu_code_block
{
   uint32_t key;

   /* Cannot be compiled, or is too often: only says so. */
   bool     interpret;
   /* It may not be what is in RAM any more. */
   bool     invalidated;
   bool     can_link;
   bool     contains_loadstore_instructions;

   cpu_block_instruction_t *instructions;
   uint32_t                 num_instructions;
   uint32_t                 instructions_capacity;

   TickCount uncached_fetch_ticks;
   uint32_t  icache_line_count;

   uint32_t  recompile_frame_number;
   uint32_t  recompile_count;
   uint32_t  invalidate_frame_number;

   /* in the same bucket of the map */
   cpu_code_block_t *next;

   cpu_block_link_list_t link_predecessors;
   cpu_block_link_list_t link_successors;

#ifdef WITH_RECOMPILER
   cpu_host_code_t  host_code;
   uint32_t         host_code_size;
   uint32_t         host_code_index; /* in the map of all of it */

   jit_backpatch_t *backpatches;
   uint32_t         num_backpatches;
   uint32_t         backpatches_capacity;
#endif
};

#ifdef WITH_RECOMPILER
RETRO_BEGIN_DECLS

/* 64K tables for the upper half of the PC, each an offset away from where it is, so that the whole
 * PC can index it. */
extern cpu_host_code_t *g_cpu_code_fast_map[0x10000];

/* What the jump at the end of a block calls first: makes it go to the block at the PC. */
void cpu_code_cache_resolve_branch(cpu_code_block_t *block, uint8_t *host_pc, uint8_t *host_resolve_pc,
      uint32_t host_pc_size);

RETRO_END_DECLS
#endif

#endif

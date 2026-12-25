#ifndef SWANSTATION_COMMON_MEMORY_ARENA_H
#define SWANSTATION_COMMON_MEMORY_ARENA_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* A block of shared memory that can be mapped at several addresses. */
typedef struct memory_arena
{
   void  *file_handle; /* Windows */
   size_t size;
   int    shmem_fd;    /* everything else; -1 when closed */
   bool   writable;
   bool   executable;
} memory_arena_t;

#define MEMORY_ARENA_INIT {NULL, 0, -1, false, false}

bool  memory_arena_create(memory_arena_t *arena, size_t size, bool writable, bool executable);
void  memory_arena_destroy(memory_arena_t *arena);

/* An address range of that size which was free a moment ago. */
void *memory_arena_find_base_address(size_t size);

void *memory_arena_map(memory_arena_t *arena, size_t offset, size_t size,
      bool writable, bool executable, void *fixed_address);
bool  memory_arena_flush(void *address, size_t size);
bool  memory_arena_unmap(void *address, size_t size);

/* Address space kept inaccessible. */
void *memory_arena_reserve(size_t size, void *fixed_address);
bool  memory_arena_unreserve(void *address, size_t size);

bool  memory_arena_protect(void *address, size_t length, bool readable, bool writable, bool executable);

RETRO_END_DECLS

#endif

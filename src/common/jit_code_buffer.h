#ifndef SWANSTATION_COMMON_JIT_CODE_BUFFER_H
#define SWANSTATION_COMMON_JIT_CODE_BUFFER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "switch_host.h"

RETRO_BEGIN_DECLS

/* Every address of the buffer's is where the code runs. This is where to
 * write it, which on the Switch is another. */
#ifdef HOST_SWITCH
extern ptrdiff_t g_jit_code_buffer_write_offset;
#define JIT_CODE_BUFFER_WRITABLE(ptr) ((void*)((uint8_t*)(ptr) + g_jit_code_buffer_write_offset))
#else
#define JIT_CODE_BUFFER_WRITABLE(ptr) ((void*)(ptr))
#endif

/* Executable memory handed out front to back: a near region for block
 * bodies and a far region for their slow paths. */
typedef struct jit_code_buffer
{
   uint8_t *code_ptr;
   uint8_t *free_code_ptr;
   uint8_t *far_code_ptr;
   uint8_t *free_far_code_ptr;
   uint32_t code_size;
   uint32_t code_used;
   uint32_t far_code_size;
   uint32_t far_code_used;
   uint32_t total_size;
   uint32_t guard_size;
   uint32_t old_protection;
   bool     owns_buffer;
} jit_code_buffer_t;

#define JIT_CODE_BUFFER_FREE_CODE_SPACE(b)     ((uint32_t)((b)->code_size - (b)->code_used))
#define JIT_CODE_BUFFER_FREE_FAR_CODE_SPACE(b) ((uint32_t)((b)->far_code_size - (b)->far_code_used))

/* Maps a buffer of its own. */
bool jit_code_buffer_allocate(jit_code_buffer_t *buf, uint32_t size, uint32_t far_code_size);

/* Makes the caller's memory executable, with guard_size inaccessible
 * bytes at each end. Not on the Switch. */
bool jit_code_buffer_initialize(jit_code_buffer_t *buf, void *buffer, uint32_t size,
      uint32_t far_code_size, uint32_t guard_size);

void jit_code_buffer_destroy(jit_code_buffer_t *buf);
void jit_code_buffer_reset(jit_code_buffer_t *buf);

void jit_code_buffer_commit_code(jit_code_buffer_t *buf, uint32_t length);
void jit_code_buffer_commit_far_code(jit_code_buffer_t *buf, uint32_t length);

/* Pads the near region up to a power-of-two alignment. */
void jit_code_buffer_align(jit_code_buffer_t *buf, uint32_t alignment, uint8_t padding_value);

void jit_code_buffer_flush_instruction_cache(void *address, uint32_t size);

/* Apple Silicon macOS keeps JIT memory either writable or executable
 * per thread; nothing to toggle anywhere else. */
#if defined(__APPLE__) && defined(__aarch64__) && TARGET_OS_OSX
void jit_code_buffer_write_protect(bool enabled);
#else
#define jit_code_buffer_write_protect(enabled) ((void)0)
#endif

RETRO_END_DECLS

#endif

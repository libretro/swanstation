#include "jit_code_buffer.h"

#include <string.h>

#include "platform.h"

#if defined(_WIN32)
#include "windows_headers.h"
#elif defined(HOST_SWITCH)
ptrdiff_t g_jit_code_buffer_write_offset;
#else
#include <errno.h>
#include <sys/mman.h>
#define HAVE_JIT_MMAP 1
#endif

#if defined(__APPLE__)
#include <libkern/OSCacheControl.h>
#if defined(__aarch64__)
#include <pthread.h>
#endif
#endif

bool jit_code_buffer_allocate(jit_code_buffer_t *buf, uint32_t size, uint32_t far_code_size)
{
   void *ptr;

   jit_code_buffer_destroy(buf);

#if defined(_WIN32)
   ptr = VirtualAlloc(NULL, size + far_code_size, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
   if (!ptr)
      return false;
#elif defined(HOST_SWITCH)
   ptr = switch_code_make(size + far_code_size, &g_jit_code_buffer_write_offset);
   if (!ptr)
      return false;
#else
   {
      int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(__APPLE__) && defined(__aarch64__)
      /* Required on Apple Silicon, along with the write protection toggle. */
      flags |= MAP_JIT;
#endif
      ptr = mmap(NULL, size + far_code_size, PROT_READ | PROT_WRITE | PROT_EXEC, flags, -1, 0);
      if (ptr == MAP_FAILED)
         return false;
   }
#endif

   buf->total_size        = size + far_code_size;
   buf->code_ptr          = (uint8_t*)ptr;
   buf->free_code_ptr     = buf->code_ptr;
   buf->code_size         = size;
   buf->code_used         = 0;
   buf->far_code_ptr      = buf->code_ptr + size;
   buf->free_far_code_ptr = buf->far_code_ptr;
   buf->far_code_size     = far_code_size;
   buf->far_code_used     = 0;
   buf->old_protection    = 0;
   buf->owns_buffer       = true;
   return true;
}

#ifndef HOST_SWITCH
bool jit_code_buffer_initialize(jit_code_buffer_t *buf, void *buffer, uint32_t size,
      uint32_t far_code_size, uint32_t guard_size)
{
   uint8_t *guard_at_end = ((uint8_t*)buffer + size) - guard_size;

   jit_code_buffer_destroy(buf);

   if ((far_code_size > 0 && guard_size >= far_code_size) || (far_code_size + (guard_size * 2)) > size)
      return false;

#if defined(_WIN32)
   {
      DWORD old_protect       = 0;
      DWORD old_guard_protect = 0;
      if (!VirtualProtect(buffer, size, PAGE_EXECUTE_READWRITE, &old_protect))
         return false;
      if (guard_size > 0
            && (!VirtualProtect(buffer, guard_size, PAGE_NOACCESS, &old_guard_protect)
             || !VirtualProtect(guard_at_end, guard_size, PAGE_NOACCESS, &old_guard_protect)))
         return false;
      buf->old_protection = (uint32_t)old_protect;
   }
#else
   if (mprotect(buffer, size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
      return false;
   if (guard_size > 0
         && (mprotect(buffer, guard_size, PROT_NONE) != 0 || mprotect(guard_at_end, guard_size, PROT_NONE) != 0))
      return false;
   buf->old_protection = PROT_READ | PROT_WRITE;
#endif

   buf->code_ptr          = (uint8_t*)buffer;
   buf->total_size        = size;
   buf->free_code_ptr     = buf->code_ptr + guard_size;
   buf->code_size         = size - far_code_size - (guard_size * 2);
   buf->code_used         = 0;
   buf->far_code_ptr      = buf->code_ptr + buf->code_size;
   buf->free_far_code_ptr = buf->far_code_ptr;
   buf->far_code_size     = far_code_size - guard_size;
   buf->far_code_used     = 0;
   buf->guard_size        = guard_size;
   buf->owns_buffer       = false;
   return true;
}
#endif

void jit_code_buffer_destroy(jit_code_buffer_t *buf)
{
   if (buf->owns_buffer)
   {
#if defined(_WIN32)
      VirtualFree(buf->code_ptr, 0, MEM_RELEASE);
#elif defined(HOST_SWITCH)
      switch_code_free();
#else
      munmap(buf->code_ptr, buf->total_size);
#endif
   }
#ifndef HOST_SWITCH
   else if (buf->code_ptr)
   {
#if defined(_WIN32)
      DWORD old_protect = 0;
      VirtualProtect(buf->code_ptr, buf->total_size, buf->old_protection, &old_protect);
#else
      mprotect(buf->code_ptr, buf->total_size, (int)buf->old_protection);
#endif
   }
#endif

   memset(buf, 0, sizeof(*buf));
}

void jit_code_buffer_commit_code(jit_code_buffer_t *buf, uint32_t length)
{
   if (length == 0)
      return;

#if defined(CPU_AARCH32) || defined(CPU_AARCH64)
   /* Instruction and data caches are not coherent on ARM. */
   jit_code_buffer_flush_instruction_cache(buf->free_code_ptr, length);
#endif
   buf->free_code_ptr += length;
   buf->code_used     += length;
}

void jit_code_buffer_commit_far_code(jit_code_buffer_t *buf, uint32_t length)
{
   if (length == 0)
      return;

#if defined(CPU_AARCH32) || defined(CPU_AARCH64)
   jit_code_buffer_flush_instruction_cache(buf->free_far_code_ptr, length);
#endif
   buf->free_far_code_ptr += length;
   buf->far_code_used     += length;
}

void jit_code_buffer_reset(jit_code_buffer_t *buf)
{
   /* Nothing allocated when running the interpreter. */
   if (!buf->code_ptr)
      return;

   jit_code_buffer_write_protect(false);

   buf->free_code_ptr = buf->code_ptr + buf->guard_size;
   buf->code_used     = 0;
   memset(JIT_CODE_BUFFER_WRITABLE(buf->free_code_ptr), 0, buf->code_size);
   jit_code_buffer_flush_instruction_cache(buf->free_code_ptr, buf->code_size);

   if (buf->far_code_size > 0)
   {
      buf->free_far_code_ptr = buf->far_code_ptr;
      buf->far_code_used     = 0;
      memset(JIT_CODE_BUFFER_WRITABLE(buf->free_far_code_ptr), 0, buf->far_code_size);
      jit_code_buffer_flush_instruction_cache(buf->free_far_code_ptr, buf->far_code_size);
   }

   jit_code_buffer_write_protect(true);
}

void jit_code_buffer_align(jit_code_buffer_t *buf, uint32_t alignment, uint8_t padding_value)
{
   const uintptr_t pos       = (uintptr_t)buf->free_code_ptr;
   const uintptr_t aligned   = (pos + (alignment - 1)) & ~(uintptr_t)(alignment - 1);
   const uint32_t  space     = JIT_CODE_BUFFER_FREE_CODE_SPACE(buf);
   uint32_t        num_bytes = (uint32_t)(aligned - pos);

   if (num_bytes > space)
      num_bytes = space;

   memset(JIT_CODE_BUFFER_WRITABLE(buf->free_code_ptr), padding_value, num_bytes);
   buf->free_code_ptr += num_bytes;
   buf->code_used     += num_bytes;
}

void jit_code_buffer_flush_instruction_cache(void *address, uint32_t size)
{
#if defined(_WIN32)
   FlushInstructionCache(GetCurrentProcess(), address, size);
#elif defined(HOST_SWITCH)
   switch_code_publish(address, size);
#elif defined(__APPLE__)
   /* Apple's own call. On iOS and tvOS the builtin below becomes a call
    * to a compiler-rt symbol those SDKs do not ship. */
   sys_icache_invalidate(address, size);
#elif defined(__GNUC__) || defined(__clang__)
   __builtin___clear_cache((char*)address, (char*)address + size);
#else
#error Unknown platform.
#endif
}

#if defined(__APPLE__) && defined(__aarch64__) && TARGET_OS_OSX
void jit_code_buffer_write_protect(bool enabled)
{
   static bool initialized;
   static bool needs_write_protect;

   if (!initialized)
   {
      initialized         = true;
      needs_write_protect = (pthread_jit_write_protect_supported_np() != 0);
   }

   if (needs_write_protect)
      pthread_jit_write_protect_np(enabled ? 1 : 0);
}
#endif

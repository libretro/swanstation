#include "switch_host.h"

#ifdef HOST_SWITCH

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>
#ifdef __SWITCH2__
#include <kaihen.h>
#endif

#include "log.h"

static const char s_channel[] = "SwitchHost";

/*
 * Code
 *
 * No memory here is both written and run: code is written at one address and
 * runs at another. On the Switch 2 the loader has what runs, and is handed
 * what is to be there.
 */

#define SVC_MAP_PROCESS_MEMORY   0x74
#define SVC_UNMAP_PROCESS_MEMORY 0x75

static struct
{
   Jit      jit;
   uint8_t *run;
   uint8_t *write;     /* NULL: there is no memory */
   bool     mapped;    /* write is a mapping made here */
} s_code;

/* The jit's pages once more, to write to. */
static uint8_t *map_to_write(void *run, size_t size)
{
   void *at;
   bool  done;

   if (!envIsSyscallHinted(SVC_MAP_PROCESS_MEMORY) || !envIsSyscallHinted(SVC_UNMAP_PROCESS_MEMORY)
         || envGetOwnProcessHandle() == INVALID_HANDLE)
      return NULL;

   virtmemLock();
   at   = virtmemFindAslr(size, 0x1000);
   done = at && R_SUCCEEDED(svcMapProcessMemory(at, envGetOwnProcessHandle(), (u64)(uintptr_t)run, size));
   virtmemUnlock();
   return done ? (uint8_t*)at : NULL;
}

void *switch_code_make(size_t size, ptrdiff_t *write_offset)
{
   if (s_code.write)
      return NULL;

   memset(&s_code, 0, sizeof(s_code));
   if (R_FAILED(jitCreate(&s_code.jit, size)))
      return NULL;

   s_code.run = (uint8_t*)jitGetRxAddr(&s_code.jit);
   if (s_code.jit.type == JitType_CodeMemory || s_code.jit.rw_addr != s_code.jit.src_addr)
      s_code.write = (uint8_t*)jitGetRwAddr(&s_code.jit);
   else if (R_SUCCEEDED(jitTransitionToExecutable(&s_code.jit)))
   {
      /* Memory that is either written or run: blocks are linked while others
       * run, so it stays executable. */
      s_code.write  = map_to_write(s_code.run, s_code.jit.size);
      s_code.mapped = s_code.write != NULL;
   }
   if (!s_code.write)
   {
      jitClose(&s_code.jit);
      return NULL;
   }

   *write_offset = (ptrdiff_t)((uintptr_t)s_code.write - (uintptr_t)s_code.run);
   return s_code.run;
}

void switch_code_free(void)
{
   if (!s_code.write)
      return;
   if (s_code.mapped && R_FAILED(svcUnmapProcessMemory(s_code.write, envGetOwnProcessHandle(),
               (u64)(uintptr_t)s_code.run, s_code.jit.size)))
      return;
   jitClose(&s_code.jit);
   s_code.write = NULL;
}

void switch_code_publish(void *address, size_t size)
{
   const size_t offset = (size_t)((uint8_t*)address - s_code.run);
   uint8_t     *from   = s_code.write + offset;

   if (!size)
      return;
#ifdef __SWITCH2__
   if (!s_code.mapped && s_code.jit.type != JitType_CodeMemory)
   {
      if (R_FAILED(kaihenPublishJitAlias(&s_code.jit, offset, from, size)))
      {
         Log_Write(s_channel, "switch_code_publish", LOGLEVEL_ERROR, "Code could not be published");
         abort(); /* What was there before would run. */
      }
   }
   else
#endif
      armDCacheFlush(from, size);
   armICacheInvalidate(address, size);
}

#endif

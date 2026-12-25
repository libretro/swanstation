#include "switch_host.h"

#ifdef HOST_SWITCH

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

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

/*
 * Faults
 *
 * libnx has one handler for a program, which it looks up when that starts. A
 * core that is loaded later (SWITCH_MODULE) asks the frontend for its faults;
 * one that is part of the program has the handler, unless the frontend does.
 */

typedef bool (*switch_fault_function)(ThreadExceptionDump *ctx);
/* RetroArch's os/libnx/crash_handler.c. */
void libnx_set_fault_handler(switch_fault_function handler);
#pragma weak libnx_set_fault_handler

static retro_atomic_ptr_t s_callback;

/* Goes on where the fault was. All is as it was there but x17: a branch needs
 * a register. The offsets are ThreadExceptionDump's. */
void swanstation_switch_resume(const ThreadExceptionDump *ctx) __attribute__((noreturn, visibility("hidden")));
__asm__(
   ".text\n"
   ".align 2\n"
   ".hidden swanstation_switch_resume\n"
   ".globl swanstation_switch_resume\n"
   ".type swanstation_switch_resume, %function\n"
   "swanstation_switch_resume:\n"
   "   ldr w1, [x0, #800]\n"        /* pstate */
   "   msr nzcv, x1\n"
   "   add x1, x0, #288\n"          /* fpu_gprs */
   "   ldp q0, q1, [x1], #32\n"
   "   ldp q2, q3, [x1], #32\n"
   "   ldp q4, q5, [x1], #32\n"
   "   ldp q6, q7, [x1], #32\n"
   "   ldp q8, q9, [x1], #32\n"
   "   ldp q10, q11, [x1], #32\n"
   "   ldp q12, q13, [x1], #32\n"
   "   ldp q14, q15, [x1], #32\n"
   "   ldp q16, q17, [x1], #32\n"
   "   ldp q18, q19, [x1], #32\n"
   "   ldp q20, q21, [x1], #32\n"
   "   ldp q22, q23, [x1], #32\n"
   "   ldp q24, q25, [x1], #32\n"
   "   ldp q26, q27, [x1], #32\n"
   "   ldp q28, q29, [x1], #32\n"
   "   ldp q30, q31, [x1], #32\n"
   "   ldr x17, [x0, #272]\n"       /* pc */
   "   ldr x1, [x0, #264]\n"        /* sp */
   "   mov sp, x1\n"
   "   ldp x29, x30, [x0, #248]\n"
   "   ldp x2, x3, [x0, #32]\n"
   "   ldp x4, x5, [x0, #48]\n"
   "   ldp x6, x7, [x0, #64]\n"
   "   ldp x8, x9, [x0, #80]\n"
   "   ldp x10, x11, [x0, #96]\n"
   "   ldp x12, x13, [x0, #112]\n"
   "   ldp x14, x15, [x0, #128]\n"
   "   ldr x16, [x0, #144]\n"
   "   ldp x18, x19, [x0, #160]\n"
   "   ldp x20, x21, [x0, #176]\n"
   "   ldp x22, x23, [x0, #192]\n"
   "   ldp x24, x25, [x0, #208]\n"
   "   ldp x26, x27, [x0, #224]\n"
   "   ldr x28, [x0, #240]\n"
   "   ldp x0, x1, [x0, #16]\n"
   "   br x17\n");

typedef char switch_dump_is_as_the_code_above_has_it[
   (offsetof(ThreadExceptionDump, cpu_gprs) == 16 && offsetof(ThreadExceptionDump, fp) == 248
    && offsetof(ThreadExceptionDump, sp) == 264 && offsetof(ThreadExceptionDump, pc) == 272
    && offsetof(ThreadExceptionDump, fpu_gprs) == 288 && offsetof(ThreadExceptionDump, pstate) == 800) ? 1 : -1];

/* Does not come back from one that was dealt with. */
static bool fault_handler(ThreadExceptionDump *ctx)
{
   /* Another thread's would be put in the same place. */
   const ThreadExceptionDump   regs     = *ctx;
   const page_fault_callback_t callback = (page_fault_callback_t)retro_atomic_load_acquire_ptr(&s_callback);

   /* The syndrome of a data abort says whether it wrote. */
   if (callback
         && callback((void*)(uintptr_t)regs.pc.x, (void*)(uintptr_t)regs.far.x, (regs.esr & (1u << 6)) != 0))
      swanstation_switch_resume(&regs);
   return false;
}

#ifndef SWITCH_MODULE
__attribute__((aligned(16))) u8 __nx_exception_stack[0x10000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);
void __libnx_exception_handler(ThreadExceptionDump *ctx);

void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
   fault_handler(ctx);
   Log_Writef(s_channel, "__libnx_exception_handler", LOGLEVEL_ERROR, "Fault at %p, address %p",
         (void*)(uintptr_t)ctx->pc.x, (void*)(uintptr_t)ctx->far.x);
}
#endif

bool switch_faults_install(page_fault_callback_t callback)
{
#ifdef SWITCH_MODULE
   if (!libnx_set_fault_handler)
      return false;
#endif
   retro_atomic_store_release_ptr(&s_callback, (void*)callback);
   if (libnx_set_fault_handler)
      libnx_set_fault_handler(fault_handler);
   return true;
}

void switch_faults_remove(void)
{
   if (libnx_set_fault_handler)
      libnx_set_fault_handler(NULL);
   retro_atomic_store_release_ptr(&s_callback, NULL);
}

#endif

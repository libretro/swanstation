/* A system for src/common/switch_host.c, on Linux. SWITCH_WAY is how it
 * gives memory for code:
 *    loader   the Switch 2's: what is written is somewhere else altogether,
 *             and only what is published is there to be run (default)
 *    object   one block at two addresses, as from svcCreateCodeMemory()
 *    one      either written or run; what is run can be mapped again
 *    none     not at all
 * And RetroArch's part of a fault: the handler is called as libnx does,
 * with the registers in one place for all threads, on one stack of its own,
 * and has to find its own way back. SWITCH_STATS prints how many there were,
 * and how often code was made, each time that has doubled. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#include <switch.h>

enum { WAY_LOADER, WAY_OBJECT, WAY_ONE, WAY_NONE };

static int way(void)
{
   const char *name = getenv("SWITCH_WAY");
   return !name || !strcmp(name, "loader") ? WAY_LOADER : !strcmp(name, "object") ? WAY_OBJECT
      : !strcmp(name, "one") ? WAY_ONE : WAY_NONE;
}

/* Pages. All of a range has one permission, or the call is refused. */

Result svcSetMemoryPermission(void *at, uint64_t size, uint32_t perm)
{
   if (((uintptr_t)at | size) & 0xfff || !size)
      return 1;
   return mprotect(at, size, perm == Perm_Rw ? PROT_READ | PROT_WRITE : perm == Perm_R ? PROT_READ : PROT_NONE) != 0;
}

/* Code: one jit is all the core asks for */

static int fd = -1;
static char *hidden;
static unsigned long published, faults;

static void count(unsigned long *n, const char *what)
{
   if (++*n & (*n - 1))
      return;
   if (getenv("SWITCH_STATS"))
      fprintf(stderr, "switch: %lu %s\n", *n, what);
}

bool envIsSyscallHinted(unsigned svc)
{
   return (svc == 0x74 || svc == 0x75) && way() == WAY_ONE;
}

Handle envGetOwnProcessHandle(void)
{
   return way() == WAY_ONE ? 1 : INVALID_HANDLE;
}

void virtmemLock(void) { }
void virtmemUnlock(void) { }

void *virtmemFindAslr(size_t size, size_t guard)
{
   void *at = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
   (void)guard;
   munmap(at, size);
   return at;
}

Result jitCreate(Jit *jit, size_t size)
{
   if (way() == WAY_NONE || fd >= 0)
      return 1;
   fd = memfd_create("switch", 0);
   if (fd < 0 || ftruncate(fd, (off_t)size))
      return 1;
   jit->type     = way() == WAY_OBJECT ? JitType_CodeMemory : JitType_SetProcessMemoryPermission;
   jit->size     = size;
   jit->src_addr = malloc(16);
   jit->rx_addr  = mmap(NULL, size, way() == WAY_ONE ? PROT_NONE : PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
   hidden        = (char *)mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
   jit->rw_addr  = way() == WAY_ONE ? jit->src_addr : way() == WAY_OBJECT ? hidden : calloc(1, size);
   return 0;
}

Result jitTransitionToExecutable(Jit *jit)
{
   return mprotect(jit->rx_addr, jit->size, PROT_READ | PROT_EXEC) != 0;
}

Result jitClose(Jit *jit)
{
   if (jit->rw_addr != jit->src_addr && jit->rw_addr != hidden)
      free(jit->rw_addr);
   free(jit->src_addr);
   munmap(jit->rx_addr, jit->size);
   munmap(hidden, jit->size);
   close(fd);
   fd = -1;
   return 0;
}

Result svcMapProcessMemory(void *dst, Handle process, uint64_t src, uint64_t size)
{
   (void)src;
   return process != 1 || mmap(dst, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0) != dst;
}

Result svcUnmapProcessMemory(void *dst, Handle process, uint64_t src, uint64_t size)
{
   (void)src;
   return process != 1 || munmap(dst, size) != 0;
}

Result kaihenPublishJitAlias(Jit *jit, size_t offset, const void *bytes, size_t size)
{
   if (way() != WAY_LOADER || offset > jit->size || size > jit->size - offset)
      return 1;
   memcpy(hidden + offset, bytes, size);
   return 0;
}

void armDCacheFlush(void *at, size_t size) { (void)at; (void)size; }

void armICacheInvalidate(void *at, size_t size)
{
   /* What emulates this processor may go by the pages that are written to, and
    * these are written to at another address */
   char *page;
   size_t pages;
   count(&published, "times code");
   page  = (char *)((uintptr_t)at & ~(uintptr_t)0xfff);
   pages = (size_t)((char *)at + size - page);
   mprotect(page, pages, PROT_READ);
   mprotect(page, pages, PROT_READ | PROT_EXEC);
   __builtin___clear_cache((char *)at, (char *)at + size);
}

/* Faults */

static bool (*fault_handler)(ThreadExceptionDump *ctx);
static ThreadExceptionDump dump;
static char stack[0x10000] __attribute__((aligned(16)));

static void entry(ThreadExceptionDump *ctx)
{
   if (fault_handler)
      fault_handler(ctx);
   fprintf(stderr, "switch: fault at %lx, address %lx: the program ends\n",
         (unsigned long)ctx->pc.x, (unsigned long)ctx->far.x);
   _exit(139);
}

/* A record of its own after the vector registers' */
static uint32_t esr_of(const ucontext_t *uc)
{
   const char *at = (const char *)uc->uc_mcontext.__reserved;
   for (;;)
   {
      const struct _aarch64_ctx *head = (const struct _aarch64_ctx *)at;
      if (!head->magic || !head->size)
         return 0;
      if (head->magic == ESR_MAGIC)
         return (uint32_t)((const struct esr_context *)at)->esr;
      at += head->size;
   }
}

static void on_signal(int sig, siginfo_t *info, void *at)
{
   ucontext_t *uc = (ucontext_t *)at;
   struct fpsimd_context *fp = (struct fpsimd_context *)uc->uc_mcontext.__reserved;
   int i;
   (void)sig;

   for (i = 0; i < 29; i++)
      dump.cpu_gprs[i].x = uc->uc_mcontext.regs[i];
   dump.fp.x   = uc->uc_mcontext.regs[29];
   dump.lr.x   = uc->uc_mcontext.regs[30];
   dump.sp.x   = uc->uc_mcontext.sp;
   dump.pc.x   = uc->uc_mcontext.pc;
   dump.pstate = (uint32_t)uc->uc_mcontext.pstate;
   dump.far.x  = (uintptr_t)info->si_addr;
   dump.esr    = esr_of(uc);
   if (fp->head.magic == FPSIMD_MAGIC)
      for (i = 0; i < 32; i++)
         dump.fpu_gprs[i].v = fp->vregs[i];
   count(&faults, "faults");
   uc->uc_mcontext.regs[0] = (uintptr_t)&dump;
   uc->uc_mcontext.sp      = (uintptr_t)(stack + sizeof(stack));
   uc->uc_mcontext.pc      = (uintptr_t)entry;
}

void libnx_set_fault_handler(bool (*handler)(ThreadExceptionDump *ctx))
{
   struct sigaction sa;
   memset(&sa, 0, sizeof(sa));
   sa.sa_flags     = SA_SIGINFO;
   sa.sa_sigaction = on_signal;
   sigaction(SIGSEGV, &sa, NULL);
   fault_handler = handler;
}

/* The x86 register indices of ucontext are GNU extensions. */
#if (defined(__linux__) || defined(__ANDROID__)) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "page_fault_handler.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <retro_atomic.h>

#include "log.h"
#include "platform.h"

#include "switch_host.h"

#if defined(_WIN32)
#include "windows_headers.h"
#elif defined(HOST_SWITCH)
/* switch_host.c has the handler. */
#elif defined(__linux__) || defined(__ANDROID__)
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#define USE_SIGSEGV 1
#elif defined(__APPLE__) || defined(__FreeBSD__)
#include <signal.h>
#include <unistd.h>
#define USE_SIGSEGV 1
#endif

#if defined(_WIN32) && (defined(CPU_X64) || defined(CPU_AARCH64))
#define USE_VEH 1
#endif

#if defined(USE_SIGSEGV) && (defined(__APPLE__) || defined(__aarch64__))
#define USE_SIGBUS 1
#endif

#if !defined(RETRO_ATOMIC_LOCK_FREE) || !defined(RETRO_ATOMIC_HAS_PTR)
#error "swanstation needs a lock-free retro_atomic backend with pointer operations"
#endif

static const char s_channel[] = "PageFaultHandler";

/* Read lock-free from the fault context. */
static retro_atomic_ptr_t s_callback;

#if defined(USE_SIGSEGV) && (defined(CPU_AARCH32) || defined(CPU_AARCH64))
static bool is_store_instruction(const void *ptr)
{
#if defined(CPU_AARCH64)
   uint32_t bits;
   memcpy(&bits, ptr, sizeof(bits));

   /* Load/store class at all? */
   if ((bits & 0x0a000000) != 0x08000000)
      return false;

   /* Load/store pair: the L bit is clear for a store. */
   if ((bits & 0x3a000000) == 0x28000000)
      return (bits & (1 << 22)) == 0;

   switch (bits & 0xC4C00000)
   {
      case 0x00000000: /* STRB_w */
      case 0x40000000: /* STRH_w */
      case 0x80000000: /* STR_w */
      case 0xC0000000: /* STR_x */
      case 0x04000000: /* STR_b */
      case 0x44000000: /* STR_h */
      case 0x84000000: /* STR_s */
      case 0xC4000000: /* STR_d */
      case 0x04800000: /* STR_q */
         return true;
      default:
         break;
   }
#else
   (void)ptr;
#endif
   return false;
}
#endif

#if defined(USE_VEH)
static PVOID s_veh_handle;
#if defined(_MSC_VER)
static __declspec(thread) int s_in_handler;
#else
static __thread int s_in_handler;
#endif

static LONG CALLBACK exception_handler(PEXCEPTION_POINTERS exi)
{
   void                 *exception_pc;
   page_fault_callback_t callback;
   bool                  handled = false;

   if (exi->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || s_in_handler)
      return EXCEPTION_CONTINUE_SEARCH;

   s_in_handler = 1;

#if defined(_M_AMD64) || defined(__x86_64__)
   exception_pc = (void*)exi->ContextRecord->Rip;
#elif defined(_M_ARM64) || defined(__aarch64__)
   exception_pc = (void*)exi->ContextRecord->Pc;
#else
   exception_pc = NULL;
#endif

   callback = (page_fault_callback_t)retro_atomic_load_acquire_ptr(&s_callback);
   if (callback)
      handled = callback(exception_pc,
            (void*)exi->ExceptionRecord->ExceptionInformation[1],
            exi->ExceptionRecord->ExceptionInformation[0] == 1);

   s_in_handler = 0;
   return handled ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

#elif defined(USE_SIGSEGV)
static struct sigaction s_old_sigsegv_action;
#if defined(USE_SIGBUS)
static struct sigaction s_old_sigbus_action;
#endif

static void sigsegv_handler(int sig, siginfo_t *info, void *ctx)
{
   void                   *exception_address;
   void                   *exception_pc;
   bool                    is_write;
   page_fault_callback_t   callback;
   const struct sigaction *sa;

   if (info->si_code != SEGV_MAPERR && info->si_code != SEGV_ACCERR)
      return;

#if defined(__linux__) || defined(__ANDROID__)
   exception_address = (void*)info->si_addr;
#if defined(CPU_X64)
   exception_pc      = (void*)((ucontext_t*)ctx)->uc_mcontext.gregs[REG_RIP];
   is_write          = (((ucontext_t*)ctx)->uc_mcontext.gregs[REG_ERR] & 2) != 0;
#elif defined(CPU_AARCH32)
   exception_pc      = (void*)((ucontext_t*)ctx)->uc_mcontext.arm_pc;
   is_write          = is_store_instruction(exception_pc);
#elif defined(CPU_AARCH64)
   exception_pc      = (void*)((ucontext_t*)ctx)->uc_mcontext.pc;
   is_write          = is_store_instruction(exception_pc);
#else
   exception_pc      = NULL;
   is_write          = false;
#endif
#elif defined(__APPLE__)
#if defined(CPU_X64)
   exception_address = (void*)((ucontext_t*)ctx)->uc_mcontext->__es.__faultvaddr;
   exception_pc      = (void*)((ucontext_t*)ctx)->uc_mcontext->__ss.__rip;
   is_write          = (((ucontext_t*)ctx)->uc_mcontext->__es.__err & 2) != 0;
#elif defined(CPU_AARCH64)
   exception_address = (void*)((ucontext_t*)ctx)->uc_mcontext->__es.__far;
   exception_pc      = (void*)((ucontext_t*)ctx)->uc_mcontext->__ss.__pc;
   is_write          = is_store_instruction(exception_pc);
#else
   exception_address = (void*)info->si_addr;
   exception_pc      = NULL;
   is_write          = false;
#endif
#else /* FreeBSD */
#if defined(CPU_X64)
   exception_address = (void*)((ucontext_t*)ctx)->uc_mcontext.mc_addr;
   exception_pc      = (void*)((ucontext_t*)ctx)->uc_mcontext.mc_rip;
   is_write          = (((ucontext_t*)ctx)->uc_mcontext.mc_err & 2) != 0;
#elif defined(CPU_AARCH64)
   exception_address = (void*)info->si_addr;
   exception_pc      = (void*)((ucontext_t*)ctx)->uc_mcontext.mc_gpregs.gp_elr;
   is_write          = is_store_instruction(exception_pc);
#else
   exception_address = (void*)info->si_addr;
   exception_pc      = NULL;
   is_write          = false;
#endif
#endif

   callback = (page_fault_callback_t)retro_atomic_load_acquire_ptr(&s_callback);
   if (callback && callback(exception_pc, exception_address, is_write))
      return;

   /* Not ours: whoever was installed before gets it. */
#if defined(USE_SIGBUS)
   sa = (sig == SIGBUS) ? &s_old_sigbus_action : &s_old_sigsegv_action;
#else
   sa = &s_old_sigsegv_action;
#endif
   if (sa->sa_flags & SA_SIGINFO)
      sa->sa_sigaction(sig, info, ctx);
   else if (sa->sa_handler == SIG_DFL)
      signal(sig, SIG_DFL);
   else if (sa->sa_handler != SIG_IGN)
      sa->sa_handler(sig);
}
#endif

bool page_fault_handler_install(page_fault_callback_t callback)
{
   if (!callback || retro_atomic_load_acquire_ptr(&s_callback))
      return false;

#if defined(USE_VEH)
   s_veh_handle = AddVectoredExceptionHandler(1, exception_handler);
   if (!s_veh_handle)
   {
      Log_Write(s_channel, "page_fault_handler_install", LOGLEVEL_ERROR,
            "Failed to add vectored exception handler");
      return false;
   }
#elif defined(USE_SIGSEGV)
   {
      struct sigaction sa;
      memset(&sa, 0, sizeof(sa));
      sa.sa_sigaction = sigsegv_handler;
      sa.sa_flags     = SA_SIGINFO;
      sigemptyset(&sa.sa_mask);
      if (sigaction(SIGSEGV, &sa, &s_old_sigsegv_action) < 0)
      {
         Log_Writef(s_channel, "page_fault_handler_install", LOGLEVEL_ERROR,
               "sigaction(SIGSEGV) failed: %d", errno);
         return false;
      }
#if defined(USE_SIGBUS)
      if (sigaction(SIGBUS, &sa, &s_old_sigbus_action) < 0)
      {
         Log_Writef(s_channel, "page_fault_handler_install", LOGLEVEL_ERROR,
               "sigaction(SIGBUS) failed: %d", errno);
         sigaction(SIGSEGV, &s_old_sigsegv_action, NULL);
         return false;
      }
#endif
   }
#elif defined(HOST_SWITCH)
   if (!switch_faults_install(callback))
      return false;
#else
   return false;
#endif

   retro_atomic_store_release_ptr(&s_callback, (void*)callback);
   return true;
}

bool page_fault_handler_remove(void)
{
   if (!retro_atomic_load_acquire_ptr(&s_callback))
      return false;

#if defined(USE_VEH)
   RemoveVectoredExceptionHandler(s_veh_handle);
   s_veh_handle = NULL;
#elif defined(HOST_SWITCH)
   switch_faults_remove();
#elif defined(USE_SIGSEGV)
#if defined(USE_SIGBUS)
   if (sigaction(SIGBUS, &s_old_sigbus_action, NULL) < 0)
   {
      Log_Writef(s_channel, "page_fault_handler_remove", LOGLEVEL_ERROR,
            "sigaction(SIGBUS) failed: %d", errno);
      return false;
   }
   memset(&s_old_sigbus_action, 0, sizeof(s_old_sigbus_action));
#endif
   if (sigaction(SIGSEGV, &s_old_sigsegv_action, NULL) < 0)
   {
      Log_Writef(s_channel, "page_fault_handler_remove", LOGLEVEL_ERROR,
            "sigaction(SIGSEGV) failed: %d", errno);
      return false;
   }
   memset(&s_old_sigsegv_action, 0, sizeof(s_old_sigsegv_action));
#endif

   retro_atomic_store_release_ptr(&s_callback, NULL);
   return true;
}

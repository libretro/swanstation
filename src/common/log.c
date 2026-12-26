#include "log.h"

#include <stdio.h>
#include <stdlib.h>

#include <retro_atomic.h>

#if !defined(RETRO_ATOMIC_LOCK_FREE) || !defined(RETRO_ATOMIC_HAS_PTR)
#error "swanstation needs a lock-free retro_atomic backend with pointer operations"
#endif

/* Longest message formatted without touching the heap. */
#define LOG_STACK_SIZE 512

static retro_atomic_ptr_t s_log_interface;
static enum LogLevel s_filter_level = LOGLEVEL_TRACE;

static const enum retro_log_level s_retro_levels[LOGLEVEL_COUNT] = {
   RETRO_LOG_ERROR, RETRO_LOG_ERROR, RETRO_LOG_WARN,  RETRO_LOG_INFO,
   RETRO_LOG_INFO,  RETRO_LOG_INFO,  RETRO_LOG_INFO,  RETRO_LOG_DEBUG,
   RETRO_LOG_DEBUG, RETRO_LOG_DEBUG
};

void Log_SetInterface(retro_log_printf_t log)
{
   retro_atomic_store_release_ptr(&s_log_interface, (void*)log);
}

void Log_SetFilterLevel(enum LogLevel level)
{
   s_filter_level = level;
}

void Log_Write(const char *channel_name, const char *function_name,
      enum LogLevel level, const char *message)
{
   retro_log_printf_t log;

   if (level > s_filter_level || level >= LOGLEVEL_COUNT)
      return;

   log = (retro_log_printf_t)retro_atomic_load_acquire_ptr(&s_log_interface);
   if (log)
      log(s_retro_levels[level], "[%s] %s\n",
            (level <= LOGLEVEL_PERF) ? function_name : channel_name, message);
}

void Log_Writev(const char *channel_name, const char *function_name,
      enum LogLevel level, const char *format, va_list ap)
{
   char    stack[LOG_STACK_SIZE];
   char   *heap;
   int     len;
   va_list ap_copy;

   if (level > s_filter_level)
      return;
   if (!retro_atomic_load_acquire_ptr(&s_log_interface))
      return;

   /* One formatting pass serves every message that fits. */
#if defined(va_copy)
   va_copy(ap_copy, ap);
#elif defined(__GNUC__)
   __va_copy(ap_copy, ap);
#else
   ap_copy = ap;
#endif
#if defined(_MSC_VER) && _MSC_VER < 1900
   len = _vscprintf(format, ap_copy);
   va_end(ap_copy);
   if (len >= 0 && len < LOG_STACK_SIZE)
      _vsnprintf(stack, sizeof(stack), format, ap);
#else
   len = vsnprintf(stack, sizeof(stack), format, ap_copy);
   va_end(ap_copy);
#endif
   if (len < 0)
      return;

   if (len < LOG_STACK_SIZE)
   {
      stack[len] = '\0';
      Log_Write(channel_name, function_name, level, stack);
      return;
   }

   if (!(heap = (char*)malloc((size_t)len + 1)))
      return;
#if defined(_MSC_VER) && _MSC_VER < 1900
   _vsnprintf(heap, (size_t)len + 1, format, ap);
#else
   vsnprintf(heap, (size_t)len + 1, format, ap);
#endif
   heap[len] = '\0';
   Log_Write(channel_name, function_name, level, heap);
   free(heap);
}

void Log_Writef(const char *channel_name, const char *function_name,
      enum LogLevel level, const char *format, ...)
{
   va_list ap;

   if (level > s_filter_level)
      return;

   va_start(ap, format);
   Log_Writev(channel_name, function_name, level, format, ap);
   va_end(ap);
}

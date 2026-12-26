#ifndef SWANSTATION_COMMON_LOG_H
#define SWANSTATION_COMMON_LOG_H

#include <stdarg.h>

#include <libretro.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

enum LogLevel
{
   LOGLEVEL_NONE = 0, /* Silences all log traffic */
   LOGLEVEL_ERROR,
   LOGLEVEL_WARNING,
   LOGLEVEL_PERF,
   LOGLEVEL_INFO,
   LOGLEVEL_VERBOSE,
   LOGLEVEL_DEV,
   LOGLEVEL_PROFILE,
   LOGLEVEL_DEBUG,
   LOGLEVEL_TRACE,
   LOGLEVEL_COUNT
};

/* The frontend's log function, or NULL to drop everything. Any thread
 * may be logging while it is swapped. */
void Log_SetInterface(retro_log_printf_t log);

/* Messages above this level are dropped. */
void Log_SetFilterLevel(enum LogLevel level);

/* Errors, warnings and perf messages are tagged with function_name,
 * the rest with channel_name. */
void Log_Write(const char *channel_name, const char *function_name,
      enum LogLevel level, const char *message);
void Log_Writev(const char *channel_name, const char *function_name,
      enum LogLevel level, const char *format, va_list ap);
void Log_Writef(const char *channel_name, const char *function_name,
      enum LogLevel level, const char *format, ...)
#if defined(__GNUC__) && !defined(_WIN32)
   __attribute__((format(printf, 4, 5)))
#endif
   ;

RETRO_END_DECLS

#endif

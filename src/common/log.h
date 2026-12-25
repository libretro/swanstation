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

#ifdef __cplusplus
#define Log_SetChannel(ChannelName) static const char* ___LogChannel___ = #ChannelName;
#define Log_ErrorPrint(msg) Log_Write(___LogChannel___, __func__, LOGLEVEL_ERROR, msg)
#define Log_ErrorPrintf(...) Log_Writef(___LogChannel___, __func__, LOGLEVEL_ERROR, __VA_ARGS__)
#define Log_WarningPrint(msg) Log_Write(___LogChannel___, __func__, LOGLEVEL_WARNING, msg)
#define Log_WarningPrintf(...) Log_Writef(___LogChannel___, __func__, LOGLEVEL_WARNING, __VA_ARGS__)
#define Log_InfoPrint(msg) Log_Write(___LogChannel___, __func__, LOGLEVEL_INFO, msg)
#define Log_InfoPrintf(...) Log_Writef(___LogChannel___, __func__, LOGLEVEL_INFO, __VA_ARGS__)
#endif

#endif

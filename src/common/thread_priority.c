#include "thread_priority.h"

#if defined(_WIN32)
#include "windows_headers.h"
#elif defined(__linux__)
#include <sys/resource.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <pthread.h>
#include <sched.h>
#endif

bool thread_lower_priority(void)
{
#if defined(_WIN32)
   return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL) != 0;
#elif defined(__linux__)
   /* Here it is about the thread, where POSIX has it be the process. */
   return setpriority(PRIO_PROCESS, 0, 5) == 0;
#elif defined(__unix__) || defined(__APPLE__)
   struct sched_param param;
   int                policy, lowest, target;

   if (pthread_getschedparam(pthread_self(), &policy, &param) != 0 || (lowest = sched_get_priority_min(policy)) < 0)
      return false;
   /* Not all the way: a thread that holds a lock there can keep others waiting for good. */
   target = (lowest + param.sched_priority) / 2;
   if (target == param.sched_priority)
      return false;
   param.sched_priority = target;
   return pthread_setschedparam(pthread_self(), policy, &param) == 0;
#else
   return false;
#endif
}

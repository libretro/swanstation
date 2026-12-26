#ifndef SWANSTATION_COMMON_FORCE_INLINE_H
#define SWANSTATION_COMMON_FORCE_INLINE_H

#include <retro_inline.h>

/* For functions that take what kind they are as constants: every use has to
 * become code of its own, with what does not apply gone. */
#if defined(_MSC_VER)
#define FORCE_INLINE static __forceinline
#elif defined(__GNUC__)
#define FORCE_INLINE static __inline__ __attribute__((always_inline))
#else
#define FORCE_INLINE static INLINE
#endif

#endif

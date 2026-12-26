#ifndef SWANSTATION_CORE_CPU_RECOMPILER_TYPES_H
#define SWANSTATION_CORE_CPU_RECOMPILER_TYPES_H

#include <stdint.h>

#include <boolean.h>

#include "common/platform.h"
#include "cpu_types.h"

/* The width of a value, in the order of the encodings: 1 << size bytes. */
typedef uint8_t reg_size_t;
enum
{
   REG_SIZE_8 = 0,
   REG_SIZE_16,
   REG_SIZE_32,
   REG_SIZE_64
};

typedef enum
{
   COND_ALWAYS = 0,

   /* what a comparison left behind */
   COND_NOT_EQUAL,
   COND_EQUAL,
   COND_OVERFLOW,
   COND_GREATER,
   COND_GREATER_EQUAL,
   COND_LESS_EQUAL,
   COND_LESS,
   COND_ABOVE,       /* unsigned greater */
   COND_ABOVE_EQUAL, /* unsigned greater or equal */
   COND_BELOW,       /* unsigned less */
   COND_BELOW_EQUAL, /* unsigned less or equal */

   /* what a value is by itself */
   COND_NEGATIVE,
   COND_POSITIVE_OR_ZERO,
   COND_NOT_ZERO,
   COND_ZERO
} jit_cond_t;
#define COND_IS_OF_ONE_VALUE(cond) ((cond) >= COND_NEGATIVE)

/* Registers of the host are numbered as its instructions number them. */
#if defined(CPU_X64)

#define HOST_REG_COUNT    16
#define HOST_POINTER_SIZE REG_SIZE_64
#if defined(_WIN32)
#define ABI_WIN64 1
#elif defined(__linux__) || defined(__ANDROID__) || defined(__APPLE__) || defined(__HAIKU__) || defined(__FreeBSD__)
#define ABI_SYSV 1
#else
#error Unknown ABI.
#endif

#elif defined(CPU_AARCH64)

#define HOST_REG_COUNT    32
#define HOST_POINTER_SIZE REG_SIZE_64

#elif defined(CPU_AARCH32)

#define HOST_REG_COUNT    16
#define HOST_POINTER_SIZE REG_SIZE_32

#else
#error There is no recompiler for this CPU.
#endif

#define HOST_REG_INVALID HOST_REG_COUNT

/* About the most code that an instruction becomes, on average over a block. */
#define MAX_NEAR_HOST_BYTES_PER_INSTRUCTION 64
#define MAX_FAR_HOST_BYTES_PER_INSTRUCTION  128

#define CODE_STORAGE_ALIGNMENT 4096

/* Machine code being written. Whatever does not fit or cannot be encoded sets failed, and the code
 * is not to be used then. */
typedef struct jit_emitter
{
   uint8_t *code;  /* where it runs */
   uint8_t *write; /* the same memory, where it can be written */
   uint32_t size;
   uint32_t pos;
   bool     failed;
} jit_emitter_t;

/* A place in the code of one emitter. Set to JIT_LABEL_INIT before use. */
#define JIT_LABEL_MAX_REFS 4
typedef struct jit_label
{
   int32_t  pos;                      /* negative until it is bound */
   uint32_t num_refs;                 /* jumps to patch when it is */
   uint32_t refs[JIT_LABEL_MAX_REFS];
} jit_label_t;
#define JIT_LABEL_INIT { -1, 0, { 0, 0, 0, 0 } }

/* An access to memory that turns into a jump to the slow path when it faults. */
typedef struct jit_backpatch
{
   uint8_t *host_pc;         /* of the instruction that faults */
   uint8_t *host_slowmem_pc;
   uint32_t host_code_size;
   uint32_t fault_count;
} jit_backpatch_t;

#endif

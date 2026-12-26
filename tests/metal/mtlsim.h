/* mtlsim.h: a stand-in for Metal and the Objective-C runtime, for
 * mtl_run.c.
 *
 * mtlsim.c takes the messages src/core/gpu_metal.c sends, holds them to what
 * Metal asks of its caller - who owns an object and for how long, what a
 * pass, a pipeline state and a draw have to agree on, what has to be bound
 * and how much of it a function reads, what a copy may span - and draws what
 * comes of them in software, by running the shaders: air_native.py turns the
 * AIR of src/common/metal, the very bytes the core hands to
 * newLibraryWithData:, into this machine's code. Whether Apple's Metal takes
 * that AIR only shows on a Mac (.github/workflows/metal.yml).
 *
 * Command buffers run in the order they were committed, as late as the
 * frontend says: what one reads is read when it runs. The GPU that is played
 * is one of an Apple device, with 1, 2 and 4 samples a pixel. x86-64 only.
 */
#ifndef MTLSIM_H
#define MTLSIM_H

#include <stddef.h>
#include <objc/runtime.h>

id MTLCreateSystemDefaultDevice(void);

/* a rule was broken: said once, counted, and the run fails */
void mtlsim_error(const char *fmt, ...);
extern unsigned mtlsim_errors;
/* triangles drawn, and the most draws and passes in one command buffer */
extern unsigned mtlsim_triangles, mtlsim_most_draws, mtlsim_most_passes;
/* n: the n-th library or pipeline state from now is refused; 0: none */
extern unsigned mtlsim_refuse;
/* Not 0: a pipeline state that blends by a second colour is refused */
extern unsigned mtlsim_one_colour;
/* Not 0: a system before AIR 2.0, which refuses each library of it */
extern unsigned mtlsim_old;
/* n: there is no memory for the n-th buffer or texture from now; 0: none */
extern unsigned mtlsim_no_memory;
/* the GPU gets to all but the newest `lag` command buffers */
void mtlsim_advance(id queue, unsigned lag);
/* objects made and not yet let go of, by anyone */
unsigned mtlsim_alive(void);
/* times a command buffer was waited for, by anyone */
extern unsigned mtlsim_waits;

/* --- what air_native.py makes of the shaders (air_native.c) ------------ */
enum
{
   MTLSIM_VERTEX_INPUT = 1,  /* index: its location */
   MTLSIM_VARYING,           /* name, comps */
   MTLSIM_POSITION,
   MTLSIM_VERTEX_ID,
   MTLSIM_SAMPLE_ID,
   MTLSIM_BUFFER,            /* index, size: what the function reads of it */
   MTLSIM_TEXTURE,           /* index */
   MTLSIM_SAMPLER,           /* index */
   MTLSIM_TARGET,            /* index: 0, or 1 for the colour that is only blended by */
   MTLSIM_DEPTH
};
/* flags */
enum
{
   MTLSIM_INTEGER = 1,
   MTLSIM_FLAT = 2,
   MTLSIM_AT_CENTROID = 4,
   MTLSIM_AT_SAMPLE = 8,
   MTLSIM_NO_PERSPECTIVE = 16,
   MTLSIM_MULTISAMPLED = 32
};

typedef struct mtlsim_arg
{
   int kind, index, comps, flags;
   unsigned size;
   const char *name;
} mtlsim_arg_t;

typedef struct mtlsim_function
{
   const char *name;
   int fragment;
   /* the library it is in, as the core carries it */
   unsigned lib_size, lib_hash;
   /* values 16 bytes apart, the resources' pointers, the results 16
    * bytes apart */
   void (*run)(const float *in, void *const *res, float *out);
   const mtlsim_arg_t *args, *outs;
   unsigned num_args, num_outs;
} mtlsim_function_t;

extern const mtlsim_function_t mtlsim_functions[];
extern const unsigned mtlsim_num_functions;

/* called by the shaders */
void mtlsim_sample(const void *texture, const void *sampler, float u, float v, int given, float level, float *out);
void mtlsim_read(const void *texture, int x, int y, int level, int sample, float *out);
void mtlsim_discard(void);

#endif

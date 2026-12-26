/* mtlsim.c: see mtlsim.h. */
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtlsim.h"

#if !defined(__x86_64__)
#error "mtlsim's objc_msgSend is written for x86-64"
#endif

typedef unsigned long nsuint;
typedef void (*imp_t)(void);

unsigned mtlsim_errors, mtlsim_triangles, mtlsim_most_draws, mtlsim_most_passes, mtlsim_waits;
unsigned mtlsim_refuse, mtlsim_one_colour, mtlsim_old, mtlsim_no_memory;

void mtlsim_error(const char *fmt, ...)
{
   va_list ap;
   if (mtlsim_errors++ >= 24)
      return;
   fputs("mtlsim: ", stderr);
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fputc('\n', stderr);
}

/* --- the runtime -------------------------------------------------------- */

#define MAX_SELS 160

struct objc_selector { const char *name; unsigned index; };
static struct objc_selector sels[MAX_SELS];
static unsigned num_sels;

SEL sel_registerName(const char *name)
{
   unsigned i;
   for (i = 0; i < num_sels; i++)
      if (!strcmp(sels[i].name, name))
         return &sels[i];
   if (num_sels == MAX_SELS)
   {
      fprintf(stderr, "mtlsim: too many selectors\n");
      abort();
   }
   sels[num_sels].name  = strdup(name);
   sels[num_sels].index = num_sels;
   return &sels[num_sels++];
}

enum
{
   K_CLASS, K_POOL, K_STRING, K_DATA, K_DEVICE, K_QUEUE, K_CMD, K_BLIT, K_RENDER,
   K_BUFFER, K_TEXTURE, K_LIBRARY, K_FUNCTION, K_PSO, K_DSS, K_SAMPLER,
   K_TEXDESC, K_PSODESC, K_VTXDESC, K_DSDESC, K_SAMPDESC, K_PASSDESC,
   K_PART,        /* an array or an attachment inside a descriptor: its owner's */
   K_COUNT
};
static const char *const kind_name[K_COUNT] =
{
   "class", "autorelease pool", "string", "data", "device", "command queue", "command buffer",
   "blit encoder", "render encoder", "buffer", "texture", "library", "function",
   "pipeline state", "depth state", "sampler state", "texture descriptor",
   "pipeline descriptor", "vertex descriptor", "depth descriptor", "sampler descriptor",
   "pass descriptor", "part of a descriptor"
};

typedef struct sim_class
{
   const char *name;
   imp_t imps[MAX_SELS];
} sim_class_t;

struct objc_object
{
   sim_class_t *isa;
   int kind, refs;         /* refs 0: dead */
   void (*dealloc)(id);
};

static unsigned alive;
unsigned mtlsim_alive(void) { return alive; }

static sim_class_t classes[K_COUNT];     /* instances', by kind */
static sim_class_t metas[8];             /* the classes' own */
static struct objc_object class_objs[8];
static const char *const class_names[8] =
{
   "NSAutoreleasePool", "NSString", "MTLTextureDescriptor", "MTLRenderPipelineDescriptor",
   "MTLVertexDescriptor", "MTLDepthStencilDescriptor", "MTLSamplerDescriptor",
   "MTLRenderPassDescriptor"
};
static void sim_setup(void);
static int set_up;

Class objc_getClass(const char *name)
{
   unsigned i;
   sim_setup();
   for (i = 0; i < 8; i++)
      if (!strcmp(class_names[i], name))
         return &class_objs[i];
   return NULL;            /* as for MTLHeapDescriptor on an old system */
}

static void *nil_imp(void) { return NULL; }

/* what objc_msgSend jumps to */
imp_t mtlsim_lookup(id obj, SEL sel)
{
   imp_t imp;
   if (!obj)
      return (imp_t)nil_imp;
   if (!obj->refs)
   {
      mtlsim_error("%s sent to a %s that was released", sel->name, kind_name[obj->kind]);
      return (imp_t)nil_imp;
   }
   imp = obj->isa->imps[sel->index];
   if (!imp)
   {
      mtlsim_error("a %s does not take %s", obj->isa->name, sel->name);
      return (imp_t)nil_imp;
   }
   return imp;
}

/* The arguments stay where the caller put them, in registers and on the
 * stack, and the method returns to the caller. */
__asm__(
   ".text\n"
   ".globl objc_msgSend\n"
   ".type objc_msgSend,@function\n"
   "objc_msgSend:\n"
   "  pushq %rbp\n"
   "  movq %rsp, %rbp\n"
   "  subq $176, %rsp\n"
   "  movq %rdi, 0(%rsp)\n"
   "  movq %rsi, 8(%rsp)\n"
   "  movq %rdx, 16(%rsp)\n"
   "  movq %rcx, 24(%rsp)\n"
   "  movq %r8, 32(%rsp)\n"
   "  movq %r9, 40(%rsp)\n"
   "  movdqu %xmm0, 48(%rsp)\n"
   "  movdqu %xmm1, 64(%rsp)\n"
   "  movdqu %xmm2, 80(%rsp)\n"
   "  movdqu %xmm3, 96(%rsp)\n"
   "  movdqu %xmm4, 112(%rsp)\n"
   "  movdqu %xmm5, 128(%rsp)\n"
   "  movdqu %xmm6, 144(%rsp)\n"
   "  movdqu %xmm7, 160(%rsp)\n"
   "  call mtlsim_lookup@PLT\n"
   "  movq 0(%rsp), %rdi\n"
   "  movq 8(%rsp), %rsi\n"
   "  movq 16(%rsp), %rdx\n"
   "  movq 24(%rsp), %rcx\n"
   "  movq 32(%rsp), %r8\n"
   "  movq 40(%rsp), %r9\n"
   "  movdqu 48(%rsp), %xmm0\n"
   "  movdqu 64(%rsp), %xmm1\n"
   "  movdqu 80(%rsp), %xmm2\n"
   "  movdqu 96(%rsp), %xmm3\n"
   "  movdqu 112(%rsp), %xmm4\n"
   "  movdqu 128(%rsp), %xmm5\n"
   "  movdqu 144(%rsp), %xmm6\n"
   "  movdqu 160(%rsp), %xmm7\n"
   "  movq %rbp, %rsp\n"
   "  popq %rbp\n"
   "  jmp *%rax\n"
   ".size objc_msgSend, .-objc_msgSend\n");

static void *obj_new(int kind, size_t size, void (*dealloc)(id))
{
   id o = (id)calloc(1, size);
   sim_setup();
   o->isa     = &classes[kind];
   o->kind    = kind;
   o->refs    = 1;
   o->dealloc = dealloc;
   alive++;
   return o;
}

static id m_retain(id o, SEL s)
{
   (void)s;
   if (o->kind != K_CLASS && o->kind != K_PART)
      o->refs++;
   return o;
}

static void m_release(id o, SEL s)
{
   (void)s;
   if (o->kind == K_CLASS || o->kind == K_PART)
      return;
   if (--o->refs)
      return;
   if (o->dealloc)
      o->dealloc(o);
   alive--;       /* the memory stays, to tell a message to the dead */
}

static id keep(void *o) { return o ? m_retain((id)o, NULL) : NULL; }
static void drop(void *o) { if (o) m_release((id)o, NULL); }

static BOOL m_responds(id o, SEL s, SEL which)
{
   (void)s;
   return o->isa->imps[which->index] != NULL;
}

/* the pools */
typedef struct { struct objc_object o; id *held; unsigned n, cap; } sim_pool_t;
static sim_pool_t *pools[16];
static unsigned num_pools;

static id autorelease(void *o)
{
   sim_pool_t *p;
   if (!num_pools)
   {
      mtlsim_error("a %s was handed out with no autorelease pool to hold it", kind_name[((id)o)->kind]);
      return (id)o;
   }
   p = pools[num_pools - 1];
   if (p->n == p->cap)
      p->held = (id *)realloc(p->held, sizeof(id) * (p->cap = p->cap * 2 + 16));
   p->held[p->n++] = (id)o;
   return (id)o;
}

static id pool_new(id cls, SEL s)
{
   sim_pool_t *p = (sim_pool_t *)obj_new(K_POOL, sizeof(*p), NULL);
   (void)cls; (void)s;
   if (num_pools == 16)
      abort();
   pools[num_pools++] = p;
   return &p->o;
}

static void pool_drain(id o, SEL s)
{
   sim_pool_t *p = (sim_pool_t *)o;
   unsigned i;
   if (!num_pools || pools[num_pools - 1] != p)
   {
      mtlsim_error("an autorelease pool drained out of turn");
      return;
   }
   num_pools--;
   for (i = 0; i < p->n; i++)
      drop(p->held[i]);
   free(p->held);
   p->held = NULL;
   m_release(o, s);
}

typedef struct { struct objc_object o; char *text; } sim_string_t;
static void string_dealloc(id o) { free(((sim_string_t *)o)->text); }
static id string_make(const char *text)
{
   sim_string_t *st = (sim_string_t *)obj_new(K_STRING, sizeof(*st), string_dealloc);
   st->text = strdup(text);
   return autorelease(st);
}
static id string_with(id cls, SEL s, const char *text) { (void)cls; (void)s; return string_make(text); }
static const char *string_utf8(id o, SEL s) { (void)s; return ((sim_string_t *)o)->text; }
/* an error is its own description */
static id string_self(id o, SEL s) { (void)s; return o; }

typedef struct { struct objc_object o; unsigned char *bytes; size_t size; } sim_data_t;
static void data_dealloc(id o) { free(((sim_data_t *)o)->bytes); }
id dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor)
{
   sim_data_t *d = (sim_data_t *)obj_new(K_DATA, sizeof(*d), data_dealloc);
   (void)queue; (void)destructor;
   d->bytes = (unsigned char *)malloc(size);
   memcpy(d->bytes, buffer, size);
   d->size = size;
   return &d->o;
}

/* --- Metal's objects ---------------------------------------------------- */

#define FMT_R8      10
#define FMT_RGBA8   70
#define FMT_DEPTH32 252
#define STORAGE_SHARED 0
#define STORAGE_PRIVATE 2
#define STORAGE_MEMORYLESS 3
#define USAGE_READ 1
#define USAGE_TARGET 4
#define MAX_LEVELS 8
#define MAX_SAMPLES 8

typedef struct { nsuint width, height, depth; } mtl_size_t;
typedef struct { nsuint x, y, z; } mtl_origin_t;
typedef struct { double red, green, blue, alpha; } mtl_color_t;
typedef struct { double x, y, width, height, znear, zfar; } mtl_viewport_t;

typedef struct { struct objc_object o; unsigned char *bytes; nsuint length; unsigned storage; } sim_buffer_t;
typedef struct sim_texture
{
   struct objc_object o;
   unsigned w, h, format, storage, usage, levels, samples;
   void *px;               /* bytes or floats, by format, a pixel's samples together: the first level's */
   void *level[MAX_LEVELS];
   struct sim_texture *of; /* a view's texture, which has the memory */
} sim_texture_t;
typedef struct { struct objc_object o; unsigned format, w, h, storage, usage, levels, type, samples; } sim_texdesc_t;
typedef struct { struct objc_object o; unsigned hash, size; } sim_library_t;
typedef struct { struct objc_object o; const mtlsim_function_t *f; } sim_function_t;
typedef struct { struct objc_object o; unsigned compare, write; } sim_dss_t;
typedef struct { struct objc_object o; unsigned linear, repeat_s, repeat_t, mips; } sim_sampler_t;

typedef struct
{
   struct objc_object o;
   unsigned format, mask, blend, src_rgb, dst_rgb, src_a, dst_a, op_rgb, op_a;
} sim_color_t;
typedef struct { struct objc_object o; unsigned format, offset, buffer; } sim_attr_t;
typedef struct { struct objc_object o; unsigned stride; } sim_layout_t;
#define MAX_ATTRS 8
#define MAX_BUFFERS 4
typedef struct
{
   struct objc_object o;
   struct objc_object attrs, layouts;
   sim_attr_t attr[MAX_ATTRS];
   sim_layout_t layout[MAX_BUFFERS];
} sim_vtxdesc_t;
typedef struct
{
   struct objc_object o;
   struct objc_object colors;
   sim_color_t color;
   sim_function_t *vs, *fs;
   sim_vtxdesc_t *layout;
   unsigned depth_format, samples;
} sim_psodesc_t;
typedef struct
{
   struct objc_object o;
   const mtlsim_function_t *vs, *fs;
   sim_color_t color;
   unsigned depth_format, has_layout, samples;
   sim_attr_t attr[MAX_ATTRS];
   sim_layout_t layout[MAX_BUFFERS];
   int link[16];           /* a fragment argument's place among the vertex results */
} sim_pso_t;
typedef struct
{
   struct objc_object o;
   sim_texture_t *tex;
   unsigned load, store, is_depth;
   mtl_color_t clear;
   double clear_depth;
} sim_att_t;
typedef struct
{
   struct objc_object o;
   struct objc_object colors;
   sim_att_t color, depth;
} sim_passdesc_t;

/* what a draw is made with */
typedef struct
{
   sim_pso_t *pso;
   sim_dss_t *dss;
   mtl_viewport_t vp;
   float half;  /* what is there is multiplied by, where the pipeline state says a constant */
   sim_buffer_t *vbuf[MAX_BUFFERS], *fbuf[2];
   nsuint voff[MAX_BUFFERS], foff[2];
   sim_texture_t *ftex[4];
   sim_sampler_t *fsamp[4];
   unsigned scissor[4], scissored;  /* x, y, width, height */
} sim_state_t;

enum { OP_PASS, OP_DRAW, OP_BUF_TEX, OP_TEX_TEX, OP_TEX_BUF };
typedef struct
{
   int kind;
   sim_state_t st;
   sim_texture_t *color, *depth;
   unsigned color_load, depth_load;
   mtl_color_t clear;
   double clear_depth;
   nsuint count, first;
   sim_buffer_t *sbuf, *dbuf;
   sim_texture_t *stex, *dtex;
   nsuint soff, doff, pitch;
   unsigned x, y, w, h, sx, sy;
} sim_op_t;

struct sim_queue;
typedef struct sim_cmd
{
   struct objc_object o;
   struct sim_queue *queue;
   sim_op_t *ops;
   unsigned num_ops, cap_ops;
   id *held;
   unsigned num_held, cap_held;
   int encoding, status;   /* 0 not committed, 2 committed, 4 completed */
} sim_cmd_t;
typedef struct sim_queue
{
   struct objc_object o;
   sim_cmd_t **pending;
   unsigned num_pending, cap_pending;
} sim_queue_t;
typedef struct
{
   struct objc_object o;
   sim_cmd_t *cmd;
   int ended;
   /* a render encoder's */
   sim_texture_t *color, *depth;
   sim_state_t st;
} sim_encoder_t;

/* --- buffers and textures ---------------------------------------------- */

static void buffer_dealloc(id o) { free(((sim_buffer_t *)o)->bytes); ((sim_buffer_t *)o)->bytes = NULL; }
static id device_new_buffer(id dev, SEL s, nsuint length, nsuint options)
{
   sim_buffer_t *b;
   (void)dev; (void)s;
   if (!length)
   {
      mtlsim_error("a buffer of no length");
      return NULL;
   }
   if (mtlsim_no_memory && !--mtlsim_no_memory)
      return NULL;
   b = (sim_buffer_t *)obj_new(K_BUFFER, sizeof(*b), buffer_dealloc);
   b->length  = length;
   b->storage = (unsigned)(options >> 4) & 15;
   b->bytes   = (unsigned char *)calloc(1, length);
   return &b->o;
}
static void *buffer_contents(id o, SEL s)
{
   sim_buffer_t *b = (sim_buffer_t *)o;
   (void)s;
   if (b->storage != STORAGE_SHARED)
   {
      mtlsim_error("the contents of a buffer that is the GPU's alone");
      return NULL;
   }
   return b->bytes;
}
static nsuint buffer_length(id o, SEL s) { (void)s; return ((sim_buffer_t *)o)->length; }

static unsigned texel_size(unsigned format)
{
   return format == FMT_R8 ? 1 : 4;
}
static void texture_dealloc(id o)
{
   sim_texture_t *t = (sim_texture_t *)o;
   unsigned i;
   for (i = 0; !t->of && i < MAX_LEVELS; i++)
   {
      free(t->level[i]);
      t->level[i] = NULL;
   }
   drop(t->of);
   t->px = NULL;
}
static unsigned level_size(unsigned size, unsigned level) { return size >> level ? size >> level : 1; }
static id texdesc_new(id cls, SEL s)
{
   sim_texdesc_t *d = (sim_texdesc_t *)obj_new(K_TEXDESC, sizeof(*d), NULL);
   (void)cls; (void)s;
   d->format  = FMT_RGBA8;
   d->storage = 1;         /* managed, as on a Mac */
   d->usage   = USAGE_READ;
   d->levels  = 1;
   d->type    = 2;
   d->samples = 1;
   return &d->o;
}
#define SETTER(fn, type, field) \
   static void fn(id o, SEL s, nsuint v) { (void)s; ((type *)o)->field = (unsigned)v; }
SETTER(texdesc_format, sim_texdesc_t, format)
SETTER(texdesc_width, sim_texdesc_t, w)
SETTER(texdesc_height, sim_texdesc_t, h)
SETTER(texdesc_storage, sim_texdesc_t, storage)
SETTER(texdesc_usage, sim_texdesc_t, usage)
SETTER(texdesc_levels, sim_texdesc_t, levels)
SETTER(texdesc_type, sim_texdesc_t, type)
SETTER(texdesc_samples, sim_texdesc_t, samples)

/* what this GPU has, as an Apple one */
static int samples_ok(nsuint samples) { return samples == 1 || samples == 2 || samples == 4; }
static BOOL device_samples(id dev, SEL s, nsuint samples) { (void)dev; (void)s; return samples_ok(samples) != 0; }

static id device_new_texture(id dev, SEL s, id desc)
{
   sim_texdesc_t *d = (sim_texdesc_t *)desc;
   sim_texture_t *t;
   (void)dev; (void)s;
   if (!d || !d->w || !d->h)
   {
      mtlsim_error("a texture of no size");
      return NULL;
   }
   if (d->w > 16384 || d->h > 16384)
   {
      mtlsim_error("a texture of %ux%u", d->w, d->h);
      return NULL;
   }
   if (d->type != (d->samples > 1 ? 4u : 2u) || !samples_ok(d->samples) || (d->samples > 1 && d->levels != 1))
   {
      mtlsim_error("a texture of type %u with %u samples", d->type, d->samples);
      return NULL;
   }
   if (d->format != FMT_RGBA8 && d->format != FMT_R8 && d->format != FMT_DEPTH32)
   {
      mtlsim_error("pixel format %u is not one mtlsim has", d->format);
      return NULL;
   }
   if (d->storage == STORAGE_MEMORYLESS && d->usage != USAGE_TARGET)
   {
      mtlsim_error("a texture in tile memory can only be drawn into");
      return NULL;
   }
   if (d->format == FMT_DEPTH32 && d->storage != STORAGE_PRIVATE && d->storage != STORAGE_MEMORYLESS)
   {
      mtlsim_error("a depth texture the CPU can reach");
      return NULL;
   }
   if (!d->levels || d->levels > MAX_LEVELS || (d->levels > 1 && !((d->w | d->h) >> (d->levels - 1))))
   {
      mtlsim_error("%u levels of a %ux%u texture", d->levels, d->w, d->h);
      return NULL;
   }
   if (mtlsim_no_memory && !--mtlsim_no_memory)
      return NULL;
   t = (sim_texture_t *)obj_new(K_TEXTURE, sizeof(*t), texture_dealloc);
   t->w = d->w; t->h = d->h; t->format = d->format; t->storage = d->storage; t->usage = d->usage;
   t->levels = d->levels;
   t->samples = d->samples;
   {
      unsigned i;
      for (i = 0; i < t->levels; i++)
      {
         /* what is in it before it is written is anything */
         size_t size = (size_t)level_size(t->w, i) * level_size(t->h, i) * texel_size(t->format) * t->samples;
         t->level[i] = malloc(size);
         if (t->level[i])
            memset(t->level[i], 0xA7, size);
      }
   }
   t->px = t->level[0];
   return &t->o;
}
typedef struct { nsuint location, length; } mtl_range_t;
static id texture_view(id o, SEL s, nsuint format, nsuint type, mtl_range_t levels, mtl_range_t slices)
{
   sim_texture_t *t = (sim_texture_t *)o, *v;
   (void)s;
   if (t->of || format != t->format || type != 2 || t->samples != 1 || levels.length != 1
         || levels.location >= t->levels || slices.location || slices.length != 1)
   {
      mtlsim_error("mtlsim has views of one level of a texture, as it is");
      return NULL;
   }
   v = (sim_texture_t *)obj_new(K_TEXTURE, sizeof(*v), texture_dealloc);
   v->of = t;
   keep(t);
   v->w = level_size(t->w, (unsigned)levels.location);
   v->h = level_size(t->h, (unsigned)levels.location);
   v->format = t->format; v->storage = t->storage; v->usage = t->usage;
   v->levels = v->samples = 1;
   v->px = v->level[0] = t->level[levels.location];
   return &v->o;
}
static nsuint texture_width(id o, SEL s) { (void)s; return ((sim_texture_t *)o)->w; }
static nsuint texture_height(id o, SEL s) { (void)s; return ((sim_texture_t *)o)->h; }
static nsuint texture_format(id o, SEL s) { (void)s; return ((sim_texture_t *)o)->format; }

/* a sample of a texel of one of the levels */
static void texel_get(const sim_texture_t *t, unsigned level, unsigned x, unsigned y, unsigned sample, float *c)
{
   const size_t at = ((size_t)y * level_size(t->w, level) + x) * t->samples + sample;
   if (t->format == FMT_RGBA8)
   {
      const unsigned char *p = (const unsigned char *)t->level[level] + at * 4;
      c[0] = p[0] / 255.0f; c[1] = p[1] / 255.0f;
      c[2] = p[2] / 255.0f; c[3] = p[3] / 255.0f;
      return;
   }
   c[0] = t->format == FMT_R8 ? ((const unsigned char *)t->level[level])[at] / 255.0f : ((const float *)t->level[level])[at];
   c[1] = c[2] = 0.0f; c[3] = 1.0f;
}

static float unit(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }   /* a NaN is 0 */

static void texel_put(sim_texture_t *t, unsigned x, unsigned y, unsigned sample, const float *c)
{
   const size_t at = ((size_t)y * t->w + x) * t->samples + sample;
   unsigned char *p = (unsigned char *)t->px + at * texel_size(t->format);
   const int n = t->format == FMT_R8 ? 1 : 4;
   int i;
   for (i = 0; i < n; i++)
      p[i] = (unsigned char)(unit(c[i]) * 255.0f + 0.5f);
}

/* --- shaders ------------------------------------------------------------ */

static id device_new_library(id dev, SEL s, id data, id *error)
{
   sim_data_t *d = (sim_data_t *)data;
   sim_library_t *l;
   unsigned i, hash = 2166136261u;
   size_t n;
   (void)dev; (void)s;
   if (mtlsim_refuse && !--mtlsim_refuse)
   {
      if (error)
         *error = string_make("refused, as it was told to");
      return NULL;
   }
   /* (the tag: its name, its length, and the version of the AIR) */
   for (n = 0; mtlsim_old && d && n + 8 < d->size; n++)
      if (!memcmp(d->bytes + n, "VERS", 4))
      {
         if (d->bytes[n + 6] < 2)
            break;
         if (error)
            *error = string_make("AIR of a later system");
         return NULL;
      }
   for (n = 0; d && n < d->size; n++)
      hash = (hash ^ d->bytes[n]) * 16777619u;
   for (i = 0; d && i < mtlsim_num_functions; i++)
      if (mtlsim_functions[i].lib_size == d->size && mtlsim_functions[i].lib_hash == hash)
         break;
   if (!d || i == mtlsim_num_functions)
   {
      mtlsim_error("a library that is not one of those the core was built with");
      if (error)
         *error = string_make("not a library mtlsim was built with");
      return NULL;
   }
   l = (sim_library_t *)obj_new(K_LIBRARY, sizeof(*l), NULL);
   l->hash = hash;
   l->size = (unsigned)d->size;
   return &l->o;
}

static id library_new_function(id o, SEL s, id name)
{
   sim_library_t *l = (sim_library_t *)o;
   const char *want = name ? ((sim_string_t *)name)->text : "";
   unsigned i;
   (void)s;
   for (i = 0; i < mtlsim_num_functions; i++)
      if (mtlsim_functions[i].lib_size == l->size && mtlsim_functions[i].lib_hash == l->hash
            && !strcmp(mtlsim_functions[i].name, want))
      {
         sim_function_t *f = (sim_function_t *)obj_new(K_FUNCTION, sizeof(*f), NULL);
         f->f = &mtlsim_functions[i];
         return &f->o;
      }
   return NULL;
}

/* --- descriptors -------------------------------------------------------- */

static void part_init(struct objc_object *o, sim_class_t *cls)
{
   o->isa  = cls;
   o->kind = K_PART;
   o->refs = 1;
}

static sim_class_t cls_color_array, cls_color, cls_attr_array, cls_attr, cls_layout_array, cls_layout;
static sim_class_t cls_pass_array, cls_att;

static void color_defaults(sim_color_t *c)
{
   part_init(&c->o, &cls_color);
   c->mask = 15;
   c->src_rgb = c->src_a = 1;
}

static void psodesc_dealloc(id o)
{
   sim_psodesc_t *d = (sim_psodesc_t *)o;
   drop(d->vs); drop(d->fs); drop(d->layout);
}
static id psodesc_new(id cls, SEL s)
{
   sim_psodesc_t *d = (sim_psodesc_t *)obj_new(K_PSODESC, sizeof(*d), psodesc_dealloc);
   (void)cls; (void)s;
   part_init(&d->colors, &cls_color_array);
   color_defaults(&d->color);
   d->samples = 1;
   return &d->o;
}
#define OWNER(type, member, part) ((type *)((char *)(part) - offsetof(type, member)))
static id psodesc_colors(id o, SEL s) { (void)s; return &((sim_psodesc_t *)o)->colors; }
static id color_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   if (i)
   {
      mtlsim_error("mtlsim has one colour attachment");
      return NULL;
   }
   return &OWNER(sim_psodesc_t, colors, o)->color.o;
}
#define OBJ_SETTER(fn, type, field, ftype) \
   static void fn(id o, SEL s, id v) \
   { ftype **f = &((type *)o)->field; (void)s; keep(v); drop(*f); *f = (ftype *)v; }
OBJ_SETTER(psodesc_vs, sim_psodesc_t, vs, sim_function_t)
OBJ_SETTER(psodesc_fs, sim_psodesc_t, fs, sim_function_t)
OBJ_SETTER(psodesc_layout, sim_psodesc_t, layout, sim_vtxdesc_t)
SETTER(psodesc_depth, sim_psodesc_t, depth_format)
SETTER(psodesc_samples, sim_psodesc_t, samples)
SETTER(color_format, sim_color_t, format)
SETTER(color_mask, sim_color_t, mask)
SETTER(color_src_rgb, sim_color_t, src_rgb)
SETTER(color_dst_rgb, sim_color_t, dst_rgb)
SETTER(color_src_a, sim_color_t, src_a)
SETTER(color_dst_a, sim_color_t, dst_a)
SETTER(color_op_rgb, sim_color_t, op_rgb)
SETTER(color_op_a, sim_color_t, op_a)
static void color_blend(id o, SEL s, BOOL v) { (void)s; ((sim_color_t *)o)->blend = v != 0; }

static id vtxdesc_make(id cls, SEL s)
{
   sim_vtxdesc_t *d = (sim_vtxdesc_t *)obj_new(K_VTXDESC, sizeof(*d), NULL);
   int i;
   (void)cls; (void)s;
   part_init(&d->attrs, &cls_attr_array);
   part_init(&d->layouts, &cls_layout_array);
   for (i = 0; i < MAX_ATTRS; i++)
      part_init(&d->attr[i].o, &cls_attr);
   for (i = 0; i < MAX_BUFFERS; i++)
      part_init(&d->layout[i].o, &cls_layout);
   return autorelease(d);
}
static id vtxdesc_attrs(id o, SEL s) { (void)s; return &((sim_vtxdesc_t *)o)->attrs; }
static id vtxdesc_layouts(id o, SEL s) { (void)s; return &((sim_vtxdesc_t *)o)->layouts; }
static id attr_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   return i < MAX_ATTRS ? &OWNER(sim_vtxdesc_t, attrs, o)->attr[i].o : NULL;
}
static id layout_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   return i < MAX_BUFFERS ? &OWNER(sim_vtxdesc_t, layouts, o)->layout[i].o : NULL;
}
SETTER(attr_format, sim_attr_t, format)
SETTER(attr_offset, sim_attr_t, offset)
SETTER(attr_buffer, sim_attr_t, buffer)
SETTER(layout_stride, sim_layout_t, stride)

static id dsdesc_new(id cls, SEL s)
{
   sim_dss_t *d = (sim_dss_t *)obj_new(K_DSDESC, sizeof(*d), NULL);
   (void)cls; (void)s;
   d->compare = 7;
   return &d->o;
}
SETTER(dsdesc_compare, sim_dss_t, compare)
static void dsdesc_write(id o, SEL s, BOOL v) { (void)s; ((sim_dss_t *)o)->write = v != 0; }
static id device_new_dss(id dev, SEL s, id desc)
{
   sim_dss_t *d = (sim_dss_t *)obj_new(K_DSS, sizeof(*d), NULL);
   (void)dev; (void)s;
   d->compare = ((sim_dss_t *)desc)->compare;
   d->write   = ((sim_dss_t *)desc)->write;
   if (d->compare != 3 && d->compare != 6 && d->compare != 7)
      mtlsim_error("depth comparison %u is not one mtlsim has", d->compare);
   return &d->o;
}

static id sampdesc_new(id cls, SEL s)
{
   (void)cls; (void)s;
   return (id)obj_new(K_SAMPDESC, sizeof(sim_sampler_t), NULL);
}
static void sampdesc_min(id o, SEL s, nsuint v) { (void)s; ((sim_sampler_t *)o)->linear = (((sim_sampler_t *)o)->linear & 2) | (v == 1); }
static void sampdesc_mag(id o, SEL s, nsuint v) { (void)s; ((sim_sampler_t *)o)->linear = (((sim_sampler_t *)o)->linear & 1) | (v == 1 ? 2 : 0); }
static void sampdesc_mip(id o, SEL s, nsuint v) { (void)s; ((sim_sampler_t *)o)->mips = (unsigned)v; }
static void sampdesc_s(id o, SEL s, nsuint v) { (void)s; ((sim_sampler_t *)o)->repeat_s = v == 2; }
static void sampdesc_t(id o, SEL s, nsuint v) { (void)s; ((sim_sampler_t *)o)->repeat_t = v == 2; }
static id device_new_sampler(id dev, SEL s, id desc)
{
   sim_sampler_t *d = (sim_sampler_t *)obj_new(K_SAMPLER, sizeof(*d), NULL);
   const sim_sampler_t *from = (const sim_sampler_t *)desc;
   (void)dev; (void)s;
   if (from->linear == 1 || from->linear == 2)
      mtlsim_error("mtlsim filters a texture one way, smaller or larger");
   d->linear = from->linear != 0;
   d->repeat_s = from->repeat_s;
   d->repeat_t = from->repeat_t;
   d->mips = from->mips;
   return &d->o;
}

static void passdesc_dealloc(id o)
{
   sim_passdesc_t *d = (sim_passdesc_t *)o;
   drop(d->color.tex); drop(d->depth.tex);
}
static id passdesc_make(id cls, SEL s)
{
   sim_passdesc_t *d = (sim_passdesc_t *)obj_new(K_PASSDESC, sizeof(*d), passdesc_dealloc);
   (void)cls; (void)s;
   part_init(&d->colors, &cls_pass_array);
   part_init(&d->color.o, &cls_att);
   part_init(&d->depth.o, &cls_att);
   d->color.store = 1;
   d->depth.is_depth = 1;
   d->depth.load = 2;
   d->depth.clear_depth = 1.0;
   return autorelease(d);
}
static id passdesc_colors(id o, SEL s) { (void)s; return &((sim_passdesc_t *)o)->colors; }
static id passdesc_depth(id o, SEL s) { (void)s; return &((sim_passdesc_t *)o)->depth.o; }
static id pass_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   return i ? NULL : &OWNER(sim_passdesc_t, colors, o)->color.o;
}
OBJ_SETTER(att_texture, sim_att_t, tex, sim_texture_t)
SETTER(att_load, sim_att_t, load)
SETTER(att_store, sim_att_t, store)
static void att_clear(id o, SEL s, mtl_color_t c) { (void)s; ((sim_att_t *)o)->clear = c; }
static void att_clear_depth(id o, SEL s, double d) { (void)s; ((sim_att_t *)o)->clear_depth = d; }

/* --- pipeline states ---------------------------------------------------- */

static int attr_comps(unsigned format)
{
   switch (format)
   {
      case 9:  return 4;   /* uchar4 normalized */
      case 28: return 1;
      case 29: return 2;
      case 30: return 3;
      case 31: return 4;
      case 36: return 1;   /* an integer */
      default: break;
   }
   return 0;
}

static id device_new_pso(id dev, SEL s, id desc, id *error)
{
   sim_psodesc_t *d = (sim_psodesc_t *)desc;
   sim_pso_t *p;
   const mtlsim_function_t *vs = d->vs ? d->vs->f : NULL, *fs = d->fs ? d->fs->f : NULL;
   char why[160];
   unsigned i, j;
   int link[16];
   (void)dev; (void)s;
   why[0] = 0;
   if (mtlsim_refuse && !--mtlsim_refuse)
      snprintf(why, sizeof(why), "refused, as it was told to");
   else if (mtlsim_one_colour && d->color.blend && d->color.dst_rgb == 17)
      snprintf(why, sizeof(why), "no second colour to blend by, as it was told to");
   else if (!vs || vs->fragment || !fs || !fs->fragment)
      snprintf(why, sizeof(why), "a pipeline state needs a vertex and a fragment function");
   else if (d->color.format != FMT_RGBA8 && d->color.format != FMT_R8 && (d->color.format || !d->depth_format))
      snprintf(why, sizeof(why), "colour format %u cannot be drawn into", d->color.format);
   else if (!samples_ok(d->samples))
      snprintf(why, sizeof(why), "a pipeline state for %u samples", d->samples);
   else if (d->depth_format && d->depth_format != FMT_DEPTH32)
      snprintf(why, sizeof(why), "depth format %u cannot be drawn into", d->depth_format);
   for (i = 0; !why[0] && i < vs->num_args; i++)
   {
      const mtlsim_arg_t *a = &vs->args[i];
      if (a->kind != MTLSIM_VERTEX_INPUT)
         continue;
      if (!d->layout || a->index >= MAX_ATTRS || !attr_comps(d->layout->attr[a->index].format))
         snprintf(why, sizeof(why), "%s reads attribute %d, which the vertex descriptor does not have",
               vs->name, a->index);
      else if ((d->layout->attr[a->index].format == 36) != (a->flags & MTLSIM_INTEGER))
         snprintf(why, sizeof(why), "attribute %d is of integers on one side only", a->index);
      else if (d->layout->attr[a->index].buffer >= MAX_BUFFERS
            || !d->layout->layout[d->layout->attr[a->index].buffer].stride)
         snprintf(why, sizeof(why), "attribute %d is in a buffer with no stride", a->index);
   }
   for (i = 0; !why[0] && i < fs->num_args; i++)
   {
      const mtlsim_arg_t *a = &fs->args[i];
      link[i] = -1;
      if (a->kind != MTLSIM_VARYING)
         continue;
      for (j = 0; j < vs->num_outs; j++)
         if (vs->outs[j].kind == MTLSIM_VARYING && !strcmp(vs->outs[j].name, a->name)
               && vs->outs[j].comps == a->comps && !((vs->outs[j].flags ^ a->flags) & MTLSIM_INTEGER))
            link[i] = (int)j;
      if (link[i] < 0)
         snprintf(why, sizeof(why), "%s reads %s, which %s does not write", fs->name, a->name, vs->name);
   }
   if (why[0])
   {
      if (error)
         *error = string_make(why);
      return NULL;
   }
   p = (sim_pso_t *)obj_new(K_PSO, sizeof(*p), NULL);
   p->vs = vs;
   p->fs = fs;
   p->color = d->color;
   p->depth_format = d->depth_format;
   p->samples = d->samples;
   memcpy(p->link, link, sizeof(link));
   if (d->layout)
   {
      p->has_layout = 1;
      memcpy(p->attr, d->layout->attr, sizeof(p->attr));
      memcpy(p->layout, d->layout->layout, sizeof(p->layout));
   }
   for (i = j = 0; i < fs->num_outs; i++)
      j |= fs->outs[i].kind == MTLSIM_TARGET && fs->outs[i].index == 1;
   if (p->color.blend && p->color.dst_rgb == 17 && !j)
      mtlsim_error("a blend by a second colour that %s does not have", fs->name);
   if (p->color.blend && ((p->color.src_rgb > 5) || (p->color.dst_rgb > 5 && p->color.dst_rgb != 11 && p->color.dst_rgb != 17) || p->color.src_a > 5
            || p->color.dst_a > 5 || (p->color.op_rgb && p->color.op_rgb != 2) || p->color.op_a))
      mtlsim_error("a blend mtlsim does not have");
   return &p->o;
}

/* --- command buffers ---------------------------------------------------- */

static void cmd_hold(sim_cmd_t *c, void *o)
{
   if (!o)
      return;
   if (c->num_held == c->cap_held)
      c->held = (id *)realloc(c->held, sizeof(id) * (c->cap_held = c->cap_held * 2 + 64));
   c->held[c->num_held++] = keep(o);
}

static sim_op_t *cmd_op(sim_cmd_t *c, int kind)
{
   sim_op_t *op;
   if (c->num_ops == c->cap_ops)
      c->ops = (sim_op_t *)realloc(c->ops, sizeof(sim_op_t) * (c->cap_ops = c->cap_ops * 2 + 64));
   op = &c->ops[c->num_ops++];
   memset(op, 0, sizeof(*op));
   op->kind = kind;
   return op;
}

static void cmd_done(sim_cmd_t *c)
{
   unsigned i;
   for (i = 0; i < c->num_held; i++)
      drop(c->held[i]);
   free(c->held); free(c->ops);
   c->held = NULL; c->ops = NULL;
   c->num_held = c->num_ops = c->cap_held = c->cap_ops = 0;
}
static void cmd_dealloc(id o) { cmd_done((sim_cmd_t *)o); }

static id queue_command_buffer(id o, SEL s)
{
   sim_cmd_t *c = (sim_cmd_t *)obj_new(K_CMD, sizeof(*c), cmd_dealloc);
   (void)s;
   c->queue = (sim_queue_t *)o;
   return autorelease(c);
}
static id device_new_queue(id dev, SEL s)
{
   (void)dev; (void)s;
   return (id)obj_new(K_QUEUE, sizeof(sim_queue_t), NULL);
}

static sim_cmd_t *enc_begin(id cmd, const char *what)
{
   sim_cmd_t *c = (sim_cmd_t *)cmd;
   if (c->status)
      mtlsim_error("%s on a command buffer that was committed", what);
   if (c->encoding)
      mtlsim_error("%s while another encoder of the command buffer is open", what);
   c->encoding = 1;
   return c;
}
static int enc_open(sim_encoder_t *e, const char *what)
{
   if (e->ended)
      mtlsim_error("%s on an encoder that has ended", what);
   return !e->ended;
}
static void enc_end(id o, SEL s)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (enc_open(e, "endEncoding"))
      e->cmd->encoding = 0;
   e->ended = 1;
}
static void enc_dealloc(id o)
{
   if (!((sim_encoder_t *)o)->ended)
      mtlsim_error("an encoder let go of before endEncoding");
}

static id cmd_blit(id cmd, SEL s)
{
   sim_encoder_t *e = (sim_encoder_t *)obj_new(K_BLIT, sizeof(*e), enc_dealloc);
   (void)s;
   e->cmd = enc_begin(cmd, "blitCommandEncoder");
   return autorelease(e);
}

static int blit_texture_ok(const sim_texture_t *t, const char *what)
{
   if (!t)
      mtlsim_error("%s: no texture", what);
   else if (t->storage == STORAGE_MEMORYLESS)
      mtlsim_error("%s: a texture in tile memory", what);
   else if (t->format == FMT_DEPTH32)
      mtlsim_error("%s: mtlsim copies no depth", what);
   else
      return 1;
   return 0;
}

static void blit_buf_tex(id o, SEL s, id src, nsuint soff, nsuint pitch, nsuint image,
      mtl_size_t size, id dst, nsuint slice, nsuint level, mtl_origin_t at)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_buffer_t *b = (sim_buffer_t *)src;
   sim_texture_t *t = (sim_texture_t *)dst;
   sim_op_t *op;
   (void)s;
   if (!enc_open(e, "a copy") || !blit_texture_ok(t, "a copy to a texture"))
      return;
   if (!b || slice || level || at.z || size.depth != 1 || !size.width || !size.height || t->samples != 1
         || at.x + size.width > t->w || at.y + size.height > t->h)
   {
      mtlsim_error("a copy to a texture outside it: %lux%lu at %lu,%lu of %ux%u", size.width,
            size.height, at.x, at.y, t->w, t->h);
      return;
   }
   if (pitch < size.width * texel_size(t->format) || pitch % texel_size(t->format)
         || image < pitch * size.height
         || soff + pitch * (size.height - 1) + size.width * texel_size(t->format) > b->length)
   {
      mtlsim_error("a copy to a texture from outside its buffer, or at a pitch that does not fit");
      return;
   }
   op = cmd_op(e->cmd, OP_BUF_TEX);
   op->sbuf = b; op->dtex = t; op->soff = soff; op->pitch = pitch;
   op->x = (unsigned)at.x; op->y = (unsigned)at.y; op->w = (unsigned)size.width; op->h = (unsigned)size.height;
   cmd_hold(e->cmd, b); cmd_hold(e->cmd, t);
}

static void blit_tex_tex(id o, SEL s, id src, nsuint sslice, nsuint slevel, mtl_origin_t from,
      mtl_size_t size, id dst, nsuint dslice, nsuint dlevel, mtl_origin_t at)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_texture_t *a = (sim_texture_t *)src, *b = (sim_texture_t *)dst;
   sim_op_t *op;
   (void)s;
   if (!enc_open(e, "a copy") || !blit_texture_ok(a, "a copy from a texture")
         || !blit_texture_ok(b, "a copy to a texture"))
      return;
   if (a->format != b->format || a->samples != b->samples)
   {
      mtlsim_error("a copy between textures of formats %u and %u, of %u and %u samples", a->format, b->format,
            a->samples, b->samples);
      return;
   }
   if (a == b || sslice || slevel || dslice || dlevel || size.depth != 1 || !size.width || !size.height
         || from.x + size.width > a->w || from.y + size.height > a->h
         || at.x + size.width > b->w || at.y + size.height > b->h)
   {
      mtlsim_error("a copy between textures outside them");
      return;
   }
   op = cmd_op(e->cmd, OP_TEX_TEX);
   op->stex = a; op->dtex = b;
   op->sx = (unsigned)from.x; op->sy = (unsigned)from.y;
   op->x = (unsigned)at.x; op->y = (unsigned)at.y; op->w = (unsigned)size.width; op->h = (unsigned)size.height;
   cmd_hold(e->cmd, a); cmd_hold(e->cmd, b);
}

static void blit_tex_buf(id o, SEL s, id src, nsuint slice, nsuint level, mtl_origin_t from,
      mtl_size_t size, id dst, nsuint doff, nsuint pitch, nsuint image)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_texture_t *t = (sim_texture_t *)src;
   sim_buffer_t *b = (sim_buffer_t *)dst;
   sim_op_t *op;
   (void)s; (void)image;
   if (!enc_open(e, "a copy") || !blit_texture_ok(t, "a copy from a texture"))
      return;
   if (!b || slice || level || t->samples != 1 || from.x + size.width > t->w || from.y + size.height > t->h
         || pitch < size.width * texel_size(t->format) || doff + pitch * size.height > b->length)
   {
      mtlsim_error("a copy from a texture outside it or its buffer");
      return;
   }
   op = cmd_op(e->cmd, OP_TEX_BUF);
   op->stex = t; op->dbuf = b; op->doff = doff; op->pitch = pitch;
   op->sx = (unsigned)from.x; op->sy = (unsigned)from.y; op->w = (unsigned)size.width; op->h = (unsigned)size.height;
   cmd_hold(e->cmd, t); cmd_hold(e->cmd, b);
}

/* --- the render encoder ------------------------------------------------- */

static unsigned target_width(const sim_encoder_t *e) { return e->color ? e->color->w : e->depth->w; }
static unsigned target_height(const sim_encoder_t *e) { return e->color ? e->color->h : e->depth->h; }
static unsigned target_samples(const sim_encoder_t *e) { return e->color ? e->color->samples : e->depth->samples; }

static id cmd_render(id cmd, SEL s, id desc)
{
   sim_passdesc_t *d = (sim_passdesc_t *)desc;
   sim_encoder_t *e = (sim_encoder_t *)obj_new(K_RENDER, sizeof(*e), enc_dealloc);
   sim_op_t *op;
   int ok = 1;
   (void)s;
   e->cmd = enc_begin(cmd, "renderCommandEncoderWithDescriptor:");
   autorelease(e);
   if (!d || (!d->color.tex && !d->depth.tex))
   {
      mtlsim_error("a pass with nothing to draw into");
      ok = 0;
   }
   else
   {
      const sim_texture_t *c = d->color.tex, *z = d->depth.tex;
      if (c && (!(c->usage & USAGE_TARGET) || c->format == FMT_DEPTH32 || c->levels != 1))
      {
         /* (the first level of several is drawn into through a view here) */
         mtlsim_error("a pass into a texture that was not made to be drawn into");
         ok = 0;
      }
      if (z && (!(z->usage & USAGE_TARGET) || z->format != FMT_DEPTH32
               || (c && (z->w != c->w || z->h != c->h || z->samples != c->samples))))
      {
         mtlsim_error("a pass whose depth is not a depth texture of the colour's size and samples");
         ok = 0;
      }
      if ((c && d->color.store != 1) || (z && d->depth.store != 1))
      {
         mtlsim_error("a pass that does not store what it draws");
         ok = 0;
      }
   }
   if (!ok)
      return &e->o;
   e->color = d->color.tex;
   e->depth = d->depth.tex;
   e->st.vp.width  = target_width(e);
   e->st.vp.height = target_height(e);
   e->st.vp.zfar   = 1.0;
   op = cmd_op(e->cmd, OP_PASS);
   op->color = e->color; op->depth = e->depth;
   op->color_load = d->color.load; op->depth_load = d->depth.load;
   op->clear = d->color.clear; op->clear_depth = d->depth.clear_depth;
   cmd_hold(e->cmd, e->color); cmd_hold(e->cmd, e->depth);
   return &e->o;
}

static void render_pso(id o, SEL s, id v)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_pso_t *p = (sim_pso_t *)v;
   (void)s;
   if (!enc_open(e, "setRenderPipelineState:") || (!e->color && !e->depth))
      return;
   if (!p)
      mtlsim_error("no pipeline state");
   else if (p->color.format != (e->color ? e->color->format : 0))
      mtlsim_error("a pipeline state for colour format %u in a pass into %u", p->color.format,
            e->color ? e->color->format : 0);
   else if (p->depth_format != (e->depth ? e->depth->format : 0))
      mtlsim_error("a pipeline state for depth format %u in a pass with %u", p->depth_format,
            e->depth ? e->depth->format : 0);
   else if (p->samples != target_samples(e))
      mtlsim_error("a pipeline state for %u samples in a pass with %u", p->samples, target_samples(e));
   else
      e->st.pso = p;
}
static void render_dss(id o, SEL s, id v) { (void)s; ((sim_encoder_t *)o)->st.dss = (sim_dss_t *)v; }
/* (grey is all that is asked for) */
static void render_blend_colour(id o, SEL s, float r, float g, float b, float a)
{
   (void)s; (void)a;
   if (r != g || g != b)
      mtlsim_error("a colour to blend by that is not grey");
   ((sim_encoder_t *)o)->st.half = r;
}
static void render_viewport(id o, SEL s, mtl_viewport_t vp)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   /* it may lie outside of what is drawn into, in part */
   if (vp.width <= 0.0 || vp.height <= 0.0 || fabs(vp.x) > 32767.0 || fabs(vp.y) > 32767.0)
      mtlsim_error("a viewport of %gx%g at %g,%g", vp.width, vp.height, vp.x, vp.y);
   e->st.vp = vp;
}
typedef struct { nsuint x, y, width, height; } mtl_rect_t;
static void render_scissor(id o, SEL s, mtl_rect_t r)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (!e->color && !e->depth)
      return;
   if (!r.width || !r.height || r.x + r.width > target_width(e) || r.y + r.height > target_height(e))
   {
      mtlsim_error("a scissor rectangle of no size, or outside what is drawn into: %lux%lu at %lu,%lu of %ux%u",
            r.width, r.height, r.x, r.y, target_width(e), target_height(e));
      return;
   }
   e->st.scissor[0] = (unsigned)r.x; e->st.scissor[1] = (unsigned)r.y;
   e->st.scissor[2] = (unsigned)r.width; e->st.scissor[3] = (unsigned)r.height;
   e->st.scissored  = 1;
}
static void render_vbuf(id o, SEL s, id b, nsuint off, nsuint i)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (i >= MAX_BUFFERS || !b || off >= ((sim_buffer_t *)b)->length)
   {
      mtlsim_error("setVertexBuffer: nothing, or past its end, or index %lu", i);
      return;
   }
   e->st.vbuf[i] = (sim_buffer_t *)b;
   e->st.voff[i] = off;
}
static void render_fbuf(id o, SEL s, id b, nsuint off, nsuint i)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (i >= 2 || !b || off >= ((sim_buffer_t *)b)->length)
   {
      mtlsim_error("setFragmentBuffer: nothing, or past its end, or index %lu", i);
      return;
   }
   e->st.fbuf[i] = (sim_buffer_t *)b;
   e->st.foff[i] = off;
}
static void render_foff(id o, SEL s, nsuint off, nsuint i)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (i >= 2 || !e->st.fbuf[i] || off >= e->st.fbuf[i]->length)
      mtlsim_error("setFragmentBufferOffset: with no buffer there, or past its end");
   else
      e->st.foff[i] = off;
}
static void render_ftex(id o, SEL s, id t, nsuint i)
{
   (void)s;
   if (i < 4)
      ((sim_encoder_t *)o)->st.ftex[i] = (sim_texture_t *)t;
}
static void render_fsamp(id o, SEL s, id t, nsuint i)
{
   (void)s;
   if (i < 4)
      ((sim_encoder_t *)o)->st.fsamp[i] = (sim_sampler_t *)t;
}

/* one memory, or two levels of one */
static int same_memory(const sim_texture_t *a, const sim_texture_t *b)
{
   unsigned i, k;
   for (i = 0; a && b && i < a->levels; i++)
      for (k = 0; k < b->levels; k++)
         if (a->level[i] == b->level[k])
            return 1;
   return 0;
}

/* what the functions of the draw's pipeline state read is there */
static int draw_ok(sim_encoder_t *e)
{
   const sim_state_t *st = &e->st;
   const mtlsim_function_t *fn[2];
   unsigned i, k;
   if (!e->color && !e->depth)
      return 0;
   if (!st->pso)
   {
      mtlsim_error("a draw with no pipeline state");
      return 0;
   }
   if (e->depth && !st->dss)
   {
      mtlsim_error("a draw into a pass with depth and no depth state set");
      return 0;
   }
   fn[0] = st->pso->vs;
   fn[1] = st->pso->fs;
   for (k = 0; k < 2; k++)
      for (i = 0; i < fn[k]->num_args; i++)
      {
         const mtlsim_arg_t *a = &fn[k]->args[i];
         if (a->kind == MTLSIM_BUFFER)
         {
            const sim_buffer_t *b = k ? st->fbuf[a->index] : st->vbuf[a->index];
            nsuint off = k ? st->foff[a->index] : st->voff[a->index];
            if (!b || off + a->size > b->length)
            {
               mtlsim_error("%s reads %u bytes of buffer %d: %s", fn[k]->name, a->size, a->index,
                     b ? "there are fewer from its offset" : "none is set");
               return 0;
            }
            if (off & 15)
            {
               mtlsim_error("%s: buffer %d at an offset that is no multiple of 16", fn[k]->name, a->index);
               return 0;
            }
         }
         else if (a->kind == MTLSIM_TEXTURE)
         {
            const sim_texture_t *t = st->ftex[a->index];
            const int drawn = same_memory(t, e->color) || same_memory(t, e->depth);
            if (!t || !(t->usage & USAGE_READ) || t->format == FMT_DEPTH32 || drawn
                  || (t->samples > 1) != ((a->flags & MTLSIM_MULTISAMPLED) != 0))
            {
               mtlsim_error("%s reads texture %d: %s", fn[k]->name, a->index, !t ? "none is set"
                     : drawn ? "it is what the pass draws into"
                     : "it was not made to be read, or is of other samples");
               return 0;
            }
         }
         else if (a->kind == MTLSIM_SAMPLER && !st->fsamp[a->index])
         {
            mtlsim_error("%s reads sampler %d: none is set", fn[k]->name, a->index);
            return 0;
         }
         else if (a->kind == MTLSIM_VERTEX_INPUT && !st->vbuf[st->pso->attr[a->index].buffer])
         {
            mtlsim_error("%s reads attribute %d: its buffer is not set", fn[k]->name, a->index);
            return 0;
         }
      }
   return 1;
}

static void render_draw(id o, SEL s, nsuint prim, nsuint first, nsuint count)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_op_t *op;
   unsigned i;
   (void)s;
   if (!enc_open(e, "a draw") || !draw_ok(e))
      return;
   if (prim != 3 || !count || count % 3)
   {
      mtlsim_error("mtlsim draws whole triangles");
      return;
   }
   op = cmd_op(e->cmd, OP_DRAW);
   op->st = e->st;
   op->count = count; op->first = first;
   op->color = e->color; op->depth = e->depth;
   cmd_hold(e->cmd, op->st.pso); cmd_hold(e->cmd, op->st.dss);
   for (i = 0; i < MAX_BUFFERS; i++)
      cmd_hold(e->cmd, op->st.vbuf[i]);
   for (i = 0; i < 2; i++)
      cmd_hold(e->cmd, op->st.fbuf[i]);
   for (i = 0; i < 4; i++)
   {
      cmd_hold(e->cmd, op->st.ftex[i]);
      cmd_hold(e->cmd, op->st.fsamp[i]);
   }
}

/* --- drawing ------------------------------------------------------------ */

static int discarded;
void mtlsim_discard(void) { discarded = 1; }

void mtlsim_read(const void *texture, int x, int y, int level, int sample, float *out)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   if (level < 0 || (unsigned)level >= t->levels || x < 0 || y < 0 || (unsigned)x >= level_size(t->w, (unsigned)level)
         || (unsigned)y >= level_size(t->h, (unsigned)level) || sample < 0 || (unsigned)sample >= t->samples)
   {
      mtlsim_error("a read of texel %d,%d, level %d, sample %d of a %ux%u texture of %u levels and %u samples",
            x, y, level, sample, t->w, t->h, t->levels, t->samples);
      out[0] = out[1] = out[2] = out[3] = 0.0f;
   }
   else
      texel_get(t, (unsigned)level, (unsigned)x, (unsigned)y, (unsigned)sample, out);
}

static int wrap(int v, int n, int repeat)
{
   if (repeat)
   {
      v %= n;
      return v < 0 ? v + n : v;
   }
   return v < 0 ? 0 : v >= n ? n - 1 : v;
}

static void sample_level(const sim_texture_t *t, const sim_sampler_t *sm, unsigned level,
      float u, float v, float *out)
{
   const int w = (int)level_size(t->w, level), h = (int)level_size(t->h, level);
   float x = u * (float)w, y = v * (float)h;
   if (!(x == x) || !(y == y) || fabsf(x) > 1e9f || fabsf(y) > 1e9f)
   {
      mtlsim_error("a sample at %g,%g", u, v);
      x = y = 0.0f;
   }
   if (!sm->linear)
      texel_get(t, level, (unsigned)wrap((int)floorf(x), w, (int)sm->repeat_s),
            (unsigned)wrap((int)floorf(y), h, (int)sm->repeat_t), 0, out);
   else
   {
      float fx = x - 0.5f, fy = y - 0.5f, c[4][4];
      int x0 = (int)floorf(fx), y0 = (int)floorf(fy), i;
      float ax = fx - (float)x0, ay = fy - (float)y0;
      int xa = wrap(x0, w, (int)sm->repeat_s), xb = wrap(x0 + 1, w, (int)sm->repeat_s);
      int ya = wrap(y0, h, (int)sm->repeat_t), yb = wrap(y0 + 1, h, (int)sm->repeat_t);
      texel_get(t, level, (unsigned)xa, (unsigned)ya, 0, c[0]);
      texel_get(t, level, (unsigned)xb, (unsigned)ya, 0, c[1]);
      texel_get(t, level, (unsigned)xa, (unsigned)yb, 0, c[2]);
      texel_get(t, level, (unsigned)xb, (unsigned)yb, 0, c[3]);
      for (i = 0; i < 4; i++)
         out[i] = (c[0][i] * (1.0f - ax) + c[1][i] * ax) * (1.0f - ay)
                + (c[2][i] * (1.0f - ax) + c[3][i] * ax) * ay;
   }
}

/* Of a texture with levels only at a level that is given: a level that is
 * found from the pixels around takes them, and nothing here needs it. */
void mtlsim_sample(const void *texture, const void *sampler, float u, float v, int given, float level, float *out)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   const sim_sampler_t *sm = (const sim_sampler_t *)sampler;
   const float last = (float)(t->levels - 1);

   if (!given && t->levels > 1)
      mtlsim_error("a sample of a texture with levels, and none given");
   if (!given || !sm->mips || !(level > 0.0f))
      level = 0.0f;
   if (level > last)
      level = last;
   if (sm->mips == 1)
      level = ceilf(level + 0.5f) - 1.0f;
   sample_level(t, sm, (unsigned)level, u, v, out);
   if (level > floorf(level))
   {
      const float a = level - floorf(level);
      float next[4];
      int i;
      sample_level(t, sm, (unsigned)level + 1, u, v, next);
      for (i = 0; i < 4; i++)
         out[i] = out[i] * (1.0f - a) + next[i] * a;
   }
}

#define MAX_OUTS 8
typedef struct { float v[MAX_OUTS][4]; } sim_vertex_t;    /* a vertex function's results, the position first */

static float blend_factor(unsigned f, const float *src, const float *src1)
{
   switch (f)
   {
      case 0: return 0.0f;
      case 1: return 1.0f;
      case 4: return src[3];
      case 5: return 1.0f - src[3];
      case 17: return src1[3];
      default: break;
   }
   return 1.0f;
}

static void run_vertex(const sim_op_t *op, unsigned index, sim_vertex_t *out)
{
   const sim_pso_t *p = op->st.pso;
   const mtlsim_function_t *f = p->vs;
   float in[16][4], res[MAX_OUTS][4];
   void *ptr[8];
   unsigned i, nin = 0, nptr = 0, k = 0;

   for (i = 0; i < f->num_args; i++)
   {
      const mtlsim_arg_t *a = &f->args[i];
      if (a->kind == MTLSIM_VERTEX_INPUT)
      {
         const sim_attr_t *at = &p->attr[a->index];
         const sim_buffer_t *b = op->st.vbuf[at->buffer];
         nsuint where = op->st.voff[at->buffer] + at->offset + (nsuint)p->layout[at->buffer].stride * index;
         int comps = attr_comps(at->format), c;
         float *v = in[nin++];
         v[0] = v[1] = v[2] = 0.0f; v[3] = 1.0f;
         if (where + (at->format == 9 ? 4u : 4u * (unsigned)comps) > b->length)
         {
            mtlsim_error("vertex %u is past the end of its buffer", index);
            continue;
         }
         if (at->format == 9)
            for (c = 0; c < 4; c++)
               v[c] = b->bytes[where + (unsigned)c] / 255.0f;
         else
            memcpy(v, b->bytes + where, 4u * (unsigned)comps);
      }
      else if (a->kind == MTLSIM_VERTEX_ID)
         memcpy(in[nin++], &index, 4);
      else if (a->kind == MTLSIM_BUFFER)
         ptr[nptr++] = op->st.vbuf[a->index]->bytes + op->st.voff[a->index];
   }
   memset(res, 0, sizeof(res));
   f->run(&in[0][0], ptr, &res[0][0]);
   /* the position first, whatever its place */
   for (i = 0; i < f->num_outs; i++)
      if (f->outs[i].kind == MTLSIM_POSITION)
         memcpy(out->v[0], res[i], 16);
      else
         memcpy(out->v[1 + k++], res[i], 16);
}

/* where a fragment function's varying is among sim_vertex_t's */
static int varying_slot(const mtlsim_function_t *vs, int out)
{
   int i, k = 0;
   for (i = 0; i < out; i++)
      if (vs->outs[i].kind != MTLSIM_POSITION)
         k++;
   return 1 + k;
}

static int64_t edge(int64_t ax, int64_t ay, int64_t bx, int64_t by, int64_t px, int64_t py)
{
   return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

/* A triangle on the screen, clockwise */
typedef struct
{
   const sim_vertex_t *v[3];
   int64_t x[3], y[3], area, bias[3];
   double z[3], rw[3];
} sim_tri_t;

/* the weights of the corners at a point, in 256ths of a pixel; whether the
 * triangle covers it, by the top left rule */
static int tri_at(const sim_tri_t *t, int64_t px, int64_t py, double *b)
{
   int64_t e[3];
   int i;
   for (i = 0; i < 3; i++)
      e[i] = edge(t->x[(i + 1) % 3], t->y[(i + 1) % 3], t->x[(i + 2) % 3], t->y[(i + 2) % 3], px, py);
   b[0] = (double)e[0] / (double)t->area;
   b[1] = (double)e[1] / (double)t->area;
   b[2] = 1.0 - b[0] - b[1];
   return e[0] + t->bias[0] >= 0 && e[1] + t->bias[1] >= 0 && e[2] + t->bias[2] >= 0;
}

static double tri_z(const sim_tri_t *t, const double *b)
{
   return b[0] * t->z[0] + b[1] * t->z[1] + b[2] * t->z[2];
}

/* where the samples of a pixel are, in 256ths of it: Direct3D's, which GPUs
 * have in common */
static const unsigned char sample_places[3][4][2] =
{
   { { 128, 128 } },
   { { 192, 192 }, { 64, 64 } },
   { { 96, 32 }, { 224, 96 }, { 32, 160 }, { 160, 224 } }
};

static int depth_passes(unsigned compare, float z, float there)
{
   return compare == 3 ? z <= there : compare == 6 ? z >= there : 1;
}

/* Runs the fragment function: the varyings at the middle of the pixel, at
 * its first sample inside the triangle, or at the one the run is for. */
static void run_fragment(const sim_op_t *op, const sim_tri_t *t, int x, int y, const double *mid, const double *first,
      const double *at, unsigned sample, float res[4][4])
{
   const sim_pso_t *p = op->st.pso;
   const mtlsim_function_t *f = p->fs;
   float in[16][4];
   void *ptr[8];
   unsigned a, nin = 0, nptr = 0;

   for (a = 0; a < f->num_args; a++)
   {
      const mtlsim_arg_t *arg = &f->args[a];
      if (arg->kind == MTLSIM_VARYING)
      {
         const int slot = varying_slot(p->vs, p->link[a]);
         const double *b = (arg->flags & MTLSIM_AT_SAMPLE) ? at : (arg->flags & MTLSIM_AT_CENTROID) ? first : mid;
         float *v = in[nin++];
         double q[3], sum = 0.0;
         int c;
         if (arg->flags & MTLSIM_FLAT)
         {
            memcpy(v, t->v[0]->v[slot], 16);
            continue;
         }
         for (c = 0; c < 3; c++)
         {
            q[c] = (arg->flags & MTLSIM_NO_PERSPECTIVE) ? b[c] : b[c] * t->rw[c];
            sum += q[c];
         }
         for (c = 0; c < 4; c++)
            v[c] = (float)((q[0] * t->v[0]->v[slot][c] + q[1] * t->v[1]->v[slot][c] + q[2] * t->v[2]->v[slot][c]) / sum);
      }
      else if (arg->kind == MTLSIM_POSITION)
      {
         float *v = in[nin++];
         v[0] = (float)x + 0.5f; v[1] = (float)y + 0.5f; v[2] = (float)tri_z(t, mid);
         v[3] = (float)(mid[0] * t->rw[0] + mid[1] * t->rw[1] + mid[2] * t->rw[2]);
      }
      else if (arg->kind == MTLSIM_SAMPLE_ID)
         memcpy(in[nin++], &sample, 4);
      else if (arg->kind == MTLSIM_BUFFER)
         ptr[nptr++] = op->st.fbuf[arg->index]->bytes + op->st.foff[arg->index];
      else if (arg->kind == MTLSIM_TEXTURE)
         ptr[nptr++] = op->st.ftex[arg->index];
      else if (arg->kind == MTLSIM_SAMPLER)
         ptr[nptr++] = op->st.fsamp[arg->index];
   }
   discarded = 0;
   f->run(&in[0][0], ptr, &res[0][0]);
}

/* one sample of one pixel: tested, blended and written */
static void put_sample(const sim_op_t *op, unsigned x, unsigned y, unsigned sample, float z, const float *color0,
      const float *color1)
{
   const sim_pso_t *p = op->st.pso;
   sim_texture_t *color = op->color, *depth = op->depth;
   float src[4], dst[4];
   int i;
   if (depth)
   {
      float *there = &((float *)depth->px)[((size_t)y * depth->w + x) * depth->samples + sample];
      if (!depth_passes(op->st.dss->compare, z, *there))
         return;
      if (op->st.dss->write)
         *there = z;
   }
   if (!color || !p->color.mask)
      return;
   for (i = 0; i < 4; i++)
      src[i] = unit(color0[i]);
   if (p->color.blend)
   {
      const float one[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
      const float *src1 = color1 ? color1 : one;
      float sf = blend_factor(p->color.src_rgb, src, src1);
      float df = p->color.dst_rgb == 11 ? op->st.half : blend_factor(p->color.dst_rgb, src, src1);
      float sa = blend_factor(p->color.src_a, src, src1), da = blend_factor(p->color.dst_a, src, src1);
      texel_get(color, 0, x, y, sample, dst);
      for (i = 0; i < 3; i++)
         src[i] = p->color.op_rgb == 2 ? dst[i] * df - src[i] * sf : src[i] * sf + dst[i] * df;
      src[3] = src[3] * sa + dst[3] * da;
   }
   texel_put(color, x, y, sample, src);
}

static void draw_triangle(const sim_op_t *op, const sim_vertex_t *corners[3])
{
   const mtlsim_function_t *f = op->st.pso->fs;
   const mtl_viewport_t *vp = &op->st.vp;
   const sim_texture_t *target = op->color ? op->color : op->depth;
   const unsigned samples = target->samples;
   const unsigned char (*places)[2] = sample_places[samples >> 1];
   sim_tri_t t;
   double sx[3], sy[3];
   int minx, miny, maxx, maxy, x, y, i, outs[3] = { -1, -1, -1 }, per_sample = 0;
   unsigned a;

   for (a = 0; a < f->num_outs; a++)
      outs[f->outs[a].kind == MTLSIM_DEPTH ? 2 : f->outs[a].index] = (int)a;
   for (a = 0; a < f->num_args; a++)
      per_sample |= f->args[a].kind == MTLSIM_SAMPLE_ID || (f->args[a].flags & MTLSIM_AT_SAMPLE);

   for (i = 0; i < 3; i++)
   {
      const float *pos = corners[i]->v[0];
      t.v[i]  = corners[i];
      t.rw[i] = 1.0 / pos[3];
      sx[i]   = vp->x + (pos[0] * t.rw[i] + 1.0) * 0.5 * vp->width;
      sy[i]   = vp->y + (1.0 - pos[1] * t.rw[i]) * 0.5 * vp->height;
      t.z[i]  = vp->znear + pos[2] * t.rw[i] * (vp->zfar - vp->znear);
      if (!(fabs(sx[i]) < 1e7) || !(fabs(sy[i]) < 1e7))
         return;
      t.x[i] = (int64_t)floor(sx[i] * 256.0 + 0.5);
      t.y[i] = (int64_t)floor(sy[i] * 256.0 + 0.5);
   }
   t.area = edge(t.x[0], t.y[0], t.x[1], t.y[1], t.x[2], t.y[2]);
   if (!t.area)
      return;
   if (t.area < 0)
   {
      const sim_vertex_t *tv = t.v[1]; int64_t ti; double td;
      t.v[1] = t.v[2]; t.v[2] = tv;
#define SWAP(a, tmp) tmp = a[1]; a[1] = a[2]; a[2] = tmp
      SWAP(t.x, ti); SWAP(t.y, ti); SWAP(t.z, td); SWAP(t.rw, td);
#undef SWAP
      t.area = -t.area;
   }
   /* the top left rule: a point on an edge is the triangle's whose edge
    * is its top or its left one */
   for (i = 0; i < 3; i++)
   {
      int64_t dx = t.x[(i + 2) % 3] - t.x[(i + 1) % 3], dy = t.y[(i + 2) % 3] - t.y[(i + 1) % 3];
      t.bias[i] = (dy < 0 || (dy == 0 && dx > 0)) ? 0 : -1;
   }
   minx = (int)floor(fmin(sx[0], fmin(sx[1], sx[2])));
   maxx = (int)ceil(fmax(sx[0], fmax(sx[1], sx[2])));
   miny = (int)floor(fmin(sy[0], fmin(sy[1], sy[2])));
   maxy = (int)ceil(fmax(sy[0], fmax(sy[1], sy[2])));
   if (minx < (int)vp->x) minx = (int)vp->x;
   if (miny < (int)vp->y) miny = (int)vp->y;
   if (maxx > (int)(vp->x + vp->width) - 1) maxx = (int)(vp->x + vp->width) - 1;
   if (maxy > (int)(vp->y + vp->height) - 1) maxy = (int)(vp->y + vp->height) - 1;
   if (minx < 0) minx = 0;
   if (miny < 0) miny = 0;
   if (maxx > (int)target->w - 1) maxx = (int)target->w - 1;
   if (maxy > (int)target->h - 1) maxy = (int)target->h - 1;
   if (op->st.scissored)
   {
      const unsigned *sc = op->st.scissor;
      if (minx < (int)sc[0]) minx = (int)sc[0];
      if (miny < (int)sc[1]) miny = (int)sc[1];
      if (maxx > (int)(sc[0] + sc[2]) - 1) maxx = (int)(sc[0] + sc[2]) - 1;
      if (maxy > (int)(sc[1] + sc[3]) - 1) maxy = (int)(sc[1] + sc[3]) - 1;
   }
   mtlsim_triangles++;

   for (y = miny; y <= maxy; y++)
      for (x = minx; x <= maxx; x++)
      {
         const int64_t px = (int64_t)x * 256, py = (int64_t)y * 256;
         double at[MAX_SAMPLES][3], mid[3];
         const double *first = NULL;
         unsigned covered = 0, k;
         float res[4][4];
         for (k = 0; k < samples; k++)
            if (tri_at(&t, px + places[k][0], py + places[k][1], at[k]))
            {
               covered |= 1u << k;
               if (!first)
                  first = at[k];
            }
         if (!covered)
            continue;
         if (tri_at(&t, px + 128, py + 128, mid))
            first = mid;
         for (k = 0; k < samples; k++)
         {
            if (!(covered >> k & 1))
               continue;
            if (per_sample || !(covered & ((1u << k) - 1)))
               run_fragment(op, &t, x, y, mid, first, at[k], k, res);
            if (discarded)
            {
               if (!per_sample)
                  break;
               continue;
            }
            put_sample(op, (unsigned)x, (unsigned)y, k, outs[2] >= 0 ? unit(res[outs[2]][0]) : (float)tri_z(&t, at[k]),
                  outs[0] >= 0 ? res[outs[0]] : NULL, outs[1] >= 0 ? res[outs[1]] : NULL);
         }
      }
}

/* How far inside the near or the far plane of clip space a point is. The
 * planes at the sides are the edges of the viewport, and what is drawn is kept
 * inside of them: a corner made there would be of the wrong colour where the
 * colours are not in perspective. */
static float clip_dist(const sim_vertex_t *v, int plane)
{
   return plane ? v->v[0][3] - v->v[0][2] : v->v[0][2];
}

/* a polygon, cut by a plane */
static int clip_plane(const sim_vertex_t **poly, int n, sim_vertex_t *made, int *nmade, int plane)
{
   const sim_vertex_t *out[16];
   int i, m = 0;
   for (i = 0; i < n; i++)
   {
      const sim_vertex_t *a = poly[i], *b = poly[(i + 1) % n];
      float da = clip_dist(a, plane), db = clip_dist(b, plane);
      if (da >= 0.0f)
         out[m++] = a;
      if ((da >= 0.0f) != (db >= 0.0f))
      {
         float t = da / (da - db);
         sim_vertex_t *v = &made[(*nmade)++];
         int k, c;
         for (k = 0; k < MAX_OUTS; k++)
            for (c = 0; c < 4; c++)
               v->v[k][c] = a->v[k][c] + (b->v[k][c] - a->v[k][c]) * t;
         out[m++] = v;
      }
   }
   memcpy(poly, out, sizeof(out[0]) * (size_t)m);
   return m;
}

/* A triangle, cut to clip space: a vertex may be behind the eye, or with
 * a w of 0 endlessly far away. */
static void draw_clipped(const sim_op_t *op, const sim_vertex_t *v[3])
{
   sim_vertex_t made[16];
   const sim_vertex_t *poly[16], *tri[3];
   int i, plane, n = 3, nmade = 0;

   poly[0] = v[0]; poly[1] = v[1]; poly[2] = v[2];
   for (plane = 0; plane < 2 && n >= 3; plane++)
      n = clip_plane(poly, n, made, &nmade, plane);
   for (i = 1; i + 1 < n; i++)
   {
      if (poly[0]->v[0][3] <= 0.0f || poly[i]->v[0][3] <= 0.0f || poly[i + 1]->v[0][3] <= 0.0f)
         continue;
      tri[0] = poly[0]; tri[1] = poly[i]; tri[2] = poly[i + 1];
      draw_triangle(op, tri);
   }
}

static void run_draw(const sim_op_t *op)
{
   nsuint i;
   sim_vertex_t v[3];
   const sim_vertex_t *tri[3];
   unsigned k;
   for (i = 0; i + 2 < op->count; i += 3)
   {
      for (k = 0; k < 3; k++)
      {
         run_vertex(op, (unsigned)(op->first + i + k), &v[k]);
         tri[k] = &v[k];
      }
      draw_clipped(op, tri);
   }
}

static void run_pass(const sim_op_t *op)
{
   /* what is not loaded is gone: something that shows where it is read */
   float c[4] = { 1.0f, 0.0f, 1.0f, 1.0f };
   unsigned x, y, k;
   size_t i;
   if (op->color && op->color_load == 2)
   {
      c[0] = (float)op->clear.red; c[1] = (float)op->clear.green;
      c[2] = (float)op->clear.blue; c[3] = (float)op->clear.alpha;
   }
   for (y = 0; op->color && op->color_load != 1 && y < op->color->h; y++)
      for (x = 0; x < op->color->w; x++)
         for (k = 0; k < op->color->samples; k++)
            texel_put(op->color, x, y, k, c);
   for (i = 0; op->depth && op->depth_load != 1 && i < (size_t)op->depth->w * op->depth->h * op->depth->samples; i++)
      ((float *)op->depth->px)[i] = op->depth_load == 2 ? (float)op->clear_depth : 0.625f;
}

static void cmd_run(sim_cmd_t *c)
{
   unsigned i, y, draws = 0, passes = 0;
   for (i = 0; i < c->num_ops; i++)
   {
      const sim_op_t *op = &c->ops[i];
      const size_t texel = op->dtex ? texel_size(op->dtex->format) * op->dtex->samples
         : op->stex ? texel_size(op->stex->format) : 0;
      switch (op->kind)
      {
         case OP_PASS:
            passes++;
            run_pass(op);
            break;
         case OP_DRAW:
            draws++;
            run_draw(op);
            break;
         case OP_BUF_TEX:
            for (y = 0; y < op->h; y++)
               memcpy((char *)op->dtex->px + ((size_t)(op->y + y) * op->dtex->w + op->x) * texel,
                     op->sbuf->bytes + op->soff + op->pitch * y, op->w * texel);
            break;
         case OP_TEX_TEX:
            for (y = 0; y < op->h; y++)
               memcpy((char *)op->dtex->px + ((size_t)(op->y + y) * op->dtex->w + op->x) * texel,
                     (const char *)op->stex->px + ((size_t)(op->sy + y) * op->stex->w + op->sx) * texel, op->w * texel);
            break;
         case OP_TEX_BUF:
            for (y = 0; y < op->h; y++)
               memcpy(op->dbuf->bytes + op->doff + op->pitch * y,
                     (const char *)op->stex->px + ((size_t)(op->sy + y) * op->stex->w + op->sx) * texel, op->w * texel);
            break;
         default:
            break;
      }
   }
   if (draws > mtlsim_most_draws)
      mtlsim_most_draws = draws;
   if (passes > mtlsim_most_passes)
      mtlsim_most_passes = passes;
   c->status = 4;
   cmd_done(c);
}

/* the GPU gets to all but the newest `lag` */
void mtlsim_advance(id queue, unsigned lag)
{
   sim_queue_t *q = (sim_queue_t *)queue;
   unsigned i, n;
   if (!q || q->num_pending <= lag)
      return;
   n = q->num_pending - lag;
   for (i = 0; i < n; i++)
   {
      cmd_run(q->pending[i]);
      drop(q->pending[i]);
   }
   memmove(q->pending, q->pending + n, sizeof(q->pending[0]) * lag);
   q->num_pending = lag;
}

static void cmd_commit(id o, SEL s)
{
   sim_cmd_t *c = (sim_cmd_t *)o;
   sim_queue_t *q = c->queue;
   (void)s;
   if (c->status)
   {
      mtlsim_error("a command buffer committed twice");
      return;
   }
   if (c->encoding)
      mtlsim_error("a command buffer committed with an encoder open");
   c->status = 2;
   if (q->num_pending == q->cap_pending)
      q->pending = (sim_cmd_t **)realloc(q->pending, sizeof(q->pending[0]) * (q->cap_pending = q->cap_pending * 2 + 16));
   q->pending[q->num_pending++] = (sim_cmd_t *)keep(c);
}
static nsuint cmd_status(id o, SEL s)
{
   const sim_cmd_t *c = (const sim_cmd_t *)o;
   (void)s;
   return (nsuint)c->status;
}
static void cmd_wait(id o, SEL s)
{
   sim_cmd_t *c = (sim_cmd_t *)o;
   sim_queue_t *q = c->queue;
   unsigned i;
   (void)s;
   mtlsim_waits++;
   if (!c->status)
   {
      mtlsim_error("waiting for a command buffer that was not committed");
      return;
   }
   for (i = 0; i < q->num_pending; i++)
      if (q->pending[i] == c)
      {
         mtlsim_advance(&q->o, q->num_pending - i - 1);
         return;
      }
}

/* --- the device --------------------------------------------------------- */

id MTLCreateSystemDefaultDevice(void)
{
   return (id)obj_new(K_DEVICE, sizeof(struct objc_object), NULL);
}

static void method(sim_class_t *c, const char *sel, void *imp)
{
   c->imps[sel_registerName(sel)->index] = (imp_t)imp;
}

static void sim_setup(void)
{
   static const char *const part_names[8] =
   {
      "colour attachment array", "colour attachment", "attribute array", "attribute",
      "layout array", "layout", "pass attachment array", "pass attachment"
   };
   sim_class_t *parts[8];
   sim_class_t *c;
   unsigned i;
   if (set_up)
      return;
   set_up = 1;
   parts[0] = &cls_color_array; parts[1] = &cls_color; parts[2] = &cls_attr_array; parts[3] = &cls_attr;
   parts[4] = &cls_layout_array; parts[5] = &cls_layout; parts[6] = &cls_pass_array; parts[7] = &cls_att;
   for (i = 0; i < K_COUNT; i++)
   {
      classes[i].name = kind_name[i];
      method(&classes[i], "retain", m_retain);
      method(&classes[i], "release", m_release);
      method(&classes[i], "respondsToSelector:", m_responds);
   }
   for (i = 0; i < 8; i++)
   {
      parts[i]->name = part_names[i];
      metas[i].name  = class_names[i];
      class_objs[i].isa  = &metas[i];
      class_objs[i].kind = K_CLASS;
      class_objs[i].refs = 1;
   }
   method(&metas[0], "new", pool_new);
   method(&classes[K_POOL], "drain", pool_drain);
   method(&metas[1], "stringWithUTF8String:", string_with);
   method(&classes[K_STRING], "UTF8String", string_utf8);
   method(&classes[K_STRING], "localizedDescription", string_self);
   method(&metas[2], "new", texdesc_new);
   method(&metas[3], "new", psodesc_new);
   method(&metas[4], "vertexDescriptor", vtxdesc_make);
   method(&metas[5], "new", dsdesc_new);
   method(&metas[6], "new", sampdesc_new);
   method(&metas[7], "renderPassDescriptor", passdesc_make);

   c = &classes[K_DEVICE];
   method(c, "newBufferWithLength:options:", device_new_buffer);
   method(c, "newTextureWithDescriptor:", device_new_texture);
   method(c, "newLibraryWithData:error:", device_new_library);
   method(c, "newRenderPipelineStateWithDescriptor:error:", device_new_pso);
   method(c, "newDepthStencilStateWithDescriptor:", device_new_dss);
   method(c, "newSamplerStateWithDescriptor:", device_new_sampler);
   method(c, "newCommandQueue", device_new_queue);
   method(c, "supportsTextureSampleCount:", device_samples);
   method(&classes[K_LIBRARY], "newFunctionWithName:", library_new_function);
   method(&classes[K_BUFFER], "contents", buffer_contents);
   method(&classes[K_BUFFER], "length", buffer_length);
   method(&classes[K_TEXTURE], "width", texture_width);
   method(&classes[K_TEXTURE], "height", texture_height);
   method(&classes[K_TEXTURE], "pixelFormat", texture_format);
   method(&classes[K_TEXTURE], "newTextureViewWithPixelFormat:textureType:levels:slices:", texture_view);

   c = &classes[K_TEXDESC];
   method(c, "setPixelFormat:", texdesc_format);
   method(c, "setWidth:", texdesc_width);
   method(c, "setHeight:", texdesc_height);
   method(c, "setStorageMode:", texdesc_storage);
   method(c, "setUsage:", texdesc_usage);
   method(c, "setMipmapLevelCount:", texdesc_levels);
   method(c, "setTextureType:", texdesc_type);
   method(c, "setSampleCount:", texdesc_samples);
   c = &classes[K_PSODESC];
   method(c, "setVertexFunction:", psodesc_vs);
   method(c, "setFragmentFunction:", psodesc_fs);
   method(c, "setVertexDescriptor:", psodesc_layout);
   method(c, "setDepthAttachmentPixelFormat:", psodesc_depth);
   method(c, "setSampleCount:", psodesc_samples);
   method(c, "colorAttachments", psodesc_colors);
   method(&cls_color_array, "objectAtIndexedSubscript:", color_array_at);
   c = &cls_color;
   method(c, "setPixelFormat:", color_format);
   method(c, "setWriteMask:", color_mask);
   method(c, "setBlendingEnabled:", color_blend);
   method(c, "setSourceRGBBlendFactor:", color_src_rgb);
   method(c, "setDestinationRGBBlendFactor:", color_dst_rgb);
   method(c, "setSourceAlphaBlendFactor:", color_src_a);
   method(c, "setDestinationAlphaBlendFactor:", color_dst_a);
   method(c, "setRgbBlendOperation:", color_op_rgb);
   method(c, "setAlphaBlendOperation:", color_op_a);
   c = &classes[K_VTXDESC];
   method(c, "attributes", vtxdesc_attrs);
   method(c, "layouts", vtxdesc_layouts);
   method(&cls_attr_array, "objectAtIndexedSubscript:", attr_array_at);
   method(&cls_layout_array, "objectAtIndexedSubscript:", layout_array_at);
   method(&cls_attr, "setFormat:", attr_format);
   method(&cls_attr, "setOffset:", attr_offset);
   method(&cls_attr, "setBufferIndex:", attr_buffer);
   method(&cls_layout, "setStride:", layout_stride);
   method(&classes[K_DSDESC], "setDepthCompareFunction:", dsdesc_compare);
   method(&classes[K_DSDESC], "setDepthWriteEnabled:", dsdesc_write);
   c = &classes[K_SAMPDESC];
   method(c, "setMinFilter:", sampdesc_min);
   method(c, "setMagFilter:", sampdesc_mag);
   method(c, "setMipFilter:", sampdesc_mip);
   method(c, "setSAddressMode:", sampdesc_s);
   method(c, "setTAddressMode:", sampdesc_t);
   c = &classes[K_PASSDESC];
   method(c, "colorAttachments", passdesc_colors);
   method(c, "depthAttachment", passdesc_depth);
   method(&cls_pass_array, "objectAtIndexedSubscript:", pass_array_at);
   c = &cls_att;
   method(c, "setTexture:", att_texture);
   method(c, "setLoadAction:", att_load);
   method(c, "setStoreAction:", att_store);
   method(c, "setClearColor:", att_clear);
   method(c, "setClearDepth:", att_clear_depth);

   method(&classes[K_QUEUE], "commandBuffer", queue_command_buffer);
   c = &classes[K_CMD];
   method(c, "blitCommandEncoder", cmd_blit);
   method(c, "renderCommandEncoderWithDescriptor:", cmd_render);
   method(c, "commit", cmd_commit);
   method(c, "status", cmd_status);
   method(c, "waitUntilCompleted", cmd_wait);
   c = &classes[K_BLIT];
   method(c, "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
         "toTexture:destinationSlice:destinationLevel:destinationOrigin:", blit_buf_tex);
   method(c, "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
         "toTexture:destinationSlice:destinationLevel:destinationOrigin:", blit_tex_tex);
   method(c, "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
         "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:", blit_tex_buf);
   method(c, "endEncoding", enc_end);
   c = &classes[K_RENDER];
   method(c, "setRenderPipelineState:", render_pso);
   method(c, "setDepthStencilState:", render_dss);
   method(c, "setViewport:", render_viewport);
   method(c, "setBlendColorRed:green:blue:alpha:", render_blend_colour);
   method(c, "setVertexBuffer:offset:atIndex:", render_vbuf);
   method(c, "setFragmentBuffer:offset:atIndex:", render_fbuf);
   method(c, "setFragmentBufferOffset:atIndex:", render_foff);
   method(c, "setFragmentTexture:atIndex:", render_ftex);
   method(c, "setFragmentSamplerState:atIndex:", render_fsamp);
   method(c, "drawPrimitives:vertexStart:vertexCount:", render_draw);
   method(c, "setScissorRect:", render_scissor);
   method(c, "endEncoding", enc_end);
}

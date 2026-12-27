/* Whether Apple's Metal takes the shaders, each by itself:
 *
 *   cc tests/metal/mac_shaders.c -framework Metal -framework Foundation -lobjc
 *   ./a.out <directory of what tools/regen_metal_air.py --unpack writes>
 *
 * The core stops at the first one that is refused, and draws in software. This
 * asks for a library, its function and a pipeline state of every one of them,
 * and says why Metal refuses those it does: the reason, and the shaders it was
 * given for. Then it makes a small picture's levels as adaptive downsampling
 * does, a step at a time, and holds each to what the shaders' formulas give; the
 * last step also with the ways there are to ask for a level (sample_forms.py).
 * Exits 77 when there is no Metal device. */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <objc/message.h>
#include <objc/runtime.h>

#include "sample_forms.h"

extern id MTLCreateSystemDefaultDevice(void);
/* Of libdispatch, whose header has it only where the compiler has blocks */
extern id dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor);

#define SHADERS_MAX 512
#define REASONS_MAX 32

typedef unsigned long ms_uint;

static void (*ms_message)(void) = (void (*)(void))objc_msgSend;
#define MS_SEL(name) sel_registerName(name)
#define MS_SEND(o, name) ((id (*)(id, SEL))ms_message)(o, MS_SEL(name))
#define MS_SEND_ID(o, name, a) ((id (*)(id, SEL, id))ms_message)(o, MS_SEL(name), a)
#define MS_SEND_UINT(o, name, a) ((id (*)(id, SEL, ms_uint))ms_message)(o, MS_SEL(name), a)
#define MS_SET(o, name, a) ((void (*)(id, SEL, ms_uint))ms_message)(o, MS_SEL(name), a)
#define MS_SET_ID(o, name, a) ((void (*)(id, SEL, id))ms_message)(o, MS_SEL(name), a)

/* What Metal said, and of how many shaders and which first */
static struct { char text[640]; char first[96]; unsigned count; } ms_reasons[REASONS_MAX];
static unsigned ms_reason_count;

static void ms_refused(const char *shader, const char *what, id error)
{
   char        text[640];
   const char *said = error ? (const char*)MS_SEND(MS_SEND(error, "localizedDescription"), "UTF8String") : NULL;
   unsigned    i;
   snprintf(text, sizeof(text), "%s: %s", what, said ? said : "no reason given");
   for (i = 0; text[i]; i++)
      if (text[i] == '\n' || text[i] == '\r')
         text[i] = ' ';
   printf("%s: %s\n", shader, text);
   for (i = 0; i < ms_reason_count; i++)
      if (!strcmp(ms_reasons[i].text, text))
         break;
   if (i == REASONS_MAX)
      return;
   if (i == ms_reason_count)
   {
      ms_reason_count++;
      snprintf(ms_reasons[i].text, sizeof(ms_reasons[i].text), "%s", text);
      snprintf(ms_reasons[i].first, sizeof(ms_reasons[i].first), "%s", shader);
   }
   ms_reasons[i].count++;
}

/* The function of a library in the directory; the caller's to keep */
static id ms_function(id device, const char *directory, const char *shader)
{
   char            path[1024];
   FILE           *file;
   long            size;
   void           *bytes;
   id              data, library, function, error = NULL;

   snprintf(path, sizeof(path), "%s/%s.metallib", directory, shader);
   if (!(file = fopen(path, "rb")))
      return NULL;
   fseek(file, 0, SEEK_END);
   size = ftell(file);
   fseek(file, 0, SEEK_SET);
   if (size <= 0 || !(bytes = malloc((size_t)size)))
   {
      fclose(file);
      return NULL;
   }
   if (fread(bytes, 1, (size_t)size, file) != (size_t)size)
      size = 0;
   fclose(file);
   data    = dispatch_data_create(bytes, (size_t)size, NULL, NULL);
   library = ((id (*)(id, SEL, id, id*))ms_message)(device, MS_SEL("newLibraryWithData:error:"), data, &error);
   free(bytes);
   if (!library)
   {
      ms_refused(shader, "library", error);
      return NULL;
   }
   function = MS_SEND_ID(library, "newFunctionWithName:",
         ((id (*)(id, SEL, const char*))ms_message)((id)objc_getClass("NSString"), MS_SEL("stringWithUTF8String:"), shader));
   if (!function)
      ms_refused(shader, "function", NULL);
   return function;
}

static void ms_attribute(id layout, ms_uint location, ms_uint format, ms_uint offset)
{
   id at = MS_SEND_UINT(MS_SEND(layout, "attributes"), "objectAtIndexedSubscript:", location);
   MS_SET(at, "setFormat:", format);
   MS_SET(at, "setOffset:", offset);
   MS_SET(at, "setBufferIndex:", 0);
}

/* --- adaptive downsampling, step by step --------------------------------- */

#define AD_SIDE   64u
#define AD_LEVELS 3u

typedef struct { ms_uint location, length; } ms_range_t;
typedef struct { ms_uint x, y, z; } ms_xyz_t;
typedef struct { double r, g, b, a; } ms_color_t;

/* How the steps are run: in one command buffer, as the core does it; each in
 * one of its own, waited for; and in that with a texture for each level */
enum { AD_TOGETHER = 0, AD_APART, AD_TEXTURES, AD_WAYS };

/* The last step's shader, for Metal's own compiler */
static const char ad_source[] =
   "#include <metal_stdlib>\n"
   "using namespace metal;\n"
   "struct ubo_t { float2 offset; float2 rcp_size; float max_level; };\n"
   "fragment float4 adaptive_composite_fs(float4 at [[position]], constant ubo_t &ubo [[buffer(0)]],\n"
   "      texture2d<float> samp0 [[texture(0)]], texture2d<float> samp1 [[texture(1)]],\n"
   "      sampler s0 [[sampler(0)]], sampler s1 [[sampler(1)]]) {\n"
   "   float2 uv  = (at.xy + ubo.offset) * ubo.rcp_size;\n"
   "   float  mip = ubo.max_level * samp1.sample(s1, uv, level(0.0)).r;\n"
   "   return float4(samp0.sample(s0, uv, level(mip)).rgb, 1.0);\n"
   "}\n";

static id ms_string(const char *text)
{
   return ((id (*)(id, SEL, const char*))ms_message)((id)objc_getClass("NSString"), MS_SEL("stringWithUTF8String:"), text);
}

/* The last step of a library of its bytes, or of Metal's compiler without */
static id ad_form_pipeline(id device, const char *directory, const char *name, const void *bytes, size_t size)
{
   id error = NULL, library, function, state, desc = MS_SEND((id)objc_getClass("MTLRenderPipelineDescriptor"), "new");
   if (bytes)
      library = ((id (*)(id, SEL, id, id*))ms_message)(device, MS_SEL("newLibraryWithData:error:"),
            dispatch_data_create(bytes, size, NULL, NULL), &error);
   else
      library = ((id (*)(id, SEL, id, id, id*))ms_message)(device, MS_SEL("newLibraryWithSource:options:error:"),
            ms_string(ad_source), NULL, &error);
   function = library ? MS_SEND_ID(library, "newFunctionWithName:", ms_string("adaptive_composite_fs")) : NULL;
   if (function)
   {
      MS_SET_ID(desc, "setVertexFunction:", ms_function(device, directory, "screen_quad_vs"));
      MS_SET_ID(desc, "setFragmentFunction:", function);
      MS_SET(MS_SEND_UINT(MS_SEND(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0), "setPixelFormat:", 70);
      error = NULL;
      state = ((id (*)(id, SEL, id, id*))ms_message)(device, MS_SEL("newRenderPipelineStateWithDescriptor:error:"), desc, &error);
      if (state)
         return state;
   }
   printf("level, %s: refused, %.300s\n", name,
         error ? (const char*)MS_SEND(MS_SEND(error, "localizedDescription"), "UTF8String") : "no reason given");
   return NULL;
}

static id ad_pipeline(id device, const char *directory, const char *shader, ms_uint format)
{
   id desc = MS_SEND((id)objc_getClass("MTLRenderPipelineDescriptor"), "new"), error = NULL;
   MS_SET_ID(desc, "setVertexFunction:", ms_function(device, directory, "screen_quad_vs"));
   MS_SET_ID(desc, "setFragmentFunction:", ms_function(device, directory, shader));
   MS_SET(MS_SEND_UINT(MS_SEND(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0), "setPixelFormat:", format);
   return ((id (*)(id, SEL, id, id*))ms_message)(device, MS_SEL("newRenderPipelineStateWithDescriptor:error:"), desc, &error);
}

static id ad_texture(id device, ms_uint format, unsigned side, unsigned levels)
{
   id desc = MS_SEND((id)objc_getClass("MTLTextureDescriptor"), "new");
   MS_SET(desc, "setPixelFormat:", format);
   MS_SET(desc, "setWidth:", side);
   MS_SET(desc, "setHeight:", side);
   MS_SET(desc, "setMipmapLevelCount:", levels);
   MS_SET(desc, "setStorageMode:", 2);      /* private, as the core's */
   MS_SET(desc, "setUsage:", 5);            /* read and drawn to */
   return MS_SEND_ID(device, "newTextureWithDescriptor:", desc);
}

static void ad_copy(id commands, id texture, unsigned level, unsigned side, id buffer, int to_texture)
{
   id       blit = MS_SEND(commands, "blitCommandEncoder");
   ms_xyz_t none = { 0, 0, 0 }, size;
   size.x = size.y = side;
   size.z = 1;
   if (to_texture)
      ((void (*)(id, SEL, id, ms_uint, ms_uint, ms_uint, ms_xyz_t, id, ms_uint, ms_uint, ms_xyz_t))ms_message)(blit,
            MS_SEL("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
               "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
            buffer, 0, 256, 256 * side, size, texture, 0, level, none);
   else
      ((void (*)(id, SEL, id, ms_uint, ms_uint, ms_xyz_t, ms_xyz_t, id, ms_uint, ms_uint, ms_uint))ms_message)(blit,
            MS_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
               "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
            texture, 0, level, none, size, buffer, 0, 256, 256 * side);
   MS_SEND(blit, "endEncoding");
}

static void ad_draw(id commands, id target, id state, id first, id second, id sampler, id ubo)
{
   id         pass = MS_SEND((id)objc_getClass("MTLRenderPassDescriptor"), "renderPassDescriptor"), at, encoder;
   ms_color_t none = { 0, 0, 0, 0 };
   at = MS_SEND_UINT(MS_SEND(pass, "colorAttachments"), "objectAtIndexedSubscript:", 0);
   MS_SET_ID(at, "setTexture:", target);
   MS_SET(at, "setLoadAction:", 2);         /* clear */
   MS_SET(at, "setStoreAction:", 1);
   ((void (*)(id, SEL, ms_color_t))ms_message)(at, MS_SEL("setClearColor:"), none);
   encoder = MS_SEND_ID(commands, "renderCommandEncoderWithDescriptor:", pass);
   MS_SET_ID(encoder, "setRenderPipelineState:", state);
   ((void (*)(id, SEL, id, ms_uint))ms_message)(encoder, MS_SEL("setFragmentTexture:atIndex:"), first, 0);
   if (second)
      ((void (*)(id, SEL, id, ms_uint))ms_message)(encoder, MS_SEL("setFragmentTexture:atIndex:"), second, 1);
   if (sampler)
   {
      ((void (*)(id, SEL, id, ms_uint))ms_message)(encoder, MS_SEL("setFragmentSamplerState:atIndex:"), sampler, 0);
      ((void (*)(id, SEL, id, ms_uint))ms_message)(encoder, MS_SEL("setFragmentSamplerState:atIndex:"), sampler, 1);
   }
   if (ubo)
      ((void (*)(id, SEL, id, ms_uint, ms_uint))ms_message)(encoder, MS_SEL("setFragmentBuffer:offset:atIndex:"), ubo, 0, 0);
   ((void (*)(id, SEL, ms_uint, ms_uint, ms_uint))ms_message)(encoder, MS_SEL("drawPrimitives:vertexStart:vertexCount:"),
         3, 0, 3);
   MS_SEND(encoder, "endEncoding");
}

static float ad_unorm(float v)
{
   v = v < 0 ? 0 : v > 1 ? 1 : v;
   return (float)floor(v * 255.0f + 0.5f) / 255.0f;
}

typedef struct { float v[AD_SIDE][AD_SIDE][4]; } ad_picture_t;

/* what the shaders' formulas make of the picture: its levels, the weights
 * and the picture made of them all */
static void ad_expected(ad_picture_t *want)
{
   unsigned l, x, y, k, i;
   for (l = 1; l < AD_LEVELS; l++)
      for (y = 0; y < AD_SIDE >> l; y++)
         for (x = 0; x < AD_SIDE >> l; x++)
         {
            const float *c[4];
            float        apart = 0, alpha = 0, bias;
            for (i = 0; i < 4; i++)
               c[i] = want[l - 1].v[y * 2 + (i >> 1)][x * 2 + (i & 1)];
            for (k = 0; k < 3; k++)
            {
               const float mean = 0.25f * (c[0][k] + c[1][k] + c[2][k] + c[3][k]);
               for (i = 0; i < 4; i++)
                  apart += (c[i][k] - mean) * (c[i][k] - mean);
               want[l].v[y][x][k] = ad_unorm(mean);
            }
            for (i = 0; i < 4; i++)
               alpha += 0.25f * c[i][3];
            bias = 1.0f - (float)(log(1000.0 * apart + 1.0) / log(2.0));
            want[l].v[y][x][3] = ad_unorm(l > 1 ? bias * alpha : bias);
         }
   for (y = 0; y < AD_SIDE >> 2; y++)
      for (x = 0; x < AD_SIDE >> 2; x++)
      {
         static const float weight[3] = { 0.25f, 0.5f, 0.25f };
         float sum = 0;
         int   dx, dy;
         for (dy = -1; dy <= 1; dy++)
            for (dx = -1; dx <= 1; dx++)
            {
               const int last = (int)(AD_SIDE >> 2) - 1;
               int       ax = (int)x + dx, ay = (int)y + dy;
               ax   = ax < 0 ? 0 : ax > last ? last : ax;
               ay   = ay < 0 ? 0 : ay > last ? last : ay;
               sum += weight[dx + 1] * weight[dy + 1] * want[2].v[ay][ax][3];
            }
         for (k = 0; k < 4; k++)
            want[3].v[y][x][k] = ad_unorm(sum);
      }
}

/* a linear sample at pixel @x, @y of the largest level, from level @l */
static float ad_sample(const ad_picture_t *p, unsigned side, unsigned l, unsigned x, unsigned y, unsigned k)
{
   const float  sx = ((float)x + 0.5f) / (float)(1u << l) - 0.5f, sy = ((float)y + 0.5f) / (float)(1u << l) - 0.5f;
   const float  ax = sx - (float)floor(sx), ay = sy - (float)floor(sy);
   const unsigned x0 = (unsigned)((int)floor(sx) + (int)side) % side, y0 = (unsigned)((int)floor(sy) + (int)side) % side;
   const unsigned x1 = (x0 + 1) % side, y1 = (y0 + 1) % side;
   return (p->v[y0][x0][k] * (1 - ax) + p->v[y0][x1][k] * ax) * (1 - ay)
      + (p->v[y1][x0][k] * (1 - ax) + p->v[y1][x1][k] * ax) * ay;
}

static void ad_expected_composite(ad_picture_t *want)
{
   unsigned x, y, k;
   for (y = 0; y < AD_SIDE; y++)
      for (x = 0; x < AD_SIDE; x++)
      {
         float    level = 3.0f * ad_sample(&want[3], AD_SIDE >> 2, 2, x, y, 0), part;
         unsigned l;
         level = level > 2 ? 2 : level;
         l     = level >= 2 ? 1 : (unsigned)level;
         part  = level - (float)l;
         for (k = 0; k < 3; k++)
         {
            want[5].v[y][x][k] = ad_sample(&want[3], AD_SIDE >> 2, 2, x, y, 0);
            want[4].v[y][x][k] = ad_sample(&want[l], AD_SIDE >> l, l, x, y, k) * (1 - part)
               + ad_sample(&want[l + 1], AD_SIDE >> (l + 1), l + 1, x, y, k) * part;
         }
         want[4].v[y][x][3] = 1;
         want[5].v[y][x][3] = 1;
      }
}

/* Whether the texture has what it should, within @near of 255 */
static int ad_compare(const char *way, const char *what, const unsigned char *got, const ad_picture_t *want, unsigned side,
      unsigned components, float near)
{
   unsigned x, y, k, other = 0, at_x = 0, at_y = 0, at_k = 0;
   float    worst = 0, sum = 0;
   for (y = 0; y < side; y++)
      for (x = 0; x < side; x++)
         for (k = 0; k < components; k++)
         {
            const float apart = (float)got[y * 256 + x * components + k] - want->v[y][x][k] * 255.0f;
            sum   += apart;
            other += fabs(apart) > near;
            if (fabs(apart) > fabs(worst))
            {
               worst = apart;
               at_x  = x;
               at_y  = y;
               at_k  = k;
            }
         }
   printf("adaptive, %s, %s: %s, %u of %u values, by %+.0f at most (%u,%u component %u, %u for %.0f), %+.2f on average\n",
         way, what, other ? "DIFFERENT" : "as it should be", other, side * side * components, worst, at_x, at_y, at_k,
         got[at_y * 256 + at_x * components + at_k], want->v[at_y][at_x][at_k] * 255.0f, sum / (float)(side * side * components));
   return other != 0;
}

static int ad_check(id device, const char *directory)
{
   static const char *const ways[AD_WAYS] = { "together", "apart", "textures of their own" };
   static ad_picture_t      want[6];
   id       first, mip, blur, composite, sampler, desc, queue, buffers[5], ubos[2], weights, target;
   unsigned way, x, y, k, i, bad = 0;

   first     = ad_pipeline(device, directory, "adaptive_mip_first_fs", 70);
   mip       = ad_pipeline(device, directory, "adaptive_mip_fs", 70);
   blur      = ad_pipeline(device, directory, "adaptive_blur_fs", 10);
   composite = ad_pipeline(device, directory, "adaptive_composite_fs", 70);
   if (!first || !mip || !blur || !composite)
      return 1;
   desc = MS_SEND((id)objc_getClass("MTLSamplerDescriptor"), "new");
   MS_SET(desc, "setMinFilter:", 1);
   MS_SET(desc, "setMagFilter:", 1);
   MS_SET(desc, "setMipFilter:", 2);
   MS_SET(desc, "setSAddressMode:", 2);
   MS_SET(desc, "setTAddressMode:", 2);
   sampler = MS_SEND_ID(device, "newSamplerStateWithDescriptor:", desc);
   queue   = MS_SEND(device, "newCommandQueue");
   for (i = 0; i < 5; i++)
      buffers[i] = ((id (*)(id, SEL, ms_uint, ms_uint))ms_message)(device, MS_SEL("newBufferWithLength:options:"),
            256 * AD_SIDE, 0);
   /* the first and last texel of the smallest level; where the picture is,
    * one over its size and the last level times what a weight is */
   for (i = 0; i < 2; i++)
   {
      static const int   area[4]  = { 0, 0, (int)(AD_SIDE >> 2) - 1, (int)(AD_SIDE >> 2) - 1 };
      static const float place[8] = { 0, 0, 1.0f / AD_SIDE, 1.0f / AD_SIDE, 3, 0, 0, 0 };
      ubos[i] = ((id (*)(id, SEL, ms_uint, ms_uint))ms_message)(device, MS_SEL("newBufferWithLength:options:"), 256, 0);
      memcpy(((void *(*)(id, SEL))ms_message)(ubos[i], MS_SEL("contents")), i ? (const void*)place : (const void*)area,
            i ? sizeof(place) : sizeof(area));
   }
   weights = ad_texture(device, 10, AD_SIDE >> 2, 1);
   target  = ad_texture(device, 70, AD_SIDE, 1);

   /* thin lines, a slope and what is even */
   for (y = 0; y < AD_SIDE; y++)
      for (x = 0; x < AD_SIDE; x++)
      {
         static const float colors[2][3] = { { 20, 40, 90 }, { 250, 200, 30 } };
         const int          line = (x < 40 && (x % 13 == 3 || y % 17 == 5)) || x == y;
         for (k = 0; k < 3; k++)
            want[0].v[y][x][k] = (colors[line][k] + (x >= 40 && y < 32 ? (float)(2 * (y + k)) : 0.0f)) / 255.0f;
         for (k = 0; k < 3; k++)
            if (want[0].v[y][x][k] > 1)
               want[0].v[y][x][k] = 1;
         want[0].v[y][x][3] = 1;
      }
   ad_expected(want);
   ad_expected_composite(want);

   for (way = 0; way < AD_WAYS; way++)
   {
      id             levels = ad_texture(device, 70, AD_SIDE, AD_LEVELS), views[AD_LEVELS], commands = NULL;
      unsigned char *upload = ((unsigned char *(*)(id, SEL))ms_message)(buffers[0], MS_SEL("contents"));
      for (y = 0; y < AD_SIDE; y++)
         for (x = 0; x < AD_SIDE; x++)
            for (k = 0; k < 4; k++)
               upload[y * 256 + x * 4 + k] = (unsigned char)(want[0].v[y][x][k] * 255.0f + 0.5f);
      for (i = 0; i < AD_LEVELS; i++)
      {
         ms_range_t level, slice;
         level.location = i;
         level.length   = 1;
         slice.location = 0;
         slice.length   = 1;
         views[i] = way == AD_TEXTURES ? ad_texture(device, 70, AD_SIDE >> i, 1)
            : ((id (*)(id, SEL, ms_uint, ms_uint, ms_range_t, ms_range_t))ms_message)(levels,
                  MS_SEL("newTextureViewWithPixelFormat:textureType:levels:slices:"), 70, 2, level, slice);
      }
      for (i = 0; i < 6; i++)
      {
         if (!commands)
            commands = MS_SEND(queue, "commandBuffer");
         if (i == 0)
            ad_copy(commands, views[0], 0, AD_SIDE, buffers[0], 1);
         else if (i < AD_LEVELS)
            ad_draw(commands, views[i], i == 1 ? first : mip, views[i - 1], NULL, NULL, NULL);
         else if (i == 3)
            ad_draw(commands, weights, blur, views[2], NULL, NULL, ubos[0]);
         else if (i == 4 && way == AD_TEXTURES)
         {
            /* (the picture is sampled from one texture with all of them) */
            id       blit = MS_SEND(commands, "blitCommandEncoder");
            unsigned l;
            for (l = 0; l < AD_LEVELS; l++)
            {
               ms_xyz_t none = { 0, 0, 0 }, size;
               size.x = size.y = AD_SIDE >> l;
               size.z = 1;
               ((void (*)(id, SEL, id, ms_uint, ms_uint, ms_xyz_t, ms_xyz_t, id, ms_uint, ms_uint, ms_xyz_t))ms_message)(blit,
                     MS_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
                        "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
                     views[l], 0, 0, none, size, levels, 0, l, none);
            }
            MS_SEND(blit, "endEncoding");
         }
         else if (i == 5)
         {
            ad_draw(commands, target, composite, levels, weights, sampler, ubos[1]);
            ad_copy(commands, views[1], 0, AD_SIDE >> 1, buffers[1], 0);
            ad_copy(commands, views[2], 0, AD_SIDE >> 2, buffers[2], 0);
            ad_copy(commands, weights, 0, AD_SIDE >> 2, buffers[3], 0);
            ad_copy(commands, target, 0, AD_SIDE, buffers[4], 0);
         }
         if (way != AD_TOGETHER || i == 5)
         {
            MS_SEND(commands, "commit");
            MS_SEND(commands, "waitUntilCompleted");
            commands = NULL;
         }
      }
      for (i = 1; i < 5; i++)
      {
         static const char *const steps[5] = { "", "level 1", "level 2", "weights", "picture" };
         bad += (unsigned)ad_compare(ways[way], steps[i], ((unsigned char *(*)(id, SEL))ms_message)(buffers[i],
                  MS_SEL("contents")), &want[i], i == 4 ? AD_SIDE : AD_SIDE >> (i > 2 ? 2 : i), i == 3 ? 1 : 4,
               i == 4 ? 10.0f : 4.0f);
      }
      /* None of these is a failure: they are to read, where the last step's
       * picture is another than it should be. */
      for (i = 0; way == AD_TOGETHER && i <= sizeof(sample_forms) / sizeof(sample_forms[0]); i++)
      {
         const int   last  = i == sizeof(sample_forms) / sizeof(sample_forms[0]);
         const char *name  = last ? "Metal's own compiler" : sample_forms[i].name;
         const int   level = !strcmp(name, "the level");
         id          state = ad_form_pipeline(device, directory, name, last ? NULL : sample_forms[i].bytes,
               last ? 0 : sample_forms[i].size);
         if (!state)
            continue;
         commands = MS_SEND(queue, "commandBuffer");
         ad_draw(commands, target, state, levels, weights, sampler, ubos[1]);
         ad_copy(commands, target, 0, AD_SIDE, buffers[4], 0);
         MS_SEND(commands, "commit");
         MS_SEND(commands, "waitUntilCompleted");
         commands = NULL;
         ad_compare("level", name, ((unsigned char *(*)(id, SEL))ms_message)(buffers[4], MS_SEL("contents")),
               &want[level ? 5 : 4], AD_SIDE, 4, 10.0f);
      }
   }
   return bad != 0;
}

static int ms_by_name(const void *a, const void *b)
{
   return strcmp(*(char *const*)a, *(char *const*)b);
}

int main(int argc, char **argv)
{
   static char *shaders[SHADERS_MAX];
   id           device, quad, batch[2];
   DIR         *directory;
   struct dirent *entry;
   unsigned     count = 0, taken = 0, i;
   int          bad;

   if (argc != 2)
   {
      fprintf(stderr, "usage: mac_shaders directory\n");
      return 2;
   }
   MS_SEND((id)objc_getClass("NSAutoreleasePool"), "new");
   if (!(device = MTLCreateSystemDefaultDevice()))
      return 77;
   if (!(directory = opendir(argv[1])))
      return 2;
   while ((entry = readdir(directory)) && count < SHADERS_MAX)
   {
      char *dot = strrchr(entry->d_name, '.');
      if (!dot || strcmp(dot, ".metallib"))
         continue;
      *dot             = 0;
      shaders[count++] = strdup(entry->d_name);
   }
   closedir(directory);
   qsort(shaders, count, sizeof(shaders[0]), ms_by_name);

   quad     = ms_function(device, argv[1], "screen_quad_vs");
   batch[0] = ms_function(device, argv[1], "batch_vs_untextured");
   batch[1] = ms_function(device, argv[1], "batch_vs_textured");
   for (i = 0; i < count; i++)
   {
      const char *shader   = shaders[i];
      const int   one      = !strncmp(shader, "batch_one_colour_fs_", 20);
      const int   is_batch = one || !strncmp(shader, "batch_fs_", 9);
      const int   textured = !strstr(shader, "_fs_untextured");
      /* those that keep a depth too, as src/core/gpu_metal.c has them */
      const int   depth    = is_batch || !strcmp(shader, "vram_fill_fs") || !strcmp(shader, "vram_copy_fs")
         || !strcmp(shader, "vram_write_fs") || !strncmp(shader, "vram_update_depth", 17);
      const int   color    = strncmp(shader, "vram_update_depth", 17) != 0;
      const int   samples  = strstr(shader, "_centroid_") || strstr(shader, "_sample_") || strstr(shader, "depth_msaa");
      id          pool, desc, at, state, function, vertex, error = NULL;

      if (strstr(shader, "_vs"))
         continue;
      pool     = MS_SEND((id)objc_getClass("NSAutoreleasePool"), "new");
      vertex   = is_batch ? batch[textured] : quad;
      function = ms_function(device, argv[1], shader);
      if (function && vertex)
      {
         desc = MS_SEND((id)objc_getClass("MTLRenderPipelineDescriptor"), "new");
         MS_SET_ID(desc, "setVertexFunction:", vertex);
         MS_SET_ID(desc, "setFragmentFunction:", function);
         if (is_batch)
         {
            id layout = MS_SEND((id)objc_getClass("MTLVertexDescriptor"), "vertexDescriptor");
            MS_SET(MS_SEND_UINT(MS_SEND(layout, "layouts"), "objectAtIndexedSubscript:", 0), "setStride:", 44);
            ms_attribute(layout, 0, 31, 0);       /* float4 */
            ms_attribute(layout, 1, 30, 16);      /* float3 */
            if (textured)
            {
               ms_attribute(layout, 2, 29, 32);   /* float2 */
               ms_attribute(layout, 3, 36, 28);   /* uint */
               ms_attribute(layout, 4, 9, 40);    /* uchar4Normalized */
            }
            MS_SET_ID(desc, "setVertexDescriptor:", layout);
         }
         if (samples)
            MS_SET(desc, "setSampleCount:", 4);
         if (depth)
            MS_SET(desc, "setDepthAttachmentPixelFormat:", 252);  /* depth32Float */
         if (color)
         {
            at = MS_SEND_UINT(MS_SEND(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
            MS_SET(at, "setPixelFormat:", !strcmp(shader, "adaptive_blur_fs") ? 10 : 70);   /* r8, rgba8 */
            if (is_batch)
            {
               ((void (*)(id, SEL, BOOL))ms_message)(at, MS_SEL("setBlendingEnabled:"), 1);
               MS_SET(at, "setSourceRGBBlendFactor:", 1);
               MS_SET(at, "setDestinationRGBBlendFactor:", one ? 11 : 17);   /* blendColor, source1Alpha */
            }
         }
         state = ((id (*)(id, SEL, id, id*))ms_message)(device, MS_SEL("newRenderPipelineStateWithDescriptor:error:"),
               desc, &error);
         if (state)
            taken++;
         else
            ms_refused(shader, "pipeline state", error);
      }
      MS_SEND(pool, "drain");
   }

   printf("%u fragment shaders taken by %s\n", taken, (const char*)MS_SEND(MS_SEND(device, "name"), "UTF8String"));
   for (i = 0; i < ms_reason_count; i++)
      printf("REFUSED %u (%s): %s\n", ms_reasons[i].count, ms_reasons[i].first, ms_reasons[i].text);
   bad = ad_check(device, argv[1]);
   return ms_reason_count || !taken || bad;
}

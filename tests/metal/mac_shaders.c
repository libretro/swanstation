/* Whether Apple's Metal takes the shaders, each by itself:
 *
 *   cc tests/metal/mac_shaders.c -framework Metal -framework Foundation -lobjc
 *   ./a.out <directory of what tools/regen_metal_air.py --unpack writes>
 *
 * The core stops at the first one that is refused, and draws in software. This
 * asks for a library, its function and a pipeline state of every one of them,
 * and says why Metal refuses those it does: the reason, and the shaders it was
 * given for. Exits 77 when there is no Metal device. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <objc/message.h>
#include <objc/runtime.h>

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
            MS_SET(MS_SEND_UINT(MS_SEND(layout, "layouts"), "objectAtIndexedSubscript:", 0), "setStride:", 32);
            ms_attribute(layout, 0, 31, 0);       /* float4 */
            ms_attribute(layout, 1, 9, 16);       /* uchar4Normalized */
            if (textured)
            {
               ms_attribute(layout, 2, 36, 24);   /* uint */
               ms_attribute(layout, 3, 36, 20);
               ms_attribute(layout, 4, 9, 28);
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
   return ms_reason_count || !taken;
}

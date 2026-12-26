#include "loader.h"

#include <stddef.h>
#include <string.h>

struct gl_loader_caps gl_caps;

#define GL_LOADER_DEFINE(ret, name, args) ret (APIENTRY *gl_loader_##name) args;
GL_LOADER_ENTRY_POINTS(GL_LOADER_DEFINE)
#undef GL_LOADER_DEFINE

struct gl_loader_symbol
{
   const char    *name;
   rglgen_func_t *slot;
};

#define GL_LOADER_SYMBOL(ret, name, args) { "gl" #name, (rglgen_func_t*)&gl_loader_##name },
static const struct gl_loader_symbol gl_loader_symbols[] = {
   GL_LOADER_ENTRY_POINTS(GL_LOADER_SYMBOL)
   { NULL, NULL }
};
#undef GL_LOADER_SYMBOL

struct gl_loader_extension
{
   const char *name;
   size_t      len;
   size_t      offset; /* of its flag in gl_loader_caps */
};

#define GL_LOADER_EXTENSION(ext) \
   { "GL_" #ext, sizeof("GL_" #ext) - 1, offsetof(struct gl_loader_caps, ext) }
static const struct gl_loader_extension gl_loader_extensions[] = {
   GL_LOADER_EXTENSION(ARB_blend_func_extended),
   GL_LOADER_EXTENSION(ARB_buffer_storage),
   GL_LOADER_EXTENSION(ARB_clip_control),
   GL_LOADER_EXTENSION(ARB_explicit_attrib_location),
   GL_LOADER_EXTENSION(ARB_explicit_uniform_location),
   GL_LOADER_EXTENSION(ARB_get_program_binary),
   GL_LOADER_EXTENSION(ARB_sample_shading),
   GL_LOADER_EXTENSION(ARB_shader_storage_buffer_object),
   GL_LOADER_EXTENSION(ARB_shading_language_420pack),
   GL_LOADER_EXTENSION(ARB_texture_storage),
   GL_LOADER_EXTENSION(ARB_uniform_buffer_object),
   GL_LOADER_EXTENSION(EXT_blend_func_extended),
   GL_LOADER_EXTENSION(EXT_buffer_storage),
   GL_LOADER_EXTENSION(EXT_clip_control),
   GL_LOADER_EXTENSION(EXT_copy_image),
   GL_LOADER_EXTENSION(KHR_debug),
   GL_LOADER_EXTENSION(OES_copy_image)
};
#undef GL_LOADER_EXTENSION

/* Sets the flag of the extension named by the @len characters at @name */
static void gl_loader_note_extension(const char *name, size_t len)
{
   size_t i;
   for (i = 0; i < sizeof(gl_loader_extensions) / sizeof(gl_loader_extensions[0]); i++)
   {
      const struct gl_loader_extension *ext = &gl_loader_extensions[i];
      if (ext->len == len && !memcmp(ext->name, name, len))
      {
         *((bool*)((char*)&gl_caps + ext->offset)) = true;
         return;
      }
   }
}

/* The context's version from its version string: "4.6.0 ..." on desktop,
 * "OpenGL ES 3.2 ..." on OpenGL ES */
static void gl_loader_read_version(unsigned *major, unsigned *minor)
{
   const char *s = (const char*)glGetString(GL_VERSION);

   *major = 0;
   *minor = 0;
   if (!s)
      return;
   while (*s && (*s < '0' || *s > '9'))
      s++;
   while (*s >= '0' && *s <= '9')
      *major = *major * 10 + (unsigned)(*s++ - '0');
   if (*s == '.')
      s++;
   while (*s >= '0' && *s <= '9')
      *minor = *minor * 10 + (unsigned)(*s++ - '0');
}

bool gl_loader_init(rglgen_proc_address_t proc, bool gles)
{
   const struct gl_loader_symbol *sym;
   unsigned                       major, minor, version;

   memset(&gl_caps, 0, sizeof(gl_caps));

   rglgen_resolve_symbols(proc);
   for (sym = gl_loader_symbols; sym->name; sym++)
      *sym->slot = proc(sym->name);

   if (!glGetString || !glGetIntegerv || !glGetError)
      return false;

   gl_loader_read_version(&major, &minor);
   if (!major)
      return false;
   version = major * 10 + minor;

   if (gles)
   {
      gl_caps.es_version_2_0 = version >= 20;
      gl_caps.es_version_3_0 = version >= 30;
      gl_caps.es_version_3_1 = version >= 31;
      gl_caps.es_version_3_2 = version >= 32;
   }
   else
   {
      gl_caps.version_3_0 = version >= 30;
      gl_caps.version_3_1 = version >= 31;
      gl_caps.version_3_2 = version >= 32;
      gl_caps.version_3_3 = version >= 33;
      gl_caps.version_4_0 = version >= 40;
      gl_caps.version_4_3 = version >= 43;
      gl_caps.version_4_4 = version >= 44;
      gl_caps.version_4_5 = version >= 45;
   }

   if (major >= 3 && glGetStringi)
   {
      GLint count = 0;
      GLint i;
      glGetIntegerv(GL_NUM_EXTENSIONS, &count);
      for (i = 0; i < count; i++)
      {
         const char *name = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
         if (name)
            gl_loader_note_extension(name, strlen(name));
      }
   }
   else
   {
      const char *list = (const char*)glGetString(GL_EXTENSIONS);
      while (list && *list)
      {
         const char *end = strchr(list, ' ');
         size_t      len = end ? (size_t)(end - list) : strlen(list);
         gl_loader_note_extension(list, len);
         list += len;
         while (*list == ' ')
            list++;
      }
   }

   return true;
}

/* OpenGL, Vulkan and Direct3D renderer test host.
 *
 * usage: gl_run core content frames [key=value ...]
 *
 * Loads the core as a frontend that offers an OpenGL context, serves each
 * key=value as a core option, loads the content and runs frames with the
 * hardware renderer drawing into a framebuffer of the host's. The context
 * comes from EGL, surfaceless where the driver has that and on a pbuffer
 * otherwise, so no display is needed:
 *
 *   GLR_API=gl (default)   a desktop OpenGL core context of the version the
 *                          core asks for
 *   GLR_API=gles           an OpenGL ES 3 context; the core is told OpenGL ES
 *                          is preferred
 *   GLR_API=vulkan         a Vulkan device the core makes, where this is
 *                          built with GLR_WITH_VULKAN
 *   GLR_API=d3d11, d3d12   a Direct3D device, in a build for Windows, which
 *                          has nothing but these
 *
 * Every entry point the core resolves goes through the host's
 * get_proc_address, which counts the names EGL does not have. The run
 * fails if the core does not ask for the API on offer, if no frame comes
 * out of the hardware framebuffer, or if the context has an error pending
 * after any frame, for Vulkan from the validation layer. GLR_DIR is the system/save directory (default ".").
 * GLR_PICTURE=1 prints a checksum of the last picture and GLR_PICTURE=2 one
 * of all of them. GLR_DUMP=file writes the last one there as a PPM. GLR_INPUT=1 presses a button every few frames.
 * GLR_BOX=1 prints where in the picture the part that is not black is,
 * each time it is somewhere else. GLR_RAMDUMP=count prints the first count words of the console's RAM.
 * GLR_GUN=position has a light gun with a crosshair point there both ways, from
 * -32767 to 32767.
 * GLR_STATES=1 saves a state before each frame and runs the frame, loads it
 * and runs the frame again; with 2 the core is told that the state stays in
 * memory, as for runahead. The pictures are to be the same as without.
 * GLR_CHANGE=frame:key=value gives an option another value before that frame.
 * GLR_VERBOSE=1 prints the core's log and the unresolved names. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro.h"
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include "d3d_host.h"
#define dlopen(name, flags) ((void*)LoadLibraryA(name))
#define dlsym(lib, name)    ((void*)GetProcAddress((HMODULE)(lib), name))
#else
#include <dlfcn.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif
#ifdef GLR_WITH_VULKAN
#include "vk_host.h"
#endif

#define GLR_FRAMEBUFFER               0x8D40
#define GLR_COLOR_ATTACHMENT0         0x8CE0
#define GLR_DEPTH_STENCIL_ATTACHMENT  0x821A
#define GLR_RENDERBUFFER              0x8D41
#define GLR_DEPTH24_STENCIL8          0x88F0
#define GLR_TEXTURE_2D                0x0DE1
#define GLR_RGBA8                     0x8058
#define GLR_RGBA                      0x1908
#define GLR_UNSIGNED_BYTE             0x1401
#define GLR_FRAMEBUFFER_COMPLETE      0x8CD5
#define GLR_MAX_SIDE                  4096

typedef void         (*glr_gen_t)(int n, unsigned *ids);
typedef void         (*glr_bind_t)(unsigned target, unsigned id);
typedef void         (*glr_tex_image_t)(unsigned target, int level, int internal, int w, int h, int border,
                                        unsigned format, unsigned type, const void *pixels);
typedef void         (*glr_rb_storage_t)(unsigned target, unsigned internal, int w, int h);
typedef void         (*glr_fb_tex_t)(unsigned target, unsigned attachment, unsigned textarget, unsigned tex, int level);
typedef void         (*glr_fb_rb_t)(unsigned target, unsigned attachment, unsigned rbtarget, unsigned rb);
typedef unsigned     (*glr_status_t)(unsigned target);
typedef unsigned     (*glr_error_t)(void);
typedef void         (*glr_read_t)(int x, int y, int w, int h, unsigned format, unsigned type, void *pixels);

static char *opt_keys[64], *opt_vals[64];
static int nopts;
static bool options_changed;
static struct retro_hw_render_callback hw;
static int have_hw;
static int want_gles;
static int want_vulkan;
static int want_d3d;
#define API_NAME() (want_d3d ? "Direct3D" : want_vulkan ? "Vulkan" : want_gles ? "OpenGL ES" : "OpenGL")
static unsigned host_fbo;
static unsigned hw_frames;
static unsigned unresolved;
static unsigned picture_w, picture_h;
static uint32_t picture_hash;

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
   va_list ap;
   if (level < RETRO_LOG_WARN && !getenv("GLR_VERBOSE"))
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

static uintptr_t get_current_framebuffer(void) { return host_fbo; }

static retro_proc_address_t get_proc_address(const char *sym)
{
#ifdef _WIN32
   retro_proc_address_t p = NULL;
#else
   retro_proc_address_t p = (retro_proc_address_t)eglGetProcAddress(sym);
#endif
   if (!p)
   {
      unresolved++;
      if (getenv("GLR_VERBOSE"))
         fprintf(stderr, "gl_run: no %s\n", sym);
   }
   return p;
}

static bool states_in_memory;

static bool environ_cb(unsigned cmd, void *data)
{
   const char *dir = getenv("GLR_DIR") ? getenv("GLR_DIR") : ".";
   int i;
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
         *(int*)data = states_in_memory ? RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
            : RETRO_SAVESTATE_CONTEXT_NORMAL;
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
         *(const char**)data = dir;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      case RETRO_ENVIRONMENT_SET_VARIABLES:
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool*)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data = options_changed;
         options_changed = false;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable*)data;
         for (i = 0; i < nopts; i++)
            if (!strcmp(opt_keys[i], var->key))
            {
               var->value = opt_vals[i];
               return true;
            }
         var->value = NULL;
         return false;
      }
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned*)data = want_d3d == 12 ? RETRO_HW_CONTEXT_D3D12 : want_d3d ? RETRO_HW_CONTEXT_D3D11
            : want_vulkan ? RETRO_HW_CONTEXT_VULKAN : want_gles ? RETRO_HW_CONTEXT_OPENGLES3 : RETRO_HW_CONTEXT_OPENGL_CORE;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback*)data;
         int gles = cb->context_type == RETRO_HW_CONTEXT_OPENGLES3
               || cb->context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION;
         int gl   = cb->context_type == RETRO_HW_CONTEXT_OPENGL_CORE
               || cb->context_type == RETRO_HW_CONTEXT_OPENGL;
         if (want_d3d ? cb->context_type != (want_d3d == 12 ? RETRO_HW_CONTEXT_D3D12 : RETRO_HW_CONTEXT_D3D11)
               : want_vulkan ? cb->context_type != RETRO_HW_CONTEXT_VULKAN : want_gles ? !gles : !gl)
            return false;
         cb->get_current_framebuffer = get_current_framebuffer;
         cb->get_proc_address        = get_proc_address;
         hw      = *cb;
         have_hw = 1;
         return true;
      }
#ifdef _WIN32
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         *(const void**)data = want_d3d == 12 ? (const void*)&d3h_interface12 : (const void*)&d3h_interface11;
         return true;
#endif
#ifdef GLR_WITH_VULKAN
      case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
         ((struct retro_hw_render_context_negotiation_interface*)data)->interface_version = 2;
         return want_vulkan != 0;
      case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
         vkh_negotiation = (const struct retro_hw_render_context_negotiation_interface_vulkan*)data;
         return want_vulkan != 0;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         *(const void**)data = &vkh_interface;
         return want_vulkan != 0;
#endif
      default:
         return false;
   }
}

static void video_cb(const void *d, unsigned w, unsigned h, size_t p)
{
   (void)p;
   picture_w = 0;
   if (d == RETRO_HW_FRAME_BUFFER_VALID)
   {
      hw_frames++;
      picture_w = w;
      picture_h = h;
#ifdef _WIN32
      d3h_take_frame();
#endif
   }
}
static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t f) { (void)d; return f; }
static void input_poll_cb(void) { }
static int16_t input_state_cb(unsigned p, unsigned d, unsigned i, unsigned id)
{
   /* A button that is held and let go */
   static unsigned presses;
   (void)i;
   if (getenv("GLR_GUN") && p == 0 && (id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X || id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y)
         && (d & RETRO_DEVICE_MASK) == RETRO_DEVICE_LIGHTGUN)
      return (int16_t)atoi(getenv("GLR_GUN"));
   if (!getenv("GLR_INPUT") || !atoi(getenv("GLR_INPUT")) || p != 0 || d != RETRO_DEVICE_JOYPAD || id != RETRO_DEVICE_ID_JOYPAD_B)
      return 0;
   return (int16_t)((++presses / 5u) & 1u);
}

static void print_box(const unsigned char *pixels)
{
   static unsigned last[4] = { ~0u, ~0u, ~0u, ~0u };
   unsigned        box[4]  = { ~0u, ~0u, 0, 0 };
   unsigned        x, y;
   /* The first line is the lowest. */
   for (y = 0; y < picture_h; y++)
      for (x = 0; x < picture_w; x++, pixels += 4)
      {
         const unsigned line = picture_h - 1 - y;
         if (!pixels[0] && !pixels[1] && !pixels[2])
            continue;
         box[0] = x < box[0] ? x : box[0];
         box[1] = line < box[1] ? line : box[1];
         box[2] = x + 1 > box[2] ? x + 1 : box[2];
         box[3] = line + 1 > box[3] ? line + 1 : box[3];
      }
   if (box[2] && memcmp(last, box, sizeof(box)))
      printf("box: %u,%u to %u,%u of %ux%u\n", box[0], box[1], box[2], box[3], (unsigned)picture_w,
            (unsigned)picture_h);
   memcpy(last, box, sizeof(box));
}

static void read_picture(unsigned char *pixels)
{
#ifdef _WIN32
   if (want_d3d == 12)
      d3h_read_picture12(picture_w, picture_h, pixels);
   else
      d3h_read_picture11(picture_w, picture_h, pixels);
#else
   glr_bind_t bind_fb = (glr_bind_t)eglGetProcAddress("glBindFramebuffer");
   glr_read_t read_px = (glr_read_t)eglGetProcAddress("glReadPixels");

#ifdef GLR_WITH_VULKAN
   if (want_vulkan)
   {
      vkh_read_picture(picture_w, picture_h, pixels);
      return;
   }
#endif
   bind_fb(GLR_FRAMEBUFFER, host_fbo);
   read_px(0, 0, (int)picture_w, (int)picture_h, GLR_RGBA, GLR_UNSIGNED_BYTE, pixels);
   bind_fb(GLR_FRAMEBUFFER, 0);
#endif
}

static void dump_picture(const char *path, const unsigned char *pixels)
{
   FILE    *f = fopen(path, "wb");
   unsigned x, y;
   if (!f)
      return;
   fprintf(f, "P6\n%u %u\n255\n", picture_w, picture_h);
   for (y = 0; y < picture_h; y++)
      for (x = 0; x < picture_w; x++)
         fwrite(pixels + ((size_t)(picture_h - 1 - y) * picture_w + x) * 4, 1, 3, f);
   fclose(f);
}

/* Adds the picture of the frame that just ran to the checksum, or starts it again with it */
static void add_picture(int restart)
{
   const size_t    size    = (size_t)picture_w * picture_h * 4;
   unsigned char  *pixels  = size ? (unsigned char*)malloc(size) : NULL;
   size_t          i;

   if (!pixels)
      return;
   read_picture(pixels);
   if (getenv("GLR_BOX"))
      print_box(pixels);
   if (getenv("GLR_DUMP"))
      dump_picture(getenv("GLR_DUMP"), pixels);
   if (restart)
      picture_hash = 0;
   picture_hash = (picture_hash * 16777619u + picture_w) * 16777619u + picture_h;
   for (i = 0; i < size; i++)
      if ((i & 3) != 3)
         picture_hash = picture_hash * 16777619u + pixels[i];
   free(pixels);
}

static void *load_file(const char *path, size_t *size)
{
   FILE *f = fopen(path, "rb");
   long  len;
   void *buf;
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   len = ftell(f);
   fseek(f, 0, SEEK_SET);
   if (len <= 0 || !(buf = malloc((size_t)len)) || fread(buf, 1, (size_t)len, f) != (size_t)len)
   {
      fclose(f);
      return NULL;
   }
   fclose(f);
   *size = (size_t)len;
   return buf;
}

#ifndef _WIN32
/* A context of the kind and version the core asked for, current with no
 * window behind it */
static int make_context(void)
{
   static const EGLint pbuffer[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
   EGLint     config_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, 0, EGL_NONE };
   EGLint     ctx_attr[8];
   EGLDisplay dpy = EGL_NO_DISPLAY;
   EGLConfig  config;
   EGLContext ctx;
   EGLSurface surf = EGL_NO_SURFACE;
   EGLint     n = 0, major, minor;
   const char *client = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
   int        a = 0;

   if (client && strstr(client, "EGL_MESA_platform_surfaceless"))
   {
      typedef EGLDisplay (*get_platform_display_t)(EGLenum, void*, const EGLint*);
      get_platform_display_t get_platform_display =
         (get_platform_display_t)eglGetProcAddress("eglGetPlatformDisplayEXT");
      if (get_platform_display)
         dpy = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
   }
   if (dpy == EGL_NO_DISPLAY)
      dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor))
      return 0;

   config_attr[3] = want_gles ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_BIT;
   if (!eglBindAPI(want_gles ? EGL_OPENGL_ES_API : EGL_OPENGL_API)
         || !eglChooseConfig(dpy, config_attr, &config, 1, &n) || n < 1)
      return 0;

   ctx_attr[a++] = EGL_CONTEXT_MAJOR_VERSION;
   ctx_attr[a++] = want_gles ? 3 : (EGLint)(hw.version_major ? hw.version_major : 3);
   ctx_attr[a++] = EGL_CONTEXT_MINOR_VERSION;
   ctx_attr[a++] = want_gles ? 0 : (EGLint)(hw.version_major ? hw.version_minor : 3);
   if (!want_gles)
   {
      ctx_attr[a++] = EGL_CONTEXT_OPENGL_PROFILE_MASK;
      ctx_attr[a++] = EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT;
   }
   ctx_attr[a] = EGL_NONE;
   if ((ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, ctx_attr)) == EGL_NO_CONTEXT)
      return 0;

   if (eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
      return 1;
   surf = eglCreatePbufferSurface(dpy, config, pbuffer);
   return surf != EGL_NO_SURFACE && eglMakeCurrent(dpy, surf, surf, ctx);
}

/* The framebuffer the core is told to draw its frames into */
static int make_framebuffer(void)
{
   glr_gen_t        gen_fb   = (glr_gen_t)eglGetProcAddress("glGenFramebuffers");
   glr_gen_t        gen_tex  = (glr_gen_t)eglGetProcAddress("glGenTextures");
   glr_gen_t        gen_rb   = (glr_gen_t)eglGetProcAddress("glGenRenderbuffers");
   glr_bind_t       bind_fb  = (glr_bind_t)eglGetProcAddress("glBindFramebuffer");
   glr_bind_t       bind_tex = (glr_bind_t)eglGetProcAddress("glBindTexture");
   glr_bind_t       bind_rb  = (glr_bind_t)eglGetProcAddress("glBindRenderbuffer");
   glr_tex_image_t  tex_img  = (glr_tex_image_t)eglGetProcAddress("glTexImage2D");
   glr_rb_storage_t storage  = (glr_rb_storage_t)eglGetProcAddress("glRenderbufferStorage");
   glr_fb_tex_t     fb_tex   = (glr_fb_tex_t)eglGetProcAddress("glFramebufferTexture2D");
   glr_fb_rb_t      fb_rb    = (glr_fb_rb_t)eglGetProcAddress("glFramebufferRenderbuffer");
   glr_status_t     status   = (glr_status_t)eglGetProcAddress("glCheckFramebufferStatus");
   unsigned         tex = 0, rb = 0;

   if (!gen_fb || !gen_tex || !gen_rb || !bind_fb || !bind_tex || !bind_rb || !tex_img || !storage || !fb_tex
         || !fb_rb || !status)
      return 0;
   gen_tex(1, &tex);
   bind_tex(GLR_TEXTURE_2D, tex);
   tex_img(GLR_TEXTURE_2D, 0, GLR_RGBA8, GLR_MAX_SIDE, GLR_MAX_SIDE, 0, GLR_RGBA, GLR_UNSIGNED_BYTE, NULL);
   bind_tex(GLR_TEXTURE_2D, 0);
   gen_rb(1, &rb);
   bind_rb(GLR_RENDERBUFFER, rb);
   storage(GLR_RENDERBUFFER, GLR_DEPTH24_STENCIL8, GLR_MAX_SIDE, GLR_MAX_SIDE);
   bind_rb(GLR_RENDERBUFFER, 0);
   gen_fb(1, &host_fbo);
   bind_fb(GLR_FRAMEBUFFER, host_fbo);
   fb_tex(GLR_FRAMEBUFFER, GLR_COLOR_ATTACHMENT0, GLR_TEXTURE_2D, tex, 0);
   fb_rb(GLR_FRAMEBUFFER, GLR_DEPTH_STENCIL_ATTACHMENT, GLR_RENDERBUFFER, rb);
   if (status(GLR_FRAMEBUFFER) != GLR_FRAMEBUFFER_COMPLETE)
      return 0;
   bind_fb(GLR_FRAMEBUFFER, 0);
   return 1;
}
#endif

/* What the core draws with, and what is left of it when the window goes away */
static int make_host(void)
{
#ifdef GLR_WITH_VULKAN
   if (want_vulkan)
      return vkh_make_context();
#endif
#ifdef _WIN32
   return d3h_make_context(want_d3d);
#else
   return make_context() && make_framebuffer();
#endif
}

static void destroy_context(void)
{
   if (hw.context_destroy)
      hw.context_destroy();
#ifdef GLR_WITH_VULKAN
   if (want_vulkan)
      vkh_destroy_context();
#endif
#ifdef _WIN32
   d3h_destroy_context();
#endif
}

static unsigned take_error(void)
{
#ifdef GLR_WITH_VULKAN
   if (want_vulkan)
      return vkh_take_error();
#endif
#ifdef _WIN32
   return d3h_take_error();
#else
   return ((glr_error_t)eglGetProcAddress("glGetError"))();
#endif
}

#define CORE_FN(type, name) type name = (type)dlsym(core, #name)
typedef void (*set_env_t)(retro_environment_t);
typedef void (*set_video_t)(retro_video_refresh_t);
typedef void (*set_audio_t)(retro_audio_sample_t);
typedef void (*set_audio_batch_t)(retro_audio_sample_batch_t);
typedef void (*set_poll_t)(retro_input_poll_t);
typedef void (*set_state_t)(retro_input_state_t);
typedef void (*void_fn_t)(void);
typedef void *(*memory_data_t)(unsigned id);
typedef bool (*load_game_t)(const struct retro_game_info*);
typedef size_t (*state_size_t)(void);
typedef void (*set_device_t)(unsigned port, unsigned device);
typedef bool (*save_state_t)(void *data, size_t size);
typedef bool (*load_state_t)(const void *data, size_t size);

static void change_option(int frame)
{
   static char change[256];
   const char *value = getenv("GLR_CHANGE");
   char       *key, *eq;
   int         i;
   if (!value || atoi(value) != frame || !strchr(value, ':'))
      return;
   strncpy(change, strchr(value, ':') + 1, sizeof(change) - 1);
   key = change;
   if (!(eq = strchr(change, '=')))
      return;
   *eq = '\0';
   for (i = 0; i < nopts && strcmp(opt_keys[i], key); i++)
      ;
   if (i == 64)
      return;
   opt_keys[i] = key;
   opt_vals[i] = eq + 1;
   if (i == nopts)
      nopts++;
   options_changed = true;
}

int main(int argc, char **argv)
{
   void                  *core;
   struct retro_game_info game;
   size_t                 size = 0, state_size = 0;
   void                  *state = NULL;
   int                    frames, i;
   unsigned               err = 0;

   if (argc < 4)
   {
      fprintf(stderr, "usage: gl_run core content frames [key=value ...]\n");
      return 2;
   }
   want_gles   = getenv("GLR_API") && !strcmp(getenv("GLR_API"), "gles");
   want_vulkan = getenv("GLR_API") && !strcmp(getenv("GLR_API"), "vulkan");
#ifdef _WIN32
   /* What is printed is compared with what a program for the host's own system prints. */
   _setmode(_fileno(stdout), _O_BINARY);
   want_d3d    = getenv("GLR_API") && !strcmp(getenv("GLR_API"), "d3d12") ? 12 : 11;
#endif
#ifndef GLR_WITH_VULKAN
   if (want_vulkan)
   {
      fprintf(stderr, "gl_run: built without GLR_WITH_VULKAN\n");
      return 2;
   }
#endif
   frames      = atoi(argv[3]);
   for (i = 4; i < argc && nopts < 64; i++)
   {
      char *eq = strchr(argv[i], '=');
      if (!eq)
         continue;
      *eq = '\0';
      opt_keys[nopts]   = argv[i];
      opt_vals[nopts++] = eq + 1;
   }

   if (!(core = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
   {
      fprintf(stderr, "gl_run: cannot load %s\n", argv[1]);
      return 2;
   }
   {
      CORE_FN(set_env_t, retro_set_environment);
      CORE_FN(set_video_t, retro_set_video_refresh);
      CORE_FN(set_audio_t, retro_set_audio_sample);
      CORE_FN(set_audio_batch_t, retro_set_audio_sample_batch);
      CORE_FN(set_poll_t, retro_set_input_poll);
      CORE_FN(set_state_t, retro_set_input_state);
      CORE_FN(void_fn_t, retro_init);
      CORE_FN(void_fn_t, retro_run);
      CORE_FN(void_fn_t, retro_unload_game);
      CORE_FN(void_fn_t, retro_deinit);
      CORE_FN(load_game_t, retro_load_game);
      CORE_FN(state_size_t, retro_serialize_size);
      CORE_FN(save_state_t, retro_serialize);
      CORE_FN(load_state_t, retro_unserialize);

      retro_set_environment(environ_cb);
      retro_init();
      retro_set_video_refresh(video_cb);
      retro_set_audio_sample(audio_cb);
      retro_set_audio_sample_batch(audio_batch_cb);
      retro_set_input_poll(input_poll_cb);
      retro_set_input_state(input_state_cb);
      memset(&game, 0, sizeof(game));
      game.path = argv[2];
      game.data = load_file(argv[2], &size);
      game.size = size;
      if (!retro_load_game(&game))
      {
         fprintf(stderr, "gl_run: retro_load_game failed\n");
         return 2;
      }
      if (!have_hw)
      {
         fprintf(stderr, "gl_run: the core did not ask for %s\n", API_NAME());
         return 1;
      }
      if (!make_host())
      {
         fprintf(stderr, "gl_run: no %s context\n", API_NAME());
         return 2;
      }

      if (getenv("GLR_GUN"))
      {
         CORE_FN(set_device_t, retro_set_controller_port_device);
         retro_set_controller_port_device(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0));
      }
      hw.context_reset();
      if (getenv("GLR_STATES"))
      {
         states_in_memory = atoi(getenv("GLR_STATES")) > 1;
         state_size       = retro_serialize_size();
         state            = malloc(state_size);
      }
      for (i = 0; i < frames; i++)
      {
         change_option(i);
         /* The window is remade: the core draws in software and then in the new context. */
         if (i == frames / 3 && hw.context_destroy)
         {
            destroy_context();
            retro_run();
#ifdef GLR_WITH_VULKAN
            if (want_vulkan && !vkh_make_context())
            {
               fprintf(stderr, "gl_run: no second Vulkan device\n");
               return 1;
            }
#endif
            hw.context_reset();
         }
         if (state && i >= 10)
         {
            /* This frame is run twice, as with a frontend's runahead. */
            if (!retro_serialize(state, state_size))
               fprintf(stderr, "gl_run: failed to save frame %d\n", i);
            retro_run();
            if (!retro_unserialize(state, state_size))
               fprintf(stderr, "gl_run: failed to load frame %d\n", i);
         }
         retro_run();
         if (getenv("GLR_BOX"))
            add_picture(0);
         else if (getenv("GLR_PICTURE") && (i == frames - 1 || atoi(getenv("GLR_PICTURE")) > 1))
            add_picture(atoi(getenv("GLR_PICTURE")) == 1);
         if ((err = take_error()) != 0)
         {
            fprintf(stderr, "gl_run: %s error 0x%04X after frame %d\n", API_NAME(), err, i);
            return 1;
         }
      }
      if (getenv("GLR_RAMDUMP"))
      {
         CORE_FN(memory_data_t, retro_get_memory_data);
         const unsigned char *ram = (const unsigned char*)retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
         for (i = 0; ram && i < atoi(getenv("GLR_RAMDUMP")); i++, ram += 4)
            printf("%08x %08x\n", (unsigned)i * 4, ram[0] | ((unsigned)ram[1] << 8) | ((unsigned)ram[2] << 16) | ((unsigned)ram[3] << 24));
      }
      /* Some frontends destroy the context once the game is unloaded. */
      if (!getenv("GLR_DESTROY_LAST"))
         destroy_context();
      retro_unload_game();
      if (getenv("GLR_DESTROY_LAST"))
         destroy_context();
      retro_deinit();
      free(state);
      free((void*)game.data);
   }

   if ((err = want_vulkan ? take_error() : 0) != 0)
      return 1;
   if (!hw_frames)
   {
      fprintf(stderr, "gl_run: no frame came from the hardware framebuffer\n");
      return 1;
   }
   printf("gl_run: %s %u.%u, %u of %d frames from the hardware renderer, %u names unresolved\n",
         API_NAME(), hw.version_major, hw.version_minor, hw_frames, frames, unresolved);
   if (getenv("GLR_PICTURE"))
      printf("picture: sum %08x\n", (unsigned)picture_hash);
   return 0;
}

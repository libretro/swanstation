/* Pictures of the hardware renderers.
 *
 * usage: hw_run core content frames [key=value ...]
 *
 * Loads the core as a frontend that offers the API HWR_API names, serves
 * each key=value as a core option, and runs frames. The pictures of the
 * frames HWR_DUMP names (n,m,...; the last one unless given) are written to
 * HWR_OUT-<frame>.ppm.
 *
 *   HWR_API=software   no hardware context
 *   HWR_API=metal      Metal: on a Mac the real one; elsewhere the stand-in
 *                      of tests/metal, which this is then built with
 *                      (HWR_MTLSIM). Exits 77 with no Metal device.
 *   HWR_API=vulkan     Vulkan, on the device the core makes (HWR_VULKAN)
 *
 *   HWR_OPTIONS=f:key=value;...  sets options before frame f runs
 *   HWR_REMAKE=f       destroys the context after frame f and makes it anew
 *   HWR_STATE=f        saves a state after frame f, runs three frames and
 *                      loads it
 *   HWR_GUN=1          a light gun in the middle of the picture
 *   HWR_HOLD=1         holds every picture to what it was, not only those written
 *   HWR_UNLOAD_FIRST=1 unloads the content before the context goes, not after
 *   HWR_RAMDUMP=n      prints the first n words of the console's RAM at the end
 *   HWR_VERBOSE=1      prints the core's log
 * HWR_DIR is the system and save directory (default "."). With the stand-in,
 *   HWR_LAG=n          the GPU gets to a command buffer n of them later (2)
 *   HWR_REFUSE=n       Metal refuses the n-th library or pipeline state
 *   HWR_ONE_COLOUR=1   Metal refuses each pipeline state that blends by a second colour
 *   HWR_OLD=1          Metal is one before AIR 2.0
 *   HWR_NO_MEMORY=n    there is no memory for the n-th buffer or texture
 *
 * With Metal the run also fails if a picture changes after it was handed
 * over, while the frontend may still show it; if anything is left of the
 * core's when the context is gone; and if a rule of Metal's is broken. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include "libretro.h"

#ifdef HWR_METAL
#include <objc/message.h>
#include <objc/runtime.h>
#include "libretro_metal.h"
#ifdef HWR_MTLSIM
#include "mtlsim.h"
#else
extern id MTLCreateSystemDefaultDevice(void);
#endif
#endif
#ifdef HWR_VULKAN
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "libretro_vulkan.h"
#endif

enum { API_SOFTWARE, API_METAL, API_VULKAN };

static int api;
static char *opt_keys[64], *opt_vals[64];
static int nopts, options_changed;
static struct retro_hw_render_callback hw;
static int have_hw, context_up;
static enum retro_pixel_format pixel_format = RETRO_PIXEL_FORMAT_0RGB1555;
static unsigned frame_no, hw_frames, software_frames, dupes, errors;

/* the picture shown, as RGB */
static unsigned char *picture;
static unsigned picture_w, picture_h;
static int wanted;      /* this frame's picture is */

static void complain(const char *fmt, ...)
{
   va_list ap;
   if (errors++ > 16)
      return;
   fprintf(stderr, "hw_run: frame %u: ", frame_no);
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fputc('\n', stderr);
}

static void take_picture(unsigned w, unsigned h)
{
   free(picture);
   picture   = (unsigned char*)malloc((size_t)w * h * 3 + 1);
   picture_w = w;
   picture_h = h;
}

static void take_rgba(const unsigned char *px, unsigned w, unsigned h, size_t pitch)
{
   unsigned x, y;
   take_picture(w, h);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
         memcpy(picture + ((size_t)y * w + x) * 3, px + y * pitch + (size_t)x * 4, 3);
}

static uint32_t hash_of(const unsigned char *px, size_t n)
{
   uint32_t hash = 2166136261u;
   size_t i;
   for (i = 0; i < n; i++)
      hash = (hash ^ px[i]) * 16777619u;
   return hash;
}

/* ---- Metal ------------------------------------------------------------- */

#ifdef HWR_METAL
typedef unsigned long nsuint;
typedef struct { nsuint width, height, depth; } hwr_size_t;
typedef struct { nsuint x, y, z; } hwr_origin_t;

static void (*msg)(void) = (void (*)(void))objc_msgSend;
#define SEL_(name) sel_registerName(name)
static id send(id o, const char *name) { return ((id (*)(id, SEL))msg)(o, SEL_(name)); }
static void release(id *o) { if (*o) send(*o, "release"); *o = NULL; }

#define NUM_INDICES 3
static id dev, queue, texture, readback;
static nsuint readback_size;
static struct retro_hw_render_interface_metal mtl_iface;
static unsigned index_now, pictures_held, own_waits;
static int fresh;
/* the pictures handed over, by the index they came under: read again when it
 * comes round, as a frontend that draws on another thread may */
static struct { id tex; uint32_t hash; unsigned w, h; } held[NUM_INDICES];

static void set_texture(void *h, void *tex)
{
   id pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
   (void)h;
   if (tex)
      send((id)tex, "retain");
   release(&texture);
   texture = (id)tex;
   fresh   = tex != NULL;
   send(pool, "drain");
}
static unsigned get_sync_index(void *h) { (void)h; return index_now; }
static unsigned get_sync_index_mask(void *h) { (void)h; return (1u << NUM_INDICES) - 1; }
static void wait_sync_index(void *h) { (void)h; }

static int metal_start(void)
{
   if (!(dev = MTLCreateSystemDefaultDevice()))
      return 0;
   queue = send(dev, "newCommandQueue");
   mtl_iface.interface_type      = RETRO_HW_RENDER_INTERFACE_METAL;
   mtl_iface.interface_version   = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
   mtl_iface.handle              = &mtl_iface;
   mtl_iface.device              = dev;
   mtl_iface.command_queue       = queue;
   mtl_iface.set_texture         = set_texture;
   mtl_iface.get_sync_index      = get_sync_index;
   mtl_iface.get_sync_index_mask = get_sync_index_mask;
   mtl_iface.wait_sync_index     = wait_sync_index;
   return 1;
}

/* What a texture holds, as the frontend's work on the queue finds it */
static uint32_t metal_read(id tex, unsigned w, unsigned h, int keep)
{
   id pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
   nsuint tw = ((nsuint (*)(id, SEL))msg)(tex, SEL_("width"));
   nsuint th = ((nsuint (*)(id, SEL))msg)(tex, SEL_("height"));
   uint32_t hash = 0;
   const nsuint row = ((nsuint)w * 4 + 255) & ~(nsuint)255;

   if (w > tw || h > th || ((nsuint (*)(id, SEL))msg)(tex, SEL_("pixelFormat")) != 70)
      complain("the texture is smaller than the frame, or not RGBA8");
   else
   {
      hwr_origin_t zero;
      hwr_size_t size;
      id cmd, blit;
      const unsigned char *px;
      unsigned y;
      if (readback_size < row * h)
      {
         release(&readback);
#ifdef HWR_MTLSIM
         const unsigned left = mtlsim_no_memory;    /* which is about the core's */
         mtlsim_no_memory = 0;
#endif
         readback_size = row * h;
         readback = ((id (*)(id, SEL, nsuint, nsuint))msg)(dev, SEL_("newBufferWithLength:options:"), readback_size, 0);
#ifdef HWR_MTLSIM
         mtlsim_no_memory = left;
#endif
      }
      memset(&zero, 0, sizeof(zero));
      size.width = w; size.height = h; size.depth = 1;
      cmd  = send(queue, "commandBuffer");
      blit = send(cmd, "blitCommandEncoder");
      ((void (*)(id, SEL, id, nsuint, nsuint, hwr_origin_t, hwr_size_t, id, nsuint, nsuint, nsuint))msg)(blit,
            SEL_("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
               "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
            tex, 0, 0, zero, size, readback, 0, row, row * h);
      send(blit, "endEncoding");
      send(cmd, "commit");
      send(cmd, "waitUntilCompleted");
      own_waits++;
      px = (const unsigned char*)send(readback, "contents");
      hash = 1;
      for (y = 0; y < h; y++)
         hash = hash * 31 + hash_of(px + y * row, (size_t)w * 4);
      if (keep)
         take_rgba(px, w, h, row);
   }
   send(pool, "drain");
   return hash;
}

static void metal_show(unsigned w, unsigned h)
{
   if (!texture)
   {
      complain("a frame with no texture");
      return;
   }
   if (!fresh)
      complain("a frame whose texture was not set");
   fresh = 0;
   if (wanted || getenv("HWR_HOLD"))
   {
      send(texture, "retain");
      release(&held[index_now].tex);
      held[index_now].tex  = texture;
      held[index_now].hash = metal_read(texture, w, h, wanted);
      held[index_now].w    = w;
      held[index_now].h    = h;
   }
   index_now = (index_now + 1) % NUM_INDICES;
   if (held[index_now].tex)
   {
      if (metal_read(held[index_now].tex, held[index_now].w, held[index_now].h, 0) != held[index_now].hash)
         complain("a picture is not what it was when it was handed over");
      release(&held[index_now].tex);
      pictures_held++;
   }
}

static void metal_gone(void)
{
   unsigned i;
   if (texture)
      complain("the texture is still set after the context went");
   release(&texture);
   for (i = 0; i < NUM_INDICES; i++)
      release(&held[i].tex);
   release(&readback);
   readback_size = 0;
#ifdef HWR_MTLSIM
   mtlsim_advance(queue, 0);
   if (mtlsim_alive() != 2)       /* the device and the queue are ours */
      complain("%u of Metal's objects were never let go of", mtlsim_alive() - 2);
#endif
}
#endif

/* ---- Vulkan ------------------------------------------------------------ */

#ifdef HWR_VULKAN
static const struct retro_hw_render_context_negotiation_interface_vulkan *neg;
static struct retro_hw_render_interface_vulkan vk_iface;
static struct retro_vulkan_context vk;
static VkInstance instance;
static const struct retro_vulkan_image *vk_image;
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
#define VKFN(name) ((PFN_##name)gdpa(vk.device, #name))

static VkDevice create_device_wrapper(VkPhysicalDevice gpu, void *opaque, const VkDeviceCreateInfo *info)
{
   VkDevice device = VK_NULL_HANDLE;
   (void)opaque;
   ((PFN_vkCreateDevice)gipa(instance, "vkCreateDevice"))(gpu, info, NULL, &device);
   return device;
}

static void vk_set_image(void *h, const struct retro_vulkan_image *image, uint32_t n, const VkSemaphore *s, uint32_t q)
{ (void)h; (void)n; (void)s; (void)q; vk_image = image; }
static uint32_t vk_index(void *h) { (void)h; return 0; }
static uint32_t vk_mask(void *h) { (void)h; return 1; }
static void vk_buffers(void *h, uint32_t n, const VkCommandBuffer *c) { (void)h; (void)n; (void)c; }
static void vk_nothing(void *h) { (void)h; }
static void vk_semaphore(void *h, VkSemaphore s) { (void)h; (void)s; }

static int vulkan_start(void)
{
   void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
   static const char *const exts[] = { "VK_KHR_surface" };
   VkInstanceCreateInfo ici;
   VkApplicationInfo app;
   VkPhysicalDevice gpu;
   uint32_t n = 1;
   if (!lib)
      return 0;
   gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
   memset(&app, 0, sizeof(app));
   app.sType      = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   app.apiVersion = VK_API_VERSION_1_1;
   memset(&ici, 0, sizeof(ici));
   ici.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   ici.pApplicationInfo        = &app;
   ici.enabledExtensionCount   = 1;
   ici.ppEnabledExtensionNames = exts;
   if (((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &instance) != VK_SUCCESS
         || ((PFN_vkEnumeratePhysicalDevices)gipa(instance, "vkEnumeratePhysicalDevices"))(instance, &n, &gpu) < 0
         || !n || !neg || !neg->create_device2
         || !neg->create_device2(&vk, instance, gpu, VK_NULL_HANDLE, gipa, create_device_wrapper, NULL))
      return 0;
   gdpa = (PFN_vkGetDeviceProcAddr)gipa(instance, "vkGetDeviceProcAddr");
   vk_iface.interface_type          = RETRO_HW_RENDER_INTERFACE_VULKAN;
   vk_iface.interface_version       = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
   vk_iface.handle                  = &vk_iface;
   vk_iface.instance                = instance;
   vk_iface.gpu                     = vk.gpu;
   vk_iface.device                  = vk.device;
   vk_iface.get_device_proc_addr    = gdpa;
   vk_iface.get_instance_proc_addr  = gipa;
   vk_iface.queue                   = vk.queue;
   vk_iface.queue_index             = vk.queue_family_index;
   vk_iface.set_image               = vk_set_image;
   vk_iface.get_sync_index          = vk_index;
   vk_iface.get_sync_index_mask     = vk_mask;
   vk_iface.set_command_buffers     = vk_buffers;
   vk_iface.wait_sync_index         = vk_nothing;
   vk_iface.lock_queue              = vk_nothing;
   vk_iface.unlock_queue            = vk_nothing;
   vk_iface.set_signal_semaphore    = vk_semaphore;
   return 1;
}

static void vulkan_show(unsigned w, unsigned h)
{
   VkBuffer buffer;
   VkDeviceMemory memory;
   VkCommandPool pool;
   VkCommandBuffer cmd;
   VkMemoryRequirements req;
   VkPhysicalDeviceMemoryProperties props;
   VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
   VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
   VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
   VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
   VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
   VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
   VkBufferImageCopy copy;
   VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
   void *px;
   uint32_t i;

   if (!wanted || !vk_image)
      return;
   bci.size  = (VkDeviceSize)w * h * 4;
   bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   VKFN(vkCreateBuffer)(vk.device, &bci, NULL, &buffer);
   VKFN(vkGetBufferMemoryRequirements)(vk.device, buffer, &req);
   ((PFN_vkGetPhysicalDeviceMemoryProperties)gipa(instance, "vkGetPhysicalDeviceMemoryProperties"))(vk.gpu, &props);
   for (i = 0; i < props.memoryTypeCount; i++)
      if ((req.memoryTypeBits >> i & 1) && (props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         break;
   mai.allocationSize  = req.size;
   mai.memoryTypeIndex = i;
   VKFN(vkAllocateMemory)(vk.device, &mai, NULL, &memory);
   VKFN(vkBindBufferMemory)(vk.device, buffer, memory, 0);
   pci.queueFamilyIndex = vk.queue_family_index;
   VKFN(vkCreateCommandPool)(vk.device, &pci, NULL, &pool);
   cai.commandPool        = pool;
   cai.commandBufferCount = 1;
   VKFN(vkAllocateCommandBuffers)(vk.device, &cai, &cmd);
   VKFN(vkBeginCommandBuffer)(cmd, &cbi);
   b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
   b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   b.oldLayout = vk_image->image_layout;
   b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   b.image     = vk_image->create_info.image;
   b.subresourceRange = vk_image->create_info.subresourceRange;
   VKFN(vkCmdPipelineBarrier)(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
         NULL, 1, &b);
   memset(&copy, 0, sizeof(copy));
   copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   copy.imageSubresource.layerCount = 1;
   copy.imageExtent.width = w; copy.imageExtent.height = h; copy.imageExtent.depth = 1;
   VKFN(vkCmdCopyImageToBuffer)(cmd, b.image, b.newLayout, buffer, 1, &copy);
   b.oldLayout = b.newLayout;
   b.newLayout = vk_image->image_layout;
   VKFN(vkCmdPipelineBarrier)(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
         NULL, 1, &b);
   VKFN(vkEndCommandBuffer)(cmd);
   si.commandBufferCount = 1;
   si.pCommandBuffers    = &cmd;
   VKFN(vkQueueSubmit)(vk.queue, 1, &si, VK_NULL_HANDLE);
   VKFN(vkQueueWaitIdle)(vk.queue);
   VKFN(vkMapMemory)(vk.device, memory, 0, VK_WHOLE_SIZE, 0, &px);
   take_rgba((const unsigned char*)px, w, h, (size_t)w * 4);
   VKFN(vkDestroyCommandPool)(vk.device, pool, NULL);
   VKFN(vkDestroyBuffer)(vk.device, buffer, NULL);
   VKFN(vkFreeMemory)(vk.device, memory, NULL);
}
#endif

/* ---- the frontend ------------------------------------------------------ */

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
   va_list ap;
   if (level < RETRO_LOG_WARN && !getenv("HWR_VERBOSE"))
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

static bool environ_cb(unsigned cmd, void *data)
{
   const char *dir = getenv("HWR_DIR") ? getenv("HWR_DIR") : ".";
   int i;
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
         *(const char**)data = dir;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         pixel_format = *(const enum retro_pixel_format*)data;
         return true;
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      case RETRO_ENVIRONMENT_SET_VARIABLES:
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool*)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data    = options_changed != 0;
         options_changed = 0;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable*)data;
         for (i = nopts - 1; i >= 0; i--)
            if (!strcmp(opt_keys[i], var->key))
            {
               var->value = opt_vals[i];
               return true;
            }
         var->value = NULL;
         return false;
      }
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned*)data = api == API_METAL ? RETRO_HW_CONTEXT_METAL : api == API_VULKAN ? RETRO_HW_CONTEXT_VULKAN
            : RETRO_HW_CONTEXT_NONE;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback*)data;
         if (   (api != API_METAL || cb->context_type != RETRO_HW_CONTEXT_METAL)
             && (api != API_VULKAN || cb->context_type != RETRO_HW_CONTEXT_VULKAN))
            return false;
         hw      = *cb;
         have_hw = 1;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
#ifdef HWR_METAL
         if (api == API_METAL && context_up)
         {
            *(const struct retro_hw_render_interface_metal**)data = &mtl_iface;
            return true;
         }
#endif
#ifdef HWR_VULKAN
         if (api == API_VULKAN && context_up)
         {
            *(const struct retro_hw_render_interface_vulkan**)data = &vk_iface;
            return true;
         }
#endif
         return false;
#ifdef HWR_VULKAN
      case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
         neg = (const struct retro_hw_render_context_negotiation_interface_vulkan*)data;
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
         ((struct retro_hw_render_context_negotiation_interface*)data)->interface_version = 2;
         return true;
#endif
      default:
         return false;
   }
}

static void software_show(const void *data, unsigned w, unsigned h, size_t pitch)
{
   unsigned x, y;
   if (!wanted)
      return;
   take_picture(w, h);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         unsigned char *out = picture + ((size_t)y * w + x) * 3;
         const unsigned char *row = (const unsigned char*)data + y * pitch;
         if (pixel_format == RETRO_PIXEL_FORMAT_XRGB8888)
         {
            out[0] = row[x * 4 + 2]; out[1] = row[x * 4 + 1]; out[2] = row[x * 4];
         }
         else
         {
            /* the five bits the console has of each */
            const unsigned v = row[x * 2] | (unsigned)row[x * 2 + 1] << 8;
            const unsigned r = pixel_format == RETRO_PIXEL_FORMAT_RGB565 ? v >> 11 : v >> 10 & 31;
            const unsigned g = pixel_format == RETRO_PIXEL_FORMAT_RGB565 ? v >> 6 & 31 : v >> 5 & 31;
            out[0] = (unsigned char)(r << 3 | r >> 2);
            out[1] = (unsigned char)(g << 3 | g >> 2);
            out[2] = (unsigned char)((v & 31) << 3 | (v & 31) >> 2);
         }
      }
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   if (!data)
      dupes++;
   else if (data == RETRO_HW_FRAME_BUFFER_VALID)
   {
      hw_frames++;
#ifdef HWR_METAL
      if (api == API_METAL)
         metal_show(w, h);
#endif
#ifdef HWR_VULKAN
      if (api == API_VULKAN)
         vulkan_show(w, h);
#endif
   }
   else
   {
      software_frames++;
      software_show(data, w, h, pitch);
   }
}
static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t f) { (void)d; return f; }
static void input_poll_cb(void) { }
static int16_t input_state_cb(unsigned p, unsigned d, unsigned i, unsigned id)
{ (void)p; (void)d; (void)i; (void)id; return 0; }

static void context_reset(void)
{
   context_up = 1;
   hw.context_reset();
}

static void context_destroy(void)
{
   hw.context_destroy();
   context_up = 0;
#ifdef HWR_METAL
   if (api == API_METAL)
      metal_gone();
#endif
}

static int listed(const char *list, unsigned frame)
{
   char *end;
   while (list && *list)
   {
      if (strtoul(list, &end, 10) == frame)
         return 1;
      list = *end ? end + 1 : end;
   }
   return 0;
}

static void write_picture(void)
{
   char name[1024];
   FILE *f;
   if (!picture || !getenv("HWR_OUT"))
      return;
   snprintf(name, sizeof(name), "%s-%u.ppm", getenv("HWR_OUT"), frame_no);
   if (!(f = fopen(name, "wb")))
   {
      complain("cannot write %s", name);
      return;
   }
   fprintf(f, "P6\n%u %u\n255\n", picture_w, picture_h);
   fwrite(picture, 3, (size_t)picture_w * picture_h, f);
   fclose(f);
}

static void set_options(char *spec)
{
   while (spec && *spec)
   {
      char *end = strchr(spec, ';'), *key = strchr(spec, ':'), *value;
      if (end)
         *end = 0;
      if (key && (unsigned)atoi(spec) == frame_no && (value = strchr(key, '=')) && nopts < 64)
      {
         size_t len = (size_t)(value - key - 1);
         opt_keys[nopts] = (char*)malloc(len + 1);
         memcpy(opt_keys[nopts], key + 1, len);
         opt_keys[nopts][len] = 0;
         opt_vals[nopts++] = strdup(value + 1);
         options_changed = 1;
      }
      if (end)
         *end = ';';
      spec = end ? end + 1 : NULL;
   }
}

#define CORE_FN(type, name) type name = (type)dlsym(core, #name)
typedef void (*set_env_t)(retro_environment_t);
typedef void (*set_video_t)(retro_video_refresh_t);
typedef void (*set_audio_t)(retro_audio_sample_t);
typedef void (*set_audio_batch_t)(retro_audio_sample_batch_t);
typedef void (*set_poll_t)(retro_input_poll_t);
typedef void (*set_state_t)(retro_input_state_t);
typedef void (*set_device_t)(unsigned, unsigned);
typedef void *(*memory_data_t)(unsigned id);
typedef void (*void_fn_t)(void);
typedef bool (*load_game_t)(const struct retro_game_info*);
typedef size_t (*size_t_fn_t)(void);
typedef bool (*serialize_t)(void*, size_t);
typedef bool (*unserialize_t)(const void*, size_t);

int main(int argc, char **argv)
{
   void *core;
   struct retro_game_info game;
   const char *name = getenv("HWR_API") ? getenv("HWR_API") : "software";
   const char *dump = getenv("HWR_DUMP");
   const unsigned remake = getenv("HWR_REMAKE") ? (unsigned)atoi(getenv("HWR_REMAKE")) : ~0u;
   const unsigned state = getenv("HWR_STATE") ? (unsigned)atoi(getenv("HWR_STATE")) : ~0u;
   unsigned frames;
   int i;
#ifdef HWR_MTLSIM
   const unsigned lag = getenv("HWR_LAG") ? (unsigned)atoi(getenv("HWR_LAG")) : 2;
#endif

   if (argc < 4)
   {
      fprintf(stderr, "usage: hw_run core content frames [key=value ...]\n");
      return 2;
   }
   api    = !strcmp(name, "metal") ? API_METAL : !strcmp(name, "vulkan") ? API_VULKAN : API_SOFTWARE;
   frames = (unsigned)atoi(argv[3]);
   for (i = 4; i < argc && nopts < 48; i++)
   {
      char *eq = strchr(argv[i], '=');
      if (!eq)
         continue;
      *eq = 0;
      opt_keys[nopts]   = argv[i];
      opt_vals[nopts++] = eq + 1;
   }
#ifdef HWR_METAL
   if (api == API_METAL && !metal_start())
   {
      fprintf(stderr, "hw_run: no Metal device\n");
      return 77;
   }
#endif
   if (!(core = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
   {
      fprintf(stderr, "hw_run: cannot load %s: %s\n", argv[1], dlerror());
      return 2;
   }
   {
      CORE_FN(set_env_t, retro_set_environment);
      CORE_FN(set_video_t, retro_set_video_refresh);
      CORE_FN(set_audio_t, retro_set_audio_sample);
      CORE_FN(set_audio_batch_t, retro_set_audio_sample_batch);
      CORE_FN(set_poll_t, retro_set_input_poll);
      CORE_FN(set_state_t, retro_set_input_state);
      CORE_FN(set_device_t, retro_set_controller_port_device);
      CORE_FN(void_fn_t, retro_init);
      CORE_FN(void_fn_t, retro_deinit);
      CORE_FN(void_fn_t, retro_run);
      CORE_FN(void_fn_t, retro_unload_game);
      CORE_FN(load_game_t, retro_load_game);
      CORE_FN(size_t_fn_t, retro_serialize_size);
      CORE_FN(serialize_t, retro_serialize);
      CORE_FN(unserialize_t, retro_unserialize);

      retro_set_environment(environ_cb);
      retro_init();
      retro_set_video_refresh(video_cb);
      retro_set_audio_sample(audio_cb);
      retro_set_audio_sample_batch(audio_batch_cb);
      retro_set_input_poll(input_poll_cb);
      retro_set_input_state(input_state_cb);
      if (getenv("HWR_GUN"))
         retro_set_controller_port_device(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0));
      memset(&game, 0, sizeof(game));
      game.path = argv[2];
      if (!retro_load_game(strcmp(argv[2], "-") ? &game : NULL))
      {
         fprintf(stderr, "hw_run: retro_load_game failed\n");
         return 2;
      }
      if (api != API_SOFTWARE && !have_hw)
      {
         fprintf(stderr, "hw_run: the core did not ask for %s\n", name);
         return 1;
      }
#ifdef HWR_VULKAN
      if (api == API_VULKAN && !vulkan_start())
      {
         fprintf(stderr, "hw_run: no Vulkan device\n");
         return 77;
      }
#endif
#ifdef HWR_MTLSIM
      if (getenv("HWR_REFUSE"))
         mtlsim_refuse = (unsigned)atoi(getenv("HWR_REFUSE"));
      if (getenv("HWR_ONE_COLOUR"))
         mtlsim_one_colour = 1;
      if (getenv("HWR_OLD"))
         mtlsim_old = 1;
      if (getenv("HWR_NO_MEMORY"))
         mtlsim_no_memory = (unsigned)atoi(getenv("HWR_NO_MEMORY"));
#endif
      if (have_hw)
         context_reset();

      for (frame_no = 0; frame_no < frames; frame_no++)
      {
         wanted = dump ? listed(dump, frame_no) : frame_no + 1 == frames;
         set_options(getenv("HWR_OPTIONS"));
         retro_run();
#ifdef HWR_MTLSIM
         if (api == API_METAL)
            mtlsim_advance(queue, lag);
#endif
         if (wanted)
            write_picture();
         if (frame_no == state)
         {
            const size_t size = retro_serialize_size();
            void *buf = malloc(size);
            if (!buf || !retro_serialize(buf, size))
               complain("the state was not saved");
            retro_run(); retro_run(); retro_run();
            if (!buf || !retro_unserialize(buf, size))
               complain("the state was not loaded");
            free(buf);
         }
         if (have_hw && frame_no == remake)
         {
            context_destroy();
            context_reset();
         }
      }
      if (getenv("HWR_RAMDUMP"))
      {
         CORE_FN(memory_data_t, retro_get_memory_data);
         const unsigned char *ram = (const unsigned char*)retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
         int                  n;
         for (n = 0; ram && n < atoi(getenv("HWR_RAMDUMP")); n++, ram += 4)
            printf("%08x %08x\n", (unsigned)n * 4, ram[0] | ((unsigned)ram[1] << 8) | ((unsigned)ram[2] << 16)
                  | ((unsigned)ram[3] << 24));
      }
      /* as RetroArch: the context goes first */
      if (have_hw && !getenv("HWR_UNLOAD_FIRST"))
         context_destroy();
      retro_unload_game();
      if (have_hw && getenv("HWR_UNLOAD_FIRST"))
         context_destroy();
      retro_deinit();
   }

   if (api != API_SOFTWARE && !hw_frames && !(software_frames && getenv("HWR_NO_MEMORY"))
         && !getenv("HWR_RAMDUMP"))
      complain("no frame came from the hardware");
   printf("hw_run: %s: %u hardware frames, %u software frames, %u with nothing new, last %ux%u, %u errors\n", name,
         hw_frames, software_frames, dupes, picture_w, picture_h, errors);
#ifdef HWR_METAL
   if (api == API_METAL)
      printf("hw_run: %u pictures held to what they were\n", pictures_held);
#endif
#ifdef HWR_MTLSIM
   if (api == API_METAL)
   {
      printf("hw_run: stand-in: %u triangles; at most %u draws and %u passes in a command buffer; %u waits by the core; %u rules "
            "broken\n", mtlsim_triangles, mtlsim_most_draws, mtlsim_most_passes, mtlsim_waits - own_waits, mtlsim_errors);
      errors += mtlsim_errors;
   }
#endif
   fflush(stdout);
   /* the Vulkan device is left to the end of the process, as the core's
    * teardown is not what this is about */
   if (api == API_VULKAN)
      _Exit(errors ? 1 : 0);
   return errors ? 1 : 0;
}

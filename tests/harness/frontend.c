/* Headless libretro frontend for the core's regression tests.
 *
 * usage: frontend core.so frames [content]
 *
 * Boots the core with the software renderer, flips the GPU thread and
 * CD readahead options while running, then optionally:
 *   RAMDUMP=offset:count  print count RAM words starting at offset
 *   STATEFUZZ=iters       corrupt and load save states, iters times
 *   SEED=n                seed for STATEFUZZ
 *   STATEFUZZ_SECTION=s   only corrupt the state section with marker s
 *   STATEFUZZ_LOG=1       print each corrupted byte before loading
 *   STATEFUZZ_DUMP=file   write the uncorrupted state to file
 *   STATEFUZZ_PATCH=o:v,… load the state with these bytes changed instead of fuzzing, then
 *                         save it again; s+o:v counts o from after section marker s
 *   STATEFUZZ_SWEEP=s:n   instead of fuzzing, set each of the n bytes after the
 *                         first section marker s to 0xFF in turn and load it
 *   DISKTEST=path         content is a two-entry M3U booted on its second entry;
 *                         swap, load a state saved before the swap, remove and
 *                         re-add entries through disk control, re-adding path,
 *                         close the tray on an empty drive and load that state,
 *                         checking that each load selects the entry it was saved on,
 *                         then query its path and label with bad buffers
 *   RELOADTEST=1          after the run, re-init and load the content twice more
 *                         under a new environment: once with a second logger,
 *                         once with a NULL one; fails if a logger is called
 *                         while it is not the current one
 *   PADTEST=1             with a DualShock on port 1 and a NeGcon Rumble on
 *                         port 2, check after each of 60 frames that saving,
 *                         loading and saving again leaves the Pad section
 *                         unchanged, pressing the analog combo on two frames;
 *                         then check that loading an early state and running a
 *                         frame matches the original run, in the running game
 *                         and in a freshly loaded one
 * FE_PADS=1 plugs the same two pads without running PADTEST.
 * FE_DEVICES=a,b,... plugs device a into port 1, b into port 2 and so on.
 * FE_INPUT=seed holds pseudo-random buttons, axes and pointer positions on
 *                         every port, and offers a rumble interface whose
 *                         changes are summed up at the end; FE_INPUT_VARY=1
 *                         changes them every frame, and FE_BITMASKS=1 hands
 *                         the buttons over as one mask
 * FE_AUDIO=1 prints how many stereo frames of sound there were and their
 *                         checksum.
 * FE_CHEATS=file sets each line of it as a cheat after five frames.
 * FE_RESTORE=1 saves a state half way through and loads it at once.
 * FE_FRAMEBUFFER=1 lends the core a framebuffer to draw in, filled with junk
 *                         and with guard bytes behind it that must stay as they are.
 * FE_PICTURE=1 prints how many pictures there were and their checksum;
 *                    FE_PICTURE_LAST=1 makes that the checksum of the last one alone.
 * FE_BOX=1 prints where in the picture the part that is not black is, each time it is somewhere else.
 * FE_GAME=1 prints the title and code of the game and the console's region.
 * FE_RESET=n resets the console n frames before the end.
 * FE_CPU_SWITCH=n changes to another of the CPU's execution modes every n frames.
 * FE_OPTIONS=key=value;...  sets core options, named without the core's prefix.
 * FE_STATE_CONTEXT=rollback reports every state load as a netplay rollback,
 * which the core loads without a fallback copy of the running state.
 * Core options come from FE_CPU, FE_FASTMEM, FE_GPUTHREAD and FE_OVERCLOCK
 * (percent, unset for the default); the BIOS
 * and save directory is FE_DIR. A load that runs for more than a minute
 * is reported as a hang (exit code 3). */
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro.h"

#ifdef _WIN32
#include <windows.h>
#define dlopen(path, flags) ((void*)LoadLibraryA(path))
#define dlsym(h, name) ((void*)GetProcAddress((HMODULE)(h), name))
#define dlerror() "LoadLibrary failed"
#define alarm(s) ((void)0)
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

static const char* opt_gpu_thread = "true";
static const char* opt_readahead = "8";
static const char* opt_fastmem = "MMap";
static const char* opt_cpu = "Recompiler";
static int options_dirty = 0;
static struct retro_disk_control_ext_callback disk_cb;
static int have_disk_cb = 0;

/* 0: log_cb, 1: log_cb_second, 2: a NULL logger */
static int logger_phase = 0;
static unsigned stale_log_calls = 0;
static unsigned second_log_calls = 0;

static void log_cb(enum retro_log_level level, const char* fmt, ...)
{
  va_list ap;
  if (logger_phase != 0)
    stale_log_calls++;
  if (level < RETRO_LOG_WARN && !getenv("VERBOSE"))
    return;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
}

static void log_cb_second(enum retro_log_level level, const char* fmt, ...)
{
  (void)level;
  (void)fmt;
  if (logger_phase != 1)
    stale_log_calls++;
  else
    second_log_calls++;
}

/* FE_INPUT: what is held is a function of the seed, the frame if it varies, and what is asked for. */
static uint32_t input_seed;
static uint32_t input_polls;
static uint32_t rumble_hash;
static uint32_t rumble_changes;
static uint16_t rumble_last[8][2];

static bool set_rumble_cb(unsigned port, enum retro_rumble_effect effect, uint16_t strength)
{
  if (port < 8 && rumble_last[port][effect & 1] != strength)
  {
    rumble_last[port][effect & 1] = strength;
    rumble_hash = rumble_hash * 31u + port * 4u + (unsigned)effect + ((uint32_t)strength << 8);
    rumble_changes++;
  }
  return true;
}

/* The value of option key in FE_OPTIONS, or NULL. */
static const char* extra_option(const char* key)
{
  static char values[16][64];
  static unsigned next;
  const char* p = getenv("FE_OPTIONS");
  const char* prefix = "swanstation_";
  const size_t len = strlen(key) - strlen(prefix);

  key += strlen(prefix);
  while (p && *p)
  {
    const char* end = strchr(p, ';');
    const size_t n = end ? (size_t)(end - p) : strlen(p);
    if (n > len + 1 && n - len - 1 < sizeof(values[0]) && !strncmp(p, key, len) && p[len] == '=')
    {
      char* value = values[next++ % 16];
      memcpy(value, p + len + 1, n - len - 1);
      value[n - len - 1] = 0;
      return value;
    }
    p = end ? end + 1 : NULL;
  }
  return NULL;
}

/* FE_FRAMEBUFFER: rows are longer than they need to be, as they can be for a video driver. */
#define GUARD_BYTES (1024 * 1024)
static uint8_t* lent_pixels;
static size_t lent_size;
static enum retro_pixel_format pixel_format = RETRO_PIXEL_FORMAT_0RGB1555;

static int guard_intact(void)
{
  size_t i;
  for (i = 0; lent_pixels && i < GUARD_BYTES; i++)
  {
    if (lent_pixels[lent_size + i] != 0xA5)
      return 0;
  }
  return 1;
}

static bool lend_framebuffer(struct retro_framebuffer* fb)
{
  const size_t pitch = (fb->width + 8) * (pixel_format == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2);
  free(lent_pixels);
  lent_size = pitch * fb->height;
  lent_pixels = (uint8_t*)malloc(lent_size + GUARD_BYTES);
  if (!lent_pixels)
    return false;
  memset(lent_pixels, 0xA5, lent_size + GUARD_BYTES);
  fb->data = lent_pixels;
  fb->pitch = pitch;
  fb->format = pixel_format;
  fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;
  return true;
}

static bool env_cb(unsigned cmd, void* data)
{
  switch (cmd)
  {
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
      if (logger_phase == 0)
        ((struct retro_log_callback*)data)->log = log_cb;
      else if (logger_phase == 1)
        ((struct retro_log_callback*)data)->log = log_cb_second;
      else
        ((struct retro_log_callback*)data)->log = NULL;
      return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
      *(const char**)data = getenv("FE_DIR");
      return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      pixel_format = *(const enum retro_pixel_format*)data;
      return true;
    case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER:
      return getenv("FE_FRAMEBUFFER") && lend_framebuffer((struct retro_framebuffer*)data);
    case RETRO_ENVIRONMENT_SET_VARIABLES:
    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      return true;
    case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
      if (!input_seed)
        return false;
      ((struct retro_rumble_interface*)data)->set_rumble_state = set_rumble_cb;
      return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
      return getenv("FE_BITMASKS") != NULL;
    case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
      if (!getenv("FE_STATE_CONTEXT") || strcmp(getenv("FE_STATE_CONTEXT"), "rollback") != 0)
        return false;
      *(int*)data = RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY;
      return true;
    case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:
      *(unsigned*)data = 1;
      return true;
    case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
      disk_cb = *(const struct retro_disk_control_ext_callback*)data;
      have_disk_cb = 1;
      return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
      *(bool*)data = options_dirty != 0;
      options_dirty = 0;
      return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE:
    {
      struct retro_variable* v = (struct retro_variable*)data;
      v->value = NULL;
      if (!strcmp(v->key, "swanstation_GPU_Renderer"))
        v->value = "Software";
      else if (!strcmp(v->key, "swanstation_GPU_UseThread"))
        v->value = opt_gpu_thread;
      else if (!strcmp(v->key, "swanstation_CDROM_ReadThread"))
        v->value = "true";
      else if (!strcmp(v->key, "swanstation_CDROM_ReadaheadSectors"))
        v->value = opt_readahead;
      else if (!strcmp(v->key, "swanstation_CPU_FastmemMode"))
        v->value = opt_fastmem;
      else if (!strcmp(v->key, "swanstation_CPU_ExecutionMode"))
        v->value = opt_cpu;
      else if (!strcmp(v->key, "swanstation_CPU_Overclock"))
        v->value = getenv("FE_OVERCLOCK");
      else if (!strcmp(v->key, "swanstation_Hacks_OldMDECRoutines"))
        v->value = getenv("FE_OLDMDEC");
      else if (getenv("FE_OPTIONS"))
        v->value = extra_option(v->key);
      return v->value != NULL;
    }
    default:
      return false;
  }
}

/* The pictures, as a checksum of what is in them, not of how they are stored. */
static uint32_t picture_hash;
static uint32_t picture_count;

static void print_box(const uint8_t* pixels, unsigned w, unsigned h, size_t pitch, unsigned pixel_size)
{
  static unsigned last[4] = {~0u, ~0u, ~0u, ~0u};
  unsigned box[4] = {~0u, ~0u, 0, 0};
  unsigned x, y, i;
  for (y = 0; y < h; y++, pixels += pitch)
    for (x = 0; x < w; x++)
    {
      for (i = 0; i < pixel_size && !pixels[x * pixel_size + i]; i++)
      {
      }
      if (i == pixel_size)
        continue;
      box[0] = x < box[0] ? x : box[0];
      box[1] = y < box[1] ? y : box[1];
      box[2] = x + 1 > box[2] ? x + 1 : box[2];
      box[3] = y + 1 > box[3] ? y + 1 : box[3];
    }
  if (box[2] && memcmp(last, box, sizeof(box)))
    printf("box: %u,%u to %u,%u of %ux%u\n", box[0], box[1], box[2], box[3], w, h);
  memcpy(last, box, sizeof(box));
}

static void video_cb(const void* data, unsigned w, unsigned h, size_t pitch)
{
  const size_t row = w * (pixel_format == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2);
  unsigned y;
  size_t x;
  if (!guard_intact())
  {
    fprintf(stderr, "the core wrote past the end of the frontend's framebuffer\n");
    exit(1);
  }
  if (data && getenv("FE_BOX"))
    print_box((const uint8_t*)data, w, h, pitch, row / w);
  if (!data || !getenv("FE_PICTURE"))
    return;
  if (getenv("FE_PICTURE_LAST"))
    picture_hash = 0;
  picture_hash = (picture_hash * 16777619u + w) * 16777619u + h;
  for (y = 0; y < h; y++)
  {
    for (x = 0; x < row; x++)
      picture_hash = picture_hash * 16777619u + ((const uint8_t*)data)[y * pitch + x];
  }
  picture_count++;
}
/* The sound, as a checksum that does not depend on how it is split into calls. */
static uint32_t audio_hash;
static uint32_t audio_frames;

static size_t audio_batch_cb(const int16_t* d, size_t f)
{
  size_t i;
  for (i = 0; i < f * 2; i++)
    audio_hash = audio_hash * 16777619u + (uint16_t)d[i];
  audio_frames += (uint32_t)f;
  return f;
}
static void audio_cb(int16_t l, int16_t r)
{
  int16_t frame[2];
  frame[0] = l;
  frame[1] = r;
  audio_batch_cb(frame, 1);
}
/* Port 1 holds L1 + R1 + L3 + R3, the analog combo the core uses with no option set, while this is set. */
static int press_analog_combo = 0;

static void input_poll_cb(void)
{
  input_polls++;
}

static int16_t random_input(unsigned p, unsigned d, unsigned i, unsigned id)
{
  uint32_t v = input_seed * 2654435761u + p * 40503u + d * 7919u + i * 104729u + id * 1299709u;
  if (getenv("FE_INPUT_VARY"))
    v += input_polls * 15485863u;
  v = (v ^ (v >> 15)) * 2246822519u;
  v = (v ^ (v >> 13)) * 3266489917u;
  v ^= v >> 16;

  if (d == RETRO_DEVICE_JOYPAD || (d == RETRO_DEVICE_LIGHTGUN && id != RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X &&
                                   id != RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y))
    return (int16_t)(v & 1u);
  if (d == RETRO_DEVICE_MOUSE)
  {
    if (id != RETRO_DEVICE_ID_MOUSE_X && id != RETRO_DEVICE_ID_MOUSE_Y)
      return (int16_t)(v & 1u);
    /* With input that does not vary the mouse moves once, before the guest first looks. */
    return (input_polls == 1 || getenv("FE_INPUT_VARY")) ? (int16_t)((v % 301u) - 150) : 0;
  }
  /* A stick only has its two axes. */
  if (i != RETRO_DEVICE_INDEX_ANALOG_BUTTON && id > RETRO_DEVICE_ID_ANALOG_Y)
    return 0;
  switch (v & 15u)
  {
    case 0:
      return 0;
    case 1:
      return 32767;
    case 2:
      return -32768;
    default:
      return (int16_t)(v >> 16);
  }
}

static int16_t input_state_cb(unsigned p, unsigned d, unsigned i, unsigned id)
{
  if (input_seed)
  {
    int16_t mask = 0;
    unsigned k;
    if (d != RETRO_DEVICE_JOYPAD || id != RETRO_DEVICE_ID_JOYPAD_MASK)
      return random_input(p, d, i, id);
    for (k = 0; k < 16; k++)
      mask |= (int16_t)(random_input(p, d, i, k) << k);
    return mask;
  }
  if (press_analog_combo && p == 0 && d == RETRO_DEVICE_JOYPAD &&
      (id == RETRO_DEVICE_ID_JOYPAD_L || id == RETRO_DEVICE_ID_JOYPAD_R || id == RETRO_DEVICE_ID_JOYPAD_L3 ||
       id == RETRO_DEVICE_ID_JOYPAD_R3))
    return 1;
  return 0;
}

typedef void (*fn_void_t)(void);
typedef void (*fn_set_t)(void*);
typedef bool (*fn_load_game_t)(const struct retro_game_info*);
typedef size_t (*fn_serialize_size_t)(void);
typedef bool (*fn_serialize_t)(void*, size_t);
typedef bool (*fn_unserialize_t)(const void*, size_t);
typedef void* (*fn_memory_data_t)(unsigned);

static void* lookup(void* h, const char* name)
{
  void* p = dlsym(h, name);
  if (!p)
  {
    fprintf(stderr, "missing %s\n", name);
    exit(1);
  }
  return p;
}

static unsigned fuzz_iteration;
#ifndef _WIN32
static void alarm_handler(int sig)
{
  (void)sig;
  fprintf(stderr, "HANG at state fuzz iteration %u\n", fuzz_iteration);
  _exit(3);
}
#endif

static uint32_t rng_state;
static uint32_t rng(void)
{
  rng_state = rng_state * 1103515245u + 12345u;
  return rng_state >> 8;
}

/* Offset of the first byte after section marker name, or 0 if there is none. */
static size_t section_start(const unsigned char* state, size_t size, const char* name)
{
  const size_t mlen = strlen(name);
  size_t p;
  for (p = 0; p + mlen + 4 < size; p++)
  {
    uint32_t l;
    memcpy(&l, state + p, 4);
    if (l == mlen && !memcmp(state + p + 4, name, mlen))
      return p + 4 + mlen;
  }
  return 0;
}

/* Corrupts bytes just after a random section marker; the bulk RAM/VRAM payloads are not interesting. */
static void corrupt_state(unsigned char* buf, const unsigned char* orig, size_t size)
{
  static const char* const markers[] = {"CPU", "DMA",    "InterruptController", "GPU",        "CDROM",
                                        "Pad", "Timers", "SPU",                 "MDEC",       "SIO",
                                        "Events", "Controller", "MemoryCard"};
  static const size_t windows[] = {1200, 200, 64, 700, 22000, 400, 120, 2600, 3200, 64, 2000, 200, 300};
  const unsigned num_markers = sizeof(markers) / sizeof(markers[0]);
  unsigned flips = 1 + rng() % 8;
  unsigned k;

  memcpy(buf, orig, size);
  for (k = 0; k < flips; k++)
  {
    const unsigned mi = rng() % num_markers;
    const size_t mlen = strlen(markers[mi]);
    size_t off = 0, p;
    unsigned found = 0;
    unsigned char v;

    if (getenv("STATEFUZZ_SECTION") && strcmp(getenv("STATEFUZZ_SECTION"), markers[mi]) != 0)
      continue;

    for (p = 0; p + mlen + 4 < size; p++)
    {
      uint32_t l;
      memcpy(&l, orig + p, 4);
      if (l == mlen && !memcmp(orig + p + 4, markers[mi], mlen))
      {
        found++;
        if (rng() % found == 0)
          off = p + 4 + mlen;
      }
    }
    if (!found)
      continue;

    off += rng() % windows[mi];
    if (off >= size)
      continue;

    v = (unsigned char)rng();
    if (rng() & 1)
      v = (rng() & 1) ? 0xFF : 0x7F;
    buf[off] = v;
  }
}

static int state_fuzz(void* h, unsigned iters, uint32_t seed)
{
  fn_void_t run = (fn_void_t)lookup(h, "retro_run");
  fn_serialize_size_t serialize_size = (fn_serialize_size_t)lookup(h, "retro_serialize_size");
  fn_serialize_t serialize = (fn_serialize_t)lookup(h, "retro_serialize");
  fn_unserialize_t unserialize = (fn_unserialize_t)lookup(h, "retro_unserialize");
  size_t size = serialize_size();
  unsigned char* orig = (unsigned char*)malloc(size);
  unsigned char* buf = (unsigned char*)malloc(size);
  unsigned loaded = 0, rejected = 0, j;

  if (!orig || !buf)
    return 1;
  if (!serialize(orig, size))
  {
    fprintf(stderr, "saving a state failed\n");
    free(orig);
    free(buf);
    return 1;
  }
  if (!unserialize(orig, size))
  {
    fprintf(stderr, "loading a state just saved failed\n");
    free(orig);
    free(buf);
    return 1;
  }

  if (getenv("STATEFUZZ_DUMP"))
  {
    FILE* f = fopen(getenv("STATEFUZZ_DUMP"), "wb");
    if (f)
    {
      fwrite(orig, 1, size, f);
      fclose(f);
    }
  }

  rng_state = seed;
#ifndef _WIN32
  signal(SIGALRM, alarm_handler);
#endif

  if (getenv("STATEFUZZ_PATCH"))
  {
    /* Replay one corruption: comma-separated [section+]offset:hexvalue pairs,
     * the offset counted from after the section's marker when one is named. */
    const char* p = getenv("STATEFUZZ_PATCH");
    memcpy(buf, orig, size);
    while (*p)
    {
      char section[32];
      unsigned long off;
      unsigned val;
      size_t base = 0;
      int n = 0;
      if (sscanf(p, "%31[^+:,]+%n", section, &n) == 1 && n > 0)
      {
        base = section_start(orig, size, section);
        if (!base)
        {
          fprintf(stderr, "section %s not found\n", section);
          free(orig);
          free(buf);
          return 1;
        }
        p += n;
        n = 0;
      }
      if (sscanf(p, "%lu:%x%n", &off, &val, &n) != 2 || base + off >= size)
      {
        fprintf(stderr, "bad STATEFUZZ_PATCH at '%s'\n", p);
        free(orig);
        free(buf);
        return 1;
      }
      buf[base + off] = (unsigned char)val;
      p += n;
      if (*p == ',')
        p++;
    }
    alarm(60);
    printf("patched state %s\n", unserialize(buf, size) ? "loaded" : "rejected");
    for (j = 0; j < 3; j++)
      run();
    /* Whatever was loaded must save again. */
    printf("patched state %s\n", serialize(buf, size) ? "saved" : "not saved");
    alarm(0);
    iters = 0;
  }
  if (getenv("STATEFUZZ_SWEEP"))
  {
    /* Deterministic: every byte of a section's head in turn, so a validated field is always hit. */
    char section[32];
    unsigned long count = 0;
    size_t start;

    if (sscanf(getenv("STATEFUZZ_SWEEP"), "%31[^:]:%lu", section, &count) != 2)
    {
      fprintf(stderr, "bad STATEFUZZ_SWEEP\n");
      free(orig);
      free(buf);
      return 1;
    }
    start = section_start(orig, size, section);
    if (!start)
    {
      fprintf(stderr, "section %s not found\n", section);
      free(orig);
      free(buf);
      return 1;
    }
    for (fuzz_iteration = 0; fuzz_iteration < count && start + fuzz_iteration < size; fuzz_iteration++)
    {
      memcpy(buf, orig, size);
      buf[start + fuzz_iteration] = 0xFF;
      alarm(60);
      if (unserialize(buf, size))
        loaded++;
      else
        rejected++;
      for (j = 0; j < 3; j++)
        run();
      alarm(0);
      if (!unserialize(orig, size))
      {
        fprintf(stderr, "restoring the good state failed at sweep byte %u\n", fuzz_iteration);
        return 1;
      }
    }
    iters = 0;
  }
  for (fuzz_iteration = 0; fuzz_iteration < iters; fuzz_iteration++)
  {
    corrupt_state(buf, orig, size);
    if (getenv("STATEFUZZ_LOG"))
    {
      size_t k;
      for (k = 0; k < size; k++)
      {
        if (buf[k] != orig[k])
          fprintf(stderr, "iteration %u: byte %lu %02x -> %02x\n", fuzz_iteration, (unsigned long)k, orig[k], buf[k]);
      }
    }
    alarm(60);
    if (unserialize(buf, size))
    {
      loaded++;
      for (j = 0; j < 3; j++)
        run();
    }
    else
    {
      rejected++;
    }
    alarm(0);

    if (!unserialize(orig, size))
    {
      fprintf(stderr, "restoring the good state failed at iteration %u\n", fuzz_iteration);
      return 1;
    }
  }

  printf("state fuzz: %u loaded, %u rejected\n", loaded, rejected);
  free(orig);
  free(buf);
  return 0;
}

#define DISK_CHECK(cond)                                    \
  do                                                        \
  {                                                         \
    if (!(cond))                                            \
    {                                                       \
      fprintf(stderr, "disk test: line %d failed: %s\n", __LINE__, #cond); \
      free(state);                                          \
      return 1;                                             \
    }                                                       \
  } while (0)

static void run_frames(fn_void_t run, unsigned n)
{
  unsigned i;
  for (i = 0; i < n; i++)
    run();
}

static int disk_test(void* h, const char* readd_path)
{
  fn_void_t run = (fn_void_t)lookup(h, "retro_run");
  fn_serialize_size_t serialize_size = (fn_serialize_size_t)lookup(h, "retro_serialize_size");
  fn_serialize_t serialize = (fn_serialize_t)lookup(h, "retro_serialize");
  fn_unserialize_t unserialize = (fn_unserialize_t)lookup(h, "retro_unserialize");
  size_t size = serialize_size();
  /* Two states back to back: the boot state, then one with an empty closed tray. */
  unsigned char* state = (unsigned char*)malloc(size * 2);
  unsigned char* empty_state = state ? state + size : NULL;
  struct retro_game_info disc;
  char title[128];
  char buf[1024];
  const size_t readd_len = strlen(readd_path);

  DISK_CHECK(state != NULL);
  DISK_CHECK(have_disk_cb);
  DISK_CHECK(disk_cb.get_num_images() == 2);
  DISK_CHECK(disk_cb.get_image_index() == 1);
  DISK_CHECK(!disk_cb.get_eject_state());

  /* The state names the playlist and its second entry. */
  DISK_CHECK(serialize(state, size));
  memcpy(title, state + 8, sizeof(title));
  DISK_CHECK(title[0] != '\0');

  /* The first entry goes in as an image of its own. */
  DISK_CHECK(disk_cb.set_eject_state(true));
  DISK_CHECK(disk_cb.set_image_index(0));
  DISK_CHECK(disk_cb.set_eject_state(false));
  run_frames(run, 3);

  /* The state also selects the entry it was saved on. */
  DISK_CHECK(disk_cb.get_image_index() == 0);
  DISK_CHECK(unserialize(state, size));
  DISK_CHECK(disk_cb.get_image_index() == 1);
  DISK_CHECK(!disk_cb.get_eject_state());
  run_frames(run, 3);

  /* Removing the selected last entry leaves index == count: no disc, and
   * the tray closes on an empty drive. */
  DISK_CHECK(!disk_cb.get_eject_state());
  DISK_CHECK(disk_cb.set_eject_state(true));
  DISK_CHECK(disk_cb.get_eject_state());
  DISK_CHECK(disk_cb.set_image_index(1));
  DISK_CHECK(disk_cb.replace_image_index(1, NULL));
  DISK_CHECK(disk_cb.get_num_images() == 1);
  DISK_CHECK(disk_cb.get_image_index() == 1);
  DISK_CHECK(disk_cb.set_eject_state(false));
  DISK_CHECK(!disk_cb.get_eject_state());
  run_frames(run, 3);

  /* The closed empty tray is part of the state, so loading it closes an open tray. */
  DISK_CHECK(serialize(empty_state, size));
  DISK_CHECK(disk_cb.set_eject_state(true));
  DISK_CHECK(disk_cb.set_image_index(0));
  DISK_CHECK(unserialize(empty_state, size));
  DISK_CHECK(!disk_cb.get_eject_state());
  DISK_CHECK(disk_cb.get_image_index() == disk_cb.get_num_images());
  run_frames(run, 3);

  /* It is still the same game with no disc in, so it keeps its own memory cards. */
  DISK_CHECK(serialize(empty_state, size));
  DISK_CHECK(memcmp(title, empty_state + 8, 5) == 0);

  /* Entries are edited with the tray open. */
  DISK_CHECK(!disk_cb.replace_image_index(0, NULL));
  DISK_CHECK(disk_cb.set_eject_state(true));
  DISK_CHECK(disk_cb.replace_image_index(0, NULL));
  DISK_CHECK(disk_cb.get_num_images() == 0);
  DISK_CHECK(disk_cb.set_eject_state(false));
  DISK_CHECK(disk_cb.set_eject_state(true));

  /* An added slot keeps no disc selected and cannot be selected until it is replaced. */
  DISK_CHECK(disk_cb.add_image_index());
  DISK_CHECK(disk_cb.get_image_index() == 1);
  DISK_CHECK(!disk_cb.set_image_index(0));

  memset(&disc, 0, sizeof(disc));
  disc.path = readd_path;
  DISK_CHECK(disk_cb.replace_image_index(0, &disc));
  DISK_CHECK(disk_cb.set_image_index(0));
  DISK_CHECK(disk_cb.set_eject_state(false));
  DISK_CHECK(!disk_cb.get_eject_state());
  run_frames(run, 3);

  /* Path and label buffers: missing, empty and short ones fail; a path
   * never comes back truncated, a label may. */
  DISK_CHECK(readd_len < sizeof(buf));
  DISK_CHECK(!disk_cb.get_image_path(0, NULL, sizeof(buf)));
  DISK_CHECK(!disk_cb.get_image_path(0, buf, 0));
  DISK_CHECK(!disk_cb.get_image_path(0, buf, readd_len));
  DISK_CHECK(disk_cb.get_image_path(0, buf, readd_len + 1) && !strcmp(buf, readd_path));
  DISK_CHECK(!disk_cb.get_image_path(1, buf, sizeof(buf)));
  DISK_CHECK(!disk_cb.get_image_label(0, NULL, sizeof(buf)));
  DISK_CHECK(!disk_cb.get_image_label(0, buf, 0));
  DISK_CHECK(disk_cb.get_image_label(0, buf, 2) && strlen(buf) == 1);

  printf("disk test: passed\n");
  free(state);
  return 0;
}

static int reload_test(void* h, const char* content)
{
  struct retro_game_info info;
  int phase;

  memset(&info, 0, sizeof(info));
  info.path = content;
  for (phase = 1; phase <= 2; phase++)
  {
    logger_phase = phase;
    ((fn_set_t)lookup(h, "retro_set_environment"))((void*)env_cb);
    ((fn_void_t)lookup(h, "retro_init"))();
    /* Ports the console does not have are ignored. */
    ((void (*)(unsigned, unsigned))lookup(h, "retro_set_controller_port_device"))(0x10000000u, RETRO_DEVICE_JOYPAD);
    if (!((fn_load_game_t)lookup(h, "retro_load_game"))(content ? &info : NULL))
    {
      fprintf(stderr, "reload test: load %d failed\n", phase);
      return 1;
    }
    run_frames((fn_void_t)lookup(h, "retro_run"), 30);
    ((fn_void_t)lookup(h, "retro_unload_game"))();
    ((fn_void_t)lookup(h, "retro_deinit"))();
  }

  if (stale_log_calls || !second_log_calls)
  {
    fprintf(stderr, "reload test: failed: %u calls to a replaced logger, %u to the current one\n", stale_log_calls,
            second_log_calls);
    return 1;
  }
  printf("reload test: passed (%u log calls after the reload)\n", second_log_calls);
  return 0;
}

#define PAD_FRAMES 60
/* With this ROM several of these frames end with a controller part way through a command. */
#define PAD_FIRST_KEPT 2
#define PAD_KEPT_STATES 9
/* The guest's poll results: the count at 0, each port's last response at 0x100 and 0x110, the card's at 0x120. */
#define PAD_RAM_BYTES 0x130
/* RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 0) and (..., 3) in the core */
#define PAD_DEVICE_DUALSHOCK RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 0)
#define PAD_DEVICE_NEGCON_RUMBLE RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 3)

typedef void (*fn_set_port_device_t)(unsigned, unsigned);

static void plug_pads(void* h)
{
  fn_set_port_device_t set_device = (fn_set_port_device_t)lookup(h, "retro_set_controller_port_device");
  set_device(0, PAD_DEVICE_DUALSHOCK);
  set_device(1, PAD_DEVICE_NEGCON_RUMBLE);
}

/* Sets every line of a file that is not a comment as a cheat. */
static void set_cheats(void* h, const char* path)
{
  char line[4096];
  unsigned index = 0;
  FILE* f = fopen(path, "r");
  if (!f)
    return;
  while (fgets(line, sizeof(line), f))
  {
    line[strcspn(line, "\r\n")] = '\0';
    if (line[0] && line[0] != '#')
      ((void (*)(unsigned, bool, const char*))lookup(h, "retro_cheat_set"))(index++, true, line);
  }
  fclose(f);
}

static int restore_state(void* h)
{
  const size_t size = ((size_t (*)(void))lookup(h, "retro_serialize_size"))();
  void* state = malloc(size);
  int ok = state && ((bool (*)(void*, size_t))lookup(h, "retro_serialize"))(state, size) &&
           ((bool (*)(const void*, size_t))lookup(h, "retro_unserialize"))(state, size);
  if (!ok)
    fprintf(stderr, "the state could not be saved and loaded\n");
  free(state);
  return ok;
}

/* What a state says of the game. */
static int print_game(void* h)
{
  const size_t size = ((size_t (*)(void))lookup(h, "retro_serialize_size"))();
  char* state = (char*)malloc(size);
  const int ok = state && ((bool (*)(void*, size_t))lookup(h, "retro_serialize"))(state, size);
  if (ok)
    printf("game: '%.127s' '%.31s' %s\n", state + 8, state + 8 + 128,
           ((unsigned (*)(void))lookup(h, "retro_get_region"))() == RETRO_REGION_PAL ? "PAL" : "NTSC");
  free(state);
  return ok;
}

/* Plugs the devices of FE_DEVICES in, from port 1 on. */
static void plug_devices(void* h, const char* list)
{
  fn_set_port_device_t set_device = (fn_set_port_device_t)lookup(h, "retro_set_controller_port_device");
  unsigned port = 0;
  while (*list)
  {
    char* end;
    set_device(port++, (unsigned)strtoul(list, &end, 0));
    list = (*end == ',') ? end + 1 : end;
  }
}

/* Offset just past a length-prefixed section marker, or 0. */
static size_t find_marker(const unsigned char* buf, size_t size, const char* name)
{
  const size_t len = strlen(name);
  size_t p;
  for (p = 0; p + len + 4 < size; p++)
  {
    uint32_t l;
    memcpy(&l, buf + p, 4);
    if (l == len && !memcmp(buf + p + 4, name, len))
      return p + 4 + len;
  }
  return 0;
}

/* Returns -1 when the Pad sections match, else the first differing offset within them. */
static long compare_pad_sections(const unsigned char* a, const unsigned char* b, size_t size)
{
  const size_t start = find_marker(a, size, "Pad");
  const size_t end = find_marker(a, size, "Timers");
  size_t o;

  if (!start || end <= start || find_marker(b, size, "Pad") != start || find_marker(b, size, "Timers") != end)
    return 0;
  for (o = start; o < end; o++)
  {
    if (a[o] != b[o])
      return (long)(o - start);
  }
  return -1;
}

#define PAD_CHECK(cond)                                                       \
  do                                                                          \
  {                                                                           \
    if (!(cond))                                                              \
    {                                                                         \
      fprintf(stderr, "pad test: line %d failed: %s\n", __LINE__, #cond);     \
      free(states);                                                           \
      return 1;                                                               \
    }                                                                         \
  } while (0)

static int pad_test(void* h, const char* content)
{
  fn_void_t run = (fn_void_t)lookup(h, "retro_run");
  fn_serialize_size_t serialize_size = (fn_serialize_size_t)lookup(h, "retro_serialize_size");
  fn_serialize_t serialize = (fn_serialize_t)lookup(h, "retro_serialize");
  fn_unserialize_t unserialize = (fn_unserialize_t)lookup(h, "retro_unserialize");
  fn_memory_data_t memory_data = (fn_memory_data_t)lookup(h, "retro_get_memory_data");
  const size_t size = serialize_size();
  /* two scratch states, then the kept states */
  unsigned char* states = (unsigned char*)malloc(size * (2 + PAD_KEPT_STATES));
  unsigned char* saved = states;
  unsigned char* resaved = states ? states + size : NULL;
  static unsigned char kept_ram[PAD_KEPT_STATES][PAD_RAM_BYTES];
  struct retro_game_info info;
  const unsigned char* ram;
  unsigned frame, k, pass;
  long diff;

  PAD_CHECK(states != NULL);
  ram = (const unsigned char*)memory_data(RETRO_MEMORY_SYSTEM_RAM);
  PAD_CHECK(ram != NULL);

  /* Saving, loading and saving again changes nothing, with the analog combo pressed on two frames. */
  for (frame = 0; frame < PAD_FRAMES; frame++)
  {
    press_analog_combo = (frame == 20 || frame == 41);
    run();
    press_analog_combo = 0;

    PAD_CHECK(serialize(saved, size));
    PAD_CHECK(unserialize(saved, size));
    PAD_CHECK(serialize(resaved, size));
    diff = compare_pad_sections(saved, resaved, size);
    if (diff != -1)
    {
      fprintf(stderr, "pad test: frame %u: a load changed Pad section byte %ld\n", frame, diff);
      free(states);
      return 1;
    }

    /* The first press switches the DualShock to analog mode, the second back to digital. */
    if (frame == 30)
      PAD_CHECK(ram[0x100] == 0x73);
    if (frame == PAD_FRAMES - 1)
      PAD_CHECK(ram[0x100] == 0x41);

    if (frame >= PAD_FIRST_KEPT && frame < PAD_FIRST_KEPT + PAD_KEPT_STATES)
    {
      memcpy(states + size * (2 + frame - PAD_FIRST_KEPT), saved, size);
      memcpy(kept_ram[frame - PAD_FIRST_KEPT], ram, PAD_RAM_BYTES);
    }
  }

  /* Both pads and the card answered; a card read replies 0x5A 0x5D after its command byte. */
  PAD_CHECK(ram[0] != 0 || ram[1] != 0);
  PAD_CHECK(ram[0x110] == 0x23);
  PAD_CHECK(ram[0x122] == 0x5A && ram[0x123] == 0x5D);

  /* Loading a kept state and running a frame matches the original run's next frame, first into
   * the running game, then each into a freshly loaded one, where nothing is mid-transfer. */
  memset(&info, 0, sizeof(info));
  info.path = content;
  for (pass = 0; pass < 2; pass++)
  {
    /* Newest first, so each load lands on what a later frame left behind, not on its own frame's leftovers. */
    for (k = PAD_KEPT_STATES - 1; k-- > 0;)
    {
      if (pass == 1)
      {
        ((fn_void_t)lookup(h, "retro_unload_game"))();
        PAD_CHECK(((fn_load_game_t)lookup(h, "retro_load_game"))(content ? &info : NULL));
        plug_pads(h);
        ram = (const unsigned char*)memory_data(RETRO_MEMORY_SYSTEM_RAM);
        PAD_CHECK(ram != NULL);
      }

      PAD_CHECK(unserialize(states + size * (2 + k), size));
      run();
      PAD_CHECK(serialize(saved, size));
      diff = compare_pad_sections(saved, states + size * (2 + k + 1), size);
      if (diff != -1 || memcmp(ram, kept_ram[k + 1], PAD_RAM_BYTES) != 0)
      {
        fprintf(stderr, "pad test: %s game: the frame after loading frame %u's state differs (Pad byte %ld%s)\n",
                pass ? "fresh" : "running", PAD_FIRST_KEPT + k, diff,
                memcmp(ram, kept_ram[k + 1], PAD_RAM_BYTES) ? ", poll results" : "");
        free(states);
        return 1;
      }
    }
  }

  printf("pad test: passed\n");
  free(states);
  return 0;
}

int main(int argc, char** argv)
{
  void* h;
  unsigned frames, i;
  struct retro_game_info info;
  int rc = 0;

  if (argc < 3)
  {
    fprintf(stderr, "usage: frontend core.so frames [content]\n");
    return 1;
  }

  h = dlopen(argv[1], RTLD_NOW);
  if (!h)
  {
    fprintf(stderr, "%s\n", dlerror());
    return 1;
  }

  frames = (unsigned)atoi(argv[2]);
  if (getenv("FE_INPUT"))
    input_seed = (uint32_t)atoi(getenv("FE_INPUT"));
  if (getenv("FE_CPU"))
    opt_cpu = getenv("FE_CPU");
  if (getenv("FE_FASTMEM"))
    opt_fastmem = getenv("FE_FASTMEM");
  if (getenv("FE_GPUTHREAD"))
    opt_gpu_thread = getenv("FE_GPUTHREAD");

  ((fn_set_t)lookup(h, "retro_set_environment"))((void*)env_cb);
  ((fn_set_t)lookup(h, "retro_set_video_refresh"))((void*)video_cb);
  ((fn_set_t)lookup(h, "retro_set_audio_sample"))((void*)audio_cb);
  ((fn_set_t)lookup(h, "retro_set_audio_sample_batch"))((void*)audio_batch_cb);
  ((fn_set_t)lookup(h, "retro_set_input_poll"))((void*)input_poll_cb);
  ((fn_set_t)lookup(h, "retro_set_input_state"))((void*)input_state_cb);
  ((fn_void_t)lookup(h, "retro_init"))();
  if (getenv("DISKTEST"))
  {
    if (argc < 4 || !have_disk_cb || !disk_cb.set_initial_image(1, getenv("DISKTEST")))
    {
      fprintf(stderr, "disk test: no disk control interface\n");
      return 1;
    }
  }

  /* FE_INITIAL=index:path is the entry of a playlist to start with. */
  if (getenv("FE_INITIAL") && have_disk_cb)
  {
    const char* p = strchr(getenv("FE_INITIAL"), ':');
    disk_cb.set_initial_image((unsigned)atoi(getenv("FE_INITIAL")), p ? p + 1 : NULL);
  }

  memset(&info, 0, sizeof(info));
  info.path = (argc > 3) ? argv[3] : NULL;
  if (!((fn_load_game_t)lookup(h, "retro_load_game"))(info.path ? &info : NULL))
  {
    fprintf(stderr, "load failed\n");
    return 1;
  }

  if (getenv("FE_GAME") && !print_game(h))
    return 1;
  if (getenv("FE_INITIAL"))
    printf("started with entry %u of %u\n", disk_cb.get_image_index(), disk_cb.get_num_images());

  if (getenv("PADTEST") || getenv("FE_PADS"))
    plug_pads(h);
  if (getenv("FE_DEVICES"))
    plug_devices(h, getenv("FE_DEVICES"));

  for (i = 0; i < frames; i++)
  {
    /* Switch the threading options while running; the GPU thread keeps its setting at the end. */
    if (i == frames / 4)
    {
      opt_gpu_thread = "false";
      opt_readahead = "0";
      options_dirty = 1;
    }
    else if (i == frames / 2)
    {
      opt_gpu_thread = getenv("FE_GPUTHREAD") ? getenv("FE_GPUTHREAD") : "true";
      opt_readahead = "3";
      options_dirty = 1;
    }
    if (getenv("FE_CPU_SWITCH") && i % (unsigned)atoi(getenv("FE_CPU_SWITCH")) == 0)
    {
      static const char* const modes[3] = {"Recompiler", "Interpreter", "CachedInterpreter"};
      opt_cpu = modes[i / (unsigned)atoi(getenv("FE_CPU_SWITCH")) % 3];
      options_dirty = 1;
    }
    if (i == 5 && getenv("FE_CHEATS"))
      set_cheats(h, getenv("FE_CHEATS"));
    if (i == frames / 2 && getenv("FE_RESTORE") && !restore_state(h))
      return 1;
    if (getenv("FE_RESET") && i + (unsigned)atoi(getenv("FE_RESET")) == frames)
      ((fn_void_t)lookup(h, "retro_reset"))();
    ((fn_void_t)lookup(h, "retro_run"))();
  }

  if (getenv("RAMDUMP"))
  {
    /* either can be hexadecimal */
    long offset = 0, count = 1, k;
    const unsigned char* ram =
      (const unsigned char*)((fn_memory_data_t)lookup(h, "retro_get_memory_data"))(RETRO_MEMORY_SYSTEM_RAM);
    if (sscanf(getenv("RAMDUMP"), "%li:%li", &offset, &count) < 1 || !ram)
    {
      fprintf(stderr, "bad RAMDUMP\n");
      return 1;
    }
    for (k = 0; k < count; k++)
    {
      uint32_t w;
      memcpy(&w, ram + offset + k * 4, 4);
      printf("%08lx %08x\n", offset + k * 4, (unsigned)w);
    }
  }

  if (getenv("DISKTEST"))
    rc = disk_test(h, getenv("DISKTEST"));
  if (!rc && getenv("PADTEST"))
    rc = pad_test(h, info.path);
  if (!rc && getenv("STATEFUZZ"))
    rc = state_fuzz(h, (unsigned)atoi(getenv("STATEFUZZ")), getenv("SEED") ? (uint32_t)atoi(getenv("SEED")) : 1u);

  if (getenv("FE_AUDIO"))
    printf("audio: %u frames, sum %08x\n", (unsigned)audio_frames, (unsigned)audio_hash);
  if (getenv("FE_PICTURE"))
    printf("picture: %u shown, sum %08x\n", (unsigned)picture_count, (unsigned)picture_hash);
  if (input_seed)
    printf("rumble: %u changes, sum %08x\n", (unsigned)rumble_changes, (unsigned)rumble_hash);

  ((fn_void_t)lookup(h, "retro_unload_game"))();
  ((fn_void_t)lookup(h, "retro_deinit"))();
  free(lent_pixels);
  if (!rc && getenv("RELOADTEST"))
    rc = reload_test(h, info.path);
  /* No dlclose(): the core's static libstdc++ keeps a pool that would then show up as a leak. */
  return rc;
}

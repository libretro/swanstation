#include "texture_replacements.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <encodings/xxh3.h>
#include <file/file_path.h>
#include <formats/image.h>
#include <retro_dirent.h>

#include "common/file_view.h"
#include "common/log.h"
#include "host_interface.h"
#include "settings.h"

static const char s_channel[] = "TextureReplacements";

#define MAX_PATH_SIZE 2048

typedef struct replacement_set
{
   texture_replacement_t *items; /* by hash */
   uint32_t               count;
   uint32_t               capacity;
} replacement_set_t;

static replacement_set_t s_vram_writes;
static char              s_game[64];

static int compare_hashes(const uint64_t a[2], const uint64_t b[2])
{
   if (a[1] != b[1])
      return (a[1] < b[1]) ? -1 : 1;
   if (a[0] != b[0])
      return (a[0] < b[0]) ? -1 : 1;
   return 0;
}

/* Where the hash is, or belongs. */
static uint32_t find_place(const replacement_set_t *set, const uint64_t hash[2], bool *found)
{
   uint32_t first = 0;
   uint32_t last  = set->count;

   *found = false;
   while (first < last)
   {
      const uint32_t middle = first + (last - first) / 2u;
      const int      order  = compare_hashes(set->items[middle].hash, hash);
      if (order == 0)
      {
         *found = true;
         return middle;
      }
      if (order < 0)
         first = middle + 1u;
      else
         last = middle;
   }
   return first;
}

static void free_set(replacement_set_t *set)
{
   uint32_t i;
   for (i = 0; i < set->count; i++)
   {
      free((void*)set->items[i].pixels);
      free(set->items[i].path);
   }
   free(set->items);
   memset(set, 0, sizeof(*set));
}

/* 16 digits */
static bool parse_hash(const char *text, uint64_t *value)
{
   unsigned i;
   *value = 0;
   for (i = 0; i < 16; i++)
   {
      const int digit = tolower((unsigned char)text[i]);
      if (!isxdigit(digit))
         return false;
      *value = (*value << 4) | (uint64_t)((digit <= '9') ? (digit - '0') : (digit - 'a' + 10));
   }
   return true;
}

/* vram-write-<upper half of the hash><lower half>.<type> */
static bool parse_name(const char *name, uint64_t hash[2])
{
   static const char *const types[4] = { "png", "jpg", "tga", "bmp" };
   unsigned i;

   if (strncasecmp(name, "vram-write-", 11) != 0 || !parse_hash(name + 11, &hash[1]) ||
         !parse_hash(name + 27, &hash[0]) || name[43] != '.')
      return false;
   for (i = 0; i < 4; i++)
      if (strcasecmp(name + 44, types[i]) == 0)
         return true;
   return false;
}

static void add_file(replacement_set_t *set, const char *path, const uint64_t hash[2])
{
   texture_replacement_t *item;
   bool                   found;
   uint32_t               place = find_place(set, hash, &found);

   if (found)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Duplicate VRAM write replacement: '%s' and '%s'",
            set->items[place].path, path);
      return;
   }
   if (set->count == set->capacity)
   {
      const uint32_t capacity = set->capacity ? set->capacity * 2u : 32u;
      if (!(item = (texture_replacement_t*)realloc(set->items, capacity * sizeof(*item))))
         return;
      set->items    = item;
      set->capacity = capacity;
   }
   item = &set->items[place];
   memmove(item + 1, item, (set->count - place) * sizeof(*item));
   memset(item, 0, sizeof(*item));
   item->hash[0] = hash[0];
   item->hash[1] = hash[1];
   if ((item->path = strdup(path)))
      set->count++;
   else
      memmove(item, item + 1, (set->count - place) * sizeof(*item));
}

/* In path, which has room for MAX_PATH_SIZE, and the directories in it. */
static void find_files(replacement_set_t *set, char *path)
{
   const size_t length = strlen(path);
   struct RDIR *dir    = retro_opendir(path);

   if (!dir)
      return;
   while (retro_readdir(dir))
   {
      const char *name = retro_dirent_get_name(dir);
      uint64_t    hash[2];

      if (name[0] == '.' || length + 1u + strlen(name) >= MAX_PATH_SIZE)
         continue;
      strcpy(path + length, PATH_DEFAULT_SLASH());
      strcpy(path + length + 1, name);
      if (retro_dirent_is_dir(dir, path))
         find_files(set, path);
      else if (parse_name(name, hash))
         add_file(set, path, hash);
      path[length] = '\0';
   }
   retro_closedir(dir);
}

static void load(texture_replacement_t *item)
{
   struct texture_image image;
   file_view_t          file;
   bool                 loaded = false;

   memset(&image, 0, sizeof(image));
   image.supports_rgba = true;
   if (file_view_open(&file, item->path))
   {
      loaded = file.size > 0 && image_texture_load_buffer(&image, image_texture_get_type(item->path),
            (void*)file.data, file.size);
      file_view_close(&file);
   }
   if (loaded && image.pixels && image.width != 0 && image.height != 0)
   {
      /* They are the decoder's, and ours to free. */
      item->pixels = image.pixels;
      item->width  = image.width;
      item->height = image.height;
      Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Loaded '%s': %ux%u", item->path, (unsigned)item->width,
            (unsigned)item->height);
      return;
   }
   if (loaded)
      image_texture_free(&image);
   item->load_failed = true;
   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to load '%s'", item->path);
}

static void load_all(void)
{
   uint32_t last_percent = ~0u;
   uint32_t i;
   for (i = 0; i < s_vram_writes.count; i++)
   {
      const uint32_t percent = (i * 100u) / s_vram_writes.count;
      if (percent != last_percent)
         host_show_progress("Preloading replacement textures...", i, s_vram_writes.count);
      last_percent = percent;
      if (!s_vram_writes.items[i].pixels && !s_vram_writes.items[i].load_failed)
         load(&s_vram_writes.items[i]);
   }
}

void texture_replacements_set_game(const char *code)
{
   if (strcmp(s_game, code) == 0 || strlen(code) >= sizeof(s_game))
      return;
   strcpy(s_game, code);
   texture_replacements_reload();
}

void texture_replacements_reload(void)
{
   static const char folder[] = "textures";
   replacement_set_t previous = s_vram_writes;
   char              path[MAX_PATH_SIZE];
   uint32_t          i;

   memset(&s_vram_writes, 0, sizeof(s_vram_writes));
   if (g_settings.enable_vram_write_replacements &&
         host_shader_cache_directory(path, sizeof(path) - sizeof(folder) - sizeof(s_game)))
   {
      strcat(path, folder);
      strcat(path, PATH_DEFAULT_SLASH());
      strcat(path, s_game);
      find_files(&s_vram_writes, path);
      Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Found %u replacement VRAM writes for '%s'",
            (unsigned)s_vram_writes.count, s_game);
   }

   /* What was loaded stays with the files that are still there. */
   for (i = 0; i < previous.count; i++)
   {
      texture_replacement_t *old = &previous.items[i];
      bool                   found;
      const uint32_t         place = find_place(&s_vram_writes, old->hash, &found);
      texture_replacement_t *item  = &s_vram_writes.items[place];
      if (!found || strcmp(item->path, old->path) != 0)
         continue;
      item->pixels      = old->pixels;
      item->width       = old->width;
      item->height      = old->height;
      item->load_failed = old->load_failed;
      old->pixels       = NULL;
   }
   free_set(&previous);

   if (g_settings.preload_textures)
      load_all();
}

void texture_replacements_shutdown(void)
{
   free_set(&s_vram_writes);
   s_game[0] = '\0';
}

const texture_replacement_t *texture_replacements_find(const void *pixels, uint32_t num_pixels)
{
   texture_replacement_t *item;
   uint64_t               hash[2];
   uint32_t               place;
   bool                   found;

   /* The hash takes a while for a large image. */
   if (s_vram_writes.count == 0)
      return NULL;
   xxh3_128(pixels, num_pixels * sizeof(uint16_t), 0, &hash[0], &hash[1]);
   place = find_place(&s_vram_writes, hash, &found);
   if (!found)
      return NULL;
   item = &s_vram_writes.items[place];
   if (!item->pixels && !item->load_failed)
      load(item);
   return item->pixels ? item : NULL;
}

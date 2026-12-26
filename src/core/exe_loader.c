#include "exe_loader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/deflate.h>
#include <file/file_path.h>
#include <retro_endianness.h>
#include <retro_miscellaneous.h>

#include "bios.h"
#include "bus.h"
#include "common/file_view.h"
#include "common/log.h"

/* A PS-EXE starts with a header of 2048 bytes. */
#define EXE_HEADER_SIZE       0x800
#define EXE_INITIAL_PC        0x10
#define EXE_INITIAL_GP        0x14
#define EXE_LOAD_ADDRESS      0x18
#define EXE_FILE_SIZE         0x1C /* without the header */
#define EXE_MEMFILL_START     0x28
#define EXE_MEMFILL_SIZE      0x2C
#define EXE_INITIAL_SP_BASE   0x30
#define EXE_INITIAL_SP_OFFSET 0x34
#define EXE_MARKER            0x4C

#define PSF_HEADER_SIZE       16
#define PSF_MAX_PROGRAM_SIZE  (2 * 1024 * 1024)
#define PSF_MAX_DEPTH         10 /* of libraries that need libraries */

static const char s_channel[] = "ExeLoader";

static uint32_t read_le32(const uint8_t *data)
{
   uint32_t value;
   memcpy(&value, data, sizeof(value));
   return retro_le_to_cpu32(value);
}

/* The file next to path that has this name. */
static void sibling_path(char *out, size_t size, const char *path, const char *name)
{
   const size_t directory = (size_t)(path_basename_nocompression(path) - path);
   strlcpy(out, path, MIN(size, directory + 1));
   strlcat(out, name, size);
}

/*
 * PS-EXE
 */

static DiscRegion exe_image_region(const uint8_t *image, size_t size)
{
   static const struct
   {
      const char *marker;
      DiscRegion  region;
   } regions[] = {
      {"Sony Computer Entertainment Inc. for North America area", DISC_REGION_NTSC_U},
      {"Sony Computer Entertainment Inc. for Japan area", DISC_REGION_NTSC_J},
      {"Sony Computer Entertainment Inc. for Europe area", DISC_REGION_PAL}
   };
   unsigned i;

   if (size >= EXE_HEADER_SIZE)
   {
      for (i = 0; i < sizeof(regions) / sizeof(regions[0]); i++)
      {
         if (memcmp(image + EXE_MARKER, regions[i].marker, strlen(regions[i].marker)) == 0)
            return regions[i].region;
      }
   }
   return DISC_REGION_OTHER;
}

static bool load_exe_image(const uint8_t *image, size_t size, bool patch_bios)
{
   uint32_t address, count, i;

   if (size < EXE_HEADER_SIZE || memcmp(image, "PS-X EXE", 8) != 0)
      return false;

   address = read_le32(image + EXE_MEMFILL_START) & ~(uint32_t)3;
   count   = read_le32(image + EXE_MEMFILL_SIZE) / 4;
   for (i = 0; i < count; i++)
      cpu_safe_write_memory_word(address + i * 4, 0);

   address = read_le32(image + EXE_LOAD_ADDRESS);
   count   = read_le32(image + EXE_FILE_SIZE);
   if (count > size - EXE_HEADER_SIZE)
      count = (uint32_t)(size - EXE_HEADER_SIZE);
   for (i = 0; i < count / 4; i++)
      cpu_safe_write_memory_word(address + i * 4, read_le32(image + EXE_HEADER_SIZE + i * 4));

   if (patch_bios)
   {
      const uint32_t sp = read_le32(image + EXE_INITIAL_SP_BASE) + read_le32(image + EXE_INITIAL_SP_OFFSET);
      if (!bios_patch_for_exe(g_bios, read_le32(image + EXE_INITIAL_PC), read_le32(image + EXE_INITIAL_GP), sp, sp))
         Log_Write(s_channel, "load_exe_image", LOGLEVEL_ERROR,
               "The BIOS cannot be made to start the program: this version of OpenBIOS is not known");
   }
   return true;
}

DiscRegion exe_region(const char *path)
{
   DiscRegion region = DISC_REGION_OTHER;
   file_view_t file;
   if (file_view_open(&file, path))
   {
      region = exe_image_region(file.data, file.size);
      file_view_close(&file);
   }
   return region;
}

static bool load_exe_file(const char *path)
{
   file_view_t file;
   bool result;

   if (!file_view_open(&file, path))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to open '%s'", path);
      return false;
   }

   result = load_exe_image(file.data, file.size, true);
   if (!result)
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "'%s' is not a valid PS-EXE", path);
   file_view_close(&file);
   return result;
}

bool exe_load(const char *path)
{
   char library[PATH_MAX_LENGTH];
   sibling_path(library, sizeof(library), path, "libps.exe");
   if (path_is_valid(library) && !load_exe_file(library))
      return false;
   return load_exe_file(path);
}

/*
 * PSF
 */

typedef struct psf
{
   file_view_t file;
   const char *tags; /* lines of name=value in the file, or NULL */
   const char *tags_end;
   uint8_t    *program; /* a PS-EXE */
   size_t      program_size;
} psf_t;

/* The first tag with this name; false if there is none or it does not fit. */
static bool psf_tag(const psf_t *psf, const char *name, char *value, size_t size)
{
   const size_t name_length = strlen(name);
   const char *p            = psf->tags;

   while (p < psf->tags_end)
   {
      const char *key, *key_end, *text;

      while (p < psf->tags_end && (uint8_t)*p <= 0x20)
         p++;
      key = p;
      while (p < psf->tags_end && *p != '=')
         p++;
      key_end = p;
      if (p < psf->tags_end)
         p++;
      text = p;
      while (p < psf->tags_end && *p != '\n')
         p++;

      if (name_length == (size_t)(key_end - key) && memcmp(key, name, name_length) == 0)
      {
         const size_t length = (size_t)(p - text);
         if (length >= size)
            return false;
         memcpy(value, text, length);
         value[length] = '\0';
         return true;
      }
   }
   return false;
}

static void psf_close(psf_t *psf)
{
   free(psf->program);
   file_view_close(&psf->file);
}

static bool psf_open(psf_t *psf, const char *path)
{
   const uint8_t *data;
   size_t size, reserved, compressed;
   void *inflater;
   int status;

   memset(psf, 0, sizeof(*psf));
   if (!file_view_open(&psf->file, path))
      return false;

   data = psf->file.data;
   size = psf->file.size;
   if (size < PSF_HEADER_SIZE || memcmp(data, "PSF\x01", 4) != 0)
      goto fail;

   reserved   = read_le32(data + 4);
   compressed = read_le32(data + 8);
   data      += PSF_HEADER_SIZE;
   size      -= PSF_HEADER_SIZE;
   if (compressed == 0 || reserved > size || compressed > size - reserved)
      goto fail;
   data      += reserved;
   size      -= reserved;

   /* zlib-wrapped, and done in one pass because the output is the largest a
    * program may be. */
   psf->program = (uint8_t*)malloc(PSF_MAX_PROGRAM_SIZE);
   inflater     = psf->program ? rinflate_new(15) : NULL;
   if (!inflater)
      goto fail;
   rinflate_set_in(inflater, data, compressed);
   rinflate_set_out(inflater, psf->program, PSF_MAX_PROGRAM_SIZE);
   status = rinflate_process(inflater, NULL, &psf->program_size);
   rinflate_free(inflater);
   if (status != RDEFLATE_PROCESS_END)
      goto fail;

   data += compressed;
   size -= compressed;
   if (size >= 5 && memcmp(data, "[TAG]", 5) == 0)
   {
      psf->tags     = (const char*)data + 5;
      psf->tags_end = (const char*)data + size;
   }
   return true;

fail:
   psf_close(psf);
   return false;
}

DiscRegion psf_region(const char *path)
{
   DiscRegion region;
   char refresh[16];
   psf_t psf;

   if (!psf_open(&psf, path))
      return DISC_REGION_OTHER;

   region = exe_image_region(psf.program, psf.program_size);
   /* The tag goes first. */
   if (psf_tag(&psf, "_region", refresh, sizeof(refresh)))
   {
      const int rate = atoi(refresh);
      if (rate == 60)
         region = DISC_REGION_NTSC_U;
      else if (rate == 50)
         region = DISC_REGION_PAL;
   }
   psf_close(&psf);
   return region;
}

/* Libraries first, so that what needs them overwrites them. Registers come
 * from the program, or from its first library if it has one. */
static bool load_psf_file(const char *path, bool use_registers, unsigned depth)
{
   psf_t psf;
   char name[PATH_MAX_LENGTH];
   char library[PATH_MAX_LENGTH];
   unsigned i;
   bool result = true;

   if (depth >= PSF_MAX_DEPTH || !psf_open(&psf, path))
      return false;

   if (psf_tag(&psf, "_lib", name, sizeof(name)))
   {
      sibling_path(library, sizeof(library), path, name);
      result = load_psf_file(library, depth == 0, depth + 1);
      if (depth == 0)
         use_registers = false;
   }

   result = result && load_exe_image(psf.program, psf.program_size, use_registers);

   for (i = 2; result; i++)
   {
      char tag[16];
      sprintf(tag, "_lib%u", i);
      if (!psf_tag(&psf, tag, name, sizeof(name)))
         break;
      sibling_path(library, sizeof(library), path, name);
      result = load_psf_file(library, false, depth + 1);
   }

   psf_close(&psf);
   return result;
}

bool psf_load(const char *path)
{
   return load_psf_file(path, true, 0);
}

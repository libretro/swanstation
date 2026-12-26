#include "bios.h"

#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <file/file_path.h>
#include <lrc_hash.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>

#include "common/log.h"
#include "settings.h"

#define BIOS_MAX_PATH 2048

#define ARRAY_COUNT(array) (sizeof(array) / sizeof((array)[0]))

/* OpenBIOS keeps changing, so it goes by its name in the image. */
static const char s_openbios_magic[8] = {'O', 'p', 'e', 'n', 'B', 'I', 'O', 'S'};
#define OPENBIOS_MAGIC_OFFSET 0x78

static const char s_channel[] = "BIOS";

static const bios_info_t s_openbios_info = {"OpenBIOS", CONSOLE_REGION_AUTO, false, {0}};

static const bios_info_t s_bios_infos[] = {
   {"SCPH-1000, DTL-H1000 (v1.0)", CONSOLE_REGION_NTSC_J, true,
      {0x23, 0x96, 0x65, 0xb1, 0xa3, 0xda, 0xde, 0x1b,
       0x5a, 0x52, 0xc0, 0x63, 0x38, 0x01, 0x10, 0x44}},
   {"SCPH-1001, 5003, DTL-H1201, H3001 (v2.2 12-04-95 A)", CONSOLE_REGION_NTSC_U, true,
      {0x92, 0x4e, 0x39, 0x2e, 0xd0, 0x55, 0x58, 0xff,
       0xdb, 0x11, 0x54, 0x08, 0xc2, 0x63, 0xdc, 0xcf}},
   {"SCPH-1002, DTL-H1002 (v2.0 05-10-95 E)", CONSOLE_REGION_PAL, true,
      {0x54, 0x84, 0x7e, 0x69, 0x34, 0x05, 0xff, 0xeb,
       0x03, 0x59, 0xc6, 0x28, 0x74, 0x34, 0xcb, 0xef}},
   {"SCPH-1002, DTL-H1102 (v2.1 07-17-95 E)", CONSOLE_REGION_PAL, true,
      {0x41, 0x7b, 0x34, 0x70, 0x63, 0x19, 0xda, 0x7c,
       0xf0, 0x01, 0xe7, 0x6e, 0x40, 0x13, 0x6c, 0x23}},
   {"SCPH-1002, DTL-H1202, H3002 (v2.2 12-04-95 E)", CONSOLE_REGION_PAL, true,
      {0xe2, 0x11, 0x0b, 0x8a, 0x2b, 0x97, 0xa8, 0xe0,
       0xb8, 0x57, 0xa4, 0x5d, 0x32, 0xf7, 0xe1, 0x87}},
   {"DTL-H1100 (v2.2 03-06-96 D)", CONSOLE_REGION_NTSC_J, true,
      {0xca, 0x5c, 0xfc, 0x32, 0x1f, 0x91, 0x67, 0x56,
       0xe3, 0xf0, 0xef, 0xfb, 0xfa, 0xeb, 0xa1, 0x3b}},
   {"SCPH-3000, DTL-H1000H (v1.1 01-22-95)", CONSOLE_REGION_NTSC_J, true,
      {0x84, 0x95, 0x15, 0x93, 0x91, 0x61, 0xe6, 0x2f,
       0x6b, 0x86, 0x6f, 0x68, 0x53, 0x00, 0x67, 0x80}},
   {"SCPH-1001, DTL-H1001 (v2.0 05-07-95 A)", CONSOLE_REGION_NTSC_U, true,
      {0xdc, 0x2b, 0x9b, 0xf8, 0xda, 0x62, 0xec, 0x93,
       0xe8, 0x68, 0xcf, 0xd2, 0x9f, 0x0d, 0x06, 0x7d}},
   {"SCPH-3500 (v2.1 07-17-95 J)", CONSOLE_REGION_NTSC_J, true,
      {0xcb, 0xa7, 0x33, 0xce, 0xef, 0xf5, 0xae, 0xf5,
       0xc3, 0x22, 0x54, 0xf1, 0xd6, 0x17, 0xfa, 0x62}},
   {"SCPH-1001, DTL-H1101 (v2.1 07-17-95 A)", CONSOLE_REGION_NTSC_U, true,
      {0xda, 0x27, 0xe8, 0xb6, 0xda, 0xb2, 0x42, 0xd8,
       0xf9, 0x1a, 0x9b, 0x25, 0xd8, 0x0c, 0x63, 0xb8}},
   {"SCPH-5000, DTL-H1200, H3000 (v2.2 12-04-95 J)", CONSOLE_REGION_NTSC_J, true,
      {0x57, 0xa0, 0x63, 0x03, 0xdf, 0xa9, 0xcf, 0x93,
       0x51, 0x22, 0x2d, 0xfc, 0xbb, 0x4a, 0x29, 0xd9}},
   {"SCPH-5500 (v3.0 09-09-96 J)", CONSOLE_REGION_NTSC_J, true,
      {0x8d, 0xd7, 0xd5, 0x29, 0x6a, 0x65, 0x0f, 0xac,
       0x73, 0x19, 0xbc, 0xe6, 0x65, 0xa6, 0xa5, 0x3c}},
   {"SCPH-5501, 5503, 7003 (v3.0 11-18-96 A)", CONSOLE_REGION_NTSC_U, true,
      {0x49, 0x0f, 0x66, 0x6e, 0x1a, 0xfb, 0x15, 0xb7,
       0x36, 0x2b, 0x40, 0x6e, 0xd1, 0xce, 0xa2, 0x46}},
   {"SCPH-5502, 5552 (v3.0 01-06-97 E)", CONSOLE_REGION_PAL, true,
      {0x32, 0x73, 0x6f, 0x17, 0x07, 0x9d, 0x0b, 0x2b,
       0x70, 0x24, 0x40, 0x7c, 0x39, 0xbd, 0x30, 0x50}},
   {"SCPH-7000, 7500, 9000 (v4.0 08-18-97 J)", CONSOLE_REGION_NTSC_J, true,
      {0x8e, 0x4c, 0x14, 0xf5, 0x67, 0x74, 0x5e, 0xff,
       0x2f, 0x04, 0x08, 0xc8, 0x12, 0x9f, 0x72, 0xa6}},
   {"SCPH-7000W (v4.1 11-14-97 A)", CONSOLE_REGION_NTSC_J, true,
      {0xb8, 0x4b, 0xe1, 0x39, 0xdb, 0x3e, 0xe6, 0xcb,
       0xd0, 0x75, 0x63, 0x0a, 0xa2, 0x0a, 0x65, 0x53}},
   {"SCPH-7001, 7501, 7503, 9001, 9003, 9903 (v4.1 12-16-97 A)", CONSOLE_REGION_NTSC_U, true,
      {0x1e, 0x68, 0xc2, 0x31, 0xd0, 0x89, 0x6b, 0x7e,
       0xad, 0xca, 0xd1, 0xd7, 0xd8, 0xe7, 0x61, 0x29}},
   {"SCPH-7002, 7502, 9002 (v4.1 12-16-97 E)", CONSOLE_REGION_PAL, true,
      {0xb9, 0xd9, 0xa0, 0x28, 0x6c, 0x33, 0xdc, 0x6b,
       0x72, 0x37, 0xbb, 0x13, 0xcd, 0x46, 0xfd, 0xee}},
   {"SCPH-100 (v4.3 03-11-00 J)", CONSOLE_REGION_NTSC_J, true,
      {0x8a, 0xbc, 0x1b, 0x54, 0x9a, 0x4a, 0x80, 0x95,
       0x4a, 0xdd, 0xc4, 0x8e, 0xf0, 0x2c, 0x45, 0x21}},
   {"SCPH-101 (v4.4 03-24-00 A)", CONSOLE_REGION_NTSC_U, true,
      {0x9a, 0x09, 0xab, 0x7e, 0x49, 0xb4, 0x22, 0xc0,
       0x07, 0xe6, 0xd5, 0x4d, 0x7c, 0x49, 0xb9, 0x65}},
   {"SCPH-101 (v4.5 05-25-00 A)", CONSOLE_REGION_NTSC_U, true,
      {0x6e, 0x37, 0x35, 0xff, 0x4c, 0x7d, 0xc8, 0x99,
       0xee, 0x98, 0x98, 0x13, 0x85, 0xf6, 0xf3, 0xd0}},
   {"SCPH-102 (v4.4 03-24-00 E)", CONSOLE_REGION_PAL, true,
      {0xb1, 0x0f, 0x5e, 0x0e, 0x3d, 0x9e, 0xb6, 0x0e,
       0x51, 0x59, 0x69, 0x06, 0x80, 0xb1, 0xe7, 0x74}},
   {"SCPH-102 (v4.5 05-25-00 E)", CONSOLE_REGION_PAL, true,
      {0xde, 0x93, 0xca, 0xec, 0x13, 0xd1, 0xa1, 0x41,
       0xa4, 0x0a, 0x79, 0xf5, 0xc8, 0x61, 0x68, 0xd6}},
   {"PSP, SCPH-1000R (v4.5 05-25-00 J)", CONSOLE_REGION_AUTO, true,
      {0xc5, 0x3c, 0xa5, 0x90, 0x89, 0x36, 0xd4, 0x12,
       0x33, 0x17, 0x90, 0xf4, 0x42, 0x6c, 0x6c, 0x33}},
   {"SCPH-1000R (v4.5 05-25-00 J)", CONSOLE_REGION_NTSC_J, true,
      {0x47, 0x6d, 0x68, 0xa9, 0x4c, 0xce, 0xc3, 0xb9,
       0xc8, 0x30, 0x3b, 0xbd, 0x1d, 0xaf, 0x28, 0x10}},
   {"PS3 (v5.0 06-23-03 A)", CONSOLE_REGION_AUTO, false,
      {0xc0, 0x2a, 0x6f, 0xbb, 0x1b, 0x27, 0x35, 0x9f,
       0x84, 0xe9, 0x2f, 0xae, 0x8b, 0xc2, 0x13, 0x16}},
   {"PS3 (v5.0 06-23-03 A)", CONSOLE_REGION_AUTO, false,
      {0x81, 0xbb, 0xe6, 0x0b, 0xa7, 0xa3, 0xd1, 0xce,
       0xa1, 0xd4, 0x8c, 0x14, 0xcb, 0xcc, 0x64, 0x7b}}
};

bool bios_load_image(const char *path, uint8_t *image)
{
   int64_t size;
   bool result = false;
   RFILE *file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);

   if (!file)
      return false;

   size = filestream_get_size(file);
   if (size == BIOS_SIZE || size == BIOS_SIZE_PS2 || size == BIOS_SIZE_PS3)
      result = filestream_read(file, image, BIOS_SIZE) == BIOS_SIZE;
   filestream_close(file);
   return result;
}

static const bios_info_t *info_for_hash(const uint8_t *image)
{
   MD5_CTX digest;
   uint8_t hash[16];
   unsigned i;

   MD5_Init(&digest);
   MD5_Update(&digest, image, BIOS_SIZE);
   MD5_Final(hash, &digest);

   for (i = 0; i < ARRAY_COUNT(s_bios_infos); i++)
   {
      if (memcmp(s_bios_infos[i].hash, hash, sizeof(hash)) == 0)
         return &s_bios_infos[i];
   }
   return NULL;
}

static bool is_openbios(const uint8_t *image)
{
   return memcmp(image + OPENBIOS_MAGIC_OFFSET, s_openbios_magic, sizeof(s_openbios_magic)) == 0;
}

const bios_info_t *bios_info(const uint8_t *image)
{
   if (is_openbios(image))
      return &s_openbios_info;
   return info_for_hash(image);
}

bool bios_find_image(ConsoleRegion region, const char *directory, uint8_t *image)
{
   char               path[BIOS_MAX_PATH];
   const char        *region_name   = settings_console_region_display_name(region);
   const bios_info_t *fallback_info = NULL; /* of another region */
   char              *fallback      = NULL;
   RDIR              *dir           = retro_opendir_include_hidden(directory, true);

   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Searching for a %s BIOS in '%s'...", region_name, directory);

   while (dir && retro_readdir(dir))
   {
      const bios_info_t *info;
      const char        *name = retro_dirent_get_name(dir);

      /* A path that is cut off names another file, and is not one of the right size. */
      fill_pathname_join_special(path, directory, name, sizeof(path));
      if (retro_dirent_is_dir(dir, path) || !bios_load_image(path, image) || !(info = bios_info(image)))
         continue;

      if (info->region == CONSOLE_REGION_AUTO || info->region == region)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Using BIOS '%s': %s", name, info->description);
         retro_closedir(dir);
         free(fallback);
         return true;
      }
      if (!fallback && (fallback = strdup(path)) != NULL)
         fallback_info = info;
   }
   if (dir)
      retro_closedir(dir);

   /* Others may have been read over it. */
   if (!fallback || !bios_load_image(fallback, image))
   {
      free(fallback);
      Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "No BIOS image found for %s region", region_name);
      return false;
   }
   Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Falling back to possibly-incompatible image '%s': %s", fallback,
         fallback_info->description);
   free(fallback);
   return true;
}

static uint32_t read_instruction(const uint8_t *image, uint32_t offset)
{
   uint32_t instruction;
   memcpy(&instruction, image + offset, sizeof(instruction));
   return instruction;
}

static void patch(uint8_t *image, uint32_t address, uint32_t instruction)
{
   memcpy(image + (address & BIOS_MASK), &instruction, sizeof(instruction));
}

/* OpenBIOS starts its shell in a function that copies it to RAM and ends in a
 * jump there. That is not at the same place in every version. 0: it is not
 * there. */
static uint32_t openbios_shell_function(const uint8_t *image)
{
   static const uint32_t jr_ra = 0x03E00008;
   uint32_t offset, i;

   if (!is_openbios(image))
      return 0;

   for (i = 0; i < BIOS_SIZE - 4; i += 4)
   {
      const uint32_t load = read_instruction(image, i);
      const uint32_t rt   = (load >> 16) & 31;

      /* lui rt, 8003h; jr rt */
      if ((load & 0xFFE0FFFFu) != 0x3C008003u || read_instruction(image, i + 4) != ((rt << 21) | 8))
         continue;

      /* It starts after the return of the one before. */
      for (offset = i; offset >= 8; offset -= 4)
      {
         if (read_instruction(image, offset - 8) == jr_ra)
            return offset;
      }
   }
   return 0;
}

/* Returns from what starts the shell. */
static void patch_return(uint8_t *image, uint32_t address)
{
   patch(image, address, 0x3C011F80);      /* lui at, 1f80 */
   patch(image, address + 4, 0x3C0A0300);  /* lui t2, 0300h */
   patch(image, address + 8, 0xAC2A1814);  /* sw t2, 1814h(at) ; turn the display on */
   patch(image, address + 12, 0x03E00008); /* jr ra */
   patch(image, address + 16, 0x00000000); /* nop */
}

bool bios_patch_fast_boot(uint8_t *image)
{
   const bios_info_t *info     = bios_info(image);
   const uint32_t     openbios = openbios_shell_function(image);

   if (openbios)
   {
      patch_return(image, openbios);
      return true;
   }
   if (!info || !info->patch_compatible)
      return false;

   /* The shell goes straight back to the bootstrap. */
   patch_return(image, 0x1FC18000);
   return true;
}

bool bios_patch_for_exe(uint8_t *image, uint32_t pc, uint32_t gp, uint32_t sp, uint32_t fp)
{
   uint32_t address = 0xBFC06FF0;

   if (is_openbios(image) && !(address = openbios_shell_function(image)))
      return false;

   /* pc comes first, it cannot be loaded in the delay slot. */
   patch(image, address, 0x3C080000 | (pc >> 16));                /* lui t0, pc >> 16 */
   patch(image, address + 4, 0x35080000 | (pc & 0xFFFF));         /* ori t0, t0, pc & FFFFh */
   patch(image, address + 8, 0x3C1C0000 | (gp >> 16));            /* lui gp, gp >> 16 */
   patch(image, address + 12, 0x379C0000 | (gp & 0xFFFF));        /* ori gp, gp, gp & FFFFh */
   patch(image, address + 16, sp ? (0x3C1D0000 | (sp >> 16)) : 0);    /* lui sp, sp >> 16 */
   patch(image, address + 20, sp ? (0x37BD0000 | (sp & 0xFFFF)) : 0); /* ori sp, sp, sp & FFFFh */
   patch(image, address + 24, fp ? (0x3C1E0000 | (fp >> 16)) : 0);    /* lui fp, fp >> 16 */
   patch(image, address + 28, 0x01000008);                            /* jr t0 */
   patch(image, address + 32, fp ? (0x37DE0000 | (fp & 0xFFFF)) : 0); /* ori fp, fp, fp & FFFFh */
   return true;
}

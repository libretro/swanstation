#include "iso_reader.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"

/* Where the root directory's record is in the primary volume descriptor. */
#define ISO_PVD_ROOT_DIRECTORY 156

/* A directory record: its fixed part, and the offsets used from it. Multi-byte values are
 * stored in both byte orders; the little-endian copy comes first. */
#define ISO_DE_SIZE            33
#define ISO_DE_LENGTH          0
#define ISO_DE_LOCATION        2
#define ISO_DE_DATA_LENGTH     10
#define ISO_DE_FLAGS           25
#define ISO_DE_FILENAME_LENGTH 32

#define ISO_DE_FLAG_DIRECTORY  (1 << 1)

/* Directories nested deeper than this are not followed. */
#define ISO_MAX_DEPTH          32

typedef struct iso_entry
{
   uint32_t location;
   uint32_t length;
   uint8_t  flags;
} iso_entry_t;

static const char s_channel[] = "ISOReader";

static uint32_t iso_le32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void iso_entry_from_record(iso_entry_t *entry, const uint8_t *de)
{
   entry->location = iso_le32(&de[ISO_DE_LOCATION]);
   entry->length   = iso_le32(&de[ISO_DE_DATA_LENGTH]);
   entry->flags    = de[ISO_DE_FLAGS];
}

static bool iso_names_equal(const uint8_t *a, const char *b, uint32_t length)
{
   uint32_t i;
   for (i = 0; i < length && a[i] != '\0' && b[i] != '\0'; i++)
   {
      if (tolower(a[i]) != tolower((unsigned char)b[i]))
         return false;
   }
   return true;
}

bool iso_reader_open(iso_reader_t *iso, cd_image_t *image, uint32_t track_number)
{
   unsigned i;

   iso->image        = image;
   iso->track_number = track_number;

   /* Volume descriptors start at sector 16; the primary one has type 1. */
   if (!cd_image_seek_track(image, track_number, 16))
      return false;

   for (i = 0; i < 256; i++)
   {
      if (cd_image_read_data(image, 1, iso->pvd) != 1)
         return false;
      if (iso->pvd[0] == 1)
         return true;
   }

   Log_Write(s_channel, "ReadPVD", LOGLEVEL_ERROR, "PVD not found");
   return false;
}

static bool iso_locate_file(iso_reader_t *iso, const char *path, iso_entry_t *entry)
{
   uint8_t  raw_sector[CD_RAW_SECTOR_SIZE];
   unsigned depth;

   iso_entry_from_record(entry, &iso->pvd[ISO_PVD_ROOT_DIRECTORY]);
   if (*path == '\0' || strcmp(path, "/") == 0)
      return true;

   /* One directory per component of the path, from the root down. */
   for (depth = 0; depth < ISO_MAX_DEPTH; depth++)
   {
      const char *component;
      uint32_t    component_length = 0;
      uint32_t    num_sectors, i;
      bool        found = false;

      if (entry->length == 0)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Directory entry record size 0 while looking for '%s'",
               path);
         return false;
      }

      while (*path == '/' || *path == '\\')
         path++;
      component = path;
      while (*path != '\0' && *path != '/' && *path != '\\')
      {
         component_length++;
         path++;
      }

      num_sectors = (entry->length + (ISO_SECTOR_SIZE - 1)) / ISO_SECTOR_SIZE;
      if (!cd_image_seek_track(iso->image, iso->track_number, entry->location))
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Seek to LBA %u failed", entry->location);
         return false;
      }

      for (i = 0; i < num_sectors && !found; i++)
      {
         const uint8_t *sector = cd_image_lend_data(iso->image, raw_sector);
         uint32_t       offset = 0;

         if (!sector)
         {
            Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to read LBA %u", entry->location + i);
            return false;
         }

         while ((offset + ISO_DE_SIZE) < ISO_SECTOR_SIZE)
         {
            const uint8_t *de              = &sector[offset];
            const uint8_t *name            = de + ISO_DE_SIZE;
            const uint32_t entry_length    = de[ISO_DE_LENGTH];
            const uint32_t filename_length = de[ISO_DE_FILENAME_LENGTH];

            if ((offset + entry_length) > ISO_SECTOR_SIZE || entry_length < ISO_DE_SIZE
                  || filename_length > (entry_length - ISO_DE_SIZE))
               break;
            offset += entry_length;

            /* The directory itself and its parent. */
            if (filename_length == 1 && (name[0] == 0 || name[0] == 1))
               continue;
            if (filename_length < component_length)
               continue;

            if (de[ISO_DE_FLAGS] & ISO_DE_FLAG_DIRECTORY)
            {
               /* Directories carry no version, so the lengths have to agree. */
               if (filename_length != component_length || !iso_names_equal(name, component, component_length))
                  continue;
            }
            else if (!iso_names_equal(name, component, component_length) || filename_length == component_length
                  || name[component_length] != ';')
               continue;

            iso_entry_from_record(entry, de);
            found = true;
            break;
         }
      }

      if (!found)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Path component '%.*s' not found", (int)component_length,
               component);
         return false;
      }

      if (*path == '\0')
         return true;

      if (!(entry->flags & ISO_DE_FLAG_DIRECTORY))
      {
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Looking for directory but got file");
         return false;
      }
   }

   return false;
}

bool iso_reader_read_file(iso_reader_t *iso, const char *path, uint8_t **data, uint32_t *size)
{
   iso_entry_t entry;
   uint32_t    num_sectors;
   uint8_t    *buffer;

   *data = NULL;
   *size = 0;

   if (!iso_locate_file(iso, path, &entry))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "File not found: '%s'", path);
      return false;
   }
   if (entry.flags & ISO_DE_FLAG_DIRECTORY)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "File is a directory: '%s'", path);
      return false;
   }

   if (!cd_image_seek_track(iso->image, iso->track_number, entry.location))
      return false;
   if (entry.length == 0)
      return true;

   /* Read a whole sector at a time, straight into the buffer handed back. */
   num_sectors = (entry.length + (ISO_SECTOR_SIZE - 1)) / ISO_SECTOR_SIZE;
   if (num_sectors > iso->image->lba_count || !(buffer = (uint8_t*)malloc((size_t)num_sectors * ISO_SECTOR_SIZE)))
      return false;

   if (cd_image_read_data(iso->image, num_sectors, buffer) != num_sectors)
   {
      free(buffer);
      return false;
   }

   *data = buffer;
   *size = entry.length;
   return true;
}

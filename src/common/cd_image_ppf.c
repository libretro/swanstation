#include "cd_image.h"

#include <stdlib.h>
#include <string.h>

#include "log.h"

#define PPF_DESC_SIZE       50
#define PPF_BLOCKCHECK_SIZE 1024

typedef struct cd_image_ppf
{
   cd_image_t  base;
   cd_image_t *parent;
   /* Patched sectors, ordered by sector number; sector i's data is the i'th added. */
   uint32_t   *sectors;
   uint32_t   *slots;
   uint8_t    *data;
   uint32_t    num_sectors;
   uint32_t    capacity;
   /* Where the patch's sector 0 is on the disc: past the pregap of a data track. */
   uint32_t    replacement_offset;
} cd_image_ppf_t;

static const char s_channel[] = "CDImagePPF";

static uint32_t ppf_read_le32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Position of the sector in the ordered list, or of the first one after it. */
static uint32_t ppf_lower_bound(const cd_image_ppf_t *ppf, uint32_t sector)
{
   uint32_t lo = 0;
   uint32_t hi = ppf->num_sectors;

   while (lo < hi)
   {
      const uint32_t mid = lo + ((hi - lo) >> 1);
      if (ppf->sectors[mid] < sector)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo;
}

static bool ppf_add_patch(cd_image_ppf_t *ppf, uint64_t offset, const uint8_t *patch, uint32_t patch_size)
{
   while (patch_size > 0)
   {
      const uint32_t sector_index   = (uint32_t)(offset / CD_RAW_SECTOR_SIZE) + ppf->replacement_offset;
      const uint32_t sector_offset  = (uint32_t)(offset % CD_RAW_SECTOR_SIZE);
      const uint32_t room           = CD_RAW_SECTOR_SIZE - sector_offset;
      const uint32_t bytes_to_patch = (patch_size < room) ? patch_size : room;
      uint32_t       pos;

      if (sector_index >= ppf->parent->lba_count)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Sector %u in patch is out of range", sector_index);
         return false;
      }

      /* Patches mostly come in ascending order. */
      if (ppf->num_sectors > 0 && ppf->sectors[ppf->num_sectors - 1] < sector_index)
         pos = ppf->num_sectors;
      else
         pos = ppf_lower_bound(ppf, sector_index);

      if (pos == ppf->num_sectors || ppf->sectors[pos] != sector_index)
      {
         /* First patch to this sector: start from the parent's copy of it. */
         if (ppf->num_sectors == ppf->capacity)
         {
            const uint32_t capacity = ppf->capacity ? ppf->capacity * 2 : 64;
            uint32_t      *sectors  = (uint32_t*)realloc(ppf->sectors, capacity * sizeof(uint32_t));
            uint32_t      *slots;
            uint8_t       *data;

            if (!sectors)
               return false;
            ppf->sectors = sectors;
            if (!(slots = (uint32_t*)realloc(ppf->slots, capacity * sizeof(uint32_t))))
               return false;
            ppf->slots = slots;
            if (!(data = (uint8_t*)realloc(ppf->data, (size_t)capacity * CD_RAW_SECTOR_SIZE)))
               return false;
            ppf->data     = data;
            ppf->capacity = capacity;
         }

         if (!cd_image_seek(ppf->parent, sector_index)
               || !cd_image_read_raw_sector(ppf->parent, &ppf->data[(size_t)ppf->num_sectors * CD_RAW_SECTOR_SIZE], NULL))
         {
            Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to read sector %u from parent image",
                  sector_index);
            return false;
         }

         memmove(&ppf->sectors[pos + 1], &ppf->sectors[pos], (ppf->num_sectors - pos) * sizeof(uint32_t));
         memmove(&ppf->slots[pos + 1], &ppf->slots[pos], (ppf->num_sectors - pos) * sizeof(uint32_t));
         ppf->sectors[pos] = sector_index;
         ppf->slots[pos]   = ppf->num_sectors++;
      }

      memcpy(&ppf->data[(size_t)ppf->slots[pos] * CD_RAW_SECTOR_SIZE + sector_offset], patch, bytes_to_patch);
      offset     += bytes_to_patch;
      patch      += bytes_to_patch;
      patch_size -= bytes_to_patch;
   }

   return true;
}

/* The entries that make up the rest of a patch: an offset of offset_size bytes, a length byte and
 * that many bytes of data. */
static bool ppf_read_entries(cd_image_ppf_t *ppf, const uint8_t *data, uint32_t pos, uint32_t count,
      uint32_t offset_size)
{
   while (count > 0)
   {
      uint64_t offset;
      uint32_t chunk_size;

      if (count < offset_size + 1)
      {
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Incomplete ppf");
         return false;
      }

      offset = ppf_read_le32(&data[pos]);
      if (offset_size == 8)
         offset |= (uint64_t)ppf_read_le32(&data[pos + 4]) << 32;
      chunk_size = data[pos + offset_size];
      pos       += offset_size + 1;
      count     -= offset_size + 1;

      if (count < chunk_size)
      {
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to read patch data");
         return false;
      }
      if (!ppf_add_patch(ppf, offset, &data[pos], chunk_size))
         return false;

      pos   += chunk_size;
      count -= chunk_size;
   }

   return true;
}

/* Length of the file_id.diz text at the end of the patch, 0 when there is none. */
static uint32_t ppf_read_file_id_diz(const uint8_t *data, uint32_t len, uint32_t version)
{
   const uint32_t lenidx = (version == 2) ? 4 : 2;
   uint32_t       dlen;

   if (len < (lenidx + 4))
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING, "Failed to read diz magic");
      return 0;
   }
   if (memcmp(&data[len - (lenidx + 4)], ".DIZ", 4) != 0)
      return 0;

   dlen = (uint32_t)data[len - lenidx] | ((uint32_t)data[len - lenidx + 1] << 8);
   if (lenidx == 4)
      dlen |= ((uint32_t)data[len - 2] << 16) | ((uint32_t)data[len - 1] << 24);

   if (dlen > len || (lenidx + 16 + dlen) > len)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING, "diz length out of range");
      return 0;
   }

   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "File_Id.diz: %.*s", (int)dlen,
         (const char*)&data[len - (lenidx + 16 + dlen)]);
   return dlen;
}

static bool ppf_read_patch(cd_image_ppf_t *ppf, const uint8_t *data, uint32_t len)
{
   const uint32_t magic = ppf_read_le32(data);
   uint32_t       version, pos, count, idlen, offset_size = 4;

   if (magic == 0x33465050)
      version = 3;
   else if (magic == 0x32465050)
      version = 2;
   else if (magic == 0x31465050)
      version = 1;
   else
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unknown PPF magic %08X", magic);
      return false;
   }

   if (len < ((version == 1) ? 56u : (version == 2) ? 1084u : 59u))
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid ppf file");
      return false;
   }

   if (version == 1)
   {
      pos   = 56;
      count = len - 56;
      if (count == 0)
         return false;
   }
   else
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Patch description: %.*s", PPF_DESC_SIZE,
            (const char*)&data[6]);
      idlen = ppf_read_file_id_diz(data, len, version);

      if (version == 2)
      {
         /* The patch carries a block of the image it was made for. */
         const uint32_t blockcheck_sector = 16 + ppf->replacement_offset;
         uint8_t        src_sector[CD_RAW_SECTOR_SIZE];

         if (!cd_image_seek(ppf->parent, blockcheck_sector) || !cd_image_read_raw_sector(ppf->parent, src_sector, NULL))
            Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Failed to read blockcheck sector %u",
                  blockcheck_sector);
         else if (memcmp(&src_sector[32], &data[60], PPF_BLOCKCHECK_SIZE) != 0)
            Log_Write(s_channel, s_channel, LOGLEVEL_WARNING,
                  "Blockcheck failed. The patch may not apply correctly.");

         pos   = 1084;
         count = len - 1084;
         if (idlen > 0)
         {
            if ((idlen + 38) > count)
            {
               Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "File is too short (diz)");
               return false;
            }
            count -= idlen + 38;
         }
         if (count == 0)
            return false;
      }
      else
      {
         offset_size = 8;
         pos         = data[57] ? 1084 : 60;
         if (pos >= len)
         {
            Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "File is too short");
            return false;
         }
         count = len - pos;
         if (idlen > 0)
         {
            if (count < (idlen + 18 + 16 + 2))
            {
               Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "File is too short (diz)");
               return false;
            }
            count -= idlen + 18 + 16 + 2;
         }
      }
   }

   if (!ppf_read_entries(ppf, data, pos, count, offset_size))
      return false;

   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Loaded %u replacement sectors from version %u PPF",
         ppf->num_sectors, version);
   return true;
}

static void cd_image_ppf_destroy(cd_image_t *image)
{
   cd_image_ppf_t *ppf = (cd_image_ppf_t*)image;

   cd_image_destroy(ppf->parent);
   free(ppf->sectors);
   free(ppf->slots);
   free(ppf->data);
}

static bool cd_image_ppf_read_sector(cd_image_t *image, void *buffer, const cd_index_t *index, cd_lba_t lba_in_index)
{
   const cd_image_ppf_t *ppf    = (const cd_image_ppf_t*)image;
   const uint32_t        sector = index->start_lba_on_disc + lba_in_index;
   const uint32_t        pos    = ppf_lower_bound(ppf, sector);

   if (pos == ppf->num_sectors || ppf->sectors[pos] != sector)
      return ppf->parent->vt->read_sector_from_index(ppf->parent, buffer, index, lba_in_index);

   memcpy(buffer, &ppf->data[(size_t)ppf->slots[pos] * CD_RAW_SECTOR_SIZE], CD_RAW_SECTOR_SIZE);
   return true;
}

static const uint8_t *cd_image_ppf_lend_sector(cd_image_t *image, const cd_index_t *index, cd_lba_t lba_in_index)
{
   const cd_image_ppf_t *ppf    = (const cd_image_ppf_t*)image;
   const uint32_t        sector = index->start_lba_on_disc + lba_in_index;
   const uint32_t        pos    = ppf_lower_bound(ppf, sector);

   if (pos < ppf->num_sectors && ppf->sectors[pos] == sector)
      return &ppf->data[(size_t)ppf->slots[pos] * CD_RAW_SECTOR_SIZE];
   return ppf->parent->vt->lend_sector ? ppf->parent->vt->lend_sector(ppf->parent, index, lba_in_index) : NULL;
}

static bool cd_image_ppf_read_subchannel_q(cd_image_t *image, cd_subchannel_q_t *subq, const cd_index_t *index,
      cd_lba_t lba_in_index)
{
   cd_image_t *parent = ((cd_image_ppf_t*)image)->parent;
   if (parent->vt->read_subchannel_q)
      return parent->vt->read_subchannel_q(parent, subq, index, lba_in_index);
   return cd_image_default_read_subchannel_q(parent, subq, index, lba_in_index);
}

static size_t cd_image_ppf_get_metadata(const cd_image_t *image, const char *type, char *out, size_t out_size)
{
   return cd_image_get_metadata(((const cd_image_ppf_t*)image)->parent, type, out, out_size);
}

/* A patched image is a single disc: only the parent's current one. */
static size_t cd_image_ppf_get_sub_image_metadata(const cd_image_t *image, uint32_t index, const char *type,
      char *out, size_t out_size)
{
   if (index != 0)
      return 0;
   return cd_image_get_sub_image_metadata(((const cd_image_ppf_t*)image)->parent, index, type, out, out_size);
}

static const cd_image_vtable_t s_ppf_vtable = {
   cd_image_ppf_destroy, cd_image_ppf_read_sector, cd_image_ppf_read_subchannel_q,
   cd_image_ppf_get_metadata, NULL, NULL, NULL, cd_image_ppf_get_sub_image_metadata,
   NULL, cd_image_ppf_lend_sector
};

cd_image_t *cd_image_overlay_ppf_patch(const char *filename, cd_image_t *parent)
{
   cd_image_ppf_t *ppf     = (cd_image_ppf_t*)cd_image_alloc(sizeof(*ppf), &s_ppf_vtable, 0);
   void           *data    = NULL;
   int64_t         size    = 0;
   RFILE          *mapping = NULL;
   bool            ok      = false;

   if (!ppf)
   {
      cd_image_destroy(parent);
      return NULL;
   }
   ppf->parent = parent;

   /* A patch is thousands of short entries, parsed where the file is. */
   if (!filestream_read_file_or_map(filename, &data, &size, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS, &mapping))
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to read '%s'", filename);
   else
   {
      if (!data || size < 4 || (uint64_t)size > 0xFFFFFFFFu)
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid ppf file '%s'", filename);
      else
      {
         if (parent->num_tracks > 0 && parent->tracks[0].mode != CD_TRACK_AUDIO && parent->num_indices > 1)
            ppf->replacement_offset = parent->indices[1].start_lba_on_disc;

         ok = cd_image_copy_toc(&ppf->base, parent)
            && cd_image_set_filename(&ppf->base, parent->filename ? parent->filename : "")
            && ppf_read_patch(ppf, (const uint8_t*)data, (uint32_t)size);
      }
      if (mapping)
         filestream_close(mapping);
      else
         free(data);
   }

   if (ok && cd_image_seek_track(&ppf->base, 1, 0))
      return &ppf->base;

   cd_image_destroy(&ppf->base);
   return NULL;
}

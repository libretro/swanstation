#include "cd_image.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"

/* Sector reconstruction after unecm.c by Neill Corlett (c) 2002, GPL licensed. */

#define ECM_TYPE_RAW         0
#define ECM_TYPE_MODE1       1
#define ECM_TYPE_MODE2_FORM1 2
#define ECM_TYPE_MODE2_FORM2 3

/* Bytes of headers scanned per read when the file is not mapped. */
#define ECM_SCAN_BLOCK_SIZE  (256 * 1024)

/* A read starts at most one sector before the one wanted and ends at most one chunk past it. */
#define ECM_CHUNK_BUFFER_SIZE (CD_RAW_SECTOR_SIZE * 4)

/* One stretch of the disc and where its data is in the file. */
typedef struct ecm_entry
{
   uint32_t disc_offset;
   uint32_t file_offset;
   uint16_t chunk_size;
   uint8_t  type;
} ecm_entry_t;

typedef struct cd_image_ecm
{
   cd_image_t      base;
   cd_image_file_t file;
   /* Ordered by disc offset. */
   ecm_entry_t    *entries;
   uint32_t        num_entries;
   uint32_t        chunk_start;
   uint32_t        chunk_length;
   uint8_t         chunk_buffer[ECM_CHUNK_BUFFER_SIZE];
} cd_image_ecm_t;

/* Reads the chunk headers of a file front to back: out of its mapping where there is one, in
 * large blocks otherwise, so that skipping a payload is arithmetic and not a seek. */
typedef struct ecm_scanner
{
   RFILE         *fp;
   const uint8_t *map;
   uint8_t       *block;
   int64_t        file_size;
   int64_t        block_base;
   uint32_t       block_length;
} ecm_scanner_t;

static const char s_channel[] = "CDImageEcm";

/* Stored bytes per sector of each type, and the bytes of disc each gives. */
static const uint16_t s_sector_sizes[4] = {0x930, 0x803, 0x804, 0x918};
static const uint16_t s_chunk_sizes[4]  = {0, 2352, 2336, 2336};

static uint8_t  s_ecc_f_lut[256];
static uint8_t  s_ecc_b_lut[256];
static uint32_t s_edc_lut[256];
static bool     s_luts_ready;

static void ecm_init_luts(void)
{
   uint32_t i, k;

   if (s_luts_ready)
      return;

   for (i = 0; i < 256; i++)
   {
      const uint32_t j   = (i << 1) ^ ((i & 0x80) ? 0x11D : 0);
      uint32_t       edc = i;

      s_ecc_f_lut[i]            = (uint8_t)j;
      s_ecc_b_lut[(i ^ j) & 0xFF] = (uint8_t)i;
      for (k = 0; k < 8; k++)
         edc = (edc >> 1) ^ ((edc & 1) ? 0xD8018001u : 0);
      s_edc_lut[i] = edc;
   }
   s_luts_ready = true;
}

static void ecm_edc_compute(const uint8_t *src, uint32_t size, uint8_t *dest)
{
   uint32_t edc = 0;

   while (size--)
      edc = (edc >> 8) ^ s_edc_lut[(edc ^ (*src++)) & 0xFF];

   dest[0] = (uint8_t)(edc >> 0);
   dest[1] = (uint8_t)(edc >> 8);
   dest[2] = (uint8_t)(edc >> 16);
   dest[3] = (uint8_t)(edc >> 24);
}

/* ECC of a block: used for both the P and the Q codes. */
static void ecm_ecc_compute(const uint8_t *src, uint32_t major_count, uint32_t minor_count, uint32_t major_mult,
      uint32_t minor_inc, uint8_t *dest)
{
   const uint32_t size = major_count * minor_count;
   uint32_t       major, minor;

   for (major = 0; major < major_count; major++)
   {
      uint32_t index = (major >> 1) * major_mult + (major & 1);
      uint8_t  ecc_a = 0;
      uint8_t  ecc_b = 0;

      for (minor = 0; minor < minor_count; minor++)
      {
         const uint8_t temp = src[index];
         index += minor_inc;
         if (index >= size)
            index -= size;
         ecc_a ^= temp;
         ecc_b ^= temp;
         ecc_a  = s_ecc_f_lut[ecc_a];
      }

      ecc_a                     = s_ecc_b_lut[s_ecc_f_lut[ecc_a] ^ ecc_b];
      dest[major]               = ecc_a;
      dest[major + major_count] = ecc_a ^ ecc_b;
   }
}

/* P and Q codes of a sector; Mode 2 computes them with the address zeroed. */
static void ecm_ecc_generate(uint8_t *sector, bool zero_address)
{
   uint8_t address[4];

   if (zero_address)
   {
      memcpy(address, sector + 12, 4);
      memset(sector + 12, 0, 4);
   }

   ecm_ecc_compute(sector + 0xC, 86, 24, 2, 86, sector + 0x81C);
   ecm_ecc_compute(sector + 0xC, 52, 43, 86, 88, sector + 0x8C8);

   if (zero_address)
      memcpy(sector + 12, address, 4);
}

/* The byte at this offset of the file, or -1 past its end or when a read fails. */
static int ecm_scanner_get_byte(ecm_scanner_t *scan, int64_t offset)
{
   if (offset < 0 || offset >= scan->file_size)
      return -1;
   if (scan->map)
      return scan->map[offset];

   if (offset < scan->block_base || offset >= (scan->block_base + (int64_t)scan->block_length))
   {
      int64_t nread;

      if (!scan->block && !(scan->block = (uint8_t*)malloc(ECM_SCAN_BLOCK_SIZE)))
         return -1;
      if (filestream_seek(scan->fp, offset, RETRO_VFS_SEEK_POSITION_START) != 0)
         return -1;
      nread = filestream_read(scan->fp, scan->block, ECM_SCAN_BLOCK_SIZE);
      if (nread <= 0)
         return -1;
      scan->block_base   = offset;
      scan->block_length = (uint32_t)nread;
   }

   return scan->block[(size_t)(offset - scan->block_base)];
}

static bool ecm_add_entry(cd_image_ecm_t *ecm, uint32_t *capacity, uint32_t disc_offset, int64_t file_offset,
      uint32_t chunk_size, uint32_t type)
{
   ecm_entry_t *entry;

   if (ecm->num_entries == *capacity)
   {
      const uint32_t new_capacity = *capacity ? (*capacity * 2) : 4096;
      ecm_entry_t   *entries      = (ecm_entry_t*)realloc(ecm->entries, (size_t)new_capacity * sizeof(ecm_entry_t));
      if (!entries)
         return false;
      ecm->entries = entries;
      *capacity    = new_capacity;
   }

   entry              = &ecm->entries[ecm->num_entries++];
   entry->disc_offset = disc_offset;
   entry->file_offset = (uint32_t)file_offset;
   entry->chunk_size  = (uint16_t)chunk_size;
   entry->type        = (uint8_t)type;
   return true;
}

/* Fills the chunk buffer with whole chunks covering size bytes of disc from disc_offset. */
static bool ecm_read_chunks(cd_image_ecm_t *ecm, uint32_t disc_offset, uint32_t size)
{
   uint32_t lo = 0;
   uint32_t hi = ecm->num_entries;
   uint32_t current;
   uint32_t total = 0;

   /* The last chunk starting at or before disc_offset. */
   while (lo < hi)
   {
      const uint32_t mid = lo + ((hi - lo) >> 1);
      if (ecm->entries[mid].disc_offset <= disc_offset)
         lo = mid + 1;
      else
         hi = mid;
   }
   current = lo ? (lo - 1) : 0;

   ecm->chunk_start  = ecm->entries[current].disc_offset;
   ecm->chunk_length = 0;
   if (ecm->chunk_start < disc_offset)
      size += disc_offset - ecm->chunk_start;

   for (; total < size; current++)
   {
      const ecm_entry_t *entry;
      uint8_t           *dst;

      if (current == ecm->num_entries)
         return false;
      entry = &ecm->entries[current];
      if (entry->chunk_size > (ECM_CHUNK_BUFFER_SIZE - ecm->chunk_length))
         return false;
      dst = &ecm->chunk_buffer[ecm->chunk_length];

      if (entry->type == ECM_TYPE_RAW)
      {
         if (!cd_image_file_read(&ecm->file, entry->file_offset, dst, entry->chunk_size))
            return false;
      }
      else
      {
         /* Rebuilt whole, then cut down to what the chunk holds. */
         uint8_t sector[CD_RAW_SECTOR_SIZE];

         memset(sector, 0, sizeof(sector));
         memset(sector + 1, 0xFF, 10);

         if (entry->type == ECM_TYPE_MODE1)
         {
            sector[0x0F] = 0x01;
            if (!cd_image_file_read(&ecm->file, entry->file_offset, sector + 0x00C, 0x003)
                  || !cd_image_file_read(&ecm->file, (uint64_t)entry->file_offset + 0x003, sector + 0x010, 0x800))
               return false;
            ecm_edc_compute(sector, 0x810, sector + 0x810);
            memset(sector + 0x814, 0, 8);
            ecm_ecc_generate(sector, false);
            memcpy(dst, sector, entry->chunk_size);
         }
         else
         {
            const bool form1 = (entry->type == ECM_TYPE_MODE2_FORM1);

            sector[0x0F] = 0x02;
            if (!cd_image_file_read(&ecm->file, entry->file_offset, sector + 0x014, form1 ? 0x804 : 0x918))
               return false;
            /* The subheader is stored once and is on the disc twice. */
            memcpy(sector + 0x10, sector + 0x14, 4);
            if (form1)
            {
               ecm_edc_compute(sector + 0x10, 0x808, sector + 0x818);
               ecm_ecc_generate(sector, true);
            }
            else
               ecm_edc_compute(sector + 0x10, 0x91C, sector + 0x92C);
            memcpy(dst, sector + 0x10, entry->chunk_size);
         }
      }

      ecm->chunk_length += entry->chunk_size;
      total             += entry->chunk_size;
   }

   return true;
}

static void cd_image_ecm_destroy(cd_image_t *image)
{
   cd_image_ecm_t *ecm = (cd_image_ecm_t*)image;

   cd_image_file_close(&ecm->file);
   free(ecm->entries);
}

static bool cd_image_ecm_read_sector(cd_image_t *image, void *buffer, const cd_index_t *index, cd_lba_t lba_in_index)
{
   cd_image_ecm_t *ecm        = (cd_image_ecm_t*)image;
   const uint32_t  file_start = (uint32_t)index->file_offset + (lba_in_index * index->file_sector_size);
   const uint32_t  file_end   = file_start + CD_RAW_SECTOR_SIZE;

   if (file_start < ecm->chunk_start || file_end > (ecm->chunk_start + ecm->chunk_length))
   {
      if (!ecm_read_chunks(ecm, file_start, CD_RAW_SECTOR_SIZE)
            || file_end > (ecm->chunk_start + ecm->chunk_length))
      {
         ecm->chunk_length = 0;
         return false;
      }
   }

   memcpy(buffer, &ecm->chunk_buffer[file_start - ecm->chunk_start], CD_RAW_SECTOR_SIZE);
   return true;
}

static const cd_image_vtable_t s_ecm_vtable = {
   cd_image_ecm_destroy, cd_image_ecm_read_sector, NULL, NULL, NULL, NULL, NULL, NULL
};

/* Builds the map of chunks from the headers that sit between them. */
static bool cd_image_ecm_scan(cd_image_ecm_t *ecm, int64_t file_size, uint32_t *disc_size, char *error)
{
   ecm_scanner_t scan;
   int64_t       file_offset = 4;
   uint32_t      disc_offset = 0;
   uint32_t      capacity    = 0;
   bool          result      = false;

   scan.fp           = ecm->file.fp;
   scan.map          = ecm->file.map;
   scan.block        = NULL;
   scan.file_size    = file_size;
   scan.block_base   = 0;
   scan.block_length = 0;

   if (ecm_scanner_get_byte(&scan, 0) != 'E' || ecm_scanner_get_byte(&scan, 1) != 'C'
         || ecm_scanner_get_byte(&scan, 2) != 'M' || ecm_scanner_get_byte(&scan, 3) != 0)
   {
      cd_image_error(error, s_channel, "Failed to read/invalid header");
      goto end;
   }

   for (;;)
   {
      int      bits  = ecm_scanner_get_byte(&scan, file_offset++);
      uint32_t type  = (uint32_t)bits & 0x03u;
      uint32_t count = ((uint32_t)bits >> 2) & 0x1F;
      uint32_t shift = 5;

      while (bits >= 0 && (bits & 0x80))
      {
         bits = ecm_scanner_get_byte(&scan, file_offset++);
         if (shift < 32)
            count |= ((uint32_t)bits & 0x7F) << shift;
         shift += 7;
      }
      if (bits < 0)
      {
         cd_image_error(error, s_channel, "Unexpected EOF after %u chunks", ecm->num_entries);
         goto end;
      }

      /* The end marker. */
      if (count == 0xFFFFFFFFu)
         break;

      count++;
      if (count >= 0x80000000u)
      {
         cd_image_error(error, s_channel, "Corrupted header after %u chunks", ecm->num_entries);
         goto end;
      }

      if (type == ECM_TYPE_RAW)
      {
         while (count > 0)
         {
            const uint32_t size = (count < CD_RAW_SECTOR_SIZE) ? count : CD_RAW_SECTOR_SIZE;
            if (!ecm_add_entry(ecm, &capacity, disc_offset, file_offset, size, type))
               goto end;
            disc_offset += size;
            file_offset += size;
            count       -= size;
         }
      }
      else
      {
         for (; count > 0 && file_offset <= file_size; count--)
         {
            if (!ecm_add_entry(ecm, &capacity, disc_offset, file_offset, s_chunk_sizes[type], type))
               goto end;
            disc_offset += s_chunk_sizes[type];
            file_offset += s_sector_sizes[type];
         }
      }

      /* A file cut short keeps the sectors it has; reads past them fail. */
      if (file_offset > file_size)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Out of file bounds after %u chunks", ecm->num_entries);
         break;
      }
   }

   *disc_size = disc_offset;
   result     = true;

end:
   free(scan.block);
   return result;
}

cd_image_t *cd_image_open_ecm(const char *filename, uint8_t open_flags, char *error)
{
   /* One Mode 2 track behind the usual two second pregap. */
   const uint8_t   control       = CD_Q_CONTROL_DATA;
   const uint32_t  pregap_frames = 2 * CD_FRAMES_PER_SECOND;
   cd_image_ecm_t *ecm           = (cd_image_ecm_t*)cd_image_alloc(sizeof(*ecm), &s_ecm_vtable, open_flags);
   cd_image_t     *image         = &ecm->base;
   uint32_t        disc_size     = 0;
   int64_t         file_size;
   cd_index_t      index;
   cd_track_t      track;

   if (!ecm)
      return NULL;

   ecm_init_luts();

   if (!cd_image_file_open(&ecm->file, filename))
   {
      cd_image_error(error, s_channel, "Failed to open binfile '%s': errno %d", filename, errno);
      goto fail;
   }

   file_size = cd_image_file_size(&ecm->file);
   if (file_size <= 0)
   {
      cd_image_error(error, s_channel, "Get file size failed: errno %d", errno);
      goto fail;
   }

   if (!cd_image_ecm_scan(ecm, file_size, &disc_size, error))
      goto fail;
   /* The scan left the file somewhere else. */
   ecm->file.position = (uint64_t)-1;

   if (ecm->num_entries == 0)
   {
      cd_image_error(error, s_channel, "No data in image '%s'", filename);
      goto fail;
   }

   image->lba_count = disc_size / CD_RAW_SECTOR_SIZE;
   if ((disc_size % CD_RAW_SECTOR_SIZE) != 0)
      Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "ECM image is misaligned with offset %u", disc_size);
   if (image->lba_count == 0)
      goto fail;

   memset(&index, 0, sizeof(index));
   index.file_sector_size   = CD_RAW_SECTOR_SIZE;
   index.start_lba_in_track = (cd_lba_t)(0 - pregap_frames);
   index.length             = pregap_frames;
   index.track_number       = 1;
   index.mode               = CD_TRACK_MODE2_RAW;
   index.control            = control;
   index.is_pregap          = true;
   if (!cd_image_add_index(image, &index))
      goto fail;

   memset(&index, 0, sizeof(index));
   index.file_sector_size  = CD_RAW_SECTOR_SIZE;
   index.start_lba_on_disc = pregap_frames;
   index.track_number      = 1;
   index.index_number      = 1;
   index.length            = image->lba_count;
   index.mode              = CD_TRACK_MODE2_RAW;
   index.control           = control;

   track.track_number = 1;
   track.start_lba    = pregap_frames;
   track.first_index  = 0;
   track.length       = image->lba_count;
   track.mode         = CD_TRACK_MODE2_RAW;
   track.control      = control;

   if (!cd_image_add_index(image, &index) || !cd_image_add_track(image, &track) || !cd_image_add_lead_out_index(image)
         || !cd_image_set_filename(image, filename))
      goto fail;

   cd_image_load_subchannel(image, filename);
   if (cd_image_seek_track(image, 1, 0))
      return image;

fail:
   cd_image_destroy(image);
   return NULL;
}

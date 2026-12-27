#include "cd_image.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/data_transfer.h>
#include <string/stdstring.h>

#include "libcrypt.h"
#include "log.h"

#define CUE_MAX_TRACK_NUMBER 99
#define CUE_MAX_INDEX_NUMBER 99

#define CUE_TRACK_FLAG_PREEMPHASIS      (1 << 0)
#define CUE_TRACK_FLAG_COPY_PERMITTED   (1 << 1)
#define CUE_TRACK_FLAG_FOUR_CHANNEL     (1 << 2)
#define CUE_TRACK_FLAG_SERIAL_COPY_MGMT (1 << 3)

/* Size of one track entry in an MDS descriptor, and the offsets used from it. */
#define MDS_TRACK_ENTRY_SIZE       80
#define MDS_TRACK_TYPE             0
#define MDS_TRACK_HAS_SUBCHANNEL   1
#define MDS_TRACK_NUMBER           4
#define MDS_TRACK_START_MSF        9
#define MDS_TRACK_EXTRA_OFFSET     12
#define MDS_TRACK_OFFSET_IN_MDF    40

/* A token of a text file: not terminated. */
typedef struct cd_token
{
   const char *ptr;
   size_t      len;
} cd_token_t;

typedef struct cue_track
{
   uint32_t           number;
   uint32_t           flags;
   uint32_t           file; /* into cue_sheet::files */
   enum cd_track_mode mode;
   cd_position_t      start;
   cd_position_t      length;
   cd_position_t      zero_pregap;
   cd_position_t      indices[CUE_MAX_INDEX_NUMBER + 1];
   bool               has_index[CUE_MAX_INDEX_NUMBER + 1];
   bool               has_length;
   bool               has_zero_pregap;
} cue_track_t;

/* Names point into the sheet's text. The entry past num_tracks is the track being declared. */
typedef struct cue_sheet
{
   cue_track_t tracks[CUE_MAX_TRACK_NUMBER + 1];
   cd_token_t  files[CUE_MAX_TRACK_NUMBER + 1];
   uint32_t    num_tracks;
   uint32_t    num_files;
   uint32_t    current_file;
   bool        has_current_file;
   bool        has_current_track;
} cue_sheet_t;

typedef struct cd_image_bin
{
   cd_image_t      base;
   cd_image_file_t file;
} cd_image_bin_t;

typedef struct cd_image_cue
{
   cd_image_t       base;
   cd_image_file_t *files;
   uint32_t         num_files;
} cd_image_cue_t;

typedef struct m3u_entry
{
   char *filename;
   char *title;
} m3u_entry_t;

typedef struct cd_image_m3u
{
   cd_image_t   base;
   m3u_entry_t *entries;
   cd_image_t  *current_image;
   uint32_t     num_entries;
   uint32_t     current_image_index;
} cd_image_m3u_t;

typedef struct cd_image_memory
{
   cd_image_t base;
   uint8_t   *memory;
   uint32_t   memory_sectors;
} cd_image_memory_t;

/* Pulls decoded sectors out of an image in index order. */
typedef struct sector_producer
{
   cd_image_t *image;
   uint32_t    index_index;
   uint32_t    lba_in_index;
} sector_producer_t;

typedef struct progress_hook
{
   cd_image_progress_t progress;
   void               *userdata;
   uint32_t            range;
} progress_hook_t;

static const char s_channel[] = "CDImage";

const uint32_t cd_track_mode_sector_sizes[8] = {2352, 2048, 2352, 2336, 2048, 2324, 2332, 2352};

static const uint16_t s_crc16_table[256] = {
   0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50A5, 0x60C6, 0x70E7, 0x8108, 0x9129, 0xA14A, 0xB16B, 0xC18C, 0xD1AD,
   0xE1CE, 0xF1EF, 0x1231, 0x0210, 0x3273, 0x2252, 0x52B5, 0x4294, 0x72F7, 0x62D6, 0x9339, 0x8318, 0xB37B, 0xA35A,
   0xD3BD, 0xC39C, 0xF3FF, 0xE3DE, 0x2462, 0x3443, 0x0420, 0x1401, 0x64E6, 0x74C7, 0x44A4, 0x5485, 0xA56A, 0xB54B,
   0x8528, 0x9509, 0xE5EE, 0xF5CF, 0xC5AC, 0xD58D, 0x3653, 0x2672, 0x1611, 0x0630, 0x76D7, 0x66F6, 0x5695, 0x46B4,
   0xB75B, 0xA77A, 0x9719, 0x8738, 0xF7DF, 0xE7FE, 0xD79D, 0xC7BC, 0x48C4, 0x58E5, 0x6886, 0x78A7, 0x0840, 0x1861,
   0x2802, 0x3823, 0xC9CC, 0xD9ED, 0xE98E, 0xF9AF, 0x8948, 0x9969, 0xA90A, 0xB92B, 0x5AF5, 0x4AD4, 0x7AB7, 0x6A96,
   0x1A71, 0x0A50, 0x3A33, 0x2A12, 0xDBFD, 0xCBDC, 0xFBBF, 0xEB9E, 0x9B79, 0x8B58, 0xBB3B, 0xAB1A, 0x6CA6, 0x7C87,
   0x4CE4, 0x5CC5, 0x2C22, 0x3C03, 0x0C60, 0x1C41, 0xEDAE, 0xFD8F, 0xCDEC, 0xDDCD, 0xAD2A, 0xBD0B, 0x8D68, 0x9D49,
   0x7E97, 0x6EB6, 0x5ED5, 0x4EF4, 0x3E13, 0x2E32, 0x1E51, 0x0E70, 0xFF9F, 0xEFBE, 0xDFDD, 0xCFFC, 0xBF1B, 0xAF3A,
   0x9F59, 0x8F78, 0x9188, 0x81A9, 0xB1CA, 0xA1EB, 0xD10C, 0xC12D, 0xF14E, 0xE16F, 0x1080, 0x00A1, 0x30C2, 0x20E3,
   0x5004, 0x4025, 0x7046, 0x6067, 0x83B9, 0x9398, 0xA3FB, 0xB3DA, 0xC33D, 0xD31C, 0xE37F, 0xF35E, 0x02B1, 0x1290,
   0x22F3, 0x32D2, 0x4235, 0x5214, 0x6277, 0x7256, 0xB5EA, 0xA5CB, 0x95A8, 0x8589, 0xF56E, 0xE54F, 0xD52C, 0xC50D,
   0x34E2, 0x24C3, 0x14A0, 0x0481, 0x7466, 0x6447, 0x5424, 0x4405, 0xA7DB, 0xB7FA, 0x8799, 0x97B8, 0xE75F, 0xF77E,
   0xC71D, 0xD73C, 0x26D3, 0x36F2, 0x0691, 0x16B0, 0x6657, 0x7676, 0x4615, 0x5634, 0xD94C, 0xC96D, 0xF90E, 0xE92F,
   0x99C8, 0x89E9, 0xB98A, 0xA9AB, 0x5844, 0x4865, 0x7806, 0x6827, 0x18C0, 0x08E1, 0x3882, 0x28A3, 0xCB7D, 0xDB5C,
   0xEB3F, 0xFB1E, 0x8BF9, 0x9BD8, 0xABBB, 0xBB9A, 0x4A75, 0x5A54, 0x6A37, 0x7A16, 0x0AF1, 0x1AD0, 0x2AB3, 0x3A92,
   0xFD2E, 0xED0F, 0xDD6C, 0xCD4D, 0xBDAA, 0xAD8B, 0x9DE8, 0x8DC9, 0x7C26, 0x6C07, 0x5C64, 0x4C45, 0x3CA2, 0x2C83,
   0x1CE0, 0x0CC1, 0xEF1F, 0xFF3E, 0xCF5D, 0xDF7C, 0xAF9B, 0xBFBA, 0x8FD9, 0x9FF8, 0x6E17, 0x7E36, 0x4E55, 0x5E74,
   0x2E93, 0x3EB2, 0x0ED1, 0x1EF0};

/*
 * Shared helpers
 */

void cd_image_error(char *error, const char *channel, const char *format, ...)
{
   char    message[CD_IMAGE_ERROR_SIZE];
   va_list ap;

   va_start(ap, format);
   vsnprintf(message, sizeof(message), format, ap);
   va_end(ap);
   message[sizeof(message) - 1] = '\0';

   Log_Write(channel, channel, LOGLEVEL_ERROR, message);
   if (error)
      memcpy(error, message, sizeof(message));
}

size_t cd_image_copy_string(char *out, size_t out_size, const char *str, size_t length)
{
   if (out_size == 0)
      return 0;
   if (length > out_size - 1)
      length = out_size - 1;
   memcpy(out, str, length);
   out[length] = '\0';
   return length;
}

static char *cd_strndup(const char *str, size_t length)
{
   char *copy = (char*)malloc(length + 1);
   if (copy)
   {
      memcpy(copy, str, length);
      copy[length] = '\0';
   }
   return copy;
}

/* Offset just past the last directory separator. */
static size_t cd_path_directory_length(const char *path, size_t length)
{
   while (length > 0 && path[length - 1] != '/'
#ifdef _WIN32
         && path[length - 1] != '\\'
#endif
         )
      length--;
   return length;
}

static bool cd_path_is_absolute(const char *path, size_t length)
{
#ifdef _WIN32
   return (length >= 3 && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'))
         && path[1] == ':' && (path[2] == '/' || path[2] == '\\'));
#else
   return (length >= 1 && path[0] == '/');
#endif
}

/* A malloc'd path for name: as it is when absolute, in the directory of base_path otherwise. */
static char *cd_path_resolve(const char *base_path, const char *name, size_t name_length)
{
   size_t dir_length = 0;
   char  *path;

   if (!cd_path_is_absolute(name, name_length))
      dir_length = cd_path_directory_length(base_path, strlen(base_path));

   if ((path = (char*)malloc(dir_length + name_length + 1)))
   {
      memcpy(path, base_path, dir_length);
      memcpy(path + dir_length, name, name_length);
      path[dir_length + name_length] = '\0';
   }
   return path;
}

char *cd_image_replace_extension(const char *path, const char *extension)
{
   const size_t length  = strlen(path);
   const size_t ext_len = strlen(extension);
   const char  *dot     = strrchr(path, '.');
   size_t       stem    = dot ? (size_t)(dot - path) + 1 : length;
   char        *out     = (char*)malloc(stem + ext_len + 1);

   if (!out)
      return NULL;
   memcpy(out, path, stem);
   if (dot)
   {
      memcpy(out + stem, extension, ext_len);
      stem += ext_len;
   }
   out[stem] = '\0';
   return out;
}

const char *cd_image_file_title(const char *path, size_t *length)
{
   const size_t full  = strlen(path);
   const char  *name  = path + cd_path_directory_length(path, full);
   size_t       len   = full - (size_t)(name - path);
   size_t       i;

   for (i = len; i > 0; i--)
   {
      if (name[i - 1] == '.')
      {
         len = i - 1;
         break;
      }
   }
   *length = len;
   return name;
}

bool cd_image_file_open(cd_image_file_t *file, const char *filename)
{
   int64_t map_size = 0;

   file->map      = NULL;
   file->map_size = 0;
   file->position = 0;
   file->fp       = filestream_open(filename, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
   if (!file->fp)
      return false;

   /* A whole-file mapping turns sector reads into copies out of it. */
   file->map = (const uint8_t*)filestream_get_mapped_ptr(file->fp, &map_size);
   if (file->map && map_size > 0 && map_size >= filestream_get_size(file->fp))
      file->map_size = (uint64_t)map_size;
   else
      file->map = NULL;
   return true;
}

void cd_image_file_close(cd_image_file_t *file)
{
   if (file->fp)
      filestream_close(file->fp);
   file->fp       = NULL;
   file->map      = NULL;
   file->map_size = 0;
}

int64_t cd_image_file_size(cd_image_file_t *file)
{
   return filestream_get_size(file->fp);
}

const uint8_t *cd_image_file_lend(const cd_image_file_t *file, uint64_t position, uint32_t size)
{
   if (!file->map || position > file->map_size || size > (file->map_size - position))
      return NULL;
   return file->map + position;
}

bool cd_image_file_read(cd_image_file_t *file, uint64_t position, void *buffer, uint32_t size)
{
   if (file->map)
   {
      if (position > file->map_size || size > (file->map_size - position))
         return false;
      memcpy(buffer, file->map + position, size);
      return true;
   }

   if (file->position != position)
   {
      if (filestream_seek(file->fp, (int64_t)position, RETRO_VFS_SEEK_POSITION_START) != 0)
         return false;
      file->position = position;
   }

   if (filestream_read(file->fp, buffer, size) != (int64_t)size)
   {
      filestream_seek(file->fp, (int64_t)file->position, RETRO_VFS_SEEK_POSITION_START);
      return false;
   }

   file->position += size;
   return true;
}

/*
 * Sub-channel replacement (SBI)
 */

uint16_t cd_subchannel_q_compute_crc(const uint8_t *data)
{
   uint16_t value = 0;
   uint32_t v;
   unsigned i;

   for (i = 0; i < 10; i++)
      value = (uint16_t)(s_crc16_table[(value >> 8) ^ data[i]] ^ (value << 8));

   v = value;
   return (uint16_t)(((~v >> 8) & 0xFF) | (~v << 8));
}

static void cd_sbi_free(cd_sbi_t *sbi)
{
   free(sbi->lbas);
   free(sbi->subqs);
   sbi->lbas  = NULL;
   sbi->subqs = NULL;
   sbi->count = 0;
}

/* Each entry is a BCD position, a type byte and ten bytes of Q. */
#define SBI_ENTRY_SIZE 14

static bool cd_sbi_load(cd_sbi_t *sbi, const char *path)
{
   void          *data    = NULL;
   int64_t        size    = 0;
   RFILE         *mapping = NULL;
   const uint8_t *entry;
   uint32_t       num_entries, i;
   bool           result  = false;

   cd_sbi_free(sbi);

   if (!filestream_read_file_or_map(path, &data, &size, RETRO_VFS_FILE_ACCESS_HINT_NONE, &mapping))
      return false;

   if (size < 4 || memcmp(data, "SBI\0", 4) != 0)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid header in '%s'", path);
      result = true;
      goto end;
   }

   num_entries = (uint32_t)((size - 4) / SBI_ENTRY_SIZE);
   if (num_entries == 0)
   {
      result = true;
      goto end;
   }

   sbi->lbas  = (cd_lba_t*)malloc(num_entries * sizeof(cd_lba_t));
   sbi->subqs = (cd_subchannel_q_t*)malloc(num_entries * sizeof(cd_subchannel_q_t));
   if (!sbi->lbas || !sbi->subqs)
      goto end;

   entry = (const uint8_t*)data + 4;
   for (i = 0; i < num_entries; i++, entry += SBI_ENTRY_SIZE)
   {
      cd_subchannel_q_t subq;
      cd_lba_t          lba;
      uint16_t          crc;
      uint32_t          pos;

      if ((entry[0] & 0x0F) > 9 || (entry[0] >> 4) > 9 || (entry[1] & 0x0F) > 9 || (entry[1] >> 4) > 9
            || (entry[2] & 0x0F) > 9 || (entry[2] >> 4) > 9)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid position [%02x:%02x:%02x] in '%s'",
               entry[0], entry[1], entry[2], path);
         goto end;
      }
      if (entry[3] != 1)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid type 0x%02X in '%s'", entry[3], path);
         goto end;
      }

      lba = (cd_lba_t)CD_BCD_TO_BINARY(entry[0]) * CD_FRAMES_PER_MINUTE
          + (cd_lba_t)CD_BCD_TO_BINARY(entry[1]) * CD_FRAMES_PER_SECOND
          + (cd_lba_t)CD_BCD_TO_BINARY(entry[2]);

      /* A CRC no valid sector has: every bit of the right one flipped. */
      memcpy(subq.data, entry + 4, 10);
      crc           = (uint16_t)(cd_subchannel_q_compute_crc(subq.data) ^ 0xFFFF);
      subq.data[10] = (uint8_t)crc;
      subq.data[11] = (uint8_t)(crc >> 8);

      /* Kept ordered by LBA; the first entry for a sector is the one used. */
      pos = sbi->count;
      while (pos > 0 && sbi->lbas[pos - 1] > lba)
         pos--;
      if (pos > 0 && sbi->lbas[pos - 1] == lba)
         continue;
      memmove(&sbi->lbas[pos + 1], &sbi->lbas[pos], (sbi->count - pos) * sizeof(cd_lba_t));
      memmove(&sbi->subqs[pos + 1], &sbi->subqs[pos], (sbi->count - pos) * sizeof(cd_subchannel_q_t));
      sbi->lbas[pos]  = lba;
      sbi->subqs[pos] = subq;
      sbi->count++;
   }

   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Loaded %u replacement sectors from '%s'", sbi->count, path);
   result = true;

end:
   if (mapping)
      filestream_close(mapping);
   else
      free(data);
   if (!result)
      cd_sbi_free(sbi);
   return result;
}

static bool cd_sbi_find(const cd_sbi_t *sbi, cd_lba_t lba, cd_subchannel_q_t *subq)
{
   uint32_t lo = 0;
   uint32_t hi = sbi->count;

   while (lo < hi)
   {
      const uint32_t mid = lo + ((hi - lo) >> 1);
      if (sbi->lbas[mid] < lba)
         lo = mid + 1;
      else
         hi = mid;
   }

   if (lo == sbi->count || sbi->lbas[lo] != lba)
      return false;
   *subq = sbi->subqs[lo];
   return true;
}

/*
 * Image
 */

cd_position_t cd_position_from_lba(cd_lba_t lba)
{
   cd_position_t pos;
   pos.frame  = (uint8_t)(lba % CD_FRAMES_PER_SECOND);
   lba       /= CD_FRAMES_PER_SECOND;
   pos.second = (uint8_t)(lba % CD_SECONDS_PER_MINUTE);
   pos.minute = (uint8_t)(lba / CD_SECONDS_PER_MINUTE);
   return pos;
}

cd_image_t *cd_image_alloc(size_t struct_size, const cd_image_vtable_t *vt, uint8_t open_flags)
{
   cd_image_t *image = (cd_image_t*)calloc(1, struct_size);
   if (image)
   {
      image->vt         = vt;
      image->open_flags = open_flags;
   }
   return image;
}

void cd_image_destroy(cd_image_t *image)
{
   if (!image)
      return;
   if (image->vt->destroy)
      image->vt->destroy(image);
   cd_sbi_free(&image->sbi);
   free(image->filename);
   free(image->tracks);
   free(image->indices);
   free(image);
}

bool cd_image_set_filename(cd_image_t *image, const char *filename)
{
   char *copy = cd_strndup(filename, strlen(filename));
   if (!copy)
      return false;
   free(image->filename);
   image->filename = copy;
   return true;
}

/* Arrays hold eight entries, then the next power of two. */
static uint32_t cd_array_capacity(uint32_t count)
{
   uint32_t capacity = 8;
   while (capacity < count)
      capacity <<= 1;
   return capacity;
}

/* Makes room for one more entry. */
static void *cd_array_grow(void *array, uint32_t count, size_t element_size)
{
   if (count == 0 || (count >= 8 && (count & (count - 1)) == 0))
      return realloc(array, (size_t)cd_array_capacity(count + 1) * element_size);
   return array;
}

bool cd_image_add_track(cd_image_t *image, const cd_track_t *track)
{
   cd_track_t *tracks = (cd_track_t*)cd_array_grow(image->tracks, image->num_tracks, sizeof(cd_track_t));
   if (!tracks)
      return false;
   image->tracks                      = tracks;
   image->tracks[image->num_tracks++] = *track;
   return true;
}

bool cd_image_add_index(cd_image_t *image, const cd_index_t *index)
{
   cd_index_t *indices = (cd_index_t*)cd_array_grow(image->indices, image->num_indices, sizeof(cd_index_t));
   if (!indices)
      return false;
   image->indices                       = indices;
   image->current_index                 = NULL;
   image->indices[image->num_indices++] = *index;
   return true;
}

bool cd_image_add_lead_out_index(cd_image_t *image)
{
   const cd_index_t *last = &image->indices[image->num_indices - 1];
   cd_index_t        index;

   memset(&index, 0, sizeof(index));
   index.start_lba_on_disc = last->start_lba_on_disc + last->length;
   index.length            = CD_LEAD_OUT_SECTOR_COUNT;
   index.track_number      = CD_LEAD_OUT_TRACK_NUMBER;
   index.index_number      = 0;
   index.control           = last->control;
   return cd_image_add_index(image, &index);
}

void cd_image_clear_toc(cd_image_t *image)
{
   image->num_tracks        = 0;
   image->num_indices       = 0;
   image->lba_count         = 0;
   image->current_index     = NULL;
   image->position_in_index = 0;
   image->position_on_disc  = 0;
}

bool cd_image_copy_toc(cd_image_t *image, const cd_image_t *source)
{
   cd_track_t *tracks  = (cd_track_t*)malloc(cd_array_capacity(source->num_tracks) * sizeof(cd_track_t));
   cd_index_t *indices = (cd_index_t*)malloc(cd_array_capacity(source->num_indices) * sizeof(cd_index_t));

   if (!tracks || !indices)
   {
      free(tracks);
      free(indices);
      return false;
   }

   memcpy(tracks, source->tracks, source->num_tracks * sizeof(cd_track_t));
   memcpy(indices, source->indices, source->num_indices * sizeof(cd_index_t));

   free(image->tracks);
   free(image->indices);
   image->tracks            = tracks;
   image->indices           = indices;
   image->num_tracks        = source->num_tracks;
   image->num_indices       = source->num_indices;
   image->lba_count         = source->lba_count;
   image->current_index     = NULL;
   image->position_in_index = 0;
   image->position_on_disc  = 0;
   return true;
}

static const cd_index_t *cd_image_index_for_disc_position(const cd_image_t *image, cd_lba_t pos)
{
   uint32_t i;
   for (i = 0; i < image->num_indices; i++)
   {
      const cd_index_t *index = &image->indices[i];
      if (pos >= index->start_lba_on_disc && (pos - index->start_lba_on_disc) < index->length)
         return index;
   }
   return NULL;
}

bool cd_image_seek(cd_image_t *image, cd_lba_t lba)
{
   const cd_index_t *new_index = image->current_index;

   if (!new_index || lba < new_index->start_lba_on_disc || (lba - new_index->start_lba_on_disc) >= new_index->length)
   {
      if (!(new_index = cd_image_index_for_disc_position(image, lba)))
         return false;
   }

   image->current_index     = new_index;
   image->position_on_disc  = lba;
   image->position_in_index = lba - new_index->start_lba_on_disc;
   return true;
}

bool cd_image_seek_track(cd_image_t *image, uint32_t track_number, cd_lba_t lba)
{
   if (track_number < 1 || track_number > image->num_tracks)
      return false;
   return cd_image_seek(image, image->tracks[track_number - 1].start_lba + lba);
}

/* The start of the first track's data: where every open leaves the image. */
static bool cd_image_seek_to_start(cd_image_t *image)
{
   return image->num_tracks > 0 && image->tracks[0].length > 0 && cd_image_seek_track(image, 1, 0);
}

static void cd_image_generate_subchannel_q(const cd_image_t *image, cd_subchannel_q_t *subq, const cd_index_t *index,
      uint32_t index_offset)
{
   cd_position_t relative;
   cd_position_t absolute = cd_position_from_lba(index->start_lba_on_disc + index_offset);

   /* A pregap counts down to its end, the rest up from the start of the track. */
   if (index->is_pregap)
      relative = cd_position_from_lba(index->length - index_offset - 1);
   else
      relative = cd_position_from_lba(index->start_lba_in_track + index_offset);

   subq->control_bits        = index->control;
   subq->track_number_bcd    = (index->track_number <= image->num_tracks)
      ? CD_BINARY_TO_BCD((uint8_t)index->track_number) : (uint8_t)index->track_number;
   subq->index_number_bcd    = CD_BINARY_TO_BCD((uint8_t)index->index_number);
   subq->relative_minute_bcd = CD_BINARY_TO_BCD(relative.minute);
   subq->relative_second_bcd = CD_BINARY_TO_BCD(relative.second);
   subq->relative_frame_bcd  = CD_BINARY_TO_BCD(relative.frame);
   subq->reserved            = 0;
   subq->absolute_minute_bcd = CD_BINARY_TO_BCD(absolute.minute);
   subq->absolute_second_bcd = CD_BINARY_TO_BCD(absolute.second);
   subq->absolute_frame_bcd  = CD_BINARY_TO_BCD(absolute.frame);
   subq->crc                 = cd_subchannel_q_compute_crc(subq->data);
}

bool cd_image_default_read_subchannel_q(cd_image_t *image, cd_subchannel_q_t *subq, const cd_index_t *index,
      cd_lba_t lba_in_index)
{
   if (image->sbi.count && cd_sbi_find(&image->sbi, index->start_lba_on_disc + lba_in_index, subq))
      return true;
   cd_image_generate_subchannel_q(image, subq, index, lba_in_index);
   return true;
}

bool cd_image_read_raw_sector(cd_image_t *image, void *buffer, cd_subchannel_q_t *subq)
{
   const cd_index_t *index;

   if (image->position_in_index == image->current_index->length && !cd_image_seek(image, image->position_on_disc))
      return false;
   index = image->current_index;

   if (buffer)
   {
      if (index->file_sector_size > 0)
      {
         if (!image->vt->read_sector_from_index(image, buffer, index, image->position_in_index))
         {
            Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Read of LBA %u failed", image->position_on_disc);
            cd_image_seek(image, image->position_on_disc);
            return false;
         }
      }
      else
      {
         /* The lead-out area, or an implicit pregap: silence. */
         memset(buffer, (index->track_number == CD_LEAD_OUT_TRACK_NUMBER) ? 0xAA : 0, CD_RAW_SECTOR_SIZE);
      }
   }

   if (subq)
   {
      const bool ok = image->vt->read_subchannel_q
         ? image->vt->read_subchannel_q(image, subq, index, image->position_in_index)
         : cd_image_default_read_subchannel_q(image, subq, index, image->position_in_index);
      if (!ok)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Subchannel read of LBA %u failed", image->position_on_disc);
         cd_image_seek(image, image->position_on_disc);
         return false;
      }
   }

   image->position_on_disc++;
   image->position_in_index++;
   return true;
}

const uint8_t *cd_image_lend_data(cd_image_t *image, uint8_t *raw_sector)
{
   const uint8_t    *sector = NULL;
   const cd_index_t *index;

   if (image->position_in_index == image->current_index->length && !cd_image_seek(image, image->position_on_disc))
      return NULL;
   index = image->current_index;

   if (image->vt->lend_sector && index->file_sector_size >= CD_RAW_SECTOR_SIZE)
      sector = image->vt->lend_sector(image, index, image->position_in_index);
   if (sector)
   {
      image->position_on_disc++;
      image->position_in_index++;
   }
   else
   {
      if (!cd_image_read_raw_sector(image, raw_sector, NULL))
         return NULL;
      sector = raw_sector;
   }
   return sector + CD_SECTOR_SYNC_SIZE + 12;
}

uint32_t cd_image_read_data(cd_image_t *image, uint32_t sector_count, void *buffer)
{
   uint8_t  raw_sector[CD_RAW_SECTOR_SIZE];
   uint8_t *buffer_ptr   = (uint8_t*)buffer;
   uint32_t sectors_read = 0;

   for (; sectors_read < sector_count; sectors_read++, buffer_ptr += CD_DATA_SECTOR_SIZE)
   {
      const uint8_t *data = cd_image_lend_data(image, raw_sector);
      if (!data)
         break;
      memcpy(buffer_ptr, data, CD_DATA_SECTOR_SIZE);
   }
   return sectors_read;
}

typedef struct libcrypt_reader
{
   cd_image_t *image;
   uint8_t     raw_sector[CD_RAW_SECTOR_SIZE];
} libcrypt_reader_t;

static const uint8_t *cd_image_libcrypt_lend(void *userdata, uint32_t sector)
{
   libcrypt_reader_t *reader = (libcrypt_reader_t*)userdata;
   return cd_image_seek_track(reader->image, 1, sector) ? cd_image_lend_data(reader->image, reader->raw_sector) : NULL;
}

void cd_image_deinterleave_q(const uint8_t *subchannel, uint8_t *q)
{
   unsigned i;

   memset(q, 0, CD_SUBCHANNEL_BYTES_PER_FRAME);
   for (i = 0; i < CD_SUBCHANNEL_BYTES_PER_FRAME * 8; i++)
      q[i >> 3] |= (uint8_t)(((subchannel[i] >> 6) & 1) << (7 - (i & 7)));
}

/* A protected disc has this many marks at least: one for each bit that is set in its key. */
#define LIBCRYPT_MIN_MARKS 8

/* The sectors LibCrypt uses whose Q the image has recorded with a wrong CRC. None if that is so for
 * more of them than a key has: such an image has room for a sub-channel, but nothing in it. */
static unsigned cd_image_recorded_marks(cd_image_t *image, uint32_t end, uint32_t *sectors)
{
   static const libcrypt_disc_t all = {NULL, 0xFFFF, 0};
   unsigned                     total, i;
   unsigned                     count = 0;

   if (!image->vt->read_recorded_q)
      return 0;

   total = libcrypt_sectors(&all, end, sectors);
   for (i = 0; i < total; i++)
   {
      cd_subchannel_q_t q;

      if (!cd_image_seek(image, sectors[i])
            || !image->vt->read_recorded_q(image, q.data, image->current_index, image->position_in_index))
         return 0;
      if (!CD_SUBCHANNEL_Q_IS_CRC_VALID(&q))
         sectors[count++] = sectors[i];
   }
   return (count >= LIBCRYPT_MIN_MARKS && count <= total / 2) ? count : 0;
}

/* Marks the sectors that hold the key of a LibCrypt disc, as an SBI file for it would. */
static void cd_image_apply_libcrypt(cd_image_t *image)
{
   libcrypt_disc_t disc;
   uint32_t        sectors[LIBCRYPT_MAX_SECTORS];
   uint32_t        end;
   unsigned        count, i;

   if (image->num_tracks == 0)
      return;
   end   = image->tracks[0].start_lba + image->tracks[0].length;
   count = cd_image_recorded_marks(image, end, sectors);
   if (count > 0)
      Log_Write(s_channel, s_channel, LOGLEVEL_INFO, "The image has the marks of LibCrypt in its sub-channel");
   else
   {
      libcrypt_reader_t reader;

      reader.image = image;
      if (!libcrypt_identify(cd_image_libcrypt_lend, &reader, &disc))
         return;
      if (disc.key == 0)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING,
               "%s is protected with LibCrypt and its key is not known, it needs an SBI file", disc.serial);
         return;
      }
      count = libcrypt_sectors(&disc, end, sectors);
      Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "%s is protected with LibCrypt, key %04X", disc.serial,
            disc.key);
   }

   image->sbi.lbas  = (cd_lba_t*)malloc(LIBCRYPT_MAX_SECTORS * sizeof(cd_lba_t));
   image->sbi.subqs = (cd_subchannel_q_t*)malloc(LIBCRYPT_MAX_SECTORS * sizeof(cd_subchannel_q_t));
   if (!image->sbi.lbas || !image->sbi.subqs)
   {
      cd_sbi_free(&image->sbi);
      return;
   }

   for (i = 0; i < count; i++)
   {
      cd_subchannel_q_t *subq = &image->sbi.subqs[image->sbi.count];

      if (!cd_image_seek(image, sectors[i]))
         continue;
      cd_image_generate_subchannel_q(image, subq, image->current_index, image->position_in_index);
      subq->crc                           = (uint16_t)(subq->crc ^ 0xFFFF);
      image->sbi.lbas[image->sbi.count++] = sectors[i];
   }
}

void cd_image_load_subchannel(cd_image_t *image, const char *image_path)
{
   char *path = cd_image_replace_extension(image_path, "sbi");

   cd_sbi_free(&image->sbi);
   if (path)
   {
      cd_sbi_load(&image->sbi, path);
      free(path);
   }
   if (image->sbi.count == 0)
      cd_image_apply_libcrypt(image);
}

size_t cd_image_default_get_metadata(const cd_image_t *image, const char *type, char *out, size_t out_size)
{
   if (out_size)
      out[0] = '\0';
   if (image->filename && strcmp(type, "title") == 0)
   {
      size_t      length;
      const char *title = cd_image_file_title(image->filename, &length);
      return cd_image_copy_string(out, out_size, title, length);
   }
   return 0;
}

size_t cd_image_get_metadata(const cd_image_t *image, const char *type, char *out, size_t out_size)
{
   if (image->vt->get_metadata)
      return image->vt->get_metadata(image, type, out, out_size);
   return cd_image_default_get_metadata(image, type, out, out_size);
}

uint32_t cd_image_get_sub_image_count(const cd_image_t *image)
{
   return image->vt->get_sub_image_count ? image->vt->get_sub_image_count(image) : 0;
}

uint32_t cd_image_get_current_sub_image(const cd_image_t *image)
{
   return image->vt->get_current_sub_image ? image->vt->get_current_sub_image(image) : 0;
}

bool cd_image_switch_sub_image(cd_image_t *image, uint32_t index, char *error)
{
   return image->vt->switch_sub_image && image->vt->switch_sub_image(image, index, error);
}

size_t cd_image_get_sub_image_metadata(const cd_image_t *image, uint32_t index, const char *type, char *out,
      size_t out_size)
{
   if (out_size)
      out[0] = '\0';
   return image->vt->get_sub_image_metadata ? image->vt->get_sub_image_metadata(image, index, type, out, out_size) : 0;
}

char *cd_image_copy_sub_image_metadata(const cd_image_t *image, uint32_t index, const char *type)
{
   const size_t size = 4096;
   char        *out  = (char*)malloc(size);

   if (out && cd_image_get_sub_image_metadata(image, index, type, out, size) == 0)
   {
      free(out);
      out = NULL;
   }
   return out;
}

/* Fills in a pregap index for a track; the caller adds where it is in the file, if it is. */
static void cd_index_init_pregap(cd_index_t *index, cd_lba_t disc_lba, uint32_t frames, uint32_t track_number,
      enum cd_track_mode mode, uint8_t control)
{
   memset(index, 0, sizeof(*index));
   index->start_lba_on_disc  = disc_lba;
   index->start_lba_in_track = (cd_lba_t)(0 - frames);
   index->length             = frames;
   index->track_number       = track_number;
   index->index_number       = 0;
   index->mode               = mode;
   index->control            = control;
   index->is_pregap          = true;
}

/*
 * Single-file raw image (.bin, .img, .iso)
 */

static void cd_image_bin_destroy(cd_image_t *image)
{
   cd_image_file_close(&((cd_image_bin_t*)image)->file);
}

static bool cd_image_bin_read_sector(cd_image_t *image, void *buffer, const cd_index_t *index, cd_lba_t lba_in_index)
{
   return cd_image_file_read(&((cd_image_bin_t*)image)->file,
         index->file_offset + ((uint64_t)lba_in_index * index->file_sector_size), buffer, index->file_sector_size);
}

static const uint8_t *cd_image_bin_lend_sector(cd_image_t *image, const cd_index_t *index, cd_lba_t lba_in_index)
{
   return cd_image_file_lend(&((cd_image_bin_t*)image)->file,
         index->file_offset + ((uint64_t)lba_in_index * index->file_sector_size), CD_RAW_SECTOR_SIZE);
}

static const cd_image_vtable_t s_bin_vtable = {
   cd_image_bin_destroy, cd_image_bin_read_sector, NULL, NULL, NULL, NULL, NULL, NULL, NULL, cd_image_bin_lend_sector
};

static cd_image_t *cd_image_open_bin(const char *filename, uint8_t open_flags, char *error)
{
   /* One Mode 2 track behind the usual two second pregap. */
   const uint8_t   control       = CD_Q_CONTROL_DATA;
   const uint32_t  pregap_frames = 2 * CD_FRAMES_PER_SECOND;
   cd_image_bin_t *bin           = (cd_image_bin_t*)cd_image_alloc(sizeof(*bin), &s_bin_vtable, open_flags);
   cd_image_t     *image         = &bin->base;
   cd_index_t      index;
   cd_track_t      track;

   if (!bin)
      return NULL;

   if (!cd_image_file_open(&bin->file, filename))
   {
      cd_image_error(error, s_channel, "Failed to open binfile '%s': errno %d", filename, errno);
      goto fail;
   }

   image->lba_count = (uint32_t)(cd_image_file_size(&bin->file) / CD_RAW_SECTOR_SIZE);

   cd_index_init_pregap(&index, 0, pregap_frames, 1, CD_TRACK_MODE2_RAW, control);
   index.file_sector_size = CD_RAW_SECTOR_SIZE;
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
   if (cd_image_seek_to_start(image))
      return image;

fail:
   cd_image_destroy(image);
   return NULL;
}

/*
 * Cue sheet
 */

static bool cd_token_match(const cd_token_t *token, const char *str)
{
   const size_t len = strlen(str);
   size_t       i;

   if (token->len != len)
      return false;
   for (i = 0; i < len; i++)
   {
      if (toupper((unsigned char)token->ptr[i]) != str[i])
         return false;
   }
   return true;
}

/* The next word of the line, or the next quoted string less its quotes; empty when there is none. */
static cd_token_t cue_get_token(const char **line, const char *end)
{
   const char *start = *line;
   const char *stop;
   cd_token_t  token;

   token.ptr = NULL;
   token.len = 0;

   while (start < end && isspace((unsigned char)*start))
      start++;
   if (start == end)
      return token;

   if (*start == '\"')
   {
      stop = ++start;
      while (stop < end && *stop != '\"')
         stop++;
      if (stop == end)
         return token;
      token.ptr = start;
      token.len = (size_t)(stop - start);
      stop++;
   }
   else
   {
      stop = start;
      while (stop < end && !isspace((unsigned char)*stop))
         stop++;
      token.ptr = start;
      token.len = (size_t)(stop - start);
   }

   *line = stop;
   return token;
}

/* A decimal number at the start of the token, optionally negative. */
static bool cd_token_to_int(const char *ptr, size_t len, int32_t *value)
{
   size_t   i        = 0;
   bool     negative = false;
   uint32_t v        = 0;

   if (len > 0 && ptr[0] == '-')
   {
      negative = true;
      i        = 1;
   }
   if (i == len || ptr[i] < '0' || ptr[i] > '9')
      return false;

   for (; i < len && ptr[i] >= '0' && ptr[i] <= '9'; i++)
   {
      if (v > (0x7FFFFFFFu - (uint32_t)(ptr[i] - '0')) / 10)
         return false;
      v = v * 10 + (uint32_t)(ptr[i] - '0');
   }

   *value = negative ? -(int32_t)v : (int32_t)v;
   return true;
}

static bool cue_get_msf(const cd_token_t *token, cd_position_t *msf)
{
   static const int32_t max_values[3] = {0x7FFFFFFF, 60, 75};
   uint32_t parts[3];
   uint32_t part  = 0;
   size_t   start = 0;

   for (;;)
   {
      size_t  stop;
      int32_t value;

      while (start < token->len && token->ptr[start] < '0')
         start++;
      if (start == token->len)
         return false;

      stop = start;
      while (stop < token->len && token->ptr[stop] >= '0' && token->ptr[stop] <= '9')
         stop++;

      if (!cd_token_to_int(token->ptr + start, stop - start, &value) || value < 0 || value > max_values[part])
         return false;

      parts[part++] = (uint32_t)value;
      if (part == 3)
         break;

      while (stop < token->len && isspace((unsigned char)token->ptr[stop]))
         stop++;
      if (stop == token->len || token->ptr[stop] != ':')
         return false;
      start = stop + 1;
   }

   msf->minute = (uint8_t)parts[0];
   msf->second = (uint8_t)parts[1];
   msf->frame  = (uint8_t)parts[2];
   return true;
}

static int cd_position_compare(const cd_position_t *a, const cd_position_t *b)
{
   if (a->minute != b->minute)
      return (int)a->minute - (int)b->minute;
   if (a->second != b->second)
      return (int)a->second - (int)b->second;
   return (int)a->frame - (int)b->frame;
}

static cue_track_t *cue_get_track(cue_sheet_t *sheet, uint32_t number)
{
   uint32_t i;
   for (i = 0; i < sheet->num_tracks; i++)
   {
      if (sheet->tracks[i].number == number)
         return &sheet->tracks[i];
   }
   return NULL;
}

static bool cue_complete_last_track(cue_sheet_t *sheet, uint32_t line_number, char *error)
{
   cue_track_t *track = &sheet->tracks[sheet->num_tracks];
   uint32_t     i;

   if (!sheet->has_current_track)
      return true;

   if (!track->has_index[1])
   {
      cd_image_error(error, s_channel, "Cue parse error at line %u: Track %u is missing index 1", line_number,
            track->number);
      return false;
   }

   for (i = 1; i <= CUE_MAX_INDEX_NUMBER; i++)
   {
      if (track->has_index[i] && track->has_index[i - 1]
            && cd_position_compare(&track->indices[i - 1], &track->indices[i]) > 0)
      {
         cd_image_error(error, s_channel, "Cue parse error at line %u: Index %u is after index %u in track %u",
               line_number, i - 1, i, track->number);
         return false;
      }
   }

   if (track->has_index[0] && track->has_zero_pregap)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING,
            "Zero pregap and index 0 specified in track %u, ignoring zero pregap", track->number);
      track->has_zero_pregap = false;
   }

   track->start = track->indices[1];
   sheet->num_tracks++;
   sheet->has_current_track = false;
   return true;
}

static bool cue_parse_line(cue_sheet_t *sheet, const char *line, const char *end, uint32_t line_number, char *error)
{
   static const char *const ignored[] = {
      "REM", "CATALOG", "CDTEXTFILE", "ISRC", "TRACK_ISRC", "TITLE", "PERFORMER", "SONGWRITER", "COMPOSER",
      "ARRANGER", "MESSAGE", "DISC_ID", "GENRE", "TOC_INFO1", "TOC_INFO2", "UPC_EAN", "SIZE_INFO"
   };
   static const struct
   {
      const char        *name;
      enum cd_track_mode mode;
   } modes[] = {
      {"AUDIO", CD_TRACK_AUDIO},           {"MODE1/2048", CD_TRACK_MODE1},
      {"MODE1/2352", CD_TRACK_MODE1_RAW},  {"MODE2/2336", CD_TRACK_MODE2},
      {"MODE2/2048", CD_TRACK_MODE2_FORM1}, {"MODE2/2342", CD_TRACK_MODE2_FORM2},
      {"MODE2/2332", CD_TRACK_MODE2_FORM_MIX}, {"MODE2/2352", CD_TRACK_MODE2_RAW}
   };
   cue_track_t     *track   = &sheet->tracks[sheet->num_tracks];
   const cd_token_t command = cue_get_token(&line, end);
   const char      *problem = NULL;
   cd_token_t       arg;
   unsigned         i;

   if (command.len == 0)
      return true;

   if (cd_token_match(&command, "FILE"))
   {
      const cd_token_t filename = cue_get_token(&line, end);
      arg = cue_get_token(&line, end);
      if (filename.len == 0)
         problem = "Missing filename";
      else if (!cd_token_match(&arg, "BINARY"))
         problem = "Only BINARY modes are supported";
      else
      {
         /* The same name always gets the same entry. */
         uint32_t file;
         for (file = 0; file < sheet->num_files; file++)
         {
            if (sheet->files[file].len == filename.len
                  && memcmp(sheet->files[file].ptr, filename.ptr, filename.len) == 0)
               break;
         }
         if (file == sheet->num_files)
         {
            if (file > CUE_MAX_TRACK_NUMBER)
               problem = "Too many files";
            else
               sheet->files[sheet->num_files++] = filename;
         }
         sheet->current_file     = file;
         sheet->has_current_file = true;
      }
   }
   else if (cd_token_match(&command, "TRACK"))
   {
      int32_t track_number = 0;

      if (!cue_complete_last_track(sheet, line_number, error))
         return false;
      track = &sheet->tracks[sheet->num_tracks];

      arg = cue_get_token(&line, end);
      if (!sheet->has_current_file)
         problem = "Starting a track declaration without a file set";
      else if (sheet->num_tracks == CUE_MAX_TRACK_NUMBER)
         problem = "Too many tracks";
      else if (arg.len == 0)
         problem = "Missing track number";
      else if (!cd_token_to_int(arg.ptr, arg.len, &track_number) || track_number < 1
            || track_number > CUE_MAX_TRACK_NUMBER)
      {
         cd_image_error(error, s_channel, "Cue parse error at line %u: Invalid track number %d", line_number,
               (int)track_number);
         return false;
      }
      else
      {
         arg = cue_get_token(&line, end);
         for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
         {
            if (cd_token_match(&arg, modes[i].name))
               break;
         }
         if (i == sizeof(modes) / sizeof(modes[0]))
         {
            cd_image_error(error, s_channel, "Cue parse error at line %u: Invalid mode: '%.*s'", line_number,
                  (int)arg.len, arg.ptr ? arg.ptr : "");
            return false;
         }

         memset(track, 0, sizeof(*track));
         track->number            = (uint32_t)track_number;
         track->file              = sheet->current_file;
         track->mode              = modes[i].mode;
         sheet->has_current_track = true;
      }
   }
   else if (cd_token_match(&command, "INDEX"))
   {
      int32_t       index_number = -1;
      cd_position_t msf;

      arg = cue_get_token(&line, end);
      if (!sheet->has_current_track)
         problem = "Setting index without track";
      else if (arg.len == 0)
         problem = "Missing index number";
      else if (!cd_token_to_int(arg.ptr, arg.len, &index_number) || index_number < 0
            || index_number > CUE_MAX_INDEX_NUMBER)
      {
         cd_image_error(error, s_channel, "Cue parse error at line %u: Invalid index number %d", line_number,
               (int)index_number);
         return false;
      }
      else if (track->has_index[index_number])
      {
         cd_image_error(error, s_channel, "Cue parse error at line %u: Duplicate index %d", line_number,
               (int)index_number);
         return false;
      }
      else
      {
         arg = cue_get_token(&line, end);
         if (arg.len == 0)
            problem = "Missing index location";
         else if (!cue_get_msf(&arg, &msf))
         {
            cd_image_error(error, s_channel, "Cue parse error at line %u: Invalid index location '%.*s'", line_number,
                  (int)arg.len, arg.ptr);
            return false;
         }
         else
         {
            track->indices[index_number]   = msf;
            track->has_index[index_number] = true;
         }
      }
   }
   else if (cd_token_match(&command, "PREGAP"))
   {
      cd_position_t msf;

      arg = cue_get_token(&line, end);
      if (!sheet->has_current_track)
         problem = "Setting pregap without track";
      else if (track->has_zero_pregap)
      {
         cd_image_error(error, s_channel, "Cue parse error at line %u: Pregap already specified for track %u",
               line_number, track->number);
         return false;
      }
      else if (arg.len == 0)
         problem = "Missing pregap location";
      else if (!cue_get_msf(&arg, &msf))
      {
         cd_image_error(error, s_channel, "Cue parse error at line %u: Invalid pregap location '%.*s'", line_number,
               (int)arg.len, arg.ptr);
         return false;
      }
      else
      {
         track->zero_pregap     = msf;
         track->has_zero_pregap = true;
      }
   }
   else if (cd_token_match(&command, "FLAGS"))
   {
      if (!sheet->has_current_track)
         problem = "Flags command outside of track";
      else
      {
         for (;;)
         {
            arg = cue_get_token(&line, end);
            if (arg.len == 0)
               break;
            if (cd_token_match(&arg, "PRE"))
               track->flags |= CUE_TRACK_FLAG_PREEMPHASIS;
            else if (cd_token_match(&arg, "DCP"))
               track->flags |= CUE_TRACK_FLAG_COPY_PERMITTED;
            else if (cd_token_match(&arg, "4CH"))
               track->flags |= CUE_TRACK_FLAG_FOUR_CHANNEL;
            else if (cd_token_match(&arg, "SCMS"))
               track->flags |= CUE_TRACK_FLAG_SERIAL_COPY_MGMT;
            else
               Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Unknown track flag '%.*s'", (int)arg.len, arg.ptr);
         }
      }
   }
   else if (cd_token_match(&command, "POSTGAP"))
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_WARNING, "Ignoring 'POSTGAP' command");
   }
   else
   {
      for (i = 0; i < sizeof(ignored) / sizeof(ignored[0]); i++)
      {
         if (cd_token_match(&command, ignored[i]))
            return true;
      }
      cd_image_error(error, s_channel, "Cue parse error at line %u: Invalid command '%.*s'", line_number,
            (int)command.len, command.ptr);
      return false;
   }

   if (problem)
   {
      cd_image_error(error, s_channel, "Cue parse error at line %u: %s", line_number, problem);
      return false;
   }
   return true;
}

/* Parses a sheet where its text is; the sheet's names keep pointing into it. */
static bool cue_parse(cue_sheet_t *sheet, const char *text, size_t size, char *error)
{
   const char *line        = text;
   const char *const end   = text + size;
   uint32_t    line_number = 1;
   uint32_t    i;

   while (line < end)
   {
      const char *line_end = (const char*)memchr(line, '\n', (size_t)(end - line));
      if (!line_end)
         line_end = end;
      if (!cue_parse_line(sheet, line, line_end, line_number, error))
         return false;
      line = (line_end < end) ? (line_end + 1) : end;
      line_number++;
   }

   if (!cue_complete_last_track(sheet, line_number, error))
      return false;

   /* A track ends where the next one in the same file starts. */
   for (i = 0; i < sheet->num_tracks; i++)
   {
      const cue_track_t *track    = &sheet->tracks[i];
      cue_track_t       *previous = (track->number > 1) ? cue_get_track(sheet, track->number - 1) : NULL;

      if (previous && previous->file == track->file)
      {
         const cd_position_t *start_index = track->has_index[0] ? &track->indices[0] : &track->indices[1];

         if (cd_position_compare(&previous->start, &track->start) > 0)
         {
            cd_image_error(error, s_channel,
                  "Cue parse error at line %u: Track %u start greater than track %u start", line_number,
                  previous->number, track->number);
            return false;
         }

         previous->length     = cd_position_from_lba(CD_POSITION_TO_LBA(*start_index) - CD_POSITION_TO_LBA(previous->start));
         previous->has_length = true;
      }
   }

   return true;
}

static void cd_image_cue_destroy(cd_image_t *image)
{
   cd_image_cue_t *cue = (cd_image_cue_t*)image;
   uint32_t        i;

   for (i = 0; i < cue->num_files; i++)
      cd_image_file_close(&cue->files[i]);
   free(cue->files);
}

static bool cd_image_cue_read_sector(cd_image_t *image, void *buffer, const cd_index_t *index, cd_lba_t lba_in_index)
{
   return cd_image_file_read(&((cd_image_cue_t*)image)->files[index->file_index],
         index->file_offset + ((uint64_t)lba_in_index * index->file_sector_size), buffer, index->file_sector_size);
}

static const uint8_t *cd_image_cue_lend_sector(cd_image_t *image, const cd_index_t *index, cd_lba_t lba_in_index)
{
   return cd_image_file_lend(&((cd_image_cue_t*)image)->files[index->file_index],
         index->file_offset + ((uint64_t)lba_in_index * index->file_sector_size), CD_RAW_SECTOR_SIZE);
}

static const cd_image_vtable_t s_cue_vtable = {
   cd_image_cue_destroy, cd_image_cue_read_sector, NULL, NULL, NULL, NULL, NULL, NULL, NULL, cd_image_cue_lend_sector
};

static bool cd_image_cue_build(cd_image_cue_t *cue, cue_sheet_t *sheet, const char *filename, char *error)
{
   cd_image_t *image    = &cue->base;
   uint32_t    disc_lba = 0;
   uint32_t    track_num;

   bool        any_file = false;

   /* One entry per file the sheet names, opened when a track first uses it. */
   if (!(cue->files = (cd_image_file_t*)calloc(sheet->num_files ? sheet->num_files : 1, sizeof(cd_image_file_t))))
      return false;
   cue->num_files = sheet->num_files;

   for (track_num = 1; track_num <= CUE_MAX_TRACK_NUMBER; track_num++)
   {
      const cue_track_t *track = cue_get_track(sheet, track_num);
      cd_image_file_t   *file;
      uint32_t           track_sector_size, track_start, track_length, pregap_frames, last_index_offset;
      uint32_t           track_end, index_num;
      uint8_t            control;
      cd_index_t         index;
      cd_track_t         image_track;

      if (!track)
         break;

      file = &cue->files[track->file];
      if (!file->fp)
      {
         const cd_token_t *name = &sheet->files[track->file];
         char             *path = cd_path_resolve(filename, name->ptr, name->len);
         bool              ok   = path && cd_image_file_open(file, path);

         if (!ok && !any_file)
         {
            /* Sheets naming a file that was since renamed are common: for the first file, try
             * the sheet's own name. */
            char *alternative = cd_image_replace_extension(filename, "bin");
            ok = alternative && cd_image_file_open(file, alternative);
            if (ok)
               Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING,
                     "Your cue sheet references an invalid file '%.*s', but this was found at '%s' instead.",
                     (int)name->len, name->ptr, alternative);
            free(alternative);
         }

         if (!ok)
         {
            cd_image_error(error, s_channel, "Failed to open track filename '%s' (from '%.*s' and '%s'): errno %d",
                  path ? path : "", (int)name->len, name->ptr, filename, errno);
            free(path);
            return false;
         }
         free(path);
         any_file = true;
      }

      track_sector_size = cd_track_mode_sector_sizes[track->mode];
      track_start       = CD_POSITION_TO_LBA(track->start);

      control = (track->mode != CD_TRACK_AUDIO) ? CD_Q_CONTROL_DATA : 0;
      if (track->flags & CUE_TRACK_FLAG_PREEMPHASIS)
         control |= CD_Q_CONTROL_PREEMPHASIS;
      if (track->flags & CUE_TRACK_FLAG_COPY_PERMITTED)
         control |= CD_Q_CONTROL_COPY_PERMITTED;
      if (track->flags & CUE_TRACK_FLAG_FOUR_CHANNEL)
         control |= CD_Q_CONTROL_FOUR_CHANNEL;

      if (track->has_length)
         track_length = CD_POSITION_TO_LBA(track->length);
      else
      {
         /* The last track of a file runs to its end. */
         const int64_t  size         = cd_image_file_size(file);
         const uint64_t file_sectors = (size > 0) ? ((uint64_t)size / track_sector_size) : 0;
         if (track_start >= file_sectors)
         {
            cd_image_error(error, s_channel,
                  "Failed to open track %u in '%s': track start is out of range (%u vs %lu)", track_num, filename,
                  track_start, (unsigned long)file_sectors);
            return false;
         }
         track_length = (uint32_t)(file_sectors - track_start);
      }

      if (track->has_index[0])
      {
         /* The pregap is in the file, ahead of index 1. */
         pregap_frames = CD_POSITION_TO_LBA(track->indices[1]) - CD_POSITION_TO_LBA(track->indices[0]);
         cd_index_init_pregap(&index, disc_lba, pregap_frames, track_num, track->mode, control);
         index.file_index       = track->file;
         index.file_offset      = (uint64_t)(track_start - pregap_frames) * track_sector_size;
         index.file_sector_size = track_sector_size;
         if (!cd_image_add_index(image, &index))
            return false;
         disc_lba += pregap_frames;
      }
      else
      {
         /* Older dumps leave out the two second pregap of track 1, and of later data tracks sharing
          * its file. An audio disc is taken at its word: adding them there breaks games. */
         const bool is_multi_track_bin = (track_num > 1 && image->num_indices > 0
               && track->file == image->indices[0].file_index);
         const bool likely_audio_cd    = (cue_get_track(sheet, 1)->mode == CD_TRACK_AUDIO);

         pregap_frames = track->has_zero_pregap ? CD_POSITION_TO_LBA(track->zero_pregap) : 0;
         if ((track_num == 1 || is_multi_track_bin) && !track->has_zero_pregap && (track_num == 1 || !likely_audio_cd))
            pregap_frames = 2 * CD_FRAMES_PER_SECOND;

         if (pregap_frames > 0)
         {
            cd_index_init_pregap(&index, disc_lba, pregap_frames, track_num, track->mode, control);
            if (!cd_image_add_index(image, &index))
               return false;
            disc_lba += pregap_frames;
         }
      }

      image_track.track_number = track_num;
      image_track.start_lba    = disc_lba;
      image_track.first_index  = image->num_indices;
      image_track.length       = track_length + pregap_frames;
      image_track.mode         = track->mode;
      image_track.control      = control;
      if (!cd_image_add_track(image, &image_track))
         return false;

      memset(&index, 0, sizeof(index));
      index.start_lba_on_disc = disc_lba;
      index.track_number      = track_num;
      index.index_number      = 1;
      index.file_index        = track->file;
      index.file_sector_size  = track_sector_size;
      index.file_offset       = (uint64_t)track_start * track_sector_size;
      index.mode              = track->mode;
      index.control           = control;

      /* One image index per sheet index, each running to the next. */
      last_index_offset = track_start;
      for (index_num = 1; index_num <= CUE_MAX_INDEX_NUMBER && track->has_index[index_num]; index_num++)
      {
         const uint32_t index_offset = CD_POSITION_TO_LBA(track->indices[index_num]);

         if (index_offset > last_index_offset)
         {
            index.length = index_offset - last_index_offset;
            if (!cd_image_add_index(image, &index))
               return false;
            disc_lba                 += index.length;
            index.start_lba_in_track += index.length;
            index.start_lba_on_disc   = disc_lba;
            index.length              = 0;
         }

         index.file_offset  = (uint64_t)index_offset * track_sector_size;
         index.index_number = index_num;
         last_index_offset  = index_offset;
      }

      track_end = track_start + track_length;
      if (track_end > last_index_offset)
      {
         index.length = track_end - last_index_offset;
         if (!cd_image_add_index(image, &index))
            return false;
         disc_lba += index.length;
      }
   }

   if (image->num_tracks == 0)
   {
      cd_image_error(error, s_channel, "File '%s' contains no tracks", filename);
      return false;
   }

   image->lba_count = disc_lba;
   return cd_image_add_lead_out_index(image);
}

static cd_image_t *cd_image_open_cue(const char *filename, uint8_t open_flags, char *error)
{
   cd_image_cue_t *cue     = (cd_image_cue_t*)cd_image_alloc(sizeof(*cue), &s_cue_vtable, open_flags);
   cue_sheet_t    *sheet   = (cue_sheet_t*)calloc(1, sizeof(*sheet));
   void           *text    = NULL;
   int64_t         size    = 0;
   RFILE          *mapping = NULL;
   bool            ok      = false;

   if (cue && sheet)
   {
      /* The sheet is parsed where the file is and returned once the image is built. */
      if (!filestream_read_file_or_map(filename, &text, &size, RETRO_VFS_FILE_ACCESS_HINT_NONE, &mapping))
         cd_image_error(error, s_channel, "Failed to open cuesheet '%s': errno %d", filename, errno);
      else
      {
         ok = cue_parse(sheet, (const char*)text, (size_t)size, error)
            && cd_image_set_filename(&cue->base, filename)
            && cd_image_cue_build(cue, sheet, filename, error);
         if (mapping)
            filestream_close(mapping);
         else
            free(text);
      }
   }

   free(sheet);
   if (ok)
   {
      cd_image_load_subchannel(&cue->base, filename);
      if (cd_image_seek_to_start(&cue->base))
         return &cue->base;
   }
   cd_image_destroy(cue ? &cue->base : NULL);
   return NULL;
}

/*
 * Playlist (.m3u)
 */

static void cd_image_m3u_destroy(cd_image_t *image)
{
   cd_image_m3u_t *m3u = (cd_image_m3u_t*)image;
   uint32_t        i;

   cd_image_destroy(m3u->current_image);
   for (i = 0; i < m3u->num_entries; i++)
   {
      free(m3u->entries[i].filename);
      free(m3u->entries[i].title);
   }
   free(m3u->entries);
}

static bool cd_image_m3u_read_sector(cd_image_t *image, void *buffer, const cd_index_t *index, cd_lba_t lba_in_index)
{
   cd_image_t *current = ((cd_image_m3u_t*)image)->current_image;
   return current->vt->read_sector_from_index(current, buffer, index, lba_in_index);
}

static const uint8_t *cd_image_m3u_lend_sector(cd_image_t *image, const cd_index_t *index, cd_lba_t lba_in_index)
{
   cd_image_t *current = ((cd_image_m3u_t*)image)->current_image;
   return current->vt->lend_sector ? current->vt->lend_sector(current, index, lba_in_index) : NULL;
}

static bool cd_image_m3u_read_subchannel_q(cd_image_t *image, cd_subchannel_q_t *subq, const cd_index_t *index,
      cd_lba_t lba_in_index)
{
   cd_image_t *current = ((cd_image_m3u_t*)image)->current_image;
   if (current->vt->read_subchannel_q)
      return current->vt->read_subchannel_q(current, subq, index, lba_in_index);
   return cd_image_default_read_subchannel_q(current, subq, index, lba_in_index);
}

static uint32_t cd_image_m3u_get_sub_image_count(const cd_image_t *image)
{
   return ((const cd_image_m3u_t*)image)->num_entries;
}

static uint32_t cd_image_m3u_get_current_sub_image(const cd_image_t *image)
{
   return ((const cd_image_m3u_t*)image)->current_image_index;
}

static bool cd_image_m3u_switch_sub_image(cd_image_t *image, uint32_t index, char *error)
{
   cd_image_m3u_t *m3u = (cd_image_m3u_t*)image;
   cd_image_t     *new_image;

   if (index >= m3u->num_entries)
      return false;
   if (index == m3u->current_image_index)
      return true;

   new_image = cd_image_open(m3u->entries[index].filename, image->open_flags, error);
   if (!new_image || !cd_image_copy_toc(image, new_image))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to load subimage %u (%s)", index,
            m3u->entries[index].filename);
      cd_image_destroy(new_image);
      return false;
   }

   cd_image_destroy(m3u->current_image);
   m3u->current_image       = new_image;
   m3u->current_image_index = index;
   cd_image_seek_to_start(image);
   return true;
}

static size_t cd_image_m3u_get_sub_image_metadata(const cd_image_t *image, uint32_t index, const char *type,
      char *out, size_t out_size)
{
   const cd_image_m3u_t *m3u = (const cd_image_m3u_t*)image;
   const m3u_entry_t    *entry;

   if (index >= m3u->num_entries)
      return 0;
   entry = &m3u->entries[index];

   if (strcmp(type, "title") == 0)
      return cd_image_copy_string(out, out_size, entry->title, strlen(entry->title));
   if (strcmp(type, "file_title") == 0)
   {
      size_t      length;
      const char *title = cd_image_file_title(entry->filename, &length);
      return cd_image_copy_string(out, out_size, title, length);
   }
   if (strcmp(type, "file_path") == 0)
      return cd_image_copy_string(out, out_size, entry->filename, strlen(entry->filename));
   return 0;
}

static const cd_image_vtable_t s_m3u_vtable = {
   cd_image_m3u_destroy, cd_image_m3u_read_sector, cd_image_m3u_read_subchannel_q,
   NULL, cd_image_m3u_get_sub_image_count,
   cd_image_m3u_get_current_sub_image, cd_image_m3u_switch_sub_image, cd_image_m3u_get_sub_image_metadata,
   NULL, cd_image_m3u_lend_sector
};

static cd_image_t *cd_image_open_m3u(const char *filename, uint8_t open_flags, char *error)
{
   cd_image_m3u_t *m3u     = (cd_image_m3u_t*)cd_image_alloc(sizeof(*m3u), &s_m3u_vtable, open_flags);
   void           *text    = NULL;
   int64_t         size    = 0;
   RFILE          *mapping = NULL;
   const char     *line, *file_end;

   if (!m3u)
      return NULL;
   m3u->current_image_index = 0xFFFFFFFFu;
   m3u->base.has_sub_images = true;

   /* The playlist is read where the file is; only its entries are copied out. */
   if (!filestream_read_file_or_map(filename, &text, &size, RETRO_VFS_FILE_ACCESS_HINT_NONE, &mapping) || size <= 0)
   {
      cd_image_error(error, s_channel, "Failed to read M3u file");
      goto fail;
   }

   line     = (const char*)text;
   file_end = line + size;
   while (line < file_end)
   {
      const char  *line_end = (const char*)memchr(line, '\n', (size_t)(file_end - line));
      const char  *start    = line;
      const char  *last;
      m3u_entry_t *entries;
      m3u_entry_t  entry;
      const char  *title;
      size_t       title_length;

      if (!line_end)
         line_end = file_end;
      line = (line_end < file_end) ? (line_end + 1) : file_end;

      while (start < line_end && isspace((unsigned char)*start))
         start++;
      /* Blank lines and comments. */
      if (start == line_end || *start == '#')
         continue;

      last = line_end - 1;
      while (last > start && isspace((unsigned char)*last))
         last--;
      if (start == last)
         continue;

      entries = (m3u_entry_t*)cd_array_grow(m3u->entries, m3u->num_entries, sizeof(m3u_entry_t));
      if (!entries)
         break;
      m3u->entries = entries;

      entry.filename = cd_path_resolve(filename, start, (size_t)(last - start) + 1);
      if (!entry.filename)
         break;
      title       = cd_image_file_title(entry.filename, &title_length);
      entry.title = cd_strndup(title, title_length);
      if (!entry.title)
      {
         free(entry.filename);
         break;
      }
      m3u->entries[m3u->num_entries++] = entry;
   }

   if (mapping)
      filestream_close(mapping);
   else
      free(text);

   Log_Writef(s_channel, s_channel, LOGLEVEL_INFO, "Loaded %u paths from m3u '%s'", m3u->num_entries, filename);

   if (m3u->num_entries > 0 && cd_image_set_filename(&m3u->base, filename)
         && cd_image_m3u_switch_sub_image(&m3u->base, 0, error))
      return &m3u->base;

fail:
   cd_image_destroy(&m3u->base);
   return NULL;
}

/*
 * Media descriptor (.mds with its .mdf)
 */

static uint32_t cd_read_le32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool cd_image_mds_read_sector(cd_image_t *image, void *buffer, const cd_index_t *index, cd_lba_t lba_in_index)
{
   /* A sector may be followed by its sub-channel data, which is not wanted here. */
   return cd_image_file_read(&((cd_image_bin_t*)image)->file,
         index->file_offset + ((uint64_t)lba_in_index * index->file_sector_size), buffer, CD_RAW_SECTOR_SIZE);
}

static bool cd_image_mds_read_recorded_q(cd_image_t *image, uint8_t *q, const cd_index_t *index, cd_lba_t lba_in_index)
{
   uint8_t subchannel[96];

   if (index->file_sector_size != CD_RAW_SECTOR_SIZE + sizeof(subchannel)
         || !cd_image_file_read(&((cd_image_bin_t*)image)->file,
            index->file_offset + ((uint64_t)lba_in_index * index->file_sector_size) + CD_RAW_SECTOR_SIZE, subchannel,
            sizeof(subchannel)))
      return false;
   cd_image_deinterleave_q(subchannel, q);
   return true;
}

/* The same single file of sectors as a raw image. */
static const cd_image_vtable_t s_mds_vtable = {
   cd_image_bin_destroy, cd_image_mds_read_sector, NULL, NULL, NULL, NULL, NULL, NULL, cd_image_mds_read_recorded_q,
   cd_image_bin_lend_sector
};

static bool cd_image_mds_parse(cd_image_t *image, const uint8_t *mds, size_t mds_size, const char *filename,
      char *error)
{
   uint32_t session_offset, track_count, track_offset, track_number;

   if (mds_size < 0x54)
   {
      cd_image_error(error, s_channel, "Failed to read mds file '%s'", filename);
      return false;
   }
   if (memcmp(mds, "MEDIA DESCRIPTOR", 16) != 0)
   {
      cd_image_error(error, s_channel, "Incorrect signature in '%s'", filename);
      return false;
   }

   session_offset = cd_read_le32(&mds[0x50]);
   if (session_offset > mds_size || (mds_size - session_offset) < 24)
   {
      cd_image_error(error, s_channel, "Invalid session offset in '%s'", filename);
      return false;
   }

   track_count  = (uint32_t)mds[session_offset + 14] | ((uint32_t)mds[session_offset + 15] << 8);
   track_offset = cd_read_le32(&mds[session_offset + 20]);
   if (track_count > 99 || track_offset >= mds_size)
   {
      cd_image_error(error, s_channel, "Invalid track count/block offset %u/%u in '%s'", track_count, track_offset,
            filename);
      return false;
   }

   /* Entries numbered A0h and up describe the session, not tracks. */
   while ((mds_size - track_offset) >= MDS_TRACK_ENTRY_SIZE && mds[track_offset + MDS_TRACK_NUMBER] >= 0xA0)
      track_offset += MDS_TRACK_ENTRY_SIZE;

   for (track_number = 1; track_number <= track_count; track_number++)
   {
      const uint8_t     *entry = &mds[track_offset];
      uint32_t           track_sector_size, extra_offset, track_start_lba, track_file_offset, track_pregap;
      uint32_t           track_length;
      enum cd_track_mode mode;
      uint8_t            control;
      cd_index_t         index;
      cd_track_t         track;

      if ((mds_size - track_offset) < MDS_TRACK_ENTRY_SIZE)
      {
         cd_image_error(error, s_channel, "End of file in '%s' at track %u", filename, track_number);
         return false;
      }
      track_offset += MDS_TRACK_ENTRY_SIZE;

      if (CD_BCD_TO_BINARY(entry[MDS_TRACK_NUMBER]) != track_number)
      {
         cd_image_error(error, s_channel, "Unexpected track number 0x%02X in track %u", entry[MDS_TRACK_NUMBER],
               track_number);
         return false;
      }

      track_sector_size = entry[MDS_TRACK_HAS_SUBCHANNEL] ? 2448 : CD_RAW_SECTOR_SIZE;
      mode              = (entry[MDS_TRACK_TYPE] == 0xA9) ? CD_TRACK_AUDIO : CD_TRACK_MODE2_RAW;
      control           = (mode != CD_TRACK_AUDIO) ? CD_Q_CONTROL_DATA : 0;
      extra_offset      = cd_read_le32(&entry[MDS_TRACK_EXTRA_OFFSET]);

      if (extra_offset > mds_size || (mds_size - extra_offset) < 8)
      {
         cd_image_error(error, s_channel, "Invalid extra offset %u in track %u", extra_offset, track_number);
         return false;
      }

      track_start_lba   = (uint32_t)CD_BCD_TO_BINARY(entry[MDS_TRACK_START_MSF]) * CD_FRAMES_PER_MINUTE
                        + (uint32_t)CD_BCD_TO_BINARY(entry[MDS_TRACK_START_MSF + 1]) * CD_FRAMES_PER_SECOND
                        + (uint32_t)CD_BCD_TO_BINARY(entry[MDS_TRACK_START_MSF + 2]);
      track_file_offset = cd_read_le32(&entry[MDS_TRACK_OFFSET_IN_MDF]);
      track_pregap      = cd_read_le32(&mds[extra_offset]);
      track_length      = cd_read_le32(&mds[extra_offset + 4]);

      if (track_pregap > 0)
      {
         if (track_pregap > track_start_lba)
         {
            cd_image_error(error, s_channel, "Track pregap %u is too large for start lba %u", track_pregap,
                  track_start_lba);
            return false;
         }

         cd_index_init_pregap(&index, track_start_lba - track_pregap, track_pregap, track_number, mode, control);
         /* Every pregap but the first track's is in the file. */
         if (track_number > 1)
         {
            index.file_offset      = track_file_offset;
            index.file_sector_size = track_sector_size;
            track_file_offset     += track_pregap * track_sector_size;
         }
         if (!cd_image_add_index(image, &index))
            return false;
      }

      track.track_number = track_number;
      track.start_lba    = track_start_lba;
      track.first_index  = image->num_indices;
      track.length       = track_length;
      track.mode         = mode;
      track.control      = control;

      memset(&index, 0, sizeof(index));
      index.start_lba_on_disc = track_start_lba;
      index.track_number      = track_number;
      index.index_number      = 1;
      index.file_sector_size  = track_sector_size;
      index.file_offset       = track_file_offset;
      index.mode              = mode;
      index.control           = control;
      index.length            = track_length;

      if (!cd_image_add_track(image, &track) || !cd_image_add_index(image, &index))
         return false;
   }

   if (image->num_tracks == 0)
   {
      cd_image_error(error, s_channel, "File '%s' contains no tracks", filename);
      return false;
   }

   image->lba_count = image->tracks[image->num_tracks - 1].start_lba + image->tracks[image->num_tracks - 1].length;
   return cd_image_add_lead_out_index(image);
}

static cd_image_t *cd_image_open_mds(const char *filename, uint8_t open_flags, char *error)
{
   cd_image_bin_t *mds          = (cd_image_bin_t*)cd_image_alloc(sizeof(*mds), &s_mds_vtable, open_flags);
   char           *mdf_filename = cd_image_replace_extension(filename, "mdf");
   void           *data         = NULL;
   int64_t         size         = 0;
   RFILE          *mapping      = NULL;
   bool            ok           = false;

   if (mds && mdf_filename)
   {
      /* The descriptor is parsed where the file is and returned afterwards. */
      if (!filestream_read_file_or_map(filename, &data, &size, RETRO_VFS_FILE_ACCESS_HINT_NONE, &mapping))
         cd_image_error(error, s_channel, "Failed to open mds '%s': errno %d", filename, errno);
      else
      {
         if (!cd_image_file_open(&mds->file, mdf_filename))
            cd_image_error(error, s_channel, "Failed to open mdf file '%s': errno %d", mdf_filename, errno);
         else
            ok = cd_image_mds_parse(&mds->base, (const uint8_t*)data, (size_t)size, filename, error)
               && cd_image_set_filename(&mds->base, filename);
         if (mapping)
            filestream_close(mapping);
         else
            free(data);
      }
   }

   free(mdf_filename);
   if (ok)
   {
      cd_image_load_subchannel(&mds->base, filename);
      if (cd_image_seek_to_start(&mds->base))
         return &mds->base;
   }
   cd_image_destroy(mds ? &mds->base : NULL);
   return NULL;
}

/*
 * Image held in RAM
 */

static void cd_image_memory_destroy(cd_image_t *image)
{
   free(((cd_image_memory_t*)image)->memory);
}

static bool cd_image_memory_read_sector(cd_image_t *image, void *buffer, const cd_index_t *index,
      cd_lba_t lba_in_index)
{
   const cd_image_memory_t *mem           = (const cd_image_memory_t*)image;
   const uint64_t           sector_number = index->file_offset + lba_in_index;

   if (sector_number >= mem->memory_sectors)
      return false;
   memcpy(buffer, &mem->memory[(size_t)sector_number * CD_RAW_SECTOR_SIZE], CD_RAW_SECTOR_SIZE);
   return true;
}

static const uint8_t *cd_image_memory_lend_sector(cd_image_t *image, const cd_index_t *index, cd_lba_t lba_in_index)
{
   const cd_image_memory_t *mem           = (const cd_image_memory_t*)image;
   const uint64_t           sector_number = index->file_offset + lba_in_index;

   return (sector_number < mem->memory_sectors) ? &mem->memory[(size_t)sector_number * CD_RAW_SECTOR_SIZE] : NULL;
}

static const cd_image_vtable_t s_memory_vtable = {
   cd_image_memory_destroy, cd_image_memory_read_sector, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
   cd_image_memory_lend_sector
};

/* data_transfer source: whole decoded sectors up to the pacing hint, rounded up to one. Returns the
 * bytes produced, 0 at the end, negative when a read fails. */
static int64_t cd_image_memory_produce(void *ud, uint8_t *dst, size_t n)
{
   sector_producer_t *prod     = (sector_producer_t*)ud;
   cd_image_t        *image    = prod->image;
   int64_t            produced = 0;

   do
   {
      const cd_index_t *index;

      /* Past finished indices and those with nothing in the file (blank pregaps). */
      while (prod->index_index < image->num_indices
            && (image->indices[prod->index_index].file_sector_size == 0
             || prod->lba_in_index >= image->indices[prod->index_index].length))
      {
         prod->index_index++;
         prod->lba_in_index = 0;
      }
      if (prod->index_index >= image->num_indices)
         return produced;

      index = &image->indices[prod->index_index];
      if (!image->vt->read_sector_from_index(image, dst, index, prod->lba_in_index))
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to read LBA %u in index %u", prod->lba_in_index,
               prod->index_index);
         return -1;
      }

      prod->lba_in_index++;
      dst      += CD_RAW_SECTOR_SIZE;
      produced += CD_RAW_SECTOR_SIZE;
   } while ((size_t)produced < n);

   return produced;
}

/* Reports progress from between the fill's pulls. */
static bool cd_image_memory_report(void *ud, size_t avail, size_t len)
{
   const progress_hook_t *hook = (const progress_hook_t*)ud;
   (void)len;
   hook->progress(hook->userdata, NULL, (uint32_t)(avail / CD_RAW_SECTOR_SIZE), hook->range);
   return true;
}

cd_image_t *cd_image_create_memory_image(cd_image_t *image, cd_image_progress_t progress, void *userdata)
{
   cd_image_memory_t *mem = (cd_image_memory_t*)cd_image_alloc(sizeof(*mem), &s_memory_vtable, image->open_flags);
   data_transfer_t   *dt  = NULL;
   sector_producer_t  producer;
   progress_hook_t    hook;
   uint64_t           memory_size;
   size_t             detached_len = 0;
   uint32_t           current_offset = 0;
   uint32_t           i;
   const cd_image_t  *holder       = image;

   if (!mem)
      return NULL;
   if (image->vt == &s_m3u_vtable)
      holder = ((const cd_image_m3u_t*)image)->current_image;

   /* Blank pregaps take no room. */
   for (i = 0; i < image->num_indices; i++)
   {
      if (image->indices[i].file_sector_size > 0)
         mem->memory_sectors += image->indices[i].length;
   }

   memory_size = (uint64_t)CD_RAW_SECTOR_SIZE * mem->memory_sectors;
   if (memory_size >= (uint64_t)(size_t)-1)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Insufficient address space");
      goto fail;
   }

   /* The length is known up front, so the transfer's buffer is one exact allocation that the
    * image adopts. A short read settles the transfer failed, never complete. */
   producer.image        = image;
   producer.index_index  = 0;
   producer.lba_in_index = 0;
   if (!(dt = data_transfer_open_source((size_t)memory_size, cd_image_memory_produce, &producer)))
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to allocate memory for %u sectors",
            mem->memory_sectors);
      goto fail;
   }

   hook.progress = progress;
   hook.userdata = userdata;
   hook.range    = mem->memory_sectors;
   if (progress)
   {
      progress(userdata, "Preloading CD image to RAM...", 0, mem->memory_sectors);
      data_transfer_iterate_while(dt, 0, cd_image_memory_report, &hook);
   }
   else
      data_transfer_iterate_while(dt, 0, NULL, NULL);

   if (!data_transfer_complete(dt))
      goto fail;

   /* A successful detach frees the transfer. */
   mem->memory = data_transfer_source_detach(dt, &detached_len);
   if (mem->memory)
      dt = NULL;
   if (!mem->memory || detached_len != (size_t)memory_size)
      goto fail;

   if (progress)
      progress(userdata, NULL, mem->memory_sectors, mem->memory_sectors);

   for (i = 0; i < image->num_tracks; i++)
   {
      if (!cd_image_add_track(&mem->base, &image->tracks[i]))
         goto fail;
   }

   for (i = 0; i < image->num_indices; i++)
   {
      cd_index_t index = image->indices[i];
      index.file_index = 0;
      if (index.file_sector_size > 0)
      {
         index.file_offset = current_offset;
         current_offset   += index.length;
      }
      if (!cd_image_add_index(&mem->base, &index))
         goto fail;
   }

   mem->base.lba_count = image->lba_count;
   if (!cd_image_set_filename(&mem->base, image->filename ? image->filename : ""))
      goto fail;
   /* What the source found next to it or in it, so that the copy reads the same. */
   if (holder->sbi.count > 0)
   {
      const cd_sbi_t *sbi = &holder->sbi;

      mem->base.sbi.lbas  = (cd_lba_t*)malloc(sbi->count * sizeof(cd_lba_t));
      mem->base.sbi.subqs = (cd_subchannel_q_t*)malloc(sbi->count * sizeof(cd_subchannel_q_t));
      if (!mem->base.sbi.lbas || !mem->base.sbi.subqs)
         goto fail;
      memcpy(mem->base.sbi.lbas, sbi->lbas, sbi->count * sizeof(cd_lba_t));
      memcpy(mem->base.sbi.subqs, sbi->subqs, sbi->count * sizeof(cd_subchannel_q_t));
      mem->base.sbi.count = sbi->count;
   }

   if (cd_image_seek_to_start(&mem->base))
      return &mem->base;

fail:
   if (dt)
      data_transfer_free(dt);
   cd_image_destroy(&mem->base);
   return NULL;
}

/*
 * Opening by extension
 */

cd_image_t *cd_image_open(const char *filename, uint8_t open_flags, char *error)
{
   const char *extension = strrchr(filename, '.');

   if (error)
      error[0] = '\0';

   if (!extension)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid filename: '%s'", filename);
      return NULL;
   }

   if (string_is_equal_noncase(extension, ".cue"))
      return cd_image_open_cue(filename, open_flags, error);
   if (string_is_equal_noncase(extension, ".bin") || string_is_equal_noncase(extension, ".img")
         || string_is_equal_noncase(extension, ".iso"))
      return cd_image_open_bin(filename, open_flags, error);
   if (string_is_equal_noncase(extension, ".chd"))
      return cd_image_open_chd(filename, open_flags, error);
   if (string_is_equal_noncase(extension, ".ecm"))
      return cd_image_open_ecm(filename, open_flags, error);
   if (string_is_equal_noncase(extension, ".mds"))
      return cd_image_open_mds(filename, open_flags, error);
   if (string_is_equal_noncase(extension, ".pbp"))
      return cd_image_open_pbp(filename, open_flags, error);
   if (string_is_equal_noncase(extension, ".m3u"))
      return cd_image_open_m3u(filename, open_flags, error);

   Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Unknown extension '%s' from filename '%s'", extension, filename);
   return NULL;
}

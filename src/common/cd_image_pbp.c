#include "cd_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/deflate.h>

#include "log.h"

#define PBP_TOC_NUM_ENTRIES         102
#define PBP_TOC_ENTRY_SIZE          10
#define PBP_BLOCK_TABLE_NUM_ENTRIES 32256
#define PBP_BLOCK_TABLE_ENTRY_SIZE  32
#define PBP_DISC_TABLE_NUM_ENTRIES  5
/* 16 sectors of 2352 bytes. */
#define PBP_DECOMPRESSED_BLOCK_SIZE 37632
#define PBP_NO_BLOCK                0xFFFFFFFFu

/* Offsets into a TOC entry: type, an unknown byte, the point, where the pregap starts, a zero
 * byte and where the user data starts. */
#define PBP_TOC_TYPE     0
#define PBP_TOC_POINT    2
#define PBP_TOC_PREGAP   3
#define PBP_TOC_USERDATA 7

#define PBP_SFO_MAX_ENTRIES 256
#define PBP_SFO_HEADER_SIZE 20
#define PBP_SFO_ENTRY_SIZE  16

typedef struct pbp_block_info
{
   uint32_t offset; /* from the start of the file; 0 for a block that is not there */
   uint16_t size;
} pbp_block_info_t;

typedef struct cd_image_pbp
{
   cd_image_t       base;
   cd_image_file_t  file;
   void            *inflater;
   /* Where each disc's ISO header is in the file. */
   uint32_t         disc_offsets[PBP_DISC_TABLE_NUM_ENTRIES];
   uint32_t         num_discs;
   uint32_t         current_disc;
   uint32_t         current_block;
   uint32_t         param_sfo_offset;
   uint32_t         data_psar_offset;
   char             title[128];
   uint8_t          toc[PBP_TOC_NUM_ENTRIES][PBP_TOC_ENTRY_SIZE];
   pbp_block_info_t blocks[PBP_BLOCK_TABLE_NUM_ENTRIES];
   uint8_t          decompressed_block[PBP_DECOMPRESSED_BLOCK_SIZE];
   uint8_t          compressed_block[0x10000];
} cd_image_pbp_t;

static const char s_channel[] = "CDImagePBP";

static uint32_t pbp_le16(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t pbp_le32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static cd_lba_t pbp_bcd_msf_to_lba(const uint8_t *msf)
{
   return (cd_lba_t)CD_BCD_TO_BINARY(msf[0]) * CD_FRAMES_PER_MINUTE
        + (cd_lba_t)CD_BCD_TO_BINARY(msf[1]) * CD_FRAMES_PER_SECOND
        + (cd_lba_t)CD_BCD_TO_BINARY(msf[2]);
}

/* Up to size - 1 bytes of text at this offset, terminated; false when not even one is there. */
static bool pbp_read_string(cd_image_pbp_t *pbp, uint64_t position, char *out, uint32_t size)
{
   const int64_t file_size = cd_image_file_size(&pbp->file);
   uint32_t      length    = size - 1;

   if (size < 2 || file_size < 0 || position >= (uint64_t)file_size)
      return false;
   if (length > ((uint64_t)file_size - position))
      length = (uint32_t)((uint64_t)file_size - position);
   if (!cd_image_file_read(&pbp->file, position, out, length))
      return false;
   out[length] = '\0';
   return true;
}

/* Reads PARAM.SFO for the two values that say this is a PS1 disc, and for its title. */
static bool pbp_load_sfo(cd_image_pbp_t *pbp, char *error)
{
   uint8_t  header[PBP_SFO_HEADER_SIZE];
   uint32_t key_table_offset, data_table_offset, num_entries, i;
   bool     has_bootable = false, bootable = false;
   bool     has_category = false, category = false;

   if (!cd_image_file_read(&pbp->file, pbp->param_sfo_offset, header, sizeof(header))
         || memcmp(header, "\0PSF", 4) != 0)
   {
      cd_image_error(error, s_channel, "Failed to load SFO header");
      return false;
   }

   key_table_offset  = pbp->param_sfo_offset + pbp_le32(&header[8]);
   data_table_offset = pbp->param_sfo_offset + pbp_le32(&header[12]);
   num_entries       = pbp_le32(&header[16]);
   if (num_entries > PBP_SFO_MAX_ENTRIES)
   {
      cd_image_error(error, s_channel, "Failed to load SFO index table");
      return false;
   }

   for (i = 0; i < num_entries; i++)
   {
      /* The longest known key is 20 characters with its terminator. */
      char     key[20];
      uint8_t  entry[PBP_SFO_ENTRY_SIZE];
      uint32_t data_type, data_size, data_offset;

      if (!cd_image_file_read(&pbp->file,
               (uint64_t)pbp->param_sfo_offset + PBP_SFO_HEADER_SIZE + (uint64_t)i * PBP_SFO_ENTRY_SIZE, entry,
               sizeof(entry)))
      {
         cd_image_error(error, s_channel, "Failed to load SFO index table");
         return false;
      }

      data_type   = pbp_le16(&entry[2]);
      data_size   = pbp_le32(&entry[4]);
      data_offset = data_table_offset + pbp_le32(&entry[12]);

      if (!pbp_read_string(pbp, (uint64_t)key_table_offset + pbp_le16(&entry[0]), key, sizeof(key)))
      {
         cd_image_error(error, s_channel, "Failed to read key string for SFO table entry %u", i);
         return false;
      }

      if (data_type == 0x0204)
      {
         /* Terminated UTF-8 text. */
         char     value[sizeof(pbp->title)];
         uint32_t size = (data_size < sizeof(value)) ? data_size : (uint32_t)sizeof(value);

         value[0] = '\0';
         if (size >= 2 && !pbp_read_string(pbp, data_offset, value, size))
         {
            cd_image_error(error, s_channel, "Failed to read data string for SFO table entry %u", i);
            return false;
         }
         if (strcmp(key, "CATEGORY") == 0)
         {
            has_category = true;
            category     = (strcmp(value, "ME") == 0);
         }
         else if (strcmp(key, "TITLE") == 0)
            cd_image_copy_string(pbp->title, sizeof(pbp->title), value, strlen(value));
         else if (strcmp(key, "BOOTABLE") == 0)
            has_bootable = true;
      }
      else if (data_type == 0x0404)
      {
         uint8_t value[4];

         if (!cd_image_file_read(&pbp->file, data_offset, value, sizeof(value)))
         {
            cd_image_error(error, s_channel, "Failed to read unsigned data value for SFO table entry %u", i);
            return false;
         }
         if (strcmp(key, "BOOTABLE") == 0)
         {
            has_bootable = true;
            bootable     = (pbp_le32(value) == 1);
         }
         else if (strcmp(key, "CATEGORY") == 0)
            has_category = true;
      }
      else
      {
         cd_image_error(error, s_channel, "Unhandled SFO data type 0x%04X found in SFO table for entry %u",
               data_type, i);
         return false;
      }
   }

   /* A PBP can hold things other than a PS1 disc. */
   if (!has_bootable || !bootable)
   {
      cd_image_error(error, s_channel, has_bootable ? "Invalid BOOTABLE value" : "No BOOTABLE value found");
      return false;
   }
   if (!has_category || !category)
   {
      cd_image_error(error, s_channel, has_category ? "Invalid CATEGORY value" : "No CATEGORY value found");
      return false;
   }
   return true;
}

static bool pbp_open_disc(cd_image_pbp_t *pbp, uint32_t disc, char *error)
{
   cd_image_t *image = &pbp->base;
   uint8_t     buffer[PBP_BLOCK_TABLE_ENTRY_SIZE * 64];
   uint32_t    iso_header_start, iso_offset, first_track, last_track, curr_track, i;
   cd_lba_t    track1_pregap_frames = 0;

   if (disc >= pbp->num_discs)
   {
      cd_image_error(error, s_channel, "File does not contain disc %u", disc + 1);
      return false;
   }

   pbp->current_block = PBP_NO_BLOCK;
   memset(pbp->blocks, 0, sizeof(pbp->blocks));
   iso_header_start = pbp->disc_offsets[disc];

   if (!cd_image_file_read(&pbp->file, iso_header_start, buffer, 12) || memcmp(buffer, "PSISOIMG0000", 12) != 0)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "ISO header magic number mismatch");
      return false;
   }

   if (!cd_image_file_read(&pbp->file, (uint64_t)iso_header_start + 0x400, buffer, 4))
      return false;
   if (memcmp(buffer, "\0PGD", 4) == 0)
   {
      cd_image_error(error, s_channel, "Encrypted PBP images are not supported");
      return false;
   }

   if (!cd_image_file_read(&pbp->file, (uint64_t)iso_header_start + 0x800, pbp->toc, sizeof(pbp->toc)))
      return false;

   /* Where the compressed disc starts. A homebrew file has no table of audio tracks: its block
    * table covers data and audio alike. */
   if (!cd_image_file_read(&pbp->file, (uint64_t)iso_header_start + 0xBFC, buffer, 4))
      return false;
   iso_offset = pbp_le32(buffer);

   for (i = 0; i < PBP_BLOCK_TABLE_NUM_ENTRIES; i += 64)
   {
      const uint32_t count = ((PBP_BLOCK_TABLE_NUM_ENTRIES - i) < 64) ? (PBP_BLOCK_TABLE_NUM_ENTRIES - i) : 64;
      uint32_t       j;

      if (!cd_image_file_read(&pbp->file,
               (uint64_t)iso_header_start + 0x4000 + (uint64_t)i * PBP_BLOCK_TABLE_ENTRY_SIZE, buffer,
               count * PBP_BLOCK_TABLE_ENTRY_SIZE))
         return false;

      for (j = 0; j < count; j++)
      {
         const uint8_t *entry = &buffer[j * PBP_BLOCK_TABLE_ENTRY_SIZE];
         const uint32_t size  = pbp_le16(&entry[4]);

         pbp->blocks[i + j].offset = size ? (iso_header_start + iso_offset + pbp_le32(entry)) : 0;
         pbp->blocks[i + j].size   = (uint16_t)size;
      }
   }

   /* The first three entries describe the disc: first track, last track and its length. */
   if (pbp->toc[0][PBP_TOC_POINT] != 0xA0 || pbp->toc[1][PBP_TOC_POINT] != 0xA1 || pbp->toc[2][PBP_TOC_POINT] != 0xA2)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid points on information tracks");
      return false;
   }

   first_track = CD_BCD_TO_BINARY(pbp->toc[0][PBP_TOC_USERDATA]);
   last_track  = CD_BCD_TO_BINARY(pbp->toc[1][PBP_TOC_USERDATA]);
   if (first_track != 1 || last_track < first_track || (last_track + 3) > PBP_TOC_NUM_ENTRIES)
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid starting track number or track count");
      return false;
   }

   /* The pregap of the data track (track 1) is taken not to be in the file, those of the other
    * tracks to be. The lengths the TOC gives are all there is to go by. */
   cd_image_clear_toc(image);
   image->lba_count = pbp_bcd_msf_to_lba(&pbp->toc[2][PBP_TOC_USERDATA]);

   for (curr_track = 1; curr_track <= last_track; curr_track++)
   {
      const uint8_t           *t              = pbp->toc[curr_track + 2];
      const bool               is_audio_track = (t[PBP_TOC_TYPE] == 0x01);
      const bool               is_first_track = (curr_track == 1);
      const enum cd_track_mode mode           = is_audio_track ? CD_TRACK_AUDIO : CD_TRACK_MODE2_RAW;
      const uint8_t            control        = is_audio_track ? 0 : CD_Q_CONTROL_DATA;
      cd_lba_t                 pregap_start   = pbp_bcd_msf_to_lba(&t[PBP_TOC_PREGAP]);
      const cd_lba_t           userdata_start = pbp_bcd_msf_to_lba(&t[PBP_TOC_USERDATA]);
      cd_lba_t                 pregap_frames;
      uint32_t                 pregap_sector_size;
      cd_index_t               pregap_index, userdata_index;
      cd_track_t               track;

      if (CD_BCD_TO_BINARY(t[PBP_TOC_POINT]) != curr_track)
         Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Mismatched TOC track number, expected %u but got %u",
               curr_track, (unsigned)CD_BCD_TO_BINARY(t[PBP_TOC_POINT]));

      if (userdata_start < pregap_start)
      {
         if (!is_first_track || is_audio_track)
         {
            Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR,
                  "Invalid TOC entry at index %u, user data (%u) should not start before pregap (%u)", curr_track,
                  userdata_start, pregap_start);
            return false;
         }
         Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING,
               "Invalid TOC entry at index %u, user data (%u) should not start before pregap (%u), assuming not in file.",
               curr_track, userdata_start, pregap_start);
         pregap_start       = 0;
         pregap_frames      = userdata_start;
         pregap_sector_size = 0;
      }
      else
      {
         pregap_frames      = userdata_start - pregap_start;
         pregap_sector_size = CD_RAW_SECTOR_SIZE;
      }

      if (is_first_track)
      {
         image->lba_count    += pregap_frames;
         track1_pregap_frames = pregap_frames;
      }

      memset(&pregap_index, 0, sizeof(pregap_index));
      pregap_index.file_offset        = is_first_track ? 0
         : ((uint64_t)(pregap_start - track1_pregap_frames) * pregap_sector_size);
      pregap_index.file_sector_size   = pregap_sector_size;
      pregap_index.start_lba_on_disc  = pregap_start;
      pregap_index.track_number       = curr_track;
      pregap_index.start_lba_in_track = (cd_lba_t)(0 - pregap_frames);
      pregap_index.length             = pregap_frames;
      pregap_index.mode               = mode;
      pregap_index.control            = control;
      pregap_index.is_pregap          = true;

      memset(&userdata_index, 0, sizeof(userdata_index));
      userdata_index.file_offset       = (uint64_t)(userdata_start - track1_pregap_frames) * CD_RAW_SECTOR_SIZE;
      userdata_index.file_sector_size  = CD_RAW_SECTOR_SIZE;
      userdata_index.start_lba_on_disc = userdata_start;
      userdata_index.track_number      = curr_track;
      userdata_index.index_number      = 1;
      userdata_index.mode              = mode;
      userdata_index.control           = control;

      if (curr_track == last_track)
      {
         if (userdata_start >= image->lba_count)
         {
            Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR,
                  "Last user data index on disc for TOC entry %u should not be 0 or less in length", curr_track);
            return false;
         }
         userdata_index.length = image->lba_count - userdata_start;
      }
      else
      {
         const uint8_t *next             = pbp->toc[curr_track + 3];
         const cd_lba_t next_track_start = pbp_bcd_msf_to_lba(&next[PBP_TOC_PREGAP]);

         if (CD_BCD_TO_BINARY(next[PBP_TOC_POINT]) != curr_track + 1 || next_track_start < userdata_start)
         {
            Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR,
                  "Unable to calculate user data index length for TOC entry %u", curr_track);
            return false;
         }
         userdata_index.length = next_track_start - userdata_start;
      }

      track.track_number = curr_track;
      track.start_lba    = userdata_start;
      track.first_index  = 2 * curr_track - 1;
      track.length       = pregap_index.length + userdata_index.length;
      track.mode         = mode;
      track.control      = control;

      if (!cd_image_add_index(image, &pregap_index) || !cd_image_add_index(image, &userdata_index)
            || !cd_image_add_track(image, &track))
         return false;
   }

   if (!cd_image_add_lead_out_index(image))
      return false;

   /* Blocks are raw deflate streams. */
   if (!pbp->inflater && !(pbp->inflater = rinflate_new(-15)))
   {
      Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to initialize zlib decompression stream");
      return false;
   }

   /* "<name>.sbi", or "<name>_<disc>.sbi" for each disc of several. */
   if (pbp->num_discs > 1)
   {
      const size_t length = strlen(image->filename);
      const char  *dot    = strrchr(image->filename, '.');
      const size_t stem   = dot ? (size_t)(dot - image->filename) : length;
      char        *path   = (char*)malloc(stem + 16);

      if (path)
      {
         memcpy(path, image->filename, stem);
         sprintf(path + stem, "_%u.sbi", disc + 1);
         cd_image_load_subchannel(image, path);
         free(path);
      }
   }
   else
      cd_image_load_subchannel(image, image->filename);

   pbp->current_disc = disc;
   return cd_image_seek_track(image, 1, 0);
}

static void cd_image_pbp_destroy(cd_image_t *image)
{
   cd_image_pbp_t *pbp = (cd_image_pbp_t*)image;

   cd_image_file_close(&pbp->file);
   if (pbp->inflater)
      rinflate_free(pbp->inflater);
}

/* The sector where it is: in the block that was inflated last, or in the file when it is stored there
 * and the file is mapped. Otherwise it is at *position in the file, or cannot be read if that is 0. */
static const uint8_t *pbp_find_sector(cd_image_pbp_t *pbp, const cd_index_t *index, cd_lba_t lba_in_index,
      uint64_t *position)
{
   const uint32_t          offset_in_file  = (uint32_t)index->file_offset + (lba_in_index * index->file_sector_size);
   const uint32_t          offset_in_block = offset_in_file % PBP_DECOMPRESSED_BLOCK_SIZE;
   const uint32_t          requested_block = offset_in_file / PBP_DECOMPRESSED_BLOCK_SIZE;
   const pbp_block_info_t *bi;

   *position = 0;
   if (requested_block >= PBP_BLOCK_TABLE_NUM_ENTRIES || pbp->blocks[requested_block].size == 0)
   {
      Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid block %u requested", requested_block);
      return NULL;
   }
   bi = &pbp->blocks[requested_block];

   /* A stored block (as long compressed as not) is read a sector at a time from where it is. */
   if (bi->size == PBP_DECOMPRESSED_BLOCK_SIZE)
   {
      *position = (uint64_t)bi->offset + offset_in_block;
      return cd_image_file_lend(&pbp->file, *position, CD_RAW_SECTOR_SIZE);
   }

   if (pbp->current_block != requested_block)
   {
      const uint8_t *input = pbp->compressed_block;

      pbp->current_block = PBP_NO_BLOCK;

      /* Inflated from the file's mapping where there is one. */
      if (pbp->file.map && bi->offset <= pbp->file.map_size && bi->size <= (pbp->file.map_size - bi->offset))
         input = pbp->file.map + bi->offset;
      else if (!cd_image_file_read(&pbp->file, bi->offset, pbp->compressed_block, bi->size))
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to decompress block %u", requested_block);
         return NULL;
      }

      rinflate_reset(pbp->inflater, -15);
      rinflate_set_in(pbp->inflater, input, bi->size);
      rinflate_set_out(pbp->inflater, pbp->decompressed_block, sizeof(pbp->decompressed_block));
      if (rinflate_process(pbp->inflater, NULL, NULL) != RDEFLATE_PROCESS_END)
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to decompress block %u", requested_block);
         return NULL;
      }
      pbp->current_block = requested_block;
   }

   return &pbp->decompressed_block[offset_in_block];
}

static bool cd_image_pbp_read_sector(cd_image_t *image, void *buffer, const cd_index_t *index, cd_lba_t lba_in_index)
{
   cd_image_pbp_t *pbp = (cd_image_pbp_t*)image;
   uint64_t        position;
   const uint8_t  *sector = pbp_find_sector(pbp, index, lba_in_index, &position);

   if (!sector)
      return position != 0 && cd_image_file_read(&pbp->file, position, buffer, CD_RAW_SECTOR_SIZE);
   memcpy(buffer, sector, CD_RAW_SECTOR_SIZE);
   return true;
}

static const uint8_t *cd_image_pbp_lend_sector(cd_image_t *image, const cd_index_t *index, cd_lba_t lba_in_index)
{
   uint64_t position;
   return pbp_find_sector((cd_image_pbp_t*)image, index, lba_in_index, &position);
}

static size_t cd_image_pbp_get_metadata(const cd_image_t *image, const char *type, char *out, size_t out_size)
{
   const cd_image_pbp_t *pbp = (const cd_image_pbp_t*)image;

   if (pbp->title[0] && strcmp(type, "title") == 0)
      return cd_image_copy_string(out, out_size, pbp->title, strlen(pbp->title));
   return cd_image_default_get_metadata(image, type, out, out_size);
}

static uint32_t cd_image_pbp_get_sub_image_count(const cd_image_t *image)
{
   return ((const cd_image_pbp_t*)image)->num_discs;
}

static uint32_t cd_image_pbp_get_current_sub_image(const cd_image_t *image)
{
   return ((const cd_image_pbp_t*)image)->current_disc;
}

static bool cd_image_pbp_switch_sub_image(cd_image_t *image, uint32_t index, char *error)
{
   cd_image_pbp_t *pbp      = (cd_image_pbp_t*)image;
   const uint32_t  old_disc = pbp->current_disc;

   if (index >= pbp->num_discs)
      return false;

   /* A disc that does not open leaves the one that was in. */
   if (!pbp_open_disc(pbp, index, error))
      pbp_open_disc(pbp, old_disc, NULL);
   return true;
}

static size_t cd_image_pbp_get_sub_image_metadata(const cd_image_t *image, uint32_t index, const char *type,
      char *out, size_t out_size)
{
   const cd_image_pbp_t *pbp  = (const cd_image_pbp_t*)image;
   const char           *name = NULL;
   char                  suffix[32];
   size_t                length;

   if (strcmp(type, "title") == 0 && pbp->title[0])
      name = pbp->title;
   else if (strcmp(type, "file_path") == 0 && image->filename && image->filename[0])
      name = image->filename;
   if (!name || out_size == 0)
      return 0;

   sprintf(suffix, " (Disc %u)", index + 1);
   length  = cd_image_copy_string(out, out_size, name, strlen(name));
   length += cd_image_copy_string(out + length, out_size - length, suffix, strlen(suffix));
   return length;
}

static const cd_image_vtable_t s_pbp_vtable = {
   cd_image_pbp_destroy, cd_image_pbp_read_sector, NULL, cd_image_pbp_get_metadata,
   cd_image_pbp_get_sub_image_count, cd_image_pbp_get_current_sub_image, cd_image_pbp_switch_sub_image,
   cd_image_pbp_get_sub_image_metadata, NULL, cd_image_pbp_lend_sector
};

static bool cd_image_pbp_open(cd_image_pbp_t *pbp, const char *filename, char *error)
{
   uint8_t  header[40];
   uint8_t  disc_table[PBP_DISC_TABLE_NUM_ENTRIES * 4];
   uint32_t i;

   if (!cd_image_file_open(&pbp->file, filename) || !cd_image_set_filename(&pbp->base, filename))
      return false;

   /* The magic, a version, then the offsets of the eight parts: PARAM.SFO first, DATA.PSAR last. */
   if (!cd_image_file_read(&pbp->file, 0, header, sizeof(header)) || memcmp(header, "\0PBP", 4) != 0)
   {
      cd_image_error(error, s_channel, "Failed to load PBP header");
      return false;
   }
   pbp->param_sfo_offset = pbp_le32(&header[8]);
   pbp->data_psar_offset = pbp_le32(&header[36]);

   if (!pbp_load_sfo(pbp, error))
      return false;

   if (!cd_image_file_read(&pbp->file, pbp->data_psar_offset, header, 16))
      return false;

   if (memcmp(header, "PSTITLEIMG000000", 16) == 0)
   {
      /* A title image: up to five discs, their offsets 200h in; an unused entry is 0. One disc may
       * be stored this way too. */
      if (!cd_image_file_read(&pbp->file, (uint64_t)pbp->data_psar_offset + 0x200, disc_table, sizeof(disc_table)))
         return false;

      if (memcmp(disc_table, "\0PGD", 4) == 0)
      {
         cd_image_error(error, s_channel, "Encrypted PBP images are not supported");
         return false;
      }

      for (i = 0; i < PBP_DISC_TABLE_NUM_ENTRIES && pbp_le32(&disc_table[i * 4]) != 0; i++)
         pbp->disc_offsets[pbp->num_discs++] = pbp->data_psar_offset + pbp_le32(&disc_table[i * 4]);

      if (pbp->num_discs == 0)
      {
         Log_Write(s_channel, s_channel, LOGLEVEL_ERROR, "Invalid number of discs (0) in multi-disc PBP file");
         return false;
      }
   }
   else
   {
      pbp->disc_offsets[0] = pbp->data_psar_offset;
      pbp->num_discs       = 1;
   }

   pbp->base.has_sub_images = (pbp->num_discs > 1);
   return pbp_open_disc(pbp, 0, error);
}

cd_image_t *cd_image_open_pbp(const char *filename, uint8_t open_flags, char *error)
{
   cd_image_pbp_t *pbp = (cd_image_pbp_t*)cd_image_alloc(sizeof(*pbp), &s_pbp_vtable, open_flags);

   if (!pbp)
      return NULL;
   if (cd_image_pbp_open(pbp, filename, error))
      return &pbp->base;
   cd_image_destroy(&pbp->base);
   return NULL;
}

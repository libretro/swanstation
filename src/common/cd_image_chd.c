#include "cd_image.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rchd.h>
#include <retro_endianness.h>

#include "log.h"
#include "platform.h"

/* A sector and its 96 bytes of sub-channel data. */
#define CHD_CD_SECTOR_DATA_SIZE (2352 + 96)
/* Tracks are padded to a multiple of this many frames. */
#define CHD_CD_TRACK_ALIGNMENT  4

#define CHD_NO_HUNK             0xFFFFFFFFu

/* What the 96 bytes after a sector of the first track are. */
enum chd_subchannel
{
   CHD_SUBCHANNEL_NONE = 0,
   /* As they come off the disc, a bit of each channel in a byte. */
   CHD_SUBCHANNEL_RAW,
   /* 12 bytes of each channel, one after another. */
   CHD_SUBCHANNEL_COOKED
};

typedef struct cd_image_chd
{
   cd_image_t     base;
   RFILE         *fp;
   rchd_t        *chd;
   /* The whole file where it is resident: the VFS's mapping of it, or a copy read ahead for
    * precaching. The decoder borrows its input from here. */
   const uint8_t *file_view;
   uint8_t       *file_copy;
   uint64_t       file_view_size;
   /* The hunk the decoder built last, read where it stands. */
   const uint8_t *hunk;
   uint32_t       hunk_size;
   uint32_t       sectors_per_hunk;
   uint32_t       current_hunk_index;
   enum chd_subchannel subchannel;
} cd_image_chd_t;

/* One track's metadata: "TRACK:%d TYPE:%s SUBTYPE:%s FRAMES:%d", and for the second form
 * " PREGAP:%d PGTYPE:%s PGSUB:%s POSTGAP:%d" after it. */
typedef struct chd_track_metadata
{
   int  track_num;
   int  frames;
   int  pregap_frames;
   int  postgap_frames;
   char type[32];
   char subtype[32];
   char pgtype[32];
} chd_track_metadata_t;

static const char s_channel[] = "CDImageCHD";

static const struct
{
   const char        *name;
   size_t             length;
   enum cd_track_mode mode;
} s_track_modes[] = {
   {"MODE2_FORM_MIX", 14, CD_TRACK_MODE2_FORM_MIX},
   {"MODE2_FORM1", 10, CD_TRACK_MODE2_FORM1},
   {"MODE2_FORM2", 10, CD_TRACK_MODE2_FORM2},
   {"MODE2_RAW", 9, CD_TRACK_MODE2_RAW},
   {"MODE1_RAW", 9, CD_TRACK_MODE1_RAW},
   {"MODE1", 5, CD_TRACK_MODE1},
   {"MODE2", 5, CD_TRACK_MODE2},
   {"AUDIO", 5, CD_TRACK_AUDIO}
};

static const char *chd_skip_ws(const char *p)
{
   while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
      p++;
   return p;
}

/* Past the literal, after any whitespace; NULL when it is not there. */
static const char *chd_match(const char *p, const char *literal)
{
   const size_t n = strlen(literal);
   if (!p)
      return NULL;
   p = chd_skip_ws(p);
   return (strncmp(p, literal, n) == 0) ? (p + n) : NULL;
}

static const char *chd_parse_int(const char *p, int *out)
{
   char *end;
   long  value;

   if (!p)
      return NULL;
   p     = chd_skip_ws(p);
   value = strtol(p, &end, 10);
   if (end == p)
      return NULL;
   *out = (int)value;
   return end;
}

/* A run of non-whitespace, copied when dst is given. */
static const char *chd_parse_word(const char *p, char *dst, size_t dst_size)
{
   const char *start;
   size_t      length;

   if (!p)
      return NULL;
   start = p = chd_skip_ws(p);
   while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
      p++;
   length = (size_t)(p - start);
   if (length == 0)
      return NULL;
   if (dst)
      cd_image_copy_string(dst, dst_size, start, length);
   return p;
}

static bool chd_parse_track_metadata(const char *str, bool second_form, chd_track_metadata_t *meta)
{
   const char *p = str;

   p = chd_parse_int(chd_match(p, "TRACK:"), &meta->track_num);
   p = chd_parse_word(chd_match(p, "TYPE:"), meta->type, sizeof(meta->type));
   p = chd_parse_word(chd_match(p, "SUBTYPE:"), meta->subtype, sizeof(meta->subtype));
   p = chd_parse_int(chd_match(p, "FRAMES:"), &meta->frames);
   if (second_form)
   {
      p = chd_parse_int(chd_match(p, "PREGAP:"), &meta->pregap_frames);
      p = chd_parse_word(chd_match(p, "PGTYPE:"), meta->pgtype, sizeof(meta->pgtype));
      p = chd_parse_word(chd_match(p, "PGSUB:"), NULL, 0);
      p = chd_parse_int(chd_match(p, "POSTGAP:"), &meta->postgap_frames);
   }
   return p != NULL;
}

/* Runs the decoder's open or read to its end, supplying each range of the file it asks for: lent
 * from the resident file where there is one, read into the decoder's own input buffer otherwise. */
static bool cd_image_chd_pump(cd_image_chd_t *chd, bool opening)
{
   rchd_request_t rq;

   for (;;)
   {
      const int res = opening ? rchd_open_step(chd->chd, &rq) : rchd_read_step(chd->chd, &rq);
      if (res == RCHD_OK)
         return true;
      if (res != RCHD_PENDING || rq.source != RCHD_SOURCE_SELF)
         return false;

      if (chd->file_view)
      {
         uint64_t resident;
         size_t   length;

         if (rq.offset >= chd->file_view_size)
            return false;
         resident = chd->file_view_size - rq.offset;
         length   = (rq.length < resident) ? rq.length : (size_t)resident;
         if (rchd_feed_borrow(chd->chd, rq.offset, RCHD_SOURCE_SELF, chd->file_view + rq.offset, length) != RCHD_OK)
            return false;
      }
      else
      {
         size_t   available;
         int64_t  got;
         uint8_t *input = rchd_feed_buffer(chd->chd, &available);

         if (!input || available == 0)
            return false;

         got = filestream_read_at(chd->fp, input, (int64_t)available, (int64_t)rq.offset);
         if (got < 0)
         {
            if (filestream_seek(chd->fp, (int64_t)rq.offset, RETRO_VFS_SEEK_POSITION_START) < 0)
               return false;
            got = filestream_read(chd->fp, input, (int64_t)available);
         }
         if (got <= 0 || rchd_feed(chd->chd, input, (size_t)got) != RCHD_OK)
            return false;
      }
   }
}

/* The text of the index'th metadata entry with this tag, terminated. */
static bool cd_image_chd_copy_metadata(const cd_image_chd_t *chd, uint32_t tag, uint32_t index, char *str,
      size_t str_size)
{
   const rchd_metadata_t *meta = rchd_metadata_find(chd->chd, tag, index);
   if (!meta || !meta->data)
      return false;
   cd_image_copy_string(str, str_size, (const char*)meta->data, meta->length);
   return true;
}

static void cd_image_chd_destroy(cd_image_t *image)
{
   cd_image_chd_t *chd = (cd_image_chd_t*)image;

   if (chd->chd)
      rchd_free(chd->chd);
   if (chd->fp)
      filestream_close(chd->fp);
   free(chd->file_copy);
}

/* Audio is stored big-endian: its samples are swapped on the way out on a little-endian host.
 * data_size is a multiple of eight. */
static void chd_copy_and_swap(uint8_t *dst, const uint8_t *src, uint32_t data_size)
{
#if defined(MSB_FIRST)
   memcpy(dst, src, data_size);
#elif defined(CPU_X64) || defined(CPU_AARCH64)
   uint32_t i;
   for (i = 0; i < data_size; i += 8)
   {
      uint64_t value;
      memcpy(&value, src + i, sizeof(value));
      value = ((value >> 8) & (((uint64_t)0x00FF00FFu << 32) | 0x00FF00FFu))
            | ((value << 8) & (((uint64_t)0xFF00FF00u << 32) | 0xFF00FF00u));
      memcpy(dst + i, &value, sizeof(value));
   }
#else
   uint32_t i;
   for (i = 0; i < data_size; i += 4)
   {
      uint32_t value;
      memcpy(&value, src + i, sizeof(value));
      value = ((value >> 8) & 0x00FF00FFu) | ((value << 8) & 0xFF00FF00u);
      memcpy(dst + i, &value, sizeof(value));
   }
#endif
}

/* A sector and what follows it, where the decoder has them; NULL when they cannot be read. */
static const uint8_t *cd_image_chd_frame(cd_image_chd_t *chd, const cd_index_t *index, cd_lba_t lba_in_index)
{
   const uint32_t disc_frame = (cd_lba_t)index->file_offset + lba_in_index;
   const uint32_t hunk_index = disc_frame / chd->sectors_per_hunk;

   if (chd->current_hunk_index != hunk_index)
   {
      /* No destination: the hunk is read where the decoder builds it. */
      if (rchd_read_hunk_begin(chd->chd, hunk_index, NULL) != RCHD_OK || !cd_image_chd_pump(chd, false)
            || !(chd->hunk = rchd_hunk_cache(chd->chd)))
      {
         Log_Writef(s_channel, s_channel, LOGLEVEL_ERROR, "Failed to read CHD hunk %u", hunk_index);
         chd->current_hunk_index = CHD_NO_HUNK;
         return NULL;
      }
      chd->current_hunk_index = hunk_index;
   }
   return chd->hunk + (disc_frame % chd->sectors_per_hunk) * CHD_CD_SECTOR_DATA_SIZE;
}

static bool cd_image_chd_read_sector(cd_image_t *image, void *buffer, const cd_index_t *index, cd_lba_t lba_in_index)
{
   const uint8_t *frame = cd_image_chd_frame((cd_image_chd_t*)image, index, lba_in_index);

   if (!frame)
      return false;
   if (index->mode == CD_TRACK_AUDIO)
      chd_copy_and_swap((uint8_t*)buffer, frame, CD_RAW_SECTOR_SIZE);
   else
      memcpy(buffer, frame, CD_RAW_SECTOR_SIZE);
   return true;
}

/* Audio has its samples swapped on the way out, other than on a big-endian host. */
static const uint8_t *cd_image_chd_lend_sector(cd_image_t *image, const cd_index_t *index, cd_lba_t lba_in_index)
{
#if !defined(MSB_FIRST)
   if (index->mode == CD_TRACK_AUDIO)
      return NULL;
#endif
   return cd_image_chd_frame((cd_image_chd_t*)image, index, lba_in_index);
}

static bool cd_image_chd_read_recorded_q(cd_image_t *image, uint8_t *q, const cd_index_t *index, cd_lba_t lba_in_index)
{
   cd_image_chd_t *chd   = (cd_image_chd_t*)image;
   const uint8_t  *frame = NULL;

   if (chd->subchannel != CHD_SUBCHANNEL_NONE && index->file_sector_size > 0)
      frame = cd_image_chd_frame(chd, index, lba_in_index);
   if (!frame)
      return false;

   if (chd->subchannel == CHD_SUBCHANNEL_RAW)
      cd_image_deinterleave_q(frame + CD_RAW_SECTOR_SIZE, q);
   else
      memcpy(q, frame + CD_RAW_SECTOR_SIZE + CD_SUBCHANNEL_BYTES_PER_FRAME, CD_SUBCHANNEL_BYTES_PER_FRAME);
   return true;
}

static const cd_image_vtable_t s_chd_vtable = {
   cd_image_chd_destroy, cd_image_chd_read_sector, NULL, NULL, NULL, NULL, NULL, NULL, cd_image_chd_read_recorded_q,
   cd_image_chd_lend_sector
};

static bool cd_image_chd_open(cd_image_chd_t *chd, const char *filename, char *error)
{
   cd_image_t        *image    = &chd->base;
   const rchd_info_t *info;
   int64_t            view_size = 0;
   uint32_t           disc_lba  = 0;
   uint64_t           file_lba  = 0;
   int                num_tracks;

   chd->current_hunk_index = CHD_NO_HUNK;
   chd->fp = filestream_open(filename, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
   if (!chd->fp)
   {
      cd_image_error(error, s_channel, "Failed to open CHD '%s': errno %d", filename, errno);
      return false;
   }

   chd->file_view = (const uint8_t*)filestream_get_mapped_ptr(chd->fp, &view_size);
   if (chd->file_view && view_size > 0)
      chd->file_view_size = (uint64_t)view_size;
   else
      chd->file_view = NULL;

   /* With no mapping to borrow from, precaching reads the file ahead once and the decoder
    * borrows from that copy. */
   if (!chd->file_view && (image->open_flags & CD_IMAGE_OPEN_PRECACHE))
   {
      const int64_t file_size = filestream_get_size(chd->fp);

      if (file_size > 0 && (uint64_t)file_size <= (uint64_t)(size_t)-1)
         chd->file_copy = (uint8_t*)malloc((size_t)file_size);
      if (chd->file_copy && filestream_seek(chd->fp, 0, RETRO_VFS_SEEK_POSITION_START) >= 0
            && filestream_read(chd->fp, chd->file_copy, file_size) == file_size)
      {
         chd->file_view      = chd->file_copy;
         chd->file_view_size = (uint64_t)file_size;
      }
      else
      {
         free(chd->file_copy);
         chd->file_copy = NULL;
         Log_Writef(s_channel, s_channel, LOGLEVEL_WARNING, "Failed to pre-cache CHD '%s'", filename);
      }
   }

   chd->chd = rchd_new();
   if (!chd->chd || !cd_image_chd_pump(chd, true))
   {
      cd_image_error(error, s_channel, "Failed to open CHD '%s'", filename);
      return false;
   }

   info = rchd_info(chd->chd);
   if (info->has_parent)
   {
      cd_image_error(error, s_channel, "CHD '%s' needs a parent image", filename);
      return false;
   }

   chd->hunk_size = info->hunk_bytes;
   if (chd->hunk_size == 0 || (chd->hunk_size % CHD_CD_SECTOR_DATA_SIZE) != 0)
   {
      cd_image_error(error, s_channel, "Hunk size (%u) is not a multiple of %u", chd->hunk_size,
            CHD_CD_SECTOR_DATA_SIZE);
      return false;
   }
   chd->sectors_per_hunk = chd->hunk_size / CHD_CD_SECTOR_DATA_SIZE;

   for (num_tracks = 0;; num_tracks++)
   {
      char                 metadata_str[256];
      chd_track_metadata_t meta;
      enum cd_track_mode   mode;
      uint8_t              control;
      bool                 pregap_in_file;
      unsigned             i;
      cd_index_t           index;
      cd_track_t           track;

      memset(&meta, 0, sizeof(meta));
      if (cd_image_chd_copy_metadata(chd, RCHD_META_CDROM_TRACK2, (uint32_t)num_tracks, metadata_str,
               sizeof(metadata_str)))
      {
         if (!chd_parse_track_metadata(metadata_str, true, &meta))
         {
            cd_image_error(error, s_channel, "Invalid track v2 metadata: '%s'", metadata_str);
            return false;
         }
      }
      else
      {
         /* The older form; no more of either means no more tracks. */
         if (!cd_image_chd_copy_metadata(chd, RCHD_META_CDROM_TRACK, (uint32_t)num_tracks, metadata_str,
                  sizeof(metadata_str)))
            break;
         if (!chd_parse_track_metadata(metadata_str, false, &meta))
         {
            cd_image_error(error, s_channel, "Invalid track metadata: '%s'", metadata_str);
            return false;
         }
      }

      if (meta.track_num != (num_tracks + 1))
      {
         cd_image_error(error, s_channel, "Incorrect track number at index %d, expected %d got %d", num_tracks,
               num_tracks + 1, meta.track_num);
         return false;
      }

      for (i = 0; i < sizeof(s_track_modes) / sizeof(s_track_modes[0]); i++)
      {
         if (strncmp(meta.type, s_track_modes[i].name, s_track_modes[i].length) == 0)
            break;
      }
      if (i == sizeof(s_track_modes) / sizeof(s_track_modes[0]))
      {
         cd_image_error(error, s_channel, "Invalid track mode: '%s'", meta.type);
         return false;
      }
      if (num_tracks == 0 && strcmp(meta.subtype, "RW_RAW") == 0)
         chd->subchannel = CHD_SUBCHANNEL_RAW;
      else if (num_tracks == 0 && strcmp(meta.subtype, "RW") == 0)
         chd->subchannel = CHD_SUBCHANNEL_COOKED;
      mode    = s_track_modes[i].mode;
      control = (mode != CD_TRACK_AUDIO) ? CD_Q_CONTROL_DATA : 0;

      /* A data track without a pregap gets the usual two seconds. */
      pregap_in_file = (meta.pregap_frames > 0 && meta.pgtype[0] == 'V');
      if (meta.pregap_frames <= 0 && mode != CD_TRACK_AUDIO)
         meta.pregap_frames = 2 * CD_FRAMES_PER_SECOND;

      if (meta.pregap_frames > 0)
      {
         memset(&index, 0, sizeof(index));
         index.start_lba_on_disc  = disc_lba;
         index.start_lba_in_track = (cd_lba_t)(0 - (uint32_t)meta.pregap_frames);
         index.length             = (uint32_t)meta.pregap_frames;
         index.track_number       = (uint32_t)meta.track_num;
         index.mode               = mode;
         index.control            = control;
         index.is_pregap          = true;

         if (pregap_in_file)
         {
            if (meta.pregap_frames > meta.frames)
            {
               cd_image_error(error, s_channel, "Pregap length %u exceeds track length %u", meta.pregap_frames,
                     meta.frames);
               return false;
            }
            index.file_offset      = file_lba;
            index.file_sector_size = CHD_CD_SECTOR_DATA_SIZE;
            file_lba              += (uint32_t)meta.pregap_frames;
            meta.frames           -= meta.pregap_frames;
         }

         if (!cd_image_add_index(image, &index))
            return false;
         disc_lba += (uint32_t)meta.pregap_frames;
      }

      track.track_number = (uint32_t)meta.track_num;
      track.start_lba    = disc_lba;
      track.first_index  = image->num_indices;
      track.length       = (uint32_t)(meta.frames + meta.pregap_frames);
      track.mode         = mode;
      track.control      = control;

      memset(&index, 0, sizeof(index));
      index.start_lba_on_disc = disc_lba;
      index.track_number      = (uint32_t)meta.track_num;
      index.index_number      = 1;
      index.file_sector_size  = CHD_CD_SECTOR_DATA_SIZE;
      index.file_offset       = file_lba;
      index.mode              = mode;
      index.control           = control;
      index.length            = (uint32_t)meta.frames;

      if (!cd_image_add_track(image, &track) || !cd_image_add_index(image, &index))
         return false;

      disc_lba += index.length;
      file_lba += index.length;
      file_lba  = (file_lba + (CHD_CD_TRACK_ALIGNMENT - 1)) / CHD_CD_TRACK_ALIGNMENT * CHD_CD_TRACK_ALIGNMENT;
   }

   if (image->num_tracks == 0)
   {
      cd_image_error(error, s_channel, "File '%s' contains no tracks", filename);
      return false;
   }

   image->lba_count = disc_lba;
   if (!cd_image_add_lead_out_index(image) || !cd_image_set_filename(image, filename))
      return false;

   cd_image_load_subchannel(image, filename);
   return cd_image_seek_track(image, 1, 0);
}

cd_image_t *cd_image_open_chd(const char *filename, uint8_t open_flags, char *error)
{
   cd_image_chd_t *chd = (cd_image_chd_t*)cd_image_alloc(sizeof(*chd), &s_chd_vtable, open_flags);

   if (!chd)
      return NULL;
   if (cd_image_chd_open(chd, filename, error))
      return &chd->base;
   cd_image_destroy(&chd->base);
   return NULL;
}

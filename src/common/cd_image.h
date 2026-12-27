#ifndef SWANSTATION_COMMON_CD_IMAGE_H
#define SWANSTATION_COMMON_CD_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <streams/file_stream.h>

RETRO_BEGIN_DECLS

typedef uint32_t cd_lba_t;

#define CD_RAW_SECTOR_SIZE            2352
#define CD_DATA_SECTOR_SIZE           2048
#define CD_SECTOR_SYNC_SIZE           12
#define CD_SECTOR_HEADER_SIZE         4
/* "Sectors", or timecode frames. */
#define CD_FRAMES_PER_SECOND          75
#define CD_SECONDS_PER_MINUTE         60
#define CD_FRAMES_PER_MINUTE          (CD_FRAMES_PER_SECOND * CD_SECONDS_PER_MINUTE)
#define CD_SUBCHANNEL_BYTES_PER_FRAME 12
#define CD_LEAD_OUT_SECTOR_COUNT      6750
#define CD_LEAD_OUT_TRACK_NUMBER      0xAA

/* Open flags. */
#define CD_IMAGE_OPEN_PRECACHE        (1 << 0) /* Read the image into RAM, where the format can. */

/* Room for any message an open reports. */
#define CD_IMAGE_ERROR_SIZE           512

#define CD_BINARY_TO_BCD(v)           ((uint8_t)((((v) / 10) << 4) + ((v) % 10)))
#define CD_BCD_TO_BINARY(v)           ((uint8_t)((((v) >> 4) * 10) + ((v) & 0x0F)))

enum cd_track_mode
{
   CD_TRACK_AUDIO = 0,       /* 2352 bytes per sector */
   CD_TRACK_MODE1,           /* 2048 bytes per sector */
   CD_TRACK_MODE1_RAW,       /* 2352 bytes per sector */
   CD_TRACK_MODE2,           /* 2336 bytes per sector */
   CD_TRACK_MODE2_FORM1,     /* 2048 bytes per sector */
   CD_TRACK_MODE2_FORM2,     /* 2324 bytes per sector */
   CD_TRACK_MODE2_FORM_MIX,  /* 2332 bytes per sector */
   CD_TRACK_MODE2_RAW        /* 2352 bytes per sector */
};

typedef struct cd_sector_header
{
   uint8_t minute;
   uint8_t second;
   uint8_t frame;
   uint8_t sector_mode;
} cd_sector_header_t;

typedef struct cd_position
{
   uint8_t minute;
   uint8_t second;
   uint8_t frame;
} cd_position_t;

#define CD_POSITION_TO_LBA(p) \
   ((cd_lba_t)(p).minute * CD_FRAMES_PER_MINUTE + (cd_lba_t)(p).second * CD_FRAMES_PER_SECOND + (cd_lba_t)(p).frame)

/* Sub-channel Q control byte. */
#define CD_Q_CONTROL_ADR_MASK       0x0F
#define CD_Q_CONTROL_PREEMPHASIS    0x10
#define CD_Q_CONTROL_COPY_PERMITTED 0x20
#define CD_Q_CONTROL_DATA           0x40
#define CD_Q_CONTROL_FOUR_CHANNEL   0x80

typedef union cd_subchannel_q
{
   uint8_t data[CD_SUBCHANNEL_BYTES_PER_FRAME];
   struct
   {
      uint8_t  control_bits;
      uint8_t  track_number_bcd;
      uint8_t  index_number_bcd;
      uint8_t  relative_minute_bcd;
      uint8_t  relative_second_bcd;
      uint8_t  relative_frame_bcd;
      uint8_t  reserved;
      uint8_t  absolute_minute_bcd;
      uint8_t  absolute_second_bcd;
      uint8_t  absolute_frame_bcd;
      uint16_t crc;
   };
} cd_subchannel_q_t;

typedef struct cd_track
{
   uint32_t           track_number;
   cd_lba_t           start_lba;
   uint32_t           first_index;
   uint32_t           length;
   enum cd_track_mode mode;
   uint8_t            control;
} cd_track_t;

typedef struct cd_index
{
   uint64_t           file_offset;
   uint32_t           file_index;
   uint32_t           file_sector_size;
   cd_lba_t           start_lba_on_disc;
   uint32_t           track_number;
   uint32_t           index_number;
   cd_lba_t           start_lba_in_track;
   uint32_t           length;
   enum cd_track_mode mode;
   uint8_t            control;
   bool               is_pregap;
} cd_index_t;

/* Sub-channel Q replacements, from an SBI file or for a known LibCrypt disc, ordered by LBA. */
typedef struct cd_sbi
{
   cd_lba_t          *lbas;
   cd_subchannel_q_t *subqs;
   uint32_t           count;
} cd_sbi_t;

typedef struct cd_image cd_image_t;

/* A NULL entry takes the behaviour every format shares. */
typedef struct cd_image_vtable
{
   /* Releases what the format holds; the image itself is freed by cd_image_destroy(). */
   void     (*destroy)(cd_image_t *image);
   bool     (*read_sector_from_index)(cd_image_t *image, void *buffer, const cd_index_t *index, cd_lba_t lba_in_index);
   bool     (*read_subchannel_q)(cd_image_t *image, cd_subchannel_q_t *subq, const cd_index_t *index, cd_lba_t lba_in_index);
   size_t   (*get_metadata)(const cd_image_t *image, const char *type, char *out, size_t out_size);
   /* Formats that can hold several discs (m3u, PBP) have all four of these. */
   uint32_t (*get_sub_image_count)(const cd_image_t *image);
   uint32_t (*get_current_sub_image)(const cd_image_t *image);
   bool     (*switch_sub_image)(cd_image_t *image, uint32_t index, char *error);
   size_t   (*get_sub_image_metadata)(const cd_image_t *image, uint32_t index, const char *type, char *out, size_t out_size);
   /* The Q the image has recorded for a sector of its first track, 12 bytes. False when it has none. */
   bool     (*read_recorded_q)(cd_image_t *image, uint8_t *q, const cd_index_t *index, cd_lba_t lba_in_index);
   /* The raw sector where the image already has it, until the next one is read or lent. NULL when it
    * has to be read, which says whether it can be. */
   const uint8_t *(*lend_sector)(cd_image_t *image, const cd_index_t *index, cd_lba_t lba_in_index);
} cd_image_vtable_t;

struct cd_image
{
   const cd_image_vtable_t *vt;
   char                    *filename;
   cd_track_t              *tracks;
   cd_index_t              *indices;
   const cd_index_t        *current_index;
   cd_sbi_t                 sbi;
   uint32_t                 num_tracks;
   uint32_t                 num_indices;
   uint32_t                 lba_count;
   cd_lba_t                 position_on_disc;
   cd_lba_t                 position_in_index;
   uint8_t                  open_flags;
   /* Holds several discs to switch between. */
   bool                     has_sub_images;
};

/* Progress of a long operation: status is NULL when only the count moved. */
typedef void (*cd_image_progress_t)(void *userdata, const char *status, uint32_t value, uint32_t range);

/* Opens by file extension. error, when given, has CD_IMAGE_ERROR_SIZE bytes. */
cd_image_t *cd_image_open(const char *filename, uint8_t open_flags, char *error);
void        cd_image_destroy(cd_image_t *image);

/* A copy of the image held in RAM. The source stays the caller's. */
cd_image_t *cd_image_create_memory_image(cd_image_t *image, cd_image_progress_t progress, void *userdata);

/* Wraps parent with a PPF patch and owns it from then on; parent is destroyed when this fails. */
cd_image_t *cd_image_overlay_ppf_patch(const char *filename, cd_image_t *parent);

cd_position_t cd_position_from_lba(cd_lba_t lba);
uint16_t      cd_subchannel_q_compute_crc(const uint8_t *data);
#define CD_SUBCHANNEL_Q_IS_CRC_VALID(q) ((q)->crc == cd_subchannel_q_compute_crc((q)->data))

/* Tracks are numbered from 1. */
#define CD_IMAGE_TRACK(image, n)             (&(image)->tracks[(n) - 1])
#define CD_IMAGE_FIRST_TRACK_NUMBER(image)   ((image)->tracks[0].track_number)
#define CD_IMAGE_LAST_TRACK_NUMBER(image)    ((image)->tracks[(image)->num_tracks - 1].track_number)

bool     cd_image_seek(cd_image_t *image, cd_lba_t lba);
/* To an LBA inside a track. */
bool     cd_image_seek_track(cd_image_t *image, uint32_t track_number, cd_lba_t lba);

/* The 2048 bytes of user data of the sector at the current position, which moves on: where the image
 * has them, or else in raw_sector, of CD_RAW_SECTOR_SIZE bytes. Until the next read; NULL if it fails. */
const uint8_t *cd_image_lend_data(cd_image_t *image, uint8_t *raw_sector);
/* The user data of sector_count sectors; returns the number of sectors read. */
uint32_t cd_image_read_data(cd_image_t *image, uint32_t sector_count, void *buffer);
/* One raw sector and its sub-channel Q; either may be NULL. */
bool     cd_image_read_raw_sector(cd_image_t *image, void *buffer, cd_subchannel_q_t *subq);

/* "title" for every format. Returns the length written, 0 when there is none. */
size_t   cd_image_get_metadata(const cd_image_t *image, const char *type, char *out, size_t out_size);

uint32_t cd_image_get_sub_image_count(const cd_image_t *image);
uint32_t cd_image_get_current_sub_image(const cd_image_t *image);
/* The image is unchanged when this fails. */
bool     cd_image_switch_sub_image(cd_image_t *image, uint32_t index, char *error);
/* "title", "file_title" and "file_path" where the format has them. */
size_t   cd_image_get_sub_image_metadata(const cd_image_t *image, uint32_t index, const char *type, char *out, size_t out_size);
/* The same in memory of its own, for the caller to free(); NULL when there is none. */
char    *cd_image_copy_sub_image_metadata(const cd_image_t *image, uint32_t index, const char *type);

/*
 * For the formats.
 */

extern const uint32_t cd_track_mode_sector_sizes[8];

/* A zeroed image of struct_size bytes, which starts with a cd_image_t. */
cd_image_t *cd_image_alloc(size_t struct_size, const cd_image_vtable_t *vt, uint8_t open_flags);
bool        cd_image_set_filename(cd_image_t *image, const char *filename);
bool        cd_image_add_track(cd_image_t *image, const cd_track_t *track);
bool        cd_image_add_index(cd_image_t *image, const cd_index_t *index);
bool        cd_image_add_lead_out_index(cd_image_t *image);
void        cd_image_clear_toc(cd_image_t *image);
bool        cd_image_copy_toc(cd_image_t *image, const cd_image_t *source);
/* Loads "<image path less extension>.sbi" when there is one, and otherwise takes the sectors LibCrypt
 * has marked from the sub-channel of the image, or from the key that is known for the disc. For when the tracks are there; the position is not kept. */
void        cd_image_load_subchannel(cd_image_t *image, const char *image_path);
/* Takes the Q out of the 96 bytes of sub-channel as they come off a disc, a bit of it in each. */
void        cd_image_deinterleave_q(const uint8_t *subchannel, uint8_t *q);
/* The sub-channel Q every format gives when it has nothing of its own. */
bool        cd_image_default_read_subchannel_q(cd_image_t *image, cd_subchannel_q_t *subq, const cd_index_t *index, cd_lba_t lba_in_index);
size_t      cd_image_default_get_metadata(const cd_image_t *image, const char *type, char *out, size_t out_size);
/* Logs the message and copies it to error when that is not NULL. */
void        cd_image_error(char *error, const char *channel, const char *format, ...);
/* A malloc'd copy of path with its extension replaced (given without the dot). */
char       *cd_image_replace_extension(const char *path, const char *extension);
/* The file name's title, less directory and extension: a pointer into path and its length. */
const char *cd_image_file_title(const char *path, size_t *length);
/* Copies at most out_size - 1 bytes and terminates; returns the length written. */
size_t      cd_image_copy_string(char *out, size_t out_size, const char *str, size_t length);

/* A file of sectors: read from the VFS's mapping of it when there is one. */
typedef struct cd_image_file
{
   RFILE         *fp;
   const uint8_t *map;
   uint64_t       map_size;
   uint64_t       position;
} cd_image_file_t;

bool    cd_image_file_open(cd_image_file_t *file, const char *filename);
void    cd_image_file_close(cd_image_file_t *file);
int64_t cd_image_file_size(cd_image_file_t *file);
bool    cd_image_file_read(cd_image_file_t *file, uint64_t position, void *buffer, uint32_t size);
/* The same bytes in the mapping; NULL without one. */
const uint8_t *cd_image_file_lend(const cd_image_file_t *file, uint64_t position, uint32_t size);

cd_image_t *cd_image_open_chd(const char *filename, uint8_t open_flags, char *error);
cd_image_t *cd_image_open_ecm(const char *filename, uint8_t open_flags, char *error);
cd_image_t *cd_image_open_pbp(const char *filename, uint8_t open_flags, char *error);

RETRO_END_DECLS

#endif

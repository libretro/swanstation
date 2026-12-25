#ifndef SWANSTATION_CORE_SAVE_STATE_VERSION_H
#define SWANSTATION_CORE_SAVE_STATE_VERSION_H

#include <stdint.h>

#define SAVE_STATE_MAGIC           0x43435544u
#define SAVE_STATE_VERSION         57u
#define SAVE_STATE_MINIMUM_VERSION 42u

#define SAVE_STATE_MAX_TITLE_LENGTH     128
#define SAVE_STATE_MAX_GAME_CODE_LENGTH 32

/* What a state starts with. All of it is aligned to four bytes. */
typedef struct save_state_header
{
   uint32_t magic;
   uint32_t version;
   char     title[SAVE_STATE_MAX_TITLE_LENGTH];
   char     game_code[SAVE_STATE_MAX_GAME_CODE_LENGTH];

   uint32_t media_filename_length;
   uint32_t offset_to_media_filename;
   uint32_t media_subimage_index;
   uint32_t unused_offset_to_playlist_filename; /* since version 51 */

   uint32_t screenshot_width;
   uint32_t screenshot_height;
   uint32_t screenshot_size;
   uint32_t offset_to_screenshot;

   uint32_t data_compression_type;
   uint32_t data_compressed_size;
   uint32_t data_uncompressed_size;
   uint32_t offset_to_data;
} save_state_header_t;

#endif

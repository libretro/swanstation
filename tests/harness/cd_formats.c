/* cd_formats dir: opens the disc that make_cd_formats.py wrote into dir in each
 * of its formats but CHD, which has a suite of its own, and checks every sector, the table of contents, the ISO 9660
 * files and the sub-channel against the raw image. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/common/cd_image.h"
#include "../../src/common/iso_reader.h"
#include "../../src/common/log.h"

#define MAX_PATH_LENGTH 1024

static const char *s_dir;
static unsigned    s_checks;
static unsigned    s_failures;
static unsigned    s_progress_calls;

static void check(int ok, const char *format, ...)
{
   va_list ap;

   s_checks++;
   if (ok)
      return;
   s_failures++;
   va_start(ap, format);
   fputs("FAILED: ", stdout);
   vprintf(format, ap);
   fputc('\n', stdout);
   va_end(ap);
}

static const char *path_of(const char *name)
{
   static char paths[4][MAX_PATH_LENGTH];
   static int  next;
   char       *path = paths[next++ & 3];
   sprintf(path, "%s/%s", s_dir, name);
   return path;
}

static uint8_t *read_file(const char *name, size_t *size)
{
   FILE    *fp = fopen(path_of(name), "rb");
   uint8_t *data;
   long     length;

   if (!fp)
   {
      printf("cannot read %s\n", name);
      exit(2);
   }
   fseek(fp, 0, SEEK_END);
   length = ftell(fp);
   fseek(fp, 0, SEEK_SET);
   data = (uint8_t*)malloc((size_t)length + 1);
   if (!data || fread(data, 1, (size_t)length, fp) != (size_t)length)
      exit(2);
   data[length] = 0;
   fclose(fp);
   *size = (size_t)length;
   return data;
}

static void count_progress(void *userdata, const char *status, uint32_t value, uint32_t range)
{
   (void)userdata;
   (void)status;
   if (value <= range)
      s_progress_calls++;
}

/* Every sector from first_lba on, count of them, against the bytes they should hold. */
static void check_sectors(const char *what, cd_image_t *image, cd_lba_t first_lba, uint32_t count,
      const uint8_t *expected)
{
   uint8_t  sector[CD_RAW_SECTOR_SIZE];
   uint32_t i, bad = 0;

   /* Front to back, then back to front so that every read is a seek. */
   check(cd_image_seek(image, first_lba), "%s: seek to %u", what, first_lba);
   for (i = 0; i < count; i++)
   {
      if (!cd_image_read_raw_sector(image, sector, NULL) || memcmp(sector, expected + (size_t)i * CD_RAW_SECTOR_SIZE, sizeof(sector)))
         bad++;
   }
   check(bad == 0, "%s: %u of %u sectors differ reading forwards", what, bad, count);

   bad = 0;
   for (i = count; i-- > 0;)
   {
      if (!cd_image_seek(image, first_lba + i) || !cd_image_read_raw_sector(image, sector, NULL)
            || memcmp(sector, expected + (size_t)i * CD_RAW_SECTOR_SIZE, sizeof(sector)))
         bad++;
   }
   check(bad == 0, "%s: %u of %u sectors differ reading backwards", what, bad, count);

   /* Lent, forwards; the buffer is for when a format has nothing to lend. */
   bad = 0;
   check(cd_image_seek(image, first_lba), "%s: seek to %u", what, first_lba);
   for (i = 0; i < count; i++)
   {
      const uint8_t *data = cd_image_lend_data(image, sector);
      if (!data || image->position_on_disc != first_lba + i + 1
            || memcmp(data, expected + (size_t)i * CD_RAW_SECTOR_SIZE + 24, CD_DATA_SECTOR_SIZE))
         bad++;
   }
   check(bad == 0, "%s: %u of %u sectors differ when lent", what, bad, count);
}

static void check_two_track_toc(const char *what, const cd_image_t *image, uint32_t data, uint32_t pregap,
      uint32_t audio)
{
   check(image->num_tracks == 2, "%s: %u tracks", what, image->num_tracks);
   if (image->num_tracks != 2)
      return;
   check(image->tracks[0].start_lba == 150 && image->tracks[0].mode != CD_TRACK_AUDIO
         && (image->tracks[0].control & CD_Q_CONTROL_DATA), "%s: track 1 starts at %u", what,
         image->tracks[0].start_lba);
   check(image->tracks[1].start_lba == 150 + data + pregap && image->tracks[1].mode == CD_TRACK_AUDIO
         && !(image->tracks[1].control & CD_Q_CONTROL_DATA), "%s: track 2 starts at %u", what,
         image->tracks[1].start_lba);
   check(image->lba_count == 150 + data + pregap + audio, "%s: %u sectors", what, image->lba_count);
   check(image->indices[image->num_indices - 1].track_number == CD_LEAD_OUT_TRACK_NUMBER
         && image->indices[image->num_indices - 1].start_lba_on_disc == image->lba_count, "%s: lead-out", what);
}

/* The sectors of the image whose Q has a wrong CRC have to be those of the list, which ends with 0. */
static void check_marks(const char *what, cd_image_t *image, const cd_lba_t *expected)
{
   cd_lba_t lba;
   cd_lba_t end = image ? (150 + image->lba_count) : 0;

   check(image != NULL, "%s: opens", what);
   for (lba = 150; lba < end; lba++)
   {
      cd_subchannel_q_t subq;

      if (!cd_image_seek(image, lba) || !cd_image_read_raw_sector(image, NULL, &subq))
      {
         check(0, "%s: Q of %u", what, lba);
         return;
      }
      if (*expected == lba)
      {
         check(!CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq), "%s: %u is marked", what, lba);
         expected++;
      }
      else if (!CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq))
         check(0, "%s: %u is not marked", what, lba);
   }
   check(*expected == 0, "%s: ends before %u", what, *expected);
}

/* A disc protected with LibCrypt has the sectors of its key marked without an SBI file. */
static void check_libcrypt(void)
{
   static const cd_lba_t marks[] = {
      15056, 15061, 15130, 15135, 15242, 15247, 15312, 15317, 15378, 15383, 16031, 16036, 16101, 16106, 16167, 16172,
      43012, 43017, 43177, 43182, 43289, 43294, 43354, 43359, 43408, 43413, 44054, 44059, 44159, 44164, 44312, 44317, 0
   };
   static const cd_lba_t dated_marks[] = {
      14105, 14110, 14231, 14236, 14579, 14584, 14649, 14654, 14899, 14904, 15130, 15135, 15628, 15633, 16167, 16172,
      42045, 42050, 42166, 42171, 42580, 42585, 42671, 42676, 42813, 42818, 43177, 43182, 43634, 43639, 44312, 44317, 0
   };
   static const char *const recorded[] = {"raw.chd", "cooked.chd", "sub.mds", "blank.chd", "blank.mds"};
   unsigned    i;
   cd_subchannel_q_t q;
   cd_lba_t    short_marks[17];
   cd_lba_t    file_marks[2];
   cd_image_t *image = cd_image_open(path_of("libcrypt.bin"), 0, NULL);
   cd_image_t *memory;

   check_marks("libcrypt", image, marks);
   memory = image ? cd_image_create_memory_image(image, NULL, NULL) : NULL;
   check_marks("libcrypt in memory", memory, marks);
   cd_image_destroy(memory);
   cd_image_destroy(image);

   file_marks[0] = 14105;
   file_marks[1] = 0;
   image         = cd_image_open(path_of("marked.bin"), 0, NULL);
   check_marks("libcrypt with an SBI file", image, file_marks);
   cd_image_destroy(image);

   memcpy(short_marks, marks, 16 * sizeof(marks[0]));
   short_marks[16] = 0;
   image           = cd_image_open(path_of("short.bin"), 0, NULL);
   check_marks("libcrypt, short", image, short_marks);
   cd_image_destroy(image);

   image = cd_image_open(path_of("dated.bin"), 0, NULL);
   check_marks("libcrypt, dated", image, dated_marks);
   cd_image_destroy(image);

   /* The copy in memory of a playlist has what is next to the entry. */
   image  = cd_image_open(path_of("marked.m3u"), 0, NULL);
   memory = image ? cd_image_create_memory_image(image, NULL, NULL) : NULL;
   check_marks("libcrypt with an SBI file, in memory", memory, file_marks);
   cd_image_destroy(memory);
   cd_image_destroy(image);

   /* A Q as a disc has it, its CRC with it. */
   memcpy(q.data, "\x41\x01\x01\x03\x06\x05\x00\x03\x08\x05\xb8\x38", sizeof(q.data));
   check(CD_SUBCHANNEL_Q_IS_CRC_VALID(&q), "the CRC of a Q is %04X", cd_subchannel_q_compute_crc(q.data));

   /* The marks a sub-channel has are taken without a known key; one with nothing in it has none. */
   for (i = 0; i < sizeof(recorded) / sizeof(recorded[0]); i++)
   {
      image = cd_image_open(path_of(recorded[i]), 0, NULL);
      check_marks(recorded[i], image, marks);
      memory = image ? cd_image_create_memory_image(image, NULL, NULL) : NULL;
      check_marks("its copy in memory", memory, marks);
      cd_image_destroy(memory);
      cd_image_destroy(image);
   }

   image = cd_image_open(path_of("unprotected.bin"), 0, NULL);
   check_marks("no libcrypt", image, &file_marks[1]);
   cd_image_destroy(image);
}

int main(int argc, char **argv)
{
   char               error[CD_IMAGE_ERROR_SIZE];
   char               text[256];
   uint8_t            sector[CD_RAW_SECTOR_SIZE];
   cd_subchannel_q_t  subq;
   iso_reader_t       iso;
   cd_image_t        *image, *memory;
   uint8_t           *disc, *patched, *expect, *exe, *file;
   const char        *cnf;
   size_t             disc_size, patched_size, expect_size, exe_size;
   uint32_t           file_size;
   unsigned           data, pregap, audio, total, version;

   if (argc < 2)
   {
      printf("usage: cd_formats dir\n");
      return 2;
   }
   s_dir   = argv[1];
   disc    = read_file("disc.bin", &disc_size);
   patched = read_file("patched.bin", &patched_size);
   expect  = read_file("expect.txt", &expect_size);
   exe     = read_file("exe.bin", &exe_size);
   if (sscanf((const char*)expect, "%u %u %u", &data, &pregap, &audio) != 3)
      return 2;
   cnf   = strchr((const char*)expect, '\n') + 1;
   total = data + pregap + audio;

   /* Cue sheet: the reference layout, its flags, the sub-channel and the file system. */
   image = cd_image_open(path_of("disc.cue"), 0, error);
   check(image != NULL, "cue: open (%s)", error);
   if (!image)
      return 1;
   check_two_track_toc("cue", image, data, pregap, audio);
   check_sectors("cue", image, 150, total, disc);
   check(image->tracks[1].control == CD_Q_CONTROL_COPY_PERMITTED, "cue: FLAGS DCP gives control %02X",
         image->tracks[1].control);
   check(cd_image_get_metadata(image, "title", text, sizeof(text)) == 4 && !strcmp(text, "disc"), "cue: title '%s'",
         text);
   check(!image->has_sub_images && cd_image_get_sub_image_count(image) == 0, "cue: no sub-images");

   /* The implicit pregap of track 1 reads as silence and counts down. */
   check(cd_image_seek(image, 149) && cd_image_read_raw_sector(image, sector, &subq) && sector[0] == 0
         && sector[2351] == 0, "cue: pregap is silence");
   check(subq.index_number_bcd == 0 && subq.relative_frame_bcd == 0 && subq.relative_second_bcd == 0
         && CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq), "cue: pregap Q");
   /* Generated Q: track 2's pregap in the file, then its first sector. */
   check(cd_image_seek(image, 150 + data + pregap) && cd_image_read_raw_sector(image, NULL, &subq)
         && subq.track_number_bcd == 0x02 && subq.index_number_bcd == 0x01 && subq.relative_minute_bcd == 0
         && subq.relative_second_bcd == 0 && subq.relative_frame_bcd == 0 && CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq),
         "cue: Q at the start of track 2");
   /* The replacement from the SBI file carries a CRC that is wrong on purpose. */
   check(image->sbi.count == 1, "cue: SBI loaded");
   check(cd_image_seek(image, 160) && cd_image_read_raw_sector(image, NULL, &subq) && subq.data[9] == 0x11
         && !CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq), "cue: replaced Q at 160");
   check(cd_image_seek(image, 161) && cd_image_read_raw_sector(image, NULL, &subq)
         && CD_SUBCHANNEL_Q_IS_CRC_VALID(&subq) && subq.absolute_frame_bcd == 0x11, "cue: generated Q at 161");
   /* Past the end: the lead-out, then nothing. */
   check(cd_image_seek(image, 150 + total) && cd_image_read_raw_sector(image, sector, &subq) && sector[0] == 0xAA,
         "cue: lead-out");
   check(!cd_image_seek(image, 150 + total + CD_LEAD_OUT_SECTOR_COUNT), "cue: seek past the lead-out");

   check(iso_reader_open(&iso, image, 1) && !memcmp(iso.pvd + 1, "CD001", 5), "iso: volume descriptor");
   check(iso_reader_read_file(&iso, "SYSTEM.CNF", &file, &file_size) && file_size == strlen(cnf) - 1
         && !memcmp(file, cnf, file_size), "iso: SYSTEM.CNF");
   free(file);
   check(iso_reader_read_file(&iso, "\\slus_000.01", &file, &file_size) && file_size == exe_size
         && !memcmp(file, exe, exe_size), "iso: executable, by a lower case name");
   free(file);
   check(!iso_reader_read_file(&iso, "MISSING.BIN", &file, &file_size) && !file, "iso: a file that is not there");
   check(cd_image_seek_track(image, 1, 4) && cd_image_read_data(image, 1, sector) == 1
         && !memcmp(sector, disc + 4 * CD_RAW_SECTOR_SIZE + 24, CD_DATA_SECTOR_SIZE), "cue: data-only read");

   /* A copy in RAM. */
   memory = cd_image_create_memory_image(image, count_progress, NULL);
   check(memory != NULL, "memory: create");
   if (memory)
   {
      check_two_track_toc("memory", memory, data, pregap, audio);
      check_sectors("memory", memory, 150, total, disc);
      check(s_progress_calls >= 2, "memory: progress reported %u times", s_progress_calls);
      check(memory->sbi.count == 1, "memory: SBI loaded");
      cd_image_destroy(memory);
   }

   /* The three versions of the patch, each over a freshly opened image that the patch then owns. */
   cd_image_destroy(image);
   for (version = 1; version <= 3; version++)
   {
      sprintf(text, "patch%u.ppf", version);
      image = cd_image_overlay_ppf_patch(path_of(text), cd_image_open(path_of("disc.cue"), 0, NULL));
      check(image != NULL, "ppf %u: open", version);
      if (!image)
         continue;
      sprintf(text, "ppf %u", version);
      check_two_track_toc(text, image, data, pregap, audio);
      check_sectors(text, image, 150, data, patched);
      check_sectors(text, image, 150 + data, pregap + audio, disc + (size_t)data * CD_RAW_SECTOR_SIZE);
      check(cd_image_get_metadata(image, "title", text, sizeof(text)) == 4, "ppf %u: title", version);
      cd_image_destroy(image);
   }
   check(!cd_image_overlay_ppf_patch(path_of("disc.cue"), cd_image_open(path_of("disc.cue"), 0, NULL)),
         "ppf: a file that is not a patch");

   image = cd_image_open(path_of("disc.bin"), 0, error);
   check(image != NULL, "bin: open (%s)", error);
   if (image)
   {
      check(image->num_tracks == 1 && image->tracks[0].start_lba == 150 && image->lba_count == total, "bin: one track");
      check_sectors("bin", image, 150, total, disc);
      cd_image_destroy(image);
   }

   image = cd_image_open(path_of("disc.mds"), 0, error);
   check(image != NULL, "mds: open (%s)", error);
   if (image)
   {
      check_two_track_toc("mds", image, data, pregap, audio);
      check_sectors("mds", image, 150, total, disc);
      cd_image_destroy(image);
   }

   image = cd_image_open(path_of("disc.ecm"), 0, error);
   check(image != NULL, "ecm: open (%s)", error);
   if (image)
   {
      check(image->num_tracks == 1 && image->lba_count == data, "ecm: %u sectors", image->lba_count);
      check_sectors("ecm", image, 150, data, disc);
      cd_image_destroy(image);
   }

   image = cd_image_open(path_of("disc.pbp"), 0, error);
   check(image != NULL, "pbp: open (%s)", error);
   if (image)
   {
      check_two_track_toc("pbp", image, data, pregap, audio);
      check_sectors("pbp", image, 150, total, disc);
      check(cd_image_get_metadata(image, "title", text, sizeof(text)) && !strcmp(text, "Test Disc"), "pbp: title '%s'",
            text);
      check(!image->has_sub_images && cd_image_get_sub_image_count(image) == 1, "pbp: one disc");
      cd_image_destroy(image);
   }

   image = cd_image_open(path_of("multi.pbp"), 0, error);
   check(image != NULL, "multi pbp: open (%s)", error);
   if (image)
   {
      check(image->has_sub_images && cd_image_get_sub_image_count(image) == 2
            && cd_image_get_current_sub_image(image) == 0, "multi pbp: two discs");
      check(cd_image_switch_sub_image(image, 1, error) && cd_image_get_current_sub_image(image) == 1,
            "multi pbp: switch to disc 2");
      check_two_track_toc("multi pbp disc 2", image, data, pregap, audio);
      check_sectors("multi pbp disc 2", image, 150, total, disc);
      check(cd_image_get_sub_image_metadata(image, 1, "title", text, sizeof(text))
            && !strcmp(text, "Two Discs (Disc 2)"), "multi pbp: sub-image title '%s'", text);
      check(!cd_image_switch_sub_image(image, 2, error), "multi pbp: a disc that is not there");
      cd_image_destroy(image);
   }

   image = cd_image_open(path_of("disc.m3u"), 0, error);
   check(image != NULL, "m3u: open (%s)", error);
   if (image)
   {
      check(image->has_sub_images && cd_image_get_sub_image_count(image) == 2, "m3u: two entries");
      check_two_track_toc("m3u entry 1", image, data, pregap, audio);
      check_sectors("m3u entry 1", image, 150, total, disc);
      check(cd_image_get_sub_image_metadata(image, 1, "title", text, sizeof(text)) && !strcmp(text, "disc"),
            "m3u: entry title '%s'", text);
      check(cd_image_get_sub_image_metadata(image, 1, "file_path", text, sizeof(text))
            && strlen(text) > 8 && !strcmp(text + strlen(text) - 8, "disc.ecm"), "m3u: entry path '%s'", text);
      check(cd_image_switch_sub_image(image, 1, error) && image->num_tracks == 1, "m3u: switch to entry 2");
      check_sectors("m3u entry 2", image, 150, data, disc);
      check(!cd_image_switch_sub_image(image, 2, error) && cd_image_get_current_sub_image(image) == 1,
            "m3u: an entry that is not there");
      cd_image_destroy(image);
   }

   check_libcrypt();

   check(!cd_image_open(path_of("missing.cue"), 0, error) && error[0], "a file that is not there");
   check(!cd_image_open(path_of("expect.txt"), 0, error), "an extension that is not an image");

   free(disc);
   free(patched);
   free(expect);
   free(exe);

   if (s_failures)
   {
      printf("cd_formats: %u of %u checks failed\n", s_failures, s_checks);
      return 1;
   }
   printf("cd_formats: all %u checks passed\n", s_checks);
   return 0;
}

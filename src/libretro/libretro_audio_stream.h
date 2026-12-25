#ifndef SWANSTATION_LIBRETRO_AUDIO_STREAM_H
#define SWANSTATION_LIBRETRO_AUDIO_STREAM_H

#include <stdint.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The sound of a frame, 16-bit stereo, on its way from the SPU to the
 * frontend. Both run on the thread that calls retro_run(). */

#define AUDIO_STREAM_SAMPLE_RATE 44100
#define AUDIO_STREAM_CHANNELS    2

/* The most stereo frames the SPU makes before it lets the CPU run again. */
#define AUDIO_STREAM_BUFFER_SIZE 2048

extern retro_audio_sample_batch_t g_retro_audio_sample_batch_callback;
/* The frontend does not want this frame's sound, which is dropped. */
extern bool g_retro_skip_audio_this_frame;

/* Empty, and not silent. */
void audio_stream_reset(void);

/* Where the next stereo frames go; returns how many fit, 0 if it is full. */
uint32_t audio_stream_begin_write(int16_t **buffer);
/* That many were written there. */
void audio_stream_end_write(uint32_t num_frames);

/* Hands everything over in one call, out of the buffer it was written to. */
void audio_stream_upload(void);

/* While silent everything written is dropped, as when frames are run again. */
void audio_stream_set_silent(bool silent);

RETRO_END_DECLS

#endif

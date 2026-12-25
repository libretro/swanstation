#include "libretro_audio_stream.h"

#include "core/c_bridge.h"
#include "core/settings.h"

/* Far more than a frame's worth, for when the CPU is overclocked or a frame
 * runs long. */
#define CAPACITY_FRAMES 16384

static uint32_t s_num_frames;
static bool s_silent;
static int16_t s_samples[CAPACITY_FRAMES * AUDIO_STREAM_CHANNELS];

void audio_stream_reset(void)
{
   s_num_frames = 0;
   s_silent     = false;
}

uint32_t audio_stream_begin_write(int16_t **buffer)
{
   const uint32_t space = CAPACITY_FRAMES - s_num_frames;
   *buffer              = s_samples + s_num_frames * AUDIO_STREAM_CHANNELS;
   return (space < AUDIO_STREAM_BUFFER_SIZE) ? space : AUDIO_STREAM_BUFFER_SIZE;
}

void audio_stream_end_write(uint32_t num_frames)
{
   if (s_silent)
      return;

   s_num_frames += num_frames;

   /* The frontend gets it once a frame, unless the slow hook is chosen. */
   if (!g_settings.audio_fast_hook)
      audio_stream_upload();
}

void audio_stream_upload(void)
{
   if (s_num_frames && !g_retro_skip_audio_this_frame)
      g_retro_audio_sample_batch_callback(s_samples, s_num_frames);
   s_num_frames = 0;
}

void audio_stream_set_silent(bool silent)
{
   s_silent = silent;
}

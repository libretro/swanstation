#include "spu.h"

#include <string.h>

#include "system.h"
#include "cdrom.h"
#include "common/fifo.h"
#include "cpu_core.h"
#include "dma.h"
#include "interrupt_controller.h"
#include "libretro/libretro_audio_stream.h"
#include "settings.h"
#include "timing_event.h"

#define RAM_SIZE                   (512 * 1024)
#define RAM_MASK                   (RAM_SIZE - 1)
#define NUM_VOICES                 24
#define NUM_VOICE_REGISTERS        8
#define NUM_REVERB_REGS            32
#define FIFO_SIZE_IN_HALFWORDS     32
#define TRANSFER_TICKS_PER_HALFWORD 16
#define SYSCLK_TICKS_PER_SPU_TICK  (PSX_MASTER_CLOCK / AUDIO_STREAM_SAMPLE_RATE) /* 0x300 */
#define CAPTURE_BUFFER_SIZE        0x400 /* bytes, for each of the four */

/* In samples, from when KON is taken to the first step of the envelope. */
#define KEY_ON_DELAY                  3
#define ADPCM_BLOCK_SIZE           16
#define NUM_SAMPLES_PER_BLOCK      28
#define NUM_SAMPLES_FROM_LAST      3

#define ENVELOPE_MAX_VOLUME        0x7FFF
#define NUM_ENVELOPE_RATES         128

#define SPUCNT_CD_AUDIO_ENABLE      (1u << 0)
#define SPUCNT_CD_AUDIO_REVERB      (1u << 2)
#define SPUCNT_RAM_TRANSFER_MODE(b) (((b) >> 4) & 3u)
#define SPUCNT_IRQ9_ENABLE          (1u << 6)
#define SPUCNT_REVERB_MASTER_ENABLE (1u << 7)
#define SPUCNT_NOISE_CLOCK(b)       (((b) >> 8) & 0x3Fu)
#define SPUCNT_MUTE_N               (1u << 14)
#define SPUCNT_ENABLE               (1u << 15)

#define SPUSTAT_MODE                0x3Fu /* the low bits of SPUCNT */
#define SPUSTAT_IRQ9_FLAG           (1u << 6)
#define SPUSTAT_DMA_REQUEST         (1u << 7)
#define SPUSTAT_DMA_READ_REQUEST    (1u << 8)
#define SPUSTAT_DMA_WRITE_REQUEST   (1u << 9)
#define SPUSTAT_TRANSFER_BUSY       (1u << 10)
#define SPUSTAT_SECOND_HALF         (1u << 11) /* of the capture buffers */

#define TRANSFER_STOPPED      0
#define TRANSFER_MANUAL_WRITE 1
#define TRANSFER_DMA_WRITE    2
#define TRANSFER_DMA_READ     3

/* The registers of a voice. */
#define VOICE_VOLUME_LEFT    0
#define VOICE_VOLUME_RIGHT   1
#define VOICE_SAMPLE_RATE    2
#define VOICE_START_ADDRESS  3 /* in units of 8 bytes, as is the repeat address */
#define VOICE_ADSR_LOW       4
#define VOICE_ADSR_HIGH      5
#define VOICE_ADSR_VOLUME    6
#define VOICE_REPEAT_ADDRESS 7

/* Both volume registers: bit 15 clear is a volume divided by 2, set a sweep. */
#define VOLUME_SWEEP_RATE(b)          ((uint8_t)((b) & 0x7Fu))
#define VOLUME_SWEEP_NEGATIVE         (1u << 12)
#define VOLUME_SWEEP_DECREASE         (1u << 13)
#define VOLUME_SWEEP_EXPONENTIAL      (1u << 14)
#define VOLUME_SWEEP_MODE             (1u << 15)

#define ADSR_SUSTAIN_LEVEL(low)       ((low) & 0x0Fu)
#define ADSR_DECAY_RATE(low)          ((uint8_t)((((low) >> 4) & 0x0Fu) << 2))
#define ADSR_ATTACK_RATE(low)         ((uint8_t)(((low) >> 8) & 0x7Fu))
#define ADSR_ATTACK_EXPONENTIAL       (1u << 15) /* low */
#define ADSR_RELEASE_RATE(high)       ((uint8_t)(((high) & 0x1Fu) << 2))
#define ADSR_RELEASE_EXPONENTIAL      (1u << 5)  /* high, as the others */
#define ADSR_SUSTAIN_RATE(high)       ((uint8_t)(((high) >> 6) & 0x7Fu))
#define ADSR_SUSTAIN_DECREASE         (1u << 14)
#define ADSR_SUSTAIN_EXPONENTIAL      (1u << 15)

/* Save states hold the phase as a byte. */
#define ADSR_PHASE_OFF     0
#define ADSR_PHASE_ATTACK  1
#define ADSR_PHASE_DECAY   2
#define ADSR_PHASE_SUSTAIN 3
#define ADSR_PHASE_RELEASE 4

#define BLOCK_LOOP_END    (1u << 0)
#define BLOCK_LOOP_REPEAT (1u << 1)
#define BLOCK_LOOP_START  (1u << 2)

/* A voice's place in its block, in 1/4096 of a sample. */
#define COUNTER_SAMPLE_INDEX(c)        (((c) >> 12) & 0x1Fu)
#define COUNTER_INTERPOLATION_INDEX(c) (((c) >> 4) & 0xFFu)

#define CLAMP(value, low, high) (((value) < (low)) ? (low) : (((value) > (high)) ? (high) : (value)))
#define CLAMP16(value)          CLAMP(value, -0x8000, 0x7FFF)
#define APPLY_VOLUME(sample, volume) (((sample) * (int32_t)(volume)) >> 15)

/* The next three are saved as they are in memory. */
typedef struct volume_envelope
{
   int32_t counter;
   uint8_t rate;
   bool decreasing;
   bool exponential;
} volume_envelope_t;

typedef struct volume_sweep
{
   volume_envelope_t envelope;
   bool envelope_active;
   int16_t current_level;
} volume_sweep_t;

typedef struct envelope_step
{
   int32_t ticks;
   int32_t step;
} envelope_step_t;

typedef struct voice
{
   volume_sweep_t left_volume;
   volume_sweep_t right_volume;
   volume_envelope_t adsr_envelope;
   uint32_t counter;
   int32_t last_volume;
   uint16_t regs[NUM_VOICE_REGISTERS];
   uint16_t current_address;
   int16_t adsr_target;
   int16_t adpcm_last_samples[2];
   /* The last three of the block before, then this one's. */
   int16_t samples[NUM_SAMPLES_FROM_LAST + NUM_SAMPLES_PER_BLOCK];
   uint8_t block_flags;
   uint8_t adsr_phase;
   uint8_t key_on_delay;
   bool has_samples;
   bool ignore_loop_address;
} voice_t;

typedef union reverb_registers
{
   uint16_t rev[NUM_REVERB_REGS];
   struct
   {
      uint16_t FB_SRC_A;
      uint16_t FB_SRC_B;
      int16_t IIR_ALPHA;
      int16_t ACC_COEF_A;
      int16_t ACC_COEF_B;
      int16_t ACC_COEF_C;
      int16_t ACC_COEF_D;
      int16_t IIR_COEF;
      int16_t FB_ALPHA;
      int16_t FB_X;
      uint16_t IIR_DEST_A[2];
      uint16_t ACC_SRC_A[2];
      uint16_t ACC_SRC_B[2];
      uint16_t IIR_SRC_A[2];
      uint16_t IIR_DEST_B[2];
      uint16_t ACC_SRC_C[2];
      uint16_t ACC_SRC_D[2];
      uint16_t IIR_SRC_B[2];
      uint16_t MIX_DEST_A[2];
      uint16_t MIX_DEST_B[2];
      int16_t IN_COEF[2];
   } r;
} reverb_registers_t;

/* For each rate, rising and falling: how often the level changes and by how
 * much. */
static const envelope_step_t s_envelope_steps[2][NUM_ENVELOPE_RATES] = {
   {
      {1, 14336}, {1, 12288}, {1, 10240}, {1, 8192},
      {1, 7168}, {1, 6144}, {1, 5120}, {1, 4096},
      {1, 3584}, {1, 3072}, {1, 2560}, {1, 2048},
      {1, 1792}, {1, 1536}, {1, 1280}, {1, 1024},
      {1, 896}, {1, 768}, {1, 640}, {1, 512},
      {1, 448}, {1, 384}, {1, 320}, {1, 256},
      {1, 224}, {1, 192}, {1, 160}, {1, 128},
      {1, 112}, {1, 96}, {1, 80}, {1, 64},
      {1, 56}, {1, 48}, {1, 40}, {1, 32},
      {1, 28}, {1, 24}, {1, 20}, {1, 16},
      {1, 14}, {1, 12}, {1, 10}, {1, 8},
      {1, 7}, {1, 6}, {1, 5}, {1, 4},
      {2, 7}, {2, 6}, {2, 5}, {2, 4},
      {4, 7}, {4, 6}, {4, 5}, {4, 4},
      {8, 7}, {8, 6}, {8, 5}, {8, 4},
      {16, 7}, {16, 6}, {16, 5}, {16, 4},
      {32, 7}, {32, 6}, {32, 5}, {32, 4},
      {64, 7}, {64, 6}, {64, 5}, {64, 4},
      {128, 7}, {128, 6}, {128, 5}, {128, 4},
      {256, 7}, {256, 6}, {256, 5}, {256, 4},
      {512, 7}, {512, 6}, {512, 5}, {512, 4},
      {1024, 7}, {1024, 6}, {1024, 5}, {1024, 4},
      {2048, 7}, {2048, 6}, {2048, 5}, {2048, 4},
      {4096, 7}, {4096, 6}, {4096, 5}, {4096, 4},
      {8192, 7}, {8192, 6}, {8192, 5}, {8192, 4},
      {16384, 7}, {16384, 6}, {16384, 5}, {16384, 4},
      {32768, 7}, {32768, 6}, {32768, 5}, {32768, 4},
      {65536, 7}, {65536, 6}, {65536, 5}, {65536, 4},
      {131072, 7}, {131072, 6}, {131072, 5}, {131072, 4},
      {262144, 7}, {262144, 6}, {262144, 5}, {262144, 4},
      {524288, 7}, {524288, 6}, {524288, 5}, {524288, 4},
      {1048576, 7}, {1048576, 6}, {1048576, 5}, {1048576, 4}
   },
   {
      {1, -16384}, {1, -14336}, {1, -12288}, {1, -10240},
      {1, -8192}, {1, -7168}, {1, -6144}, {1, -5120},
      {1, -4096}, {1, -3584}, {1, -3072}, {1, -2560},
      {1, -2048}, {1, -1792}, {1, -1536}, {1, -1280},
      {1, -1024}, {1, -896}, {1, -768}, {1, -640},
      {1, -512}, {1, -448}, {1, -384}, {1, -320},
      {1, -256}, {1, -224}, {1, -192}, {1, -160},
      {1, -128}, {1, -112}, {1, -96}, {1, -80},
      {1, -64}, {1, -56}, {1, -48}, {1, -40},
      {1, -32}, {1, -28}, {1, -24}, {1, -20},
      {1, -16}, {1, -14}, {1, -12}, {1, -10},
      {1, -8}, {1, -7}, {1, -6}, {1, -5},
      {2, -8}, {2, -7}, {2, -6}, {2, -5},
      {4, -8}, {4, -7}, {4, -6}, {4, -5},
      {8, -8}, {8, -7}, {8, -6}, {8, -5},
      {16, -8}, {16, -7}, {16, -6}, {16, -5},
      {32, -8}, {32, -7}, {32, -6}, {32, -5},
      {64, -8}, {64, -7}, {64, -6}, {64, -5},
      {128, -8}, {128, -7}, {128, -6}, {128, -5},
      {256, -8}, {256, -7}, {256, -6}, {256, -5},
      {512, -8}, {512, -7}, {512, -6}, {512, -5},
      {1024, -8}, {1024, -7}, {1024, -6}, {1024, -5},
      {2048, -8}, {2048, -7}, {2048, -6}, {2048, -5},
      {4096, -8}, {4096, -7}, {4096, -6}, {4096, -5},
      {8192, -8}, {8192, -7}, {8192, -6}, {8192, -5},
      {16384, -8}, {16384, -7}, {16384, -6}, {16384, -5},
      {32768, -8}, {32768, -7}, {32768, -6}, {32768, -5},
      {65536, -8}, {65536, -7}, {65536, -6}, {65536, -5},
      {131072, -8}, {131072, -7}, {131072, -6}, {131072, -5},
      {262144, -8}, {262144, -7}, {262144, -6}, {262144, -5},
      {524288, -8}, {524288, -7}, {524288, -6}, {524288, -5},
      {1048576, -8}, {1048576, -7}, {1048576, -6}, {1048576, -5}
   }};

static const int16_t s_gauss[0x200] = {
   -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001,
   -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001,
   0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0001,
   0x0001, 0x0001, 0x0001, 0x0002, 0x0002, 0x0002, 0x0003, 0x0003,
   0x0003, 0x0004, 0x0004, 0x0005, 0x0005, 0x0006, 0x0007, 0x0007,
   0x0008, 0x0009, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E,
   0x000F, 0x0010, 0x0011, 0x0012, 0x0013, 0x0015, 0x0016, 0x0018,
   0x0019, 0x001B, 0x001C, 0x001E, 0x0020, 0x0021, 0x0023, 0x0025,
   0x0027, 0x0029, 0x002C, 0x002E, 0x0030, 0x0033, 0x0035, 0x0038,
   0x003A, 0x003D, 0x0040, 0x0043, 0x0046, 0x0049, 0x004D, 0x0050,
   0x0054, 0x0057, 0x005B, 0x005F, 0x0063, 0x0067, 0x006B, 0x006F,
   0x0074, 0x0078, 0x007D, 0x0082, 0x0087, 0x008C, 0x0091, 0x0096,
   0x009C, 0x00A1, 0x00A7, 0x00AD, 0x00B3, 0x00BA, 0x00C0, 0x00C7,
   0x00CD, 0x00D4, 0x00DB, 0x00E3, 0x00EA, 0x00F2, 0x00FA, 0x0101,
   0x010A, 0x0112, 0x011B, 0x0123, 0x012C, 0x0135, 0x013F, 0x0148,
   0x0152, 0x015C, 0x0166, 0x0171, 0x017B, 0x0186, 0x0191, 0x019C,
   0x01A8, 0x01B4, 0x01C0, 0x01CC, 0x01D9, 0x01E5, 0x01F2, 0x0200,
   0x020D, 0x021B, 0x0229, 0x0237, 0x0246, 0x0255, 0x0264, 0x0273,
   0x0283, 0x0293, 0x02A3, 0x02B4, 0x02C4, 0x02D6, 0x02E7, 0x02F9,
   0x030B, 0x031D, 0x0330, 0x0343, 0x0356, 0x036A, 0x037E, 0x0392,
   0x03A7, 0x03BC, 0x03D1, 0x03E7, 0x03FC, 0x0413, 0x042A, 0x0441,
   0x0458, 0x0470, 0x0488, 0x04A0, 0x04B9, 0x04D2, 0x04EC, 0x0506,
   0x0520, 0x053B, 0x0556, 0x0572, 0x058E, 0x05AA, 0x05C7, 0x05E4,
   0x0601, 0x061F, 0x063E, 0x065C, 0x067C, 0x069B, 0x06BB, 0x06DC,
   0x06FD, 0x071E, 0x0740, 0x0762, 0x0784, 0x07A7, 0x07CB, 0x07EF,
   0x0813, 0x0838, 0x085D, 0x0883, 0x08A9, 0x08D0, 0x08F7, 0x091E,
   0x0946, 0x096F, 0x0998, 0x09C1, 0x09EB, 0x0A16, 0x0A40, 0x0A6C,
   0x0A98, 0x0AC4, 0x0AF1, 0x0B1E, 0x0B4C, 0x0B7A, 0x0BA9, 0x0BD8,
   0x0C07, 0x0C38, 0x0C68, 0x0C99, 0x0CCB, 0x0CFD, 0x0D30, 0x0D63,
   0x0D97, 0x0DCB, 0x0E00, 0x0E35, 0x0E6B, 0x0EA1, 0x0ED7, 0x0F0F,
   0x0F46, 0x0F7F, 0x0FB7, 0x0FF1, 0x102A, 0x1065, 0x109F, 0x10DB,
   0x1116, 0x1153, 0x118F, 0x11CD, 0x120B, 0x1249, 0x1288, 0x12C7,
   0x1307, 0x1347, 0x1388, 0x13C9, 0x140B, 0x144D, 0x1490, 0x14D4,
   0x1517, 0x155C, 0x15A0, 0x15E6, 0x162C, 0x1672, 0x16B9, 0x1700,
   0x1747, 0x1790, 0x17D8, 0x1821, 0x186B, 0x18B5, 0x1900, 0x194B,
   0x1996, 0x19E2, 0x1A2E, 0x1A7B, 0x1AC8, 0x1B16, 0x1B64, 0x1BB3,
   0x1C02, 0x1C51, 0x1CA1, 0x1CF1, 0x1D42, 0x1D93, 0x1DE5, 0x1E37,
   0x1E89, 0x1EDC, 0x1F2F, 0x1F82, 0x1FD6, 0x202A, 0x207F, 0x20D4,
   0x2129, 0x217F, 0x21D5, 0x222C, 0x2282, 0x22DA, 0x2331, 0x2389,
   0x23E1, 0x2439, 0x2492, 0x24EB, 0x2545, 0x259E, 0x25F8, 0x2653,
   0x26AD, 0x2708, 0x2763, 0x27BE, 0x281A, 0x2876, 0x28D2, 0x292E,
   0x298B, 0x29E7, 0x2A44, 0x2AA1, 0x2AFF, 0x2B5C, 0x2BBA, 0x2C18,
   0x2C76, 0x2CD4, 0x2D33, 0x2D91, 0x2DF0, 0x2E4F, 0x2EAE, 0x2F0D,
   0x2F6C, 0x2FCC, 0x302B, 0x308B, 0x30EA, 0x314A, 0x31AA, 0x3209,
   0x3269, 0x32C9, 0x3329, 0x3389, 0x33E9, 0x3449, 0x34A9, 0x3509,
   0x3569, 0x35C9, 0x3629, 0x3689, 0x36E8, 0x3748, 0x37A8, 0x3807,
   0x3867, 0x38C6, 0x3926, 0x3985, 0x39E4, 0x3A43, 0x3AA2, 0x3B00,
   0x3B5F, 0x3BBD, 0x3C1B, 0x3C79, 0x3CD7, 0x3D35, 0x3D92, 0x3DEF,
   0x3E4C, 0x3EA9, 0x3F05, 0x3F62, 0x3FBD, 0x4019, 0x4074, 0x40D0,
   0x412A, 0x4185, 0x41DF, 0x4239, 0x4292, 0x42EB, 0x4344, 0x439C,
   0x43F4, 0x444C, 0x44A3, 0x44FA, 0x4550, 0x45A6, 0x45FC, 0x4651,
   0x46A6, 0x46FA, 0x474E, 0x47A1, 0x47F4, 0x4846, 0x4898, 0x48E9,
   0x493A, 0x498A, 0x49D9, 0x4A29, 0x4A77, 0x4AC5, 0x4B13, 0x4B5F,
   0x4BAC, 0x4BF7, 0x4C42, 0x4C8D, 0x4CD7, 0x4D20, 0x4D68, 0x4DB0,
   0x4DF7, 0x4E3E, 0x4E84, 0x4EC9, 0x4F0E, 0x4F52, 0x4F95, 0x4FD7,
   0x5019, 0x505A, 0x509A, 0x50DA, 0x5118, 0x5156, 0x5194, 0x51D0,
   0x520C, 0x5247, 0x5281, 0x52BA, 0x52F3, 0x532A, 0x5361, 0x5397,
   0x53CC, 0x5401, 0x5434, 0x5467, 0x5499, 0x54CA, 0x54FA, 0x5529,
   0x5558, 0x5585, 0x55B2, 0x55DE, 0x5609, 0x5632, 0x565B, 0x5684,
   0x56AB, 0x56D1, 0x56F6, 0x571B, 0x573E, 0x5761, 0x5782, 0x57A3,
   0x57C3, 0x57E2, 0x57FF, 0x581C, 0x5838, 0x5853, 0x586D, 0x5886,
   0x589E, 0x58B5, 0x58CB, 0x58E0, 0x58F4, 0x5907, 0x5919, 0x592A,
   0x593A, 0x5949, 0x5958, 0x5965, 0x5971, 0x597C, 0x5986, 0x598F,
   0x5997, 0x599E, 0x59A4, 0x59A9, 0x59AD, 0x59B0, 0x59B2, 0x59B3};

/* The ones that are 0 are left out, and the middle one, which is 0x4000. */
static const int16_t s_reverb_resample_coefficients[20] = {
   -1, 2, -10, 35, -103, 266, -616, 1332, -2960, 10246, 10246, -2960, 1332, -616, 266, -103, 35, -10, 2, -1};

static timing_event_t s_tick_event;
static timing_event_t s_transfer_event;

static TickCount s_ticks_carry;
static TickCount s_cpu_ticks_per_spu_tick;
static TickCount s_cpu_tick_divider;
static uint32_t s_overclock_denominator;
static bool s_overclock_active;

static uint32_t s_transfer_address;
static uint32_t s_key_on_register;
static uint32_t s_key_off_register;
/* What was written last, which is what they read as. */
static uint32_t s_key_on_written;
static uint32_t s_key_off_written;
static uint32_t s_endx_register;
static uint32_t s_pitch_modulation_enable_register;
static uint32_t s_noise_mode_register;
static uint32_t s_noise_count;
static uint32_t s_noise_level;
static uint32_t s_reverb_on_register;
static uint32_t s_reverb_base_address;
static uint32_t s_reverb_current_address;
static int32_t s_reverb_resample_buffer_position;

static volume_sweep_t s_main_volume_left;
static volume_sweep_t s_main_volume_right;

static uint16_t s_SPUCNT;
static uint16_t s_SPUSTAT;
static uint16_t s_transfer_control;
static uint16_t s_transfer_address_reg;
static uint16_t s_irq_address;
static uint16_t s_capture_buffer_position;
static uint16_t s_main_volume_left_reg;
static uint16_t s_main_volume_right_reg;
static int16_t s_cd_audio_volume_left;
static int16_t s_cd_audio_volume_right;
static int16_t s_external_volume_left;
static int16_t s_external_volume_right;
static int16_t s_reverb_vLOUT;
static int16_t s_reverb_vROUT;
static uint16_t s_reverb_mBASE;
static reverb_registers_t s_reverb;

static FIFO_DECLARE(uint16_t, FIFO_SIZE_IN_HALFWORDS) s_transfer_fifo;

static voice_t s_voices[NUM_VOICES];

/* Each holds its samples twice, so that any run of them is in one piece. */
static int16_t s_reverb_downsample_buffer[2][128];
static int16_t s_reverb_upsample_buffer[2][64];

static uint8_t s_ram[RAM_SIZE];

/* The interrupt for the RAM address IRQ is on, and has not happened yet. */
#define IS_RAM_IRQ_TRIGGERABLE() ((s_SPUCNT & SPUCNT_IRQ9_ENABLE) && !(s_SPUSTAT & SPUSTAT_IRQ9_FLAG))
#define IS_RAM_IRQ_ADDRESS(address) (((uint32_t)s_irq_address * 8) == (address))
#define IS_VOICE_ON(voice) ((voice)->adsr_phase != ADSR_PHASE_OFF)
#define SET_SPUSTAT(flag, on) (s_SPUSTAT = (uint16_t)((on) ? (s_SPUSTAT | (flag)) : (s_SPUSTAT & ~(flag))))

static void trigger_ram_irq(void)
{
   s_SPUSTAT |= SPUSTAT_IRQ9_FLAG;
   interrupt_controller_request(INTERRUPT_SPU);
}

/*
 * Envelopes
 */

static void envelope_reset(volume_envelope_t *envelope, uint8_t rate, bool decreasing, bool exponential)
{
   envelope->rate        = rate;
   envelope->decreasing  = decreasing;
   envelope->exponential = exponential;
   envelope->counter     = s_envelope_steps[decreasing ? 1 : 0][rate].ticks;
}

/* Whether it is time for a step, and how long it then is until the next one. */
static INLINE bool envelope_is_due(volume_envelope_t *envelope)
{
   if (--envelope->counter > 0)
      return false;
   envelope->counter = s_envelope_steps[0][envelope->rate].ticks;
   return true;
}

/* An exponential rise goes at a quarter of the speed from 0x6000 on: rates up to 39 have smaller steps, rates from 44 on
 * wait longer after a step that ends there, and the ones between do half of each. */
static INLINE int32_t envelope_rise_step(const volume_envelope_t *envelope, int32_t step, int32_t magnitude)
{
   if (magnitude < 0x6000 || envelope->rate >= 44)
      return step;
   return (envelope->rate < 40) ? (step >> 2) : (step >> 1);
}

static INLINE void envelope_rise_wait(volume_envelope_t *envelope, int32_t magnitude)
{
   if (magnitude >= 0x6000 && envelope->rate >= 40)
      envelope->counter <<= (envelope->rate < 44) ? 1 : 2;
}

static INLINE int16_t envelope_tick(volume_envelope_t *envelope, int16_t current_level)
{
   int32_t step, level;

   if (!envelope_is_due(envelope))
      return current_level;

   step = s_envelope_steps[envelope->decreasing ? 1 : 0][envelope->rate].step;
   if (envelope->exponential)
      step = envelope->decreasing ? ((step * current_level) >> 15) : envelope_rise_step(envelope, step, current_level);

   level = current_level + step;
   level = CLAMP(level, 0, ENVELOPE_MAX_VOLUME);
   if (envelope->exponential && !envelope->decreasing)
      envelope_rise_wait(envelope, level);
   return (int16_t)level;
}

/* Raw bytes from a save state: a bool must be 0 or 1, the rate must index
 * the table. */
static bool is_valid_bool(const bool *value)
{
   uint8_t byte;
   memcpy(&byte, value, sizeof(byte));
   return byte <= 1;
}

static bool envelope_is_valid(const volume_envelope_t *envelope)
{
   return envelope->rate < NUM_ENVELOPE_RATES && is_valid_bool(&envelope->decreasing)
          && is_valid_bool(&envelope->exponential);
}

static bool sweep_is_valid(const volume_sweep_t *sweep)
{
   return envelope_is_valid(&sweep->envelope) && is_valid_bool(&sweep->envelope_active);
}

static void sweep_reset(volume_sweep_t *sweep, uint16_t reg)
{
   if (!(reg & VOLUME_SWEEP_MODE))
   {
      sweep->current_level   = (int16_t)(uint16_t)(reg << 1);
      sweep->envelope_active = false;
      return;
   }

   envelope_reset(&sweep->envelope, VOLUME_SWEEP_RATE(reg), (reg & VOLUME_SWEEP_DECREASE) != 0,
         (reg & VOLUME_SWEEP_EXPONENTIAL) != 0);
   sweep->envelope_active = true;
}

/* reg is what set it up. With the phase bit the volume rises towards -0x8000 and falls to 0 from there. As Mednafen has it,
 * and what a console does (nugget, tests/spu/volsweep). */
static void sweep_step(volume_sweep_t *sweep, uint16_t reg)
{
   volume_envelope_t *envelope = &sweep->envelope;
   const bool negative         = (reg & VOLUME_SWEEP_NEGATIVE) != 0;
   const int32_t current       = sweep->current_level;
   int32_t level;

   if (envelope->decreasing)
   {
      if (negative && envelope->exponential)
         level = current + ((s_envelope_steps[1][envelope->rate].step * current) >> 15);
      else
      {
         /* It is over once there, and at once from the other side. */
         if (negative ? (current >= 0) : (current <= 0))
         {
            sweep->current_level   = 0;
            sweep->envelope_active = false;
            return;
         }
         if (negative)
            level = current + s_envelope_steps[0][envelope->rate].step;
         else if (envelope->exponential)
            level = current + ((s_envelope_steps[1][envelope->rate].step * current) >> 15);
         else
            level = current + s_envelope_steps[1][envelope->rate].step;
         if (negative ? (level > 0) : (level < 0))
            level = 0;
      }
   }
   else
   {
      int32_t step = s_envelope_steps[negative ? 1 : 0][envelope->rate].step;
      if (envelope->exponential)
         step = envelope_rise_step(envelope, step, (negative ? ~current : current) & 0x7FFF);
      level = CLAMP16(current + step);
      if (envelope->exponential)
         envelope_rise_wait(envelope, (negative ? ~level : level) & 0x7FFF);
      sweep->envelope_active = (level != (negative ? -0x8000 : 0x7FFF));
   }

   sweep->current_level = (int16_t)level;
}

static INLINE void sweep_tick(volume_sweep_t *sweep, uint16_t reg)
{
   if (sweep->envelope_active && envelope_is_due(&sweep->envelope))
      sweep_step(sweep, reg);
}

/*
 * Voices
 */

/* Sets the envelope up for the phase the voice is in. */
static void voice_update_adsr_envelope(voice_t *v)
{
   const uint32_t low  = v->regs[VOICE_ADSR_LOW];
   const uint32_t high = v->regs[VOICE_ADSR_HIGH];

   switch (v->adsr_phase)
   {
      case ADSR_PHASE_OFF:
         v->adsr_target = 0;
         envelope_reset(&v->adsr_envelope, 0, false, false);
         break;

      case ADSR_PHASE_ATTACK:
         v->adsr_target = ENVELOPE_MAX_VOLUME;
         envelope_reset(&v->adsr_envelope, ADSR_ATTACK_RATE(low), false, (low & ADSR_ATTACK_EXPONENTIAL) != 0);
         break;

      case ADSR_PHASE_DECAY:
      {
         const uint32_t level = (ADSR_SUSTAIN_LEVEL(low) + 1) * 0x800;
         v->adsr_target       = (int16_t)((level < ENVELOPE_MAX_VOLUME) ? level : ENVELOPE_MAX_VOLUME);
         envelope_reset(&v->adsr_envelope, ADSR_DECAY_RATE(low), true, true);
      }
      break;

      case ADSR_PHASE_SUSTAIN:
         v->adsr_target = 0;
         envelope_reset(&v->adsr_envelope, ADSR_SUSTAIN_RATE(high), (high & ADSR_SUSTAIN_DECREASE) != 0,
               (high & ADSR_SUSTAIN_EXPONENTIAL) != 0);
         break;

      case ADSR_PHASE_RELEASE:
         v->adsr_target = 0;
         envelope_reset(&v->adsr_envelope, ADSR_RELEASE_RATE(high), true, (high & ADSR_RELEASE_EXPONENTIAL) != 0);
         break;

      default:
         break;
   }
}

static void voice_key_on(voice_t *v)
{
   v->current_address         = v->regs[VOICE_START_ADDRESS] & 0xFFFEu;
   v->counter                 = NUM_SAMPLES_FROM_LAST << 12; /* its first four samples are heard at first */
   v->regs[VOICE_ADSR_VOLUME] = 0;
   v->adpcm_last_samples[0]   = 0;
   v->adpcm_last_samples[1]   = 0;

   v->has_samples         = false;
   v->key_on_delay        = KEY_ON_DELAY;
   v->ignore_loop_address = false;
   v->adsr_phase          = ADSR_PHASE_ATTACK;
   voice_update_adsr_envelope(v);
}

/* A voice that has yet to start does not take it: Dragon Ball GT Final Bout
 * would miss notes, going by Mednafen. */
static void voice_key_off(voice_t *v)
{
   if (v->adsr_phase == ADSR_PHASE_OFF || v->adsr_phase == ADSR_PHASE_RELEASE || v->key_on_delay != 0)
      return;

   v->adsr_phase = ADSR_PHASE_RELEASE;
   voice_update_adsr_envelope(v);
}

static void voice_force_off(voice_t *v)
{
   if (v->adsr_phase == ADSR_PHASE_OFF)
      return;

   v->regs[VOICE_ADSR_VOLUME] = 0;
   v->adsr_phase              = ADSR_PHASE_OFF;
}

static INLINE void voice_tick_adsr(voice_t *v)
{
   const int16_t level        = envelope_tick(&v->adsr_envelope, (int16_t)v->regs[VOICE_ADSR_VOLUME]);
   v->regs[VOICE_ADSR_VOLUME] = (uint16_t)level;

   /* Sustain lasts until the voice is keyed off. */
   if (v->adsr_phase == ADSR_PHASE_SUSTAIN)
      return;

   /* A decay goes on until it is below the sustain level (nugget, tests/spu/spu). */
   if (v->adsr_phase == ADSR_PHASE_DECAY)
   {
      if (level >= v->adsr_target)
         return;
   }
   else if (v->adsr_envelope.decreasing ? (level > v->adsr_target) : (level < v->adsr_target))
      return;

   v->adsr_phase = (v->adsr_phase == ADSR_PHASE_ATTACK || v->adsr_phase == ADSR_PHASE_DECAY)
                      ? (uint8_t)(v->adsr_phase + 1) : ADSR_PHASE_OFF;
   voice_update_adsr_envelope(v);
}

static void voice_decode_block(voice_t *v, const uint8_t *block)
{
   /* Filters of 5 to 15 are reserved, and add nothing. */
   static const int32_t filter_table_pos[16] = {0, 60, 115, 98, 122};
   static const int32_t filter_table_neg[16] = {0, 0, -52, -55, -60};

   /* Shifts of 13 to 15 are reserved, and leave the sign: -128 or 0. */
   const bool sign_only     = (block[0] & 0x0Fu) > 12;
   const uint32_t shift     = sign_only ? 8 : (block[0] & 0x0Fu);
   const uint32_t mask      = sign_only ? 0x88u : 0xFFu;
   const int32_t filter_pos = filter_table_pos[block[0] >> 4];
   const int32_t filter_neg = filter_table_neg[block[0] >> 4];
   int32_t last0               = v->adpcm_last_samples[0];
   int32_t last1               = v->adpcm_last_samples[1];
   int16_t *out                = &v->samples[NUM_SAMPLES_FROM_LAST];
   uint32_t i;

   memcpy(v->samples, &v->samples[NUM_SAMPLES_PER_BLOCK], NUM_SAMPLES_FROM_LAST * sizeof(int16_t));

   for (i = 0; i < NUM_SAMPLES_PER_BLOCK / 2; i++)
   {
      const uint32_t data = block[2 + i] & mask;
      int32_t sample;

      /* What the filter adds has a bit more until it is summed (nugget, tests/spu/adpcm-decode). */
      sample = ((int16_t)(uint16_t)(data << 12) >> shift)
               + ((((last0 * filter_pos) >> 5) + ((last1 * filter_neg) >> 5)) >> 1);
      last1  = last0;
      last0  = CLAMP16(sample);
      out[0] = (int16_t)last0;

      sample = ((int16_t)(uint16_t)((data & 0xF0u) << 8) >> shift)
               + ((((last0 * filter_pos) >> 5) + ((last1 * filter_neg) >> 5)) >> 1);
      last1  = last0;
      last0  = CLAMP16(sample);
      out[1] = (int16_t)last0;
      out   += 2;
   }

   v->adpcm_last_samples[0] = (int16_t)last0;
   v->adpcm_last_samples[1] = (int16_t)last1;
   v->block_flags           = block[1];
}

/* Each product is rounded down to one bit more than the result (nugget, tests/spu/adpcm-decode). */
static INLINE int32_t voice_interpolate(const voice_t *v)
{
   const uint32_t i = COUNTER_INTERPOLATION_INDEX(v->counter);
   const int16_t *s = &v->samples[COUNTER_SAMPLE_INDEX(v->counter)];

   return (((s_gauss[0x0FF - i] * s[0]) >> 14) + ((s_gauss[0x1FF - i] * s[1]) >> 14)
           + ((s_gauss[0x100 + i] * s[2]) >> 14) + ((s_gauss[i] * s[3]) >> 14)) >> 1;
}

/* Decodes the block the voice is at, out of RAM. */
static void voice_read_block(voice_t *v)
{
   const uint32_t ram_address = ((uint32_t)v->current_address * 8) & RAM_MASK;

   if (IS_RAM_IRQ_TRIGGERABLE()
         && (IS_RAM_IRQ_ADDRESS(ram_address) || IS_RAM_IRQ_ADDRESS((ram_address + 8) & RAM_MASK)))
      trigger_ram_irq();

   if (ram_address + ADPCM_BLOCK_SIZE <= RAM_SIZE)
      voice_decode_block(v, &s_ram[ram_address]);
   else
   {
      uint8_t block[ADPCM_BLOCK_SIZE];
      const uint32_t before_end = RAM_SIZE - ram_address;
      memcpy(block, &s_ram[ram_address], before_end);
      memcpy(block + before_end, s_ram, ADPCM_BLOCK_SIZE - before_end);
      voice_decode_block(v, block);
   }
}

/* Makes one sample of a voice that is on or, with the interrupt enabled,
 * reads RAM all the same. */
static INLINE void sample_voice(uint32_t voice_index, int32_t *left, int32_t *right)
{
   voice_t *v     = &s_voices[voice_index];
   int32_t volume = 0;
   uint32_t step;

   if (!v->has_samples)
   {
      voice_read_block(v);
      v->has_samples = true;

      if ((v->block_flags & BLOCK_LOOP_START) && !v->ignore_loop_address)
         v->regs[VOICE_REPEAT_ADDRESS] = v->current_address;
   }

   /* The header is read once more for each sample that it still waits. */
   if (v->key_on_delay != 0)
   {
      v->key_on_delay--;
      if (v->block_flags & BLOCK_LOOP_START)
         v->regs[VOICE_REPEAT_ADDRESS] = v->current_address;
      v->last_volume = 0;
      *left          = 0;
      *right         = 0;
      sweep_tick(&v->left_volume, v->regs[VOICE_VOLUME_LEFT]);
      sweep_tick(&v->right_volume, v->regs[VOICE_VOLUME_RIGHT]);
      return;
   }

   if (v->regs[VOICE_ADSR_VOLUME] != 0)
   {
      const int32_t sample = ((s_noise_mode_register >> voice_index) & 1u) ? (int16_t)(uint16_t)s_noise_level
                                                                           : voice_interpolate(v);
      volume               = APPLY_VOLUME(sample, (int16_t)v->regs[VOICE_ADSR_VOLUME]);
   }
   v->last_volume = volume;

   if (IS_VOICE_ON(v))
      voice_tick_adsr(v);

   step = v->regs[VOICE_SAMPLE_RATE];
   if (voice_index > 0 && ((s_pitch_modulation_enable_register >> voice_index) & 1u))
   {
      /* Modulated by the voice before it. */
      const int32_t factor = CLAMP16(s_voices[voice_index - 1].last_volume) + 0x8000;
      step = (uint16_t)(((uint32_t)(int32_t)(int16_t)step * (uint32_t)factor) >> 15);
   }
   if (step > 0x3FFF)
      step = 0x3FFF;

   /* At most 4 samples on, so the index stays within its 5 bits. */
   v->counter += step;

   if (COUNTER_SAMPLE_INDEX(v->counter) >= NUM_SAMPLES_PER_BLOCK)
   {
      v->counter        -= NUM_SAMPLES_PER_BLOCK << 12;
      v->has_samples     = false;
      v->current_address = (uint16_t)(v->current_address + 2);

      if (v->block_flags & BLOCK_LOOP_END)
      {
         s_endx_register   |= 1u << voice_index;
         v->current_address = v->regs[VOICE_REPEAT_ADDRESS] & 0xFFFEu;

         if (!(v->block_flags & BLOCK_LOOP_REPEAT))
            voice_force_off(v);
      }
   }

   *left  = APPLY_VOLUME(volume, v->left_volume.current_level);
   *right = APPLY_VOLUME(volume, v->right_volume.current_level);
   sweep_tick(&v->left_volume, v->regs[VOICE_VOLUME_LEFT]);
   sweep_tick(&v->right_volume, v->regs[VOICE_VOLUME_RIGHT]);
}

/* Dr Hell's noise waveform, as pcsx-r has it. */
static INLINE void update_noise(void)
{
   static const uint8_t noise_wave_add[64] = {
      1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0,
      0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1};
   static const uint8_t noise_freq_add[5] = {0, 84, 140, 180, 210};
   const uint32_t noise_clock             = SPUCNT_NOISE_CLOCK(s_SPUCNT);
   const uint32_t level                   = (0x8000u >> (noise_clock >> 2)) << 16;

   s_noise_count += 0x10000u + noise_freq_add[noise_clock & 3u];
   if ((s_noise_count & 0xFFFFu) >= noise_freq_add[4])
   {
      s_noise_count += 0x10000;
      s_noise_count -= noise_freq_add[noise_clock & 3u];
   }

   if (s_noise_count < level)
      return;

   s_noise_count %= level;
   s_noise_level  = (s_noise_level << 1) | noise_wave_add[(s_noise_level >> 10) & 63u];
}

/*
 * Reverb: the algorithm is Mednafen's.
 */

#define REVERB_ADDRESS_MASK (RAM_MASK / 2)

/* In bytes; address is in halfwords from the current one, and stays inside
 * the work area. */
static INLINE uint32_t reverb_memory_address(uint32_t address)
{
   uint32_t offset = s_reverb_current_address + (address & REVERB_ADDRESS_MASK);
   offset         += s_reverb_base_address & (uint32_t)((int32_t)(offset << 13) >> 31);
   return (offset & REVERB_ADDRESS_MASK) * 2u;
}

static INLINE int32_t reverb_read(uint32_t address, int32_t offset)
{
   int16_t data;
   memcpy(&data, &s_ram[reverb_memory_address((address << 2) + (uint32_t)offset)], sizeof(data));
   return data;
}

static INLINE void reverb_write(uint32_t address, int32_t value)
{
   const int16_t data = (int16_t)value;
   memcpy(&s_ram[reverb_memory_address(address << 2)], &data, sizeof(data));
}

/* 44.1 kHz to 22.05 kHz */
static INLINE int32_t reverb_downsample(const int16_t *src)
{
   int32_t out = 0x4000 * src[19];
   uint32_t i;
   for (i = 0; i < 20; i++)
      out += s_reverb_resample_coefficients[i] * src[i * 2];
   out >>= 15;
   return CLAMP16(out);
}

/* And back: for the samples in between, the others being there already. */
static INLINE int32_t reverb_upsample(const int16_t *src)
{
   int32_t out = 0;
   uint32_t i;
   for (i = 0; i < 20; i++)
      out += s_reverb_resample_coefficients[i] * src[i];
   out >>= 14;
   return CLAMP16(out);
}

#define REVERB_NEG(sample) (((sample) == -32768) ? 0x7FFF : -(sample))

static INLINE int32_t reverb_iiasm(int32_t alpha, int32_t sample)
{
   if (alpha == -32768)
      return (sample == -32768) ? 0 : (sample * -65536);
   return sample * (32768 - alpha);
}

/* One step at 22.05 kHz for the left or right channel; returns the output. */
static INLINE int32_t reverb_step(uint32_t lr, int32_t input)
{
   const reverb_registers_t *regs = &s_reverb;
   const bool enabled             = (s_SPUCNT & SPUCNT_REVERB_MASTER_ENABLE) != 0;
   int32_t acc, fb_a, fb_b, mda, mdb, value;

   if (enabled)
   {
      const int32_t in = (input * regs->r.IN_COEF[lr]) >> 14;
      int32_t input_a, input_b, iir_a, iir_b;

      value   = (((reverb_read(regs->r.IIR_SRC_A[lr], 0) * regs->r.IIR_COEF) >> 14) + in) >> 1;
      input_a = CLAMP16(value);
      value   = (((reverb_read(regs->r.IIR_SRC_B[lr ^ 1], 0) * regs->r.IIR_COEF) >> 14) + in) >> 1;
      input_b = CLAMP16(value);
      value   = (((input_a * regs->r.IIR_ALPHA) >> 14)
                 + (reverb_iiasm(regs->r.IIR_ALPHA, reverb_read(regs->r.IIR_DEST_A[lr], -1)) >> 14)) >> 1;
      iir_a   = CLAMP16(value);
      value   = (((input_b * regs->r.IIR_ALPHA) >> 14)
                 + (reverb_iiasm(regs->r.IIR_ALPHA, reverb_read(regs->r.IIR_DEST_B[lr], -1)) >> 14)) >> 1;
      iir_b   = CLAMP16(value);

      reverb_write(regs->r.IIR_DEST_A[lr], iir_a);
      reverb_write(regs->r.IIR_DEST_B[lr], iir_b);
   }

   acc = ((reverb_read(regs->r.ACC_SRC_A[lr], 0) * regs->r.ACC_COEF_A) >> 14)
         + ((reverb_read(regs->r.ACC_SRC_B[lr], 0) * regs->r.ACC_COEF_B) >> 14)
         + ((reverb_read(regs->r.ACC_SRC_C[lr], 0) * regs->r.ACC_COEF_C) >> 14)
         + ((reverb_read(regs->r.ACC_SRC_D[lr], 0) * regs->r.ACC_COEF_D) >> 14);

   fb_a  = reverb_read((uint32_t)regs->r.MIX_DEST_A[lr] - regs->r.FB_SRC_A, 0);
   fb_b  = reverb_read((uint32_t)regs->r.MIX_DEST_B[lr] - regs->r.FB_SRC_B, 0);
   value = (acc + ((fb_a * REVERB_NEG(regs->r.FB_ALPHA)) >> 14)) >> 1;
   mda   = CLAMP16(value);
   value = fb_a + ((((mda * regs->r.FB_ALPHA) >> 14) + ((fb_b * REVERB_NEG(regs->r.FB_X)) >> 14)) >> 1);
   mdb   = CLAMP16(value);

   if (enabled)
   {
      reverb_write(regs->r.MIX_DEST_A[lr], mda);
      reverb_write(regs->r.MIX_DEST_B[lr], mdb);
   }

   value = fb_b + ((mdb * regs->r.FB_X) >> 15);
   return CLAMP16(value);
}

static void process_reverb(int32_t left_in, int32_t right_in, int32_t *left_out, int32_t *right_out)
{
   const uint32_t position  = (uint32_t)s_reverb_resample_buffer_position;
   const uint32_t half      = position >> 1;
   const uint32_t up_offset = (half - 19) & 0x1F;
   int32_t out[2];

   s_reverb_downsample_buffer[0][position | 0x00] = (int16_t)left_in;
   s_reverb_downsample_buffer[0][position | 0x40] = (int16_t)left_in;
   s_reverb_downsample_buffer[1][position | 0x00] = (int16_t)right_in;
   s_reverb_downsample_buffer[1][position | 0x40] = (int16_t)right_in;

   if (position & 1u)
   {
      uint32_t lr;
      for (lr = 0; lr < 2; lr++)
      {
         const int32_t input    = reverb_downsample(&s_reverb_downsample_buffer[lr][(position - 38) & 0x3F]);
         const int16_t result   = (int16_t)reverb_step(lr, input);

         s_reverb_upsample_buffer[lr][half | 0x20] = result;
         s_reverb_upsample_buffer[lr][half]        = result;
      }

      s_reverb_current_address = (s_reverb_current_address + 1) & 0x3FFFFu;
      if (s_reverb_current_address == 0)
         s_reverb_current_address = s_reverb_base_address;

      out[0] = reverb_upsample(&s_reverb_upsample_buffer[0][up_offset]);
      out[1] = reverb_upsample(&s_reverb_upsample_buffer[1][up_offset]);
   }
   else
   {
      out[0] = s_reverb_upsample_buffer[0][up_offset + 9];
      out[1] = s_reverb_upsample_buffer[1][up_offset + 9];
   }

   s_reverb_resample_buffer_position = (int32_t)((position + 1) & 0x3F);

   *left_out  = APPLY_VOLUME(out[0], s_reverb_vLOUT);
   *right_out = APPLY_VOLUME(out[1], s_reverb_vROUT);
}

/*
 * RAM transfers
 */

static void update_dma_request(void)
{
   const uint32_t mode = SPUCNT_RAM_TRANSFER_MODE(s_SPUCNT);
   uint32_t flags      = 0;

   if (mode == TRANSFER_DMA_READ && FIFO_IS_FULL(s_transfer_fifo))
      flags = SPUSTAT_DMA_READ_REQUEST | SPUSTAT_DMA_REQUEST;
   else if (mode == TRANSFER_DMA_WRITE && FIFO_IS_EMPTY(s_transfer_fifo))
      flags = SPUSTAT_DMA_WRITE_REQUEST | SPUSTAT_DMA_REQUEST;

   s_SPUSTAT = (uint16_t)((s_SPUSTAT & ~(SPUSTAT_DMA_READ_REQUEST | SPUSTAT_DMA_WRITE_REQUEST | SPUSTAT_DMA_REQUEST))
         | flags);

   /* This can call straight back. */
   dma_set_request(DMA_CHANNEL_SPU, flags != 0);
}

/* Time a DMA spends on the bus comes out of the slice that asked for it, or
 * an oversized block would keep the loop going for ever. */
static TickCount update_dma_request_in_transfer(void)
{
   const TickCount pending_before = g_state.pending_ticks;
   update_dma_request();
   return g_state.pending_ticks - pending_before;
}

static void advance_transfer_address(void)
{
   s_transfer_address = (s_transfer_address + sizeof(uint16_t)) & RAM_MASK;
   if (IS_RAM_IRQ_TRIGGERABLE() && IS_RAM_IRQ_ADDRESS(s_transfer_address))
      trigger_ram_irq();
}

static void write_fifo_to_ram(void)
{
   const uint16_t value = FIFO_POP(s_transfer_fifo);
   memcpy(&s_ram[s_transfer_address], &value, sizeof(value));
   advance_transfer_address();
}

static void read_fifo_from_ram(void)
{
   uint16_t value;
   memcpy(&value, &s_ram[s_transfer_address], sizeof(value));
   FIFO_PUSH(s_transfer_fifo, value);
   advance_transfer_address();
}

static void execute_transfer(void *param, TickCount ticks, TickCount ticks_late)
{
   uint32_t remaining;

   (void)param;
   (void)ticks_late;

   /* The DMA can empty the queue again, or fill it, in the same slice. */
   if (SPUCNT_RAM_TRANSFER_MODE(s_SPUCNT) == TRANSFER_DMA_READ)
   {
      while (ticks > 0 && !FIFO_IS_FULL(s_transfer_fifo))
      {
         read_fifo_from_ram();
         ticks -= TRANSFER_TICKS_PER_HALFWORD;
         ticks -= update_dma_request_in_transfer();
      }
      remaining = FIFO_SPACE(s_transfer_fifo);
   }
   else
   {
      while (ticks > 0 && !FIFO_IS_EMPTY(s_transfer_fifo))
      {
         write_fifo_to_ram();
         ticks -= TRANSFER_TICKS_PER_HALFWORD;
         ticks -= update_dma_request_in_transfer();
      }
      remaining = FIFO_SIZE(s_transfer_fifo);
   }

   if (remaining == 0)
   {
      SET_SPUSTAT(SPUSTAT_TRANSFER_BUSY, false);
      timing_event_deactivate(&s_transfer_event);
      return;
   }

   SET_SPUSTAT(SPUSTAT_TRANSFER_BUSY, true);
   timing_event_schedule(&s_transfer_event,
         (TickCount)(remaining * TRANSFER_TICKS_PER_HALFWORD) + ((ticks < 0) ? -ticks : 0));
}

static void update_transfer_event(void)
{
   const uint32_t mode = SPUCNT_RAM_TRANSFER_MODE(s_SPUCNT);
   uint32_t remaining  = 0;

   if (mode == TRANSFER_DMA_READ)
      remaining = FIFO_SPACE(s_transfer_fifo);
   else if (mode != TRANSFER_STOPPED)
      remaining = FIFO_SIZE(s_transfer_fifo);

   if (remaining == 0)
      timing_event_deactivate(&s_transfer_event);
   else if (!s_transfer_event.active)
      timing_event_schedule(&s_transfer_event, (TickCount)(remaining * TRANSFER_TICKS_PER_HALFWORD));

   SET_SPUSTAT(SPUSTAT_TRANSFER_BUSY, s_transfer_event.active);
}

void spu_dma_read(uint32_t *words, uint32_t word_count)
{
   uint16_t *halfwords           = (uint16_t*)words;
   const uint32_t halfword_count = word_count * 2;
   const uint32_t size           = FIFO_SIZE(s_transfer_fifo);
   const uint32_t count          = (halfword_count < size) ? halfword_count : size;

   if (count > 0)
      FIFO_POP_RANGE(s_transfer_fifo, halfwords, count);

   /* As measured on the console, a block longer than the queue gets the last
    * halfword over and over. */
   if (count < halfword_count)
   {
      const uint16_t fill_value = (count > 0) ? halfwords[count - 1] : 0;
      uint32_t i;
      for (i = count; i < halfword_count; i++)
         halfwords[i] = fill_value;
   }

   update_dma_request();
   update_transfer_event();
}

void spu_dma_write(const uint32_t *words, uint32_t word_count)
{
   const uint32_t space = FIFO_SPACE(s_transfer_fifo);
   const uint32_t count = (word_count * 2 < space) ? word_count * 2 : space;

   FIFO_PUSH_RANGE(s_transfer_fifo, words, count);
   update_dma_request();
   update_transfer_event();
}

/*
 * Running
 */

static INLINE void write_capture_buffer(uint32_t index, int32_t value)
{
   const uint32_t ram_address = (index * CAPTURE_BUFFER_SIZE) | s_capture_buffer_position;
   const int16_t data         = (int16_t)value;

   memcpy(&s_ram[ram_address], &data, sizeof(data));
   if (IS_RAM_IRQ_TRIGGERABLE() && IS_RAM_IRQ_ADDRESS(ram_address))
      trigger_ram_irq();
}

static void key_voices(void)
{
   const uint32_t key_off = s_key_off_register;
   const uint32_t key_on  = s_key_on_register;
   uint32_t i;

   s_key_off_register = 0;
   s_key_on_register  = 0;

   for (i = 0; i < NUM_VOICES; i++)
   {
      if ((key_off >> i) & 1u)
         voice_key_off(&s_voices[i]);
      if ((key_on >> i) & 1u)
      {
         s_endx_register &= ~(1u << i);
         voice_key_on(&s_voices[i]);
      }
   }
}

/* Makes one stereo frame. */
static INLINE void make_frame(int16_t *output)
{
   int32_t left_sum = 0, right_sum = 0;
   int32_t reverb_in_left = 0, reverb_in_right = 0;
   int32_t reverb_out_left, reverb_out_right;
   int16_t cd_audio[2];
   uint32_t i;

   for (i = 0; i < NUM_VOICES; i++)
   {
      int32_t left, right;

      if (!IS_VOICE_ON(&s_voices[i]) && !(s_SPUCNT & SPUCNT_IRQ9_ENABLE))
      {
         s_voices[i].last_volume = 0;
         continue;
      }

      sample_voice(i, &left, &right);
      left_sum  += left;
      right_sum += right;
      if ((s_reverb_on_register >> i) & 1u)
      {
         reverb_in_left  += left;
         reverb_in_right += right;
      }
   }

   if (!(s_SPUCNT & SPUCNT_MUTE_N))
   {
      left_sum  = 0;
      right_sum = 0;
   }

   update_noise();

   cdrom_get_audio_frame(cd_audio);
   if (s_SPUCNT & SPUCNT_CD_AUDIO_ENABLE)
   {
      const int32_t left  = APPLY_VOLUME(cd_audio[0], s_cd_audio_volume_left);
      const int32_t right = APPLY_VOLUME(cd_audio[1], s_cd_audio_volume_right);

      left_sum  += left;
      right_sum += right;
      if (s_SPUCNT & SPUCNT_CD_AUDIO_REVERB)
      {
         reverb_in_left  += left;
         reverb_in_right += right;
      }
   }

   process_reverb(CLAMP16(reverb_in_left), CLAMP16(reverb_in_right), &reverb_out_left, &reverb_out_right);
   left_sum  += reverb_out_left;
   right_sum += reverb_out_right;

   output[0] = (int16_t)APPLY_VOLUME(CLAMP16(left_sum), s_main_volume_left.current_level);
   output[1] = (int16_t)APPLY_VOLUME(CLAMP16(right_sum), s_main_volume_right.current_level);
   sweep_tick(&s_main_volume_left, s_main_volume_left_reg);
   sweep_tick(&s_main_volume_right, s_main_volume_right_reg);

   write_capture_buffer(0, cd_audio[0]);
   write_capture_buffer(1, cd_audio[1]);
   write_capture_buffer(2, CLAMP16(s_voices[1].last_volume));
   write_capture_buffer(3, CLAMP16(s_voices[3].last_volume));
   s_capture_buffer_position = (uint16_t)((s_capture_buffer_position + sizeof(int16_t)) % CAPTURE_BUFFER_SIZE);
   SET_SPUSTAT(SPUSTAT_SECOND_HALF, s_capture_buffer_position >= CAPTURE_BUFFER_SIZE / 2);
}

static void execute(void *param, TickCount ticks, TickCount ticks_late)
{
   uint32_t remaining_frames;

   (void)param;
   (void)ticks_late;

   if (s_overclock_active)
   {
      const uint64_t num = (uint64_t)ticks * s_overclock_denominator + (uint32_t)s_ticks_carry;
      remaining_frames   = (uint32_t)(num / (uint32_t)s_cpu_tick_divider);
      s_ticks_carry      = (TickCount)(num % (uint32_t)s_cpu_tick_divider);
   }
   else
   {
      remaining_frames = (uint32_t)((ticks + s_ticks_carry) / SYSCLK_TICKS_PER_SPU_TICK);
      s_ticks_carry    = (ticks + s_ticks_carry) % SYSCLK_TICKS_PER_SPU_TICK;
   }

   while (remaining_frames > 0)
   {
      /* With nowhere to put the sound the SPU still has to run. */
      int16_t discard_frames[64 * AUDIO_STREAM_CHANNELS];
      int16_t *output;
      uint32_t space     = audio_stream_begin_write(&output);
      const bool discard = (space == 0);
      uint32_t count, i;

      if (discard)
      {
         output = discard_frames;
         space  = 64;
      }

      count = (remaining_frames < space) ? remaining_frames : space;
      for (i = 0; i < count; i++)
      {
         make_frame(output);
         output += AUDIO_STREAM_CHANNELS;

         /* Voices are keyed on and off after the first frame. */
         if (i == 0 && (s_key_off_register | s_key_on_register) != 0)
            key_voices();
      }

      if (!discard)
         audio_stream_end_write(count);
      remaining_frames -= count;
   }
}

/* The SPU runs a whole buffer at a time, or a frame at a time while a game
 * waits for the interrupt. */
static void update_event_interval(void)
{
   const uint32_t interval = ((s_SPUCNT & (SPUCNT_ENABLE | SPUCNT_IRQ9_ENABLE)) == (SPUCNT_ENABLE | SPUCNT_IRQ9_ENABLE))
                                ? 1 : AUDIO_STREAM_BUFFER_SIZE;
   const TickCount interval_ticks = (TickCount)interval * s_cpu_ticks_per_spu_tick;

   if (s_tick_event.active && s_tick_event.interval == interval_ticks)
      return;

   /* What is pending would be lost when the event is scheduled again. */
   timing_event_invoke_early(&s_tick_event, true);

   s_tick_event.interval = interval_ticks;
   timing_event_schedule(&s_tick_event, s_overclock_active ? interval_ticks : (interval_ticks - s_ticks_carry));
}

static void update_cpu_clock(void)
{
   s_overclock_active      = g_settings.cpu_overclock_active;
   s_overclock_denominator = g_settings.cpu_overclock_denominator;
   /* (ticks * denominator) / numerator / 0x300 is done in one division. */
   s_cpu_ticks_per_spu_tick = system_scale_ticks_to_overclock(SYSCLK_TICKS_PER_SPU_TICK);
   s_cpu_tick_divider       = (TickCount)(g_settings.cpu_overclock_numerator * SYSCLK_TICKS_PER_SPU_TICK);
}

void spu_generate_pending_samples(void)
{
   TickCount ticks;
   bool force;

   if (s_transfer_event.active)
      timing_event_invoke_early(&s_transfer_event, false);

   ticks = timing_event_ticks_since_last_execution(&s_tick_event);
   if (s_overclock_active)
      force = ((uint64_t)ticks * s_overclock_denominator + (uint32_t)s_ticks_carry) >= (uint32_t)s_cpu_tick_divider;
   else
      force = (ticks + s_ticks_carry) >= SYSCLK_TICKS_PER_SPU_TICK;

   timing_event_invoke_early(&s_tick_event, force);
}

void spu_initialize(void)
{
   update_cpu_clock();
   timing_event_init(&s_tick_event, "SPU Sample", s_cpu_ticks_per_spu_tick, s_cpu_ticks_per_spu_tick, execute, NULL,
         false);
   timing_event_init(&s_transfer_event, "SPU Transfer", TRANSFER_TICKS_PER_HALFWORD, TRANSFER_TICKS_PER_HALFWORD,
         execute_transfer, NULL, false);
   spu_reset();
}

void spu_cpu_clock_changed(void)
{
   update_cpu_clock();
   s_ticks_carry = 0;
   update_event_interval();
}

void spu_shutdown(void)
{
   timing_event_shutdown(&s_tick_event);
   timing_event_shutdown(&s_transfer_event);
}

void spu_reset(void)
{
   uint32_t i;

   s_ticks_carry                      = 0;
   s_SPUCNT                           = 0;
   s_SPUSTAT                          = 0;
   s_transfer_address                 = 0;
   s_transfer_address_reg             = 0;
   s_irq_address                      = 0;
   s_capture_buffer_position          = 0;
   s_main_volume_left_reg             = 0;
   s_main_volume_right_reg            = 0;
   s_cd_audio_volume_left             = 0;
   s_cd_audio_volume_right            = 0;
   s_external_volume_left             = 0;
   s_external_volume_right            = 0;
   s_key_on_register                  = 0;
   s_key_off_register                 = 0;
   s_key_on_written                   = 0;
   s_key_off_written                  = 0;
   s_endx_register                    = 0;
   s_pitch_modulation_enable_register = 0;
   s_noise_mode_register              = 0;
   s_noise_count                      = 0;
   s_noise_level                      = 1;
   s_reverb_on_register               = 0;
   s_reverb_vLOUT                     = 0;
   s_reverb_vROUT                     = 0;
   s_reverb_mBASE                     = 0;
   s_reverb_base_address              = 0;
   s_reverb_current_address           = 0;
   s_reverb_resample_buffer_position  = 0;
   /* Saved as they are in memory, so what is between the members counts. */
   memset(&s_main_volume_left, 0, sizeof(s_main_volume_left));
   memset(&s_main_volume_right, 0, sizeof(s_main_volume_right));
   memset(&s_reverb, 0, sizeof(s_reverb));
   memset(s_reverb_downsample_buffer, 0, sizeof(s_reverb_downsample_buffer));
   memset(s_reverb_upsample_buffer, 0, sizeof(s_reverb_upsample_buffer));

   for (i = 0; i < NUM_VOICES; i++)
   {
      voice_t *v = &s_voices[i];

      v->current_address = 0;
      memset(v->regs, 0, sizeof(v->regs));
      v->counter        = 0;
      v->block_flags    = 0;
      v->key_on_delay = 0;
      memset(v->samples, 0, sizeof(v->samples));
      v->adpcm_last_samples[0] = 0;
      v->adpcm_last_samples[1] = 0;
      envelope_reset(&v->adsr_envelope, 0, false, false);
      v->adsr_phase          = ADSR_PHASE_OFF;
      v->adsr_target         = 0;
      v->has_samples         = false;
      v->ignore_loop_address = false;
   }

   FIFO_CLEAR(s_transfer_fifo);
   timing_event_deactivate(&s_transfer_event);
   memset(s_ram, 0, sizeof(s_ram));
   update_event_interval();
}

bool spu_do_state(state_wrapper_t *sw)
{
   bool first_block = false;
   uint32_t i;

   STATE_DO(sw, s_ticks_carry);
   STATE_DO(sw, s_SPUCNT);
   STATE_DO(sw, s_SPUSTAT);
   STATE_DO(sw, s_transfer_control);
   STATE_DO(sw, s_transfer_address);
   STATE_DO(sw, s_transfer_address_reg);
   STATE_DO(sw, s_irq_address);
   STATE_DO(sw, s_capture_buffer_position);
   STATE_DO(sw, s_main_volume_left_reg);
   STATE_DO(sw, s_main_volume_right_reg);
   STATE_DO(sw, s_main_volume_left);
   STATE_DO(sw, s_main_volume_right);
   STATE_DO(sw, s_cd_audio_volume_left);
   STATE_DO(sw, s_cd_audio_volume_right);
   STATE_DO(sw, s_external_volume_left);
   STATE_DO(sw, s_external_volume_right);
   STATE_DO(sw, s_key_on_register);
   STATE_DO(sw, s_key_off_register);
   STATE_DO_EX(sw, s_key_on_written, 60, 0);
   STATE_DO_EX(sw, s_key_off_written, 60, 0);
   STATE_DO(sw, s_endx_register);
   STATE_DO(sw, s_pitch_modulation_enable_register);
   STATE_DO(sw, s_noise_mode_register);
   STATE_DO(sw, s_noise_count);
   STATE_DO(sw, s_noise_level);
   STATE_DO(sw, s_reverb_on_register);
   STATE_DO(sw, s_reverb_base_address);
   STATE_DO(sw, s_reverb_current_address);
   STATE_DO(sw, s_reverb_vLOUT);
   STATE_DO(sw, s_reverb_vROUT);
   STATE_DO(sw, s_reverb_mBASE);
   STATE_DO(sw, s_reverb.rev);
   /* The format has both channels of each of these twice. */
   for (i = 0; i < 2; i++)
      STATE_DO(sw, s_reverb_downsample_buffer);
   for (i = 0; i < 2; i++)
      STATE_DO(sw, s_reverb_upsample_buffer);
   STATE_DO(sw, s_reverb_resample_buffer_position);

   for (i = 0; i < NUM_VOICES; i++)
   {
      voice_t *v = &s_voices[i];

      STATE_DO(sw, v->current_address);
      STATE_DO(sw, v->regs);
      STATE_DO(sw, v->counter);
      STATE_DO(sw, v->block_flags);
      STATE_DO_BOOL_EX(sw, first_block, 47, false); /* no longer needed */
      STATE_DO_EX(sw, v->key_on_delay, 60, 0);
      STATE_DO_ARRAY(sw, &v->samples[NUM_SAMPLES_FROM_LAST], NUM_SAMPLES_PER_BLOCK);
      STATE_DO_ARRAY(sw, &v->samples[0], NUM_SAMPLES_FROM_LAST);
      STATE_DO(sw, v->adpcm_last_samples);
      STATE_DO(sw, v->last_volume);
      STATE_DO(sw, v->left_volume);
      STATE_DO(sw, v->right_volume);
      STATE_DO(sw, v->adsr_envelope);
      STATE_DO(sw, v->adsr_phase);
      STATE_DO(sw, v->adsr_target);
      state_do_bool(sw, &v->has_samples);
      state_do_bool(sw, &v->ignore_loop_address);
   }

   FIFO_DO_STATE(sw, s_transfer_fifo);
   STATE_DO(sw, s_ram);

   if (sw->reading)
   {
      /* A carry from under another overclock is kept modulo this divider. */
      if (s_ticks_carry < 0)
         return false;
      s_ticks_carry %= (s_cpu_tick_divider > SYSCLK_TICKS_PER_SPU_TICK) ? s_cpu_tick_divider
                                                                        : SYSCLK_TICKS_PER_SPU_TICK;

      if (s_transfer_address >= RAM_SIZE || (s_transfer_address & 1u) != 0
            || (uint32_t)s_reverb_resample_buffer_position > 0x3F || !sweep_is_valid(&s_main_volume_left)
            || !sweep_is_valid(&s_main_volume_right))
         return false;

      for (i = 0; i < NUM_VOICES; i++)
      {
         const voice_t *v = &s_voices[i];
         if (COUNTER_SAMPLE_INDEX(v->counter) >= NUM_SAMPLES_PER_BLOCK || v->key_on_delay > KEY_ON_DELAY
               || !sweep_is_valid(&v->left_volume)
               || !sweep_is_valid(&v->right_volume) || !envelope_is_valid(&v->adsr_envelope))
            return false;
      }

      update_event_interval();
      update_transfer_event();
   }

   return !sw->error;
}

/*
 * Registers
 */

static uint16_t read_voice_register(uint32_t offset)
{
   const uint32_t reg_index   = (offset % 0x10) / 2;
   const uint32_t voice_index = offset / 0x10;
   const voice_t *v           = &s_voices[voice_index];

   /* The volume changes as the voice plays, or once it is keyed on. */
   if (reg_index >= VOICE_ADSR_VOLUME && (IS_VOICE_ON(v) || ((s_key_on_register >> voice_index) & 1u)))
      spu_generate_pending_samples();

   return v->regs[reg_index];
}

static void write_voice_register(uint32_t offset, uint16_t value)
{
   const uint32_t reg_index   = (offset % 0x10) / 2;
   const uint32_t voice_index = offset / 0x10;
   voice_t *v                 = &s_voices[voice_index];

   if (IS_VOICE_ON(v) || ((s_key_on_register >> voice_index) & 1u))
      spu_generate_pending_samples();

   v->regs[reg_index] = value;

   switch (reg_index)
   {
      case VOICE_VOLUME_LEFT:
         sweep_reset(&v->left_volume, value);
         break;
      case VOICE_VOLUME_RIGHT:
         sweep_reset(&v->right_volume, value);
         break;
      case VOICE_ADSR_LOW:
      case VOICE_ADSR_HIGH:
         if (IS_VOICE_ON(v))
            voice_update_adsr_envelope(v);
         break;
      case VOICE_REPEAT_ADDRESS:
         /* Until the voice has started, the loop start flag of a block
          * still replaces it (nugget, tests/spu/konlatch). */
         if (IS_VOICE_ON(v) && v->key_on_delay == 0)
            v->ignore_loop_address = true;
         break;
      default:
         break;
   }
}

/* The interrupt address was moved to where a voice has just been. */
static void check_for_late_ram_irqs(void)
{
   uint32_t i;
   for (i = 0; i < NUM_VOICES; i++)
   {
      /* A voice that has yet to read its block will notice by itself. */
      const uint32_t address = (uint32_t)s_voices[i].current_address * 8;
      if (s_voices[i].has_samples && (IS_RAM_IRQ_ADDRESS(address) || IS_RAM_IRQ_ADDRESS((address + 8) & RAM_MASK)))
      {
         trigger_ram_irq();
         return;
      }
   }
}

static void write_control_register(uint16_t value)
{
   const uint32_t old_mode = SPUCNT_RAM_TRANSFER_MODE(s_SPUCNT);
   uint32_t i;

   spu_generate_pending_samples();

   if (old_mode != TRANSFER_STOPPED && SPUCNT_RAM_TRANSFER_MODE(value) == TRANSFER_STOPPED)
   {
      /* What a DMA has queued still goes to RAM, or it would end up where
       * the next transfer starts. The console probably does it gradually. */
      if (old_mode == TRANSFER_DMA_WRITE)
      {
         while (!FIFO_IS_EMPTY(s_transfer_fifo))
            write_fifo_to_ram();
      }
      else
         FIFO_CLEAR(s_transfer_fifo);
   }

   /* Voices stop at once, not on the next frame. */
   if (!(value & SPUCNT_ENABLE) && (s_SPUCNT & SPUCNT_ENABLE))
   {
      for (i = 0; i < NUM_VOICES; i++)
         voice_force_off(&s_voices[i]);
   }

   s_SPUCNT  = value;
   s_SPUSTAT = (uint16_t)((s_SPUSTAT & ~SPUSTAT_MODE) | (value & SPUSTAT_MODE));

   /* Only a transfer that is at the address counts here. A voice that is
    * there, such as one parked on a silent loop, raises the interrupt when
    * it reads its block; doing it here as well would count twice for games
    * that turn the interrupt off and on to follow a streaming buffer. */
   if (!(value & SPUCNT_IRQ9_ENABLE))
      s_SPUSTAT &= (uint16_t)~SPUSTAT_IRQ9_FLAG;
   else if (IS_RAM_IRQ_TRIGGERABLE() && IS_RAM_IRQ_ADDRESS(s_transfer_address))
      trigger_ram_irq();

   update_event_interval();
   update_dma_request();
   update_transfer_event();
}

#define LOW_HALF(reg)              ((uint16_t)(reg))
#define HIGH_HALF(reg)             ((uint16_t)((reg) >> 16))
#define SET_LOW_HALF(reg, value)   ((reg) = ((reg) & 0xFFFF0000u) | (value))
#define SET_HIGH_HALF(reg, value)  ((reg) = ((reg) & 0x0000FFFFu) | ((uint32_t)(value) << 16))

/* offset is that of the register from 1F801C00h, as in 0x180 for 1F801D80h. */
uint16_t spu_read_register(uint32_t offset)
{
   switch (offset)
   {
      case 0x180: return s_main_volume_left_reg;
      case 0x182: return s_main_volume_right_reg;
      case 0x184: return (uint16_t)s_reverb_vLOUT;
      case 0x186: return (uint16_t)s_reverb_vROUT;
      case 0x188: return LOW_HALF(s_key_on_written);
      case 0x18A: return HIGH_HALF(s_key_on_written);
      case 0x18C: return LOW_HALF(s_key_off_written);
      case 0x18E: return HIGH_HALF(s_key_off_written);
      case 0x190: return LOW_HALF(s_pitch_modulation_enable_register);
      case 0x192: return HIGH_HALF(s_pitch_modulation_enable_register);
      case 0x194: return LOW_HALF(s_noise_mode_register);
      case 0x196: return HIGH_HALF(s_noise_mode_register);
      case 0x198: return LOW_HALF(s_reverb_on_register);
      case 0x19A: return HIGH_HALF(s_reverb_on_register);
      case 0x19C:
         spu_generate_pending_samples();
         return LOW_HALF(s_endx_register);
      case 0x19E:
         spu_generate_pending_samples();
         return HIGH_HALF(s_endx_register);
      case 0x1A2: return s_reverb_mBASE;
      case 0x1A4: return s_irq_address;
      case 0x1A6: return s_transfer_address_reg;
      case 0x1AA: return s_SPUCNT;
      case 0x1AC: return s_transfer_control;
      case 0x1AE:
         spu_generate_pending_samples();
         return s_SPUSTAT;
      case 0x1B0: return (uint16_t)s_cd_audio_volume_left;
      case 0x1B2: return (uint16_t)s_cd_audio_volume_right;
      case 0x1B4: return (uint16_t)s_external_volume_left;
      case 0x1B6: return (uint16_t)s_external_volume_right;
      case 0x1B8:
         spu_generate_pending_samples();
         return (uint16_t)s_main_volume_left.current_level;
      case 0x1BA:
         spu_generate_pending_samples();
         return (uint16_t)s_main_volume_right.current_level;
      default:
         break;
   }

   if (offset < 0x180)
      return read_voice_register(offset);

   if (offset >= 0x1C0 && offset < 0x200)
      return s_reverb.rev[(offset - 0x1C0) / 2];

   if (offset >= 0x200 && offset < 0x260)
   {
      const voice_t *v = &s_voices[(offset - 0x200) / 4];
      spu_generate_pending_samples();
      return (uint16_t)((offset & 0x02) ? v->right_volume.current_level : v->left_volume.current_level);
   }

   return 0xFFFF;
}

void spu_write_register(uint32_t offset, uint16_t value)
{
   if (offset < 0x180)
   {
      write_voice_register(offset, value);
      return;
   }

   if (offset >= 0x1C0)
   {
      if (offset < 0x200)
      {
         spu_generate_pending_samples();
         s_reverb.rev[(offset - 0x1C0) / 2] = value;
      }
      return;
   }

   /* These do not change what is still to be generated, or see to it
    * themselves. */
   switch (offset)
   {
      case 0x1A6:
         timing_event_invoke_early(&s_transfer_event, false);
         s_transfer_address_reg = value;
         s_transfer_address     = (uint32_t)value * 8;
         if (IS_RAM_IRQ_TRIGGERABLE() && IS_RAM_IRQ_ADDRESS(s_transfer_address))
            trigger_ram_irq();
         return;

      case 0x1A8:
         if (!FIFO_IS_FULL(s_transfer_fifo))
         {
            FIFO_PUSH(s_transfer_fifo, value);
            update_transfer_event();
         }
         return;

      case 0x1AA:
         write_control_register(value);
         return;

      case 0x1AC:
         s_transfer_control = value;
         return;

      case 0x1B4: /* nothing is ever connected to the external input */
         s_external_volume_left = (int16_t)value;
         return;
      case 0x1B6:
         s_external_volume_right = (int16_t)value;
         return;

      case 0x19C: /* read only, or not there */
      case 0x19E:
      case 0x1A0:
      case 0x1AE:
      case 0x1B8:
      case 0x1BA:
      case 0x1BC:
      case 0x1BE:
         return;

      default:
         break;
   }

   spu_generate_pending_samples();

   switch (offset)
   {
      case 0x180:
         s_main_volume_left_reg = value;
         sweep_reset(&s_main_volume_left, value);
         break;
      case 0x182:
         s_main_volume_right_reg = value;
         sweep_reset(&s_main_volume_right, value);
         break;
      case 0x184: s_reverb_vLOUT = (int16_t)value; break;
      case 0x186: s_reverb_vROUT = (int16_t)value; break;
      case 0x188:
         SET_LOW_HALF(s_key_on_register, value);
         SET_LOW_HALF(s_key_on_written, value);
         break;
      case 0x18A:
         SET_HIGH_HALF(s_key_on_register, value);
         SET_HIGH_HALF(s_key_on_written, value);
         break;
      case 0x18C:
         SET_LOW_HALF(s_key_off_register, value);
         SET_LOW_HALF(s_key_off_written, value);
         break;
      case 0x18E:
         SET_HIGH_HALF(s_key_off_register, value);
         SET_HIGH_HALF(s_key_off_written, value);
         break;
      case 0x190: SET_LOW_HALF(s_pitch_modulation_enable_register, value); break;
      case 0x192: SET_HIGH_HALF(s_pitch_modulation_enable_register, value); break;
      case 0x194: SET_LOW_HALF(s_noise_mode_register, value); break;
      case 0x196: SET_HIGH_HALF(s_noise_mode_register, value); break;
      case 0x198: SET_LOW_HALF(s_reverb_on_register, value); break;
      case 0x19A: SET_HIGH_HALF(s_reverb_on_register, value); break;
      case 0x1A2:
         s_reverb_mBASE           = value;
         s_reverb_base_address    = ((uint32_t)value << 2) & 0x3FFFFu;
         s_reverb_current_address = s_reverb_base_address;
         break;
      case 0x1A4:
         s_irq_address = value;
         if (IS_RAM_IRQ_TRIGGERABLE())
         {
            if (IS_RAM_IRQ_ADDRESS(s_transfer_address))
               trigger_ram_irq();
            else
               check_for_late_ram_irqs();
         }
         break;
      case 0x1B0: s_cd_audio_volume_left = (int16_t)value; break;
      case 0x1B2: s_cd_audio_volume_right = (int16_t)value; break;
      default:
         break;
   }
}

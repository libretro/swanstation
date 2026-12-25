#include "libretro_game_settings.h"

#include <string.h>

#include <compat/strl.h>

#include "core/settings.h"

#define TRAIT_FORCE_INTERPRETER                    (1u << 0)
#define TRAIT_FORCE_SOFTWARE_RENDERER              (1u << 1)
#define TRAIT_FORCE_SOFTWARE_RENDERER_FOR_READBACKS (1u << 2)
#define TRAIT_FORCE_INTERLACING                    (1u << 3)
#define TRAIT_DISABLE_TRUE_COLOR                   (1u << 4)
#define TRAIT_DISABLE_UPSCALING                    (1u << 5)
#define TRAIT_DISABLE_SCALED_DITHERING             (1u << 6)
#define TRAIT_DISABLE_WIDESCREEN                   (1u << 7)
#define TRAIT_DISABLE_FORCE_NTSC_TIMINGS           (1u << 8)
#define TRAIT_DISABLE_PGXP                         (1u << 9)
#define TRAIT_DISABLE_PGXP_CULLING                 (1u << 10)
#define TRAIT_DISABLE_PGXP_TEXTURE_CORRECTION      (1u << 11)
#define TRAIT_DISABLE_PGXP_COLOR_CORRECTION        (1u << 12)
#define TRAIT_FORCE_PGXP_VERTEX_CACHE              (1u << 13)
#define TRAIT_FORCE_PGXP_CPU_MODE                  (1u << 14)
#define TRAIT_DISABLE_PGXP_DEPTH_BUFFER            (1u << 15)
#define TRAIT_FORCE_RECOMPILER_MEMORY_EXCEPTIONS   (1u << 16)
#define TRAIT_FORCE_RECOMPILER_ICACHE              (1u << 17)
#define TRAIT_FORCE_RECOMPILER_LUT_FASTMEM         (1u << 18)
#define TRAIT_FORCE_OLD_AUDIO_HOOK                 (1u << 19)

/* 0 leaves a number as it is. */
struct game_settings
{
   uint32_t  traits;
   TickCount dma_max_slice_ticks;
   TickCount dma_halt_ticks;
   TickCount gpu_max_run_ahead;
};

typedef struct game_entry
{
   char    code[11];
   uint8_t settings; /* one of these */
} game_entry_t;

enum
{
   /* Drawn in software with the GPU's lines: these cannot be scaled up, and
    * PGXP has to be off. */
   NO_UPSCALING_AND_NO_PGXP,
   NO_PGXP_COLOR_CORRECTION,
   INTERLACING,
   INTERLACING_AND_NO_UPSCALING_AND_NO_PGXP,
   SOFTWARE_RENDERER_AND_INTERLACING,
   SOFTWARE_RENDERER,
   SOFTWARE_RENDERER_FOR_READBACKS,
   NO_TRUE_COLOR,
   PGXP_CPU_MODE_AND_NO_TRUE_COLOR,
   INTERPRETER,
   PGXP_VERTEX_CACHE,
   NO_PGXP_CULLING,
   NO_PGXP,
   PGXP_CPU_MODE,
   NO_PGXP_CULLING_AND_PGXP_CPU_MODE,
   PGXP_CPU_MODE_AND_LUT_FASTMEM,
   DMA_100_200_GPU_1,
   DMA_200_GPU_1,
   NO_UPSCALING,
   INTERLACING_AND_NO_UPSCALING,
   DMA_100_150,
   INTERPRETER_AND_PGXP_CPU_MODE_DMA_400_155,
   DMA_100,
   ICACHE_DMA_100_150,
   ICACHE,
   LUT_FASTMEM,
   OLD_AUDIO_HOOK,
   /* The parts of a character come in an order that makes PGXP's depths fail
    * against earlier parts of the same one, and they go missing at times. */
   NO_PGXP_DEPTH_BUFFER
};

static const struct game_settings s_settings[] = {
   {TRAIT_DISABLE_UPSCALING | TRAIT_DISABLE_PGXP, 0, 0, 0}, /* NO_UPSCALING_AND_NO_PGXP */
   {TRAIT_DISABLE_PGXP_COLOR_CORRECTION, 0, 0, 0}, /* NO_PGXP_COLOR_CORRECTION */
   {TRAIT_FORCE_INTERLACING, 0, 0, 0}, /* INTERLACING */
   {TRAIT_FORCE_INTERLACING | TRAIT_DISABLE_UPSCALING | TRAIT_DISABLE_PGXP, 0, 0, 0}, /* INTERLACING_AND_NO_UPSCALING_AND_NO_PGXP */
   {TRAIT_FORCE_SOFTWARE_RENDERER | TRAIT_FORCE_INTERLACING, 0, 0, 0}, /* SOFTWARE_RENDERER_AND_INTERLACING */
   {TRAIT_FORCE_SOFTWARE_RENDERER, 0, 0, 0}, /* SOFTWARE_RENDERER */
   {TRAIT_FORCE_SOFTWARE_RENDERER_FOR_READBACKS, 0, 0, 0}, /* SOFTWARE_RENDERER_FOR_READBACKS */
   {TRAIT_DISABLE_TRUE_COLOR, 0, 0, 0}, /* NO_TRUE_COLOR */
   {TRAIT_FORCE_PGXP_CPU_MODE | TRAIT_DISABLE_TRUE_COLOR, 0, 0, 0}, /* PGXP_CPU_MODE_AND_NO_TRUE_COLOR */
   {TRAIT_FORCE_INTERPRETER, 0, 0, 0}, /* INTERPRETER */
   {TRAIT_FORCE_PGXP_VERTEX_CACHE, 0, 0, 0}, /* PGXP_VERTEX_CACHE */
   {TRAIT_DISABLE_PGXP_CULLING, 0, 0, 0}, /* NO_PGXP_CULLING */
   {TRAIT_DISABLE_PGXP, 0, 0, 0}, /* NO_PGXP */
   {TRAIT_FORCE_PGXP_CPU_MODE, 0, 0, 0}, /* PGXP_CPU_MODE */
   {TRAIT_DISABLE_PGXP_CULLING | TRAIT_FORCE_PGXP_CPU_MODE, 0, 0, 0}, /* NO_PGXP_CULLING_AND_PGXP_CPU_MODE */
   {TRAIT_FORCE_PGXP_CPU_MODE | TRAIT_FORCE_RECOMPILER_LUT_FASTMEM, 0, 0, 0}, /* PGXP_CPU_MODE_AND_LUT_FASTMEM */
   {0u, 100, 200, 1}, /* DMA_100_200_GPU_1 */
   {0u, 200, 0, 1}, /* DMA_200_GPU_1 */
   {TRAIT_DISABLE_UPSCALING, 0, 0, 0}, /* NO_UPSCALING */
   {TRAIT_FORCE_INTERLACING | TRAIT_DISABLE_UPSCALING, 0, 0, 0}, /* INTERLACING_AND_NO_UPSCALING */
   {0u, 100, 150, 0}, /* DMA_100_150 */
   {TRAIT_FORCE_INTERPRETER | TRAIT_FORCE_PGXP_CPU_MODE, 400, 155, 0}, /* INTERPRETER_AND_PGXP_CPU_MODE_DMA_400_155 */
   {0u, 100, 0, 0}, /* DMA_100 */
   {TRAIT_FORCE_RECOMPILER_ICACHE, 100, 150, 0}, /* ICACHE_DMA_100_150 */
   {TRAIT_FORCE_RECOMPILER_ICACHE, 0, 0, 0}, /* ICACHE */
   {TRAIT_FORCE_RECOMPILER_LUT_FASTMEM, 0, 0, 0}, /* LUT_FASTMEM */
   {TRAIT_FORCE_OLD_AUDIO_HOOK, 0, 0, 0}, /* OLD_AUDIO_HOOK */
   {TRAIT_DISABLE_PGXP_DEPTH_BUFFER, 0, 0, 0} /* NO_PGXP_DEPTH_BUFFER */
};

static const game_entry_t s_games[] = {
   {"SLUS-00077", NO_UPSCALING_AND_NO_PGXP}, /* Doom (NTSC-U) */
   {"SLES-00132", NO_UPSCALING_AND_NO_PGXP}, /* Doom (PAL) */
   {"SLPS-00308", NO_UPSCALING_AND_NO_PGXP}, /* Doom (NTSC-J) */
   {"SLUS-00331", NO_UPSCALING_AND_NO_PGXP}, /* Final Doom (NTSC-U) */
   {"SLES-00487", NO_UPSCALING_AND_NO_PGXP}, /* Final Doom (PAL) */
   {"SLPS-00727", NO_UPSCALING_AND_NO_PGXP}, /* Final Doom (NTSC-J) */
   {"SLES-00703", NO_UPSCALING_AND_NO_PGXP}, /* Duke Nukem (PAL) */
   {"SLES-00987", NO_UPSCALING_AND_NO_PGXP}, /* Duke Nukem (PAL) */
   {"SLES-01027", NO_UPSCALING_AND_NO_PGXP}, /* Duke Nukem (PAL-FR) */
   {"SLPS-01557", NO_UPSCALING_AND_NO_PGXP}, /* Duke Nukem - Total Meltdown (NTSC-J) */
   {"SLUS-00355", NO_UPSCALING_AND_NO_PGXP}, /* Duke Nukem - Total Meltdown (NTSC-U) */
   {"SLES-00081", NO_UPSCALING_AND_NO_PGXP}, /* Defcon 5 (PAL) */
   {"SLES-00146", NO_UPSCALING_AND_NO_PGXP}, /* Defcon 5 (PAL) */
   {"SLES-00148", NO_UPSCALING_AND_NO_PGXP}, /* Defcon 5 (PAL) */
   {"SLES-00149", NO_UPSCALING_AND_NO_PGXP}, /* Defcon 5 (PAL) */
   {"SLPS-00275", NO_UPSCALING_AND_NO_PGXP}, /* Defcon 5 (NTSC-J) */
   {"SLES-00147", NO_UPSCALING_AND_NO_PGXP}, /* Defcon 5 (PAL) */
   {"SLUS-00009", NO_UPSCALING_AND_NO_PGXP}, /* Defcon 5 (NTSC-U) */
   {"SLUS-00297", NO_UPSCALING_AND_NO_PGXP}, /* Star Wars - Dark Forces (NTSC-U) */
   {"SLES-00585", NO_UPSCALING_AND_NO_PGXP}, /* Star Wars - Dark Forces (PAL) */
   {"SLES-00640", NO_UPSCALING_AND_NO_PGXP}, /* Star Wars - Dark Forces (Italy) (En,It) */
   {"SLPS-00685", NO_UPSCALING_AND_NO_PGXP}, /* Star Wars - Dark Forces (NTSC-J) */
   {"SLES-00646", NO_UPSCALING_AND_NO_PGXP}, /* Star Wars - Dark Forces (Spain) */
   {"SLES-00555", NO_UPSCALING_AND_NO_PGXP}, /* Hexen (Europe) */
   {"SLUS-00348", NO_UPSCALING_AND_NO_PGXP}, /* Hexen (USA) */
   {"SLPS-00972", NO_UPSCALING_AND_NO_PGXP}, /* Hexen - Beyond Heretic (Japan) */

   {"SCUS-94244", NO_PGXP_COLOR_CORRECTION}, /* Crash Bandicoot - Warped (NTSC-U) */
   {"SCES-01420", NO_PGXP_COLOR_CORRECTION}, /* Crash Bandicoot 3 - Warped (PAL) */
   {"SCPS-10073", NO_PGXP_COLOR_CORRECTION}, /* Crash Bandicoot 3 - Buttobi! Sekai Isshuu (NTSC-J) */

   {"SLPM-87089", INTERLACING}, /* Pop'n Music 6 (NTSC-J) */
   {"SLPS-03336", INTERLACING}, /* Mr. Driller G (NTSC-J) */
   {"SLUS-00952", INTERLACING}, /* Arcade Party Pak (NTSC-U) */
   {"SCES-01312", INTERLACING}, /* Devil Dice (PAL) */
   {"SLPS-03553", INTERLACING}, /* Naruto - Shinobi no Sato no Jintori Kassen (NTSC-J) */
   {"SLPS-01211", INTERLACING}, /* Time Bokan Series - Bokandesuyo (NTSC-J) */
   {"SLUS-00656", INTERLACING}, /* Rat Attack (NTSC-U) */
   {"SLUS-00912", INTERLACING}, /* Destruction Derby Raw (NTSC-U) */
   {"SLPS-01434", INTERLACING}, /* 3D Kakutou Tsukuru (NTSC-J) */
   {"SLPM-86750", INTERLACING}, /* Shiritsu Justice Gakuen - Nekketsu Seishun Nikki 2 [Capkore] (NTSC-J) */
   {"SLPS-02120", INTERLACING}, /* Shiritsu Justice Gakuen - Nekketsu Seishun Nikki 2 (NTSC-J) */

   {"SLES-00483", INTERLACING_AND_NO_UPSCALING_AND_NO_PGXP}, /* Worms Pinball (PAL) */

   {"SLUS-01260", SOFTWARE_RENDERER_AND_INTERLACING}, /* Pro Pinball Big Race USA (NTSC-U) */
   {"SLES-01211", SOFTWARE_RENDERER_AND_INTERLACING}, /* Pro Pinball Big Race USA (PAL) */
   {"SLUS-01261", SOFTWARE_RENDERER_AND_INTERLACING}, /* Pro Pinball - Fantastic Journey (NTSC-U) */
   {"SLES-02466", SOFTWARE_RENDERER_AND_INTERLACING}, /* Pro Pinball - Fantastic Journey (PAL) */
   {"SLES-00639", SOFTWARE_RENDERER_AND_INTERLACING}, /* Pro Pinball: Timeshock! (NTSC-U) */
   {"SLES-90039", SOFTWARE_RENDERER_AND_INTERLACING}, /* Pro Pinball: Timeshock! (NTSC-U) */
   {"SLES-00606", SOFTWARE_RENDERER_AND_INTERLACING}, /* Pro Pinball: Timeshock! (PAL) */
   {"SLES-00259", SOFTWARE_RENDERER_AND_INTERLACING}, /* Pro Pinball - The Web (PAL) */

   {"SCPS-10126", SOFTWARE_RENDERER}, /* Addie No Okurimono - To Moze from Addie (NTSC-J) */

   {"SCPS-45446", SOFTWARE_RENDERER_FOR_READBACKS}, /* Chrono Trigger */
   {"SLPM-87374", SOFTWARE_RENDERER_FOR_READBACKS}, /* Chrono Trigger (NTSC-J) */
   {"SLUS-01363", SOFTWARE_RENDERER_FOR_READBACKS}, /* Final Fantasy Chronicles - Chrono Trigger (NTSC-U) */
   {"SCPS-10091", SOFTWARE_RENDERER_FOR_READBACKS}, /* Saru! Get You! (NTSC-J) */
   {"SCPS-91196", SOFTWARE_RENDERER_FOR_READBACKS}, /* Saru! Get You! (NTSC-J) */
   {"SCPS-91331", SOFTWARE_RENDERER_FOR_READBACKS}, /* Saru! Get You! (NTSC-J) */
   {"SCPS-45411", SOFTWARE_RENDERER_FOR_READBACKS}, /* Saru! Get You! (NTSC-J) */
   {"SCUS-94423", SOFTWARE_RENDERER_FOR_READBACKS}, /* Ape Escape (NTSC-U) */
   {"SCES-01564", SOFTWARE_RENDERER_FOR_READBACKS}, /* Ape Escape (PAL) */
   {"SCES-02028", SOFTWARE_RENDERER_FOR_READBACKS}, /* Ape Escape (PAL-FR) */
   {"SCES-02029", SOFTWARE_RENDERER_FOR_READBACKS}, /* Ape Escape (PAL-DE) */
   {"SCES-02030", SOFTWARE_RENDERER_FOR_READBACKS}, /* Ape Escape (PAL-IT) */
   {"SCES-02031", SOFTWARE_RENDERER_FOR_READBACKS}, /* Ape Escape (PAL-ES) */

   {"SLPS-00078", NO_TRUE_COLOR}, /* Gakkou no kowai uwasa - Hanako Sangakita!! (NTSC-J) */
   {"SLES-01064", NO_TRUE_COLOR}, /* Mega Man 8 (PAL) */
   {"SLUS-00453", NO_TRUE_COLOR}, /* Mega Man 8 (NTSC-U) */
   {"SLPS-00630", NO_TRUE_COLOR}, /* Mega Man 8 (NTSC-J) */

   {"SCES-01705", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Europe) (Disc 1) */
   {"SCES-11705", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Europe) (Disc 2) */
   {"SCES-02565", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (France) (Disc 1) */
   {"SCES-12565", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (France) (Disc 2) */
   {"SCES-02566", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Germany) (Disc 1) */
   {"SCES-12566", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Germany) (Disc 2) */
   {"SCES-02567", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Italy) (Disc 1) */
   {"SCES-12567", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Italy) (Disc 2) */
   {"SLPS-02190", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Japan) (Disc 1) */
   {"SLPS-02191", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Japan) (Disc 2) */
   {"SCES-02568", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Spain) (Disc 1) */
   {"SCES-12568", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (Spain) (Disc 2) */
   {"SLUS-01092", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (USA) (Disc 1) */
   {"SLUS-01164", PGXP_CPU_MODE_AND_NO_TRUE_COLOR}, /* Dragon Valor (USA) (Disc 2) */

   {"SCED-01979", INTERPRETER}, /* Formula One '99 (PAL) */
   {"SCES-02222", INTERPRETER}, /* Formula One '99 (PAL) */
   {"SCES-01979", INTERPRETER}, /* Formula One '99 (PAL) */
   {"SCPS-10101", INTERPRETER}, /* Formula One '99 (NTSC-J) */
   {"SLUS-00870", INTERPRETER}, /* Formula One '99 (NTSC-U) */
   {"SCES-02777", INTERPRETER}, /* Formula One 2000 (PAL) */
   {"SCES-02779", INTERPRETER}, /* Formula One 2000 (I-S) */
   {"SCES-02778", INTERPRETER}, /* Formula One 2000 (PAL) */
   {"SLUS-01134", INTERPRETER}, /* Formula One 2000 (NTSC-U) */
   {"SCES-03404", INTERPRETER}, /* Formula One 2001 (PAL) */
   {"SCES-03423", INTERPRETER}, /* Formula One 2001 (PAL) */
   {"SCES-03424", INTERPRETER}, /* Formula One 2001 (PAL) */
   {"SCES-03524", INTERPRETER}, /* Formula One 2001 (PAL) */
   {"SCES-03886", INTERPRETER}, /* Formula One Arcade (PAL) */
   {"SLED-00491", INTERPRETER}, /* Formula One [Demo] (PAL) */
   {"SLUS-00684", INTERPRETER}, /* Jackie Chan's Stuntmaster (NTSC-U) */
   {"SCES-01444", INTERPRETER}, /* Jackie Chan's Stuntmaster (PAL) */

   {"SLPS-02361", PGXP_VERTEX_CACHE}, /* Touge Max G (NTSC-J) */

   {"SLES-03868", NO_PGXP_CULLING}, /* Marcel Desailly Pro Football (PAL) */
   {"SLED-02439", NO_PGXP_CULLING}, /* Compilation 03 */
   {"SLPS-01762", NO_PGXP_CULLING}, /* Pepsiman (NTSC-J) */
   {"SCES-01659", NO_PGXP_CULLING}, /* Kingsley's Adventure (Europe) (En,Fr,De,Es,It,Nl,Sv,No,Da,Fi) */
   {"SLUS-00801", NO_PGXP_CULLING}, /* Kingsley's Adventure (USA) */

   {"SLPS-00935", NO_PGXP}, /* Choukousoku GranDoll (NTSC-J) */
   {"SLPS-00870", NO_PGXP}, /* Choukousoku GranDoll (NTSC-J) */
   {"SLPS-00869", NO_PGXP}, /* Choukousoku GranDoll (NTSC-J) */

   {"SCES-02835", PGXP_CPU_MODE}, /* Spyro - Year Of The Dragon (PAL) */
   {"SCES-02104", PGXP_CPU_MODE}, /* Spyro 2 - Gateway To Glimmer (PAL) */
   {"SCUS-94467", PGXP_CPU_MODE}, /* Spyro - Year of the Dragon (USA) */
   {"SCUS-94425", PGXP_CPU_MODE}, /* Spyro 2 - Ripto's Rage! (USA) */
   {"SCPS-10085", PGXP_CPU_MODE}, /* Spyro The Dragon (NTSC-J) */
   {"SCUS-94290", PGXP_CPU_MODE}, /* Spyro the Dragon (USA) (Demo 1) */
   {"SLES-00933", PGXP_CPU_MODE}, /* Newman Haas Racing (Europe) (En,Fr,De,It) */
   {"SLUS-00602", PGXP_CPU_MODE}, /* Newman Haas Racing (USA) */
   {"SLPM-86967", PGXP_CPU_MODE}, /* Persona 2 - Batsu - Eternal Punishment (Japan) (Disc 1) */
   {"SLPS-02826", PGXP_CPU_MODE}, /* Persona 2 - Batsu - Eternal Punishment (Japan) (Disc 2) */
   {"SLPS-02785", PGXP_CPU_MODE}, /* Persona 2 - Batsu - Eternal Punishment (Japan) (Disc 1) (Deluxe Pack) */
   {"SLPS-02786", PGXP_CPU_MODE}, /* Persona 2 - Batsu - Eternal Punishment (Japan) (Disc 2) (Deluxe Pack) */
   {"SCPS-45495", PGXP_CPU_MODE}, /* Persona 2 - Eternal Punishment */
   {"SCPS-45496", PGXP_CPU_MODE}, /* Persona 2 - Eternal Punishment */
   {"SLUS-01158", PGXP_CPU_MODE}, /* Persona 2 - Eternal Punishment (USA) */
   {"SLUS-01339", PGXP_CPU_MODE}, /* Persona 2 - Eternal Punishment (USA) (Bonus Disc) */
   {"SCPS-45410", PGXP_CPU_MODE}, /* Persona 2 - Innocent Sin (aka Persona 2 - Innocent Sin / Persona 2 - Tsumi) */
   {"SLPS-02100", PGXP_CPU_MODE}, /* Persona 2 - Tsumi - Innocent Sin (Japan) */
   {"SLPS-01923", PGXP_CPU_MODE}, /* Persona 2 - Tsumi - Innocent Sin (Japan) (Demo) */
   {"SLPS-91211", PGXP_CPU_MODE}, /* Persona 2 - Tsumi - Innocent Sin (Japan) (Rev 1) */
   {"SLES-02397", PGXP_CPU_MODE}, /* Grandia (Europe) (Disc 1) */
   {"SLES-12397", PGXP_CPU_MODE}, /* Grandia (Europe) (Disc 2) */
   {"SLES-02398", PGXP_CPU_MODE}, /* Grandia (France) (Disc 1) */
   {"SLES-12398", PGXP_CPU_MODE}, /* Grandia (France) (Disc 2) */
   {"SLES-02399", PGXP_CPU_MODE}, /* Grandia (Germany) (Disc 1) */
   {"SLES-12399", PGXP_CPU_MODE}, /* Grandia (Germany) (Disc 2) */
   {"SLPS-02124", PGXP_CPU_MODE}, /* Grandia (NTSC-J) */
   {"SLPS-91205", PGXP_CPU_MODE}, /* Grandia [PlayStation The Best] (NTSC-J) */
   {"SLPS-02125", PGXP_CPU_MODE}, /* Grandia (NTSC-J) */
   {"SLPS-91206", PGXP_CPU_MODE}, /* Grandia [PlayStation The Best] (NTSC-J) */
   {"SCUS-94457", PGXP_CPU_MODE}, /* Grandia (NTSC-U) */
   {"SCUS-94465", PGXP_CPU_MODE}, /* Grandia (NTSC-U) */
   {"SLPM-80297", PGXP_CPU_MODE}, /* Grandia Prelude Taikenban (NTSC-J) */
   {"SLES-00593", PGXP_CPU_MODE}, /* Croc - Legend of the Gobbos (PAL) */
   {"SLED-00038", PGXP_CPU_MODE}, /* Croc - Legend of the Gobbos [Demo] (PAL) */
   {"SLUS-00530", PGXP_CPU_MODE}, /* Croc - Legend of the Gobbos (NTSC-U) */
   {"SLED-02119", PGXP_CPU_MODE}, /* Croc 2 (Europe) (Demo) */
   {"SLES-02088", PGXP_CPU_MODE}, /* Croc 2 (Europe) (En,Fr,De,Es,It,Nl,Sv) */
   {"SLUS-00634", PGXP_CPU_MODE}, /* Croc 2 (USA) */
   {"SLUS-90056", PGXP_CPU_MODE}, /* Croc 2 (USA) (Demo) */
   {"SLPM-86310", PGXP_CPU_MODE}, /* Croc Adventure (Japan) */
   {"SLPM-80473", PGXP_CPU_MODE}, /* Croc Adventure (Japan) (Demo) */
   {"SLPS-01055", PGXP_CPU_MODE}, /* Croc! Pau-Pau Island (Japan) */
   {"SLPM-80173", PGXP_CPU_MODE}, /* Croc! Pau-Pau Island (Japan) (Demo) */
   {"SLES-02600", PGXP_CPU_MODE}, /* Alundra 2 - A New Legend Begins (Europe) */
   {"SLUS-01017", PGXP_CPU_MODE}, /* Alundra 2 - A New Legend Begins (USA) */
   {"SLES-02602", PGXP_CPU_MODE}, /* Alundra 2 - Der Beginn einer neuen Legende (Germany) */
   {"SCPS-10115", PGXP_CPU_MODE}, /* Alundra 2 - Mashinka no Nazo (Japan) */
   {"PAPX-90097", PGXP_CPU_MODE}, /* Alundra 2 - Mashinka no Nazo (Japan) (Demo) */
   {"SLES-02601", PGXP_CPU_MODE}, /* Alundra 2 - Une Legende Est Nee (France) */
   {"SCUS-94409", PGXP_CPU_MODE}, /* Codename - Tenka (USA) */
   {"SCES-03000", PGXP_CPU_MODE}, /* Disney's Aladdin in Nasira's Revenge (Europe) */
   {"SCUS-94569", PGXP_CPU_MODE}, /* Disney's Aladdin in Nasira's Revenge (USA) */
   {"SLES-03972", PGXP_CPU_MODE}, /* Harry Potter and the Chamber of Secrets (Europe) (En,Fr,De) */
   {"SLES-03974", PGXP_CPU_MODE}, /* Harry Potter and the Chamber of Secrets (Europe) (En,Nl,Da) */
   {"SLES-03973", PGXP_CPU_MODE}, /* Harry Potter and the Chamber of Secrets (Europe) (Es,It,Pt) */
   {"SLES-03975", PGXP_CPU_MODE}, /* Harry Potter and the Chamber of Secrets (Scandinavia) (En,Sv,No) */
   {"SLUS-01503", PGXP_CPU_MODE}, /* Harry Potter and the Chamber of Secrets (USA) (En,Fr,Es) */
   {"SLUS-01417", PGXP_CPU_MODE}, /* Harry Potter and the Philosopher's Stone (Canada) (En,Fr,De) */
   {"SLES-03662", PGXP_CPU_MODE}, /* Harry Potter and the Philosopher's Stone (Europe) (En,Fr,De) */
   {"SCPS-45077", PGXP_CPU_MODE}, /* Formula 1 */
   {"SLES-00298", PGXP_CPU_MODE}, /* Formula 1 (Europe) (En,Fr,De,Es,It) */
   {"SIPS-60011", PGXP_CPU_MODE}, /* Formula 1 (Japan) */
   {"SCUS-94353", PGXP_CPU_MODE}, /* Formula 1 (USA) */
   {"SLES-03665", PGXP_CPU_MODE}, /* Harry Potter and the Philosopher's Stone (PAL) */
   {"SLES-03663", PGXP_CPU_MODE}, /* Harry Potter and the Philosopher's Stone (PAL) */
   {"SLES-03664", PGXP_CPU_MODE}, /* Harry Potter & The Philosopher's Stone (PAL) */
   {"SLUS-01415", PGXP_CPU_MODE}, /* Harry Potter & The Sorcerer's Stone (NTSC-U) */
   {"SLES-03976", PGXP_CPU_MODE}, /* Harry Potter ja Salaisuuksien Kammio (PAL) */
   {"SLPS-03492", PGXP_CPU_MODE}, /* Harry Potter to Himitsu no Heya (NTSC-J) */
   {"SLPS-03355", PGXP_CPU_MODE}, /* Harry Potter to Kenja no Ishi (NTSC-J) */
   {"SLPM-84013", PGXP_CPU_MODE}, /* Harry Potter to Kenja no Ishi Coca-Cola Version (NTSC-J) */
   {"SCUS-94309", PGXP_CPU_MODE}, /* Jet Moto (USA) */
   {"SLES-00613", PGXP_CPU_MODE}, /* Lifeforce Tenka (Europe) */
   {"SLED-00690", PGXP_CPU_MODE}, /* Lifeforce Tenka (Europe) (Demo) */
   {"SLES-00614", PGXP_CPU_MODE}, /* Lifeforce Tenka (France) */
   {"SLES-00615", PGXP_CPU_MODE}, /* Lifeforce Tenka (Germany) */
   {"SLES-00616", PGXP_CPU_MODE}, /* Lifeforce Tenka (Italy) */
   {"SLES-00617", PGXP_CPU_MODE}, /* Lifeforce Tenka (Spain) */
   {"SCPS-45320", PGXP_CPU_MODE}, /* Metal Gear Solid */
   {"SCPS-45321", PGXP_CPU_MODE}, /* Metal Gear Solid */
   {"SCPS-45322", PGXP_CPU_MODE}, /* Metal Gear Solid */
   {"PAPX-90044", PGXP_CPU_MODE}, /* Metal Gear Solid (Asia) (Demo) */
   {"SCPS-45317", PGXP_CPU_MODE}, /* Metal Gear Solid (Asia) (Disc 1) */
   {"SCPS-45318", PGXP_CPU_MODE}, /* Metal Gear Solid (Asia) (Disc 2) */
   {"SLED-01400", PGXP_CPU_MODE}, /* Metal Gear Solid (Europe) (Demo 1) */
   {"SLED-01775", PGXP_CPU_MODE}, /* Metal Gear Solid (Europe) (Demo 2) */
   {"SLES-01370", PGXP_CPU_MODE}, /* Metal Gear Solid (Europe) (Disc 1) */
   {"SLES-11370", PGXP_CPU_MODE}, /* Metal Gear Solid (Europe) (Disc 2) */
   {"SLES-01506", PGXP_CPU_MODE}, /* Metal Gear Solid (France) (Disc 1) */
   {"SLES-11506", PGXP_CPU_MODE}, /* Metal Gear Solid (France) (Disc 2) */
   {"SLES-01507", PGXP_CPU_MODE}, /* Metal Gear Solid (Germany) (Disc 1) */
   {"SLES-11507", PGXP_CPU_MODE}, /* Metal Gear Solid (Germany) (Disc 2) */
   {"SLES-01508", PGXP_CPU_MODE}, /* Metal Gear Solid (Italy) (Disc 1) */
   {"SLES-11508", PGXP_CPU_MODE}, /* Metal Gear Solid (Italy) (Disc 2) */
   {"SLPM-86098", PGXP_CPU_MODE}, /* Metal Gear Solid (Japan) (Demo) */
   {"SLPM-86114", PGXP_CPU_MODE}, /* Metal Gear Solid (Japan) (Disc 1) */
   {"SLPM-86115", PGXP_CPU_MODE}, /* Metal Gear Solid (Japan) (Disc 2) */
   {"SLPM-87411", PGXP_CPU_MODE}, /* Metal Gear Solid [Premium Package Sai Hakkou Kinen] */
   {"SLPM-87412", PGXP_CPU_MODE}, /* Metal Gear Solid [Premium Package Sai Hakkou Kinen] */
   {"SLPM-87413", PGXP_CPU_MODE}, /* Metal Gear Solid [Premium Package Sai Hakkou Kinen] */
   {"SLES-01734", PGXP_CPU_MODE}, /* Metal Gear Solid (Spain) (Disc 1) */
   {"SLES-11734", PGXP_CPU_MODE}, /* Metal Gear Solid (Spain) (Disc 2) */
   {"SLUS-90035", PGXP_CPU_MODE}, /* Metal Gear Solid (USA) (Demo) */
   {"SLUS-00594", PGXP_CPU_MODE}, /* Metal Gear Solid (USA) (Disc 1) */
   {"SLUS-00776", PGXP_CPU_MODE}, /* Metal Gear Solid (USA) (Disc 2) */
   {"SLPM-86485", PGXP_CPU_MODE}, /* Metal Gear Solid [Konami the Best] */
   {"SLPM-86486", PGXP_CPU_MODE}, /* Metal Gear Solid [Konami the Best] */
   {"SLPM-87030", PGXP_CPU_MODE}, /* Metal Gear Solid [PSOne Books] */
   {"SLPM-87031", PGXP_CPU_MODE}, /* Metal Gear Solid [PSOne Books] */
   {"SLPS-00417", PGXP_CPU_MODE}, /* Racingroovy VS (Japan) */
   {"SLUS-00818", PGXP_CPU_MODE}, /* Street Sk8er (USA) */
   {"SLUS-01083", PGXP_CPU_MODE}, /* Street Sk8er 2 (USA) */
   {"SLES-01759", PGXP_CPU_MODE}, /* Street Skater (Europe) (En,Fr,De) */
   {"SLES-02703", PGXP_CPU_MODE}, /* Street Skater 2 (Europe) (En,Fr,De) */
   {"SCUS-94484", PGXP_CPU_MODE}, /* Wild Arms 2 (USA) (Disc 1) */
   {"SCUS-94498", PGXP_CPU_MODE}, /* Wild Arms 2 (USA) (Disc 2) */
   {"SCPS-45429", PGXP_CPU_MODE}, /* Wild Arms 2nd Ignition */
   {"SCPS-45430", PGXP_CPU_MODE}, /* Wild Arms 2nd Ignition */

   {"SCES-01438", NO_PGXP_CULLING_AND_PGXP_CPU_MODE}, /* Spyro The Dragon (PAL) */
   {"SCUS-94228", NO_PGXP_CULLING_AND_PGXP_CPU_MODE}, /* Spyro The Dragon (NTSC-U) */

   {"SCPS-45404", PGXP_CPU_MODE_AND_LUT_FASTMEM}, /* Racing Lagoon (NTSC-J) */

   {"SLPS-02376", DMA_100_200_GPU_1}, /* Little Princess - Maru Oukoko No Ningyou Hime 2 (NTSC-J) */

   {"SLES-10643", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLPS-00638", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (NTSC-J) */
   {"SLPS-00639", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (NTSC-J) */
   {"SLES-00644", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLES-10644", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLUS-00381", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (NTSC-U) */
   {"SLUS-00386", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (NTSC-U) */
   {"SLES-00654", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLES-10654", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLES-10656", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLES-00584", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLES-10584", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLES-00643", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLES-00656", DMA_200_GPU_1}, /* Star Wars - Rebel Assault II - The Hidden Empire (PAL) */
   {"SLES-00056", DMA_200_GPU_1}, /* Rock & Roll Racing 2 - Red Asphalt (PAL) */
   {"SLUS-00282", DMA_200_GPU_1}, /* Red Asphalt (NTSC-U) */
   {"SLUS-01138", DMA_200_GPU_1}, /* Vampire Hunter D (NTSC-U) */

   {"SLUS-00022", NO_UPSCALING}, /* Slam'n'Jam '96 Featuring Magic & Kareem */
   {"SLPS-00365", NO_UPSCALING}, /* Tekkyuu - True Pinball (Japan) */
   {"SLES-00052", NO_UPSCALING}, /* True Pinball (Europe) */

   {"SLUS-00337", INTERLACING_AND_NO_UPSCALING}, /* True Pinball (NTSC-U) */

   {"SLPS-02832", DMA_100_150}, /* Lagnacure Legend (Japan) */
   {"SLES-02510", DMA_100_150}, /* Sesame Street - Elmo's Letter Adventure (Europe) */
   {"SLUS-00621", DMA_100_150}, /* Sesame Street - Elmo's Letter Adventure (USA) */

   {"SCPS-10001", INTERPRETER_AND_PGXP_CPU_MODE_DMA_400_155}, /* Motor Toon Grand Prix (Japan) */

   {"SLUS-00232", DMA_100}, /* Pandemonium! (NTSC-U) */
   {"SLES-00526", DMA_100}, /* Pandemonium! (PAL) */
   {"SLED-00570", DMA_100}, /* Pandemonium! (Demo Disc)(PAL) */
   {"SLUS-00547", DMA_100}, /* Adidas Power Soccer '98 (NTSC-U) */
   {"SLES-01239", DMA_100}, /* Adidas Power Soccer '98 (PAL) */
   {"SLED-01311", DMA_100}, /* Adidas Power Soccer '98 (PAL) */
   {"SLED-01310", DMA_100}, /* Adidas Power Soccer '98 (PAL-FR) */
   {"SLPS-00900", DMA_100}, /* Armored Core (NTSC-J) */
   {"SLPS-03581", DMA_100}, /* Armored Core [Premium Box] (NTSC-J) */
   {"SLPS-91064", DMA_100}, /* Armored Core [PlayStation The Best] (NTSC-J) */
   {"SCUS-94182", DMA_100}, /* Armored Core (NTSC-U) */
   {"SLUS-01323", DMA_100}, /* Armored Core [Reprint] (NTSC-U) */
   {"SCES-00842", DMA_100}, /* Armored Core (PAL) */
   {"SLUS-00524", DMA_100}, /* Road Rash 3D (NTSC-U) */
   {"SLES-00910", DMA_100}, /* Road Rash 3D (PAL) */
   {"SLES-01157", DMA_100}, /* Road Rash 3D (PAL) */
   {"SLES-01158", DMA_100}, /* Road Rash 3D (PAL) */
   {"SLES-01182", DMA_100}, /* Castrol Honda Superbike Racing (Europe) (En,Fr,De,It) */
   {"SLUS-00882", DMA_100}, /* Castrol Honda Superbike Racing (USA) */
   {"SLES-02731", DMA_100}, /* Vampire Hunter D (Europe) (En,Fr,De) */
   {"SLPS-02477", DMA_100}, /* Vampire Hunter D (Japan) */
   {"SLPS-03198", DMA_100}, /* Vampire Hunter D (Japan) (Rev 1) */
   {"SLPS-91523", DMA_100}, /* Vampire Hunter D [PSOne Books] */

   {"SLPM-87395", ICACHE_DMA_100_150}, /* Chrono Cross [Ultimate Hits] (NTSC-J) */
   {"SLPM-87396", ICACHE_DMA_100_150}, /* Chrono Cross (Disc 2/2) [Ultimate Hits] (NTSC-J) */
   {"SLPS-02364", ICACHE_DMA_100_150}, /* Chrono Cross (NTSC-J) */
   {"SLPS-02365", ICACHE_DMA_100_150}, /* Chrono Cross (Disc 2/2) (NTSC-J) */
   {"SLPS-02777", ICACHE_DMA_100_150}, /* Chrono Cross (Square Millennium Collection) (NTSC-J) */
   {"SLPS-02778", ICACHE_DMA_100_150}, /* Chrono Cross (Disc 2/2) (Square Millennium Collection) (NTSC-J) */
   {"SLPS-91464", ICACHE_DMA_100_150}, /* Chrono Cross [PSOne Books] (NTSC-J) */
   {"SLPS-91465", ICACHE_DMA_100_150}, /* Chrono Cross (Disc 2/2) [PSOne Books] (NTSC-J) */
   {"SLUS-01041", ICACHE_DMA_100_150}, /* Chrono Cross (NTSC-U) */
   {"SLUS-01080", ICACHE_DMA_100_150}, /* Chrono Cross (Disc 2/2) (NTSC-U) */

   {"SLED-01401", ICACHE}, /* International Superstar Soccer '98 Pro Demo (PAL-DE) */
   {"SLED-01513", ICACHE}, /* International Superstar Soccer '98 Pro Demo (PAL) */
   {"SLES-01218", ICACHE}, /* International Superstar Soccer '98 Pro (PAL) */
   {"SLES-01264", ICACHE}, /* International Superstar Soccer '98 Pro (PAL) */
   {"SCPS-45294", ICACHE}, /* International Superstar Soccer '98 Pro (NTSC-J) */
   {"SLUS-00674", ICACHE}, /* International Superstar Soccer '98 Pro (NTSC-U) */
   {"SLPM-86086", ICACHE}, /* World Soccer Jikkyou Winning Eleven 3 - World Cup France '98 (NTSC-J) */
   {"SLPS-00435", ICACHE}, /* PS1 Megatudo 2096 (NTSC-J) */
   {"SLUS-00388", ICACHE}, /* NBA Jam Extreme (NTSC-U) */
   {"SLES-00529", ICACHE}, /* NBA Jam Extreme (PAL) */
   {"SLPS-00699", ICACHE}, /* NBA Jam Extreme (NTSC-J) */
   {"SCES-02834", ICACHE}, /* Crash Bash (PAL) */
   {"SCUS-94200", ICACHE}, /* Battle Arena Toshinden (NTSC-U) */
   {"SCES-00002", ICACHE}, /* Battle Arena Toshinden (PAL) */
   {"SCUS-94003", ICACHE}, /* Battle Arena Toshinden (NTSC-U) */
   {"SLPS-00025", ICACHE}, /* Battle Arena Toshinden (NTSC-J) */
   {"SLES-01987", ICACHE}, /* The Next Tetris (PAL) */
   {"SLPS-01774", ICACHE}, /* The Next Tetris (NTSC-J) */
   {"SLPS-02701", ICACHE}, /* The Next Tetris [BPS The Choice] (NTSC-J) */
   {"SLUS-00862", ICACHE}, /* The Next Tetris (NTSC-U) */
   {"SLES-03552", ICACHE}, /* Breath of Fire IV (PAL) */
   {"SLUS-01324", ICACHE}, /* Breath of Fire IV (NTSC-U) */
   {"SLPS-02728", ICACHE}, /* Breath of Fire IV (NTSC-J) */
   {"SLPM-87159", ICACHE}, /* Breath of Fire IV [PlayStation The Best] (NTSC-J) */
   {"SCPS-10059", ICACHE}, /* Legaia Densetsu (NTSC-J) */
   {"SCUS-94254", ICACHE}, /* Legend of Legaia (NTSC-U) */
   {"SCES-01752", ICACHE}, /* Legend of Legaia (PAL) */
   {"SCES-01944", ICACHE}, /* Legend of Legaia (PAL) */
   {"SCES-01947", ICACHE}, /* Legend of Legaia (PAL) */
   {"SCES-01946", ICACHE}, /* Legend of Legaia (PAL) */
   {"SCES-01945", ICACHE}, /* Legend of Legaia (PAL) */
   {"SLES-01265", ICACHE}, /* World Cup '98 (PAL) */
   {"SLUS-00644", ICACHE}, /* World Cup '98 (NTSC-U) */
   {"SLPS-00267", ICACHE}, /* Deadheat Road (NTSC-J) */
   {"SLUS-00292", ICACHE}, /* Suikoden (NTSC-U) */
   {"SCUS-94577", ICACHE}, /* NHL Faceoff 2001 (NTSC-U) */
   {"SCUS-94578", ICACHE}, /* NHL Faceoff 2001 Demo (NTSC-U) */
   {"SLPS-00712", ICACHE}, /* Tenga Seiha (NTSC-J) */
   {"SLES-03449", ICACHE}, /* Roland Garros 2001 (PAL) */
   {"SLUS-00707", ICACHE}, /* Silent Hill (NTSC-U) */
   {"SLPM-86192", ICACHE}, /* Silent Hill (NTSC-J) */
   {"SLES-01514", ICACHE}, /* Silent Hill (PAL) */
   {"SLUS-00875", ICACHE}, /* Spiderman (NTSC-U) */
   {"SLPM-86739", ICACHE}, /* Spiderman (NTSC-J) */
   {"SLES-02886", ICACHE}, /* Spiderman (PAL) */
   {"SLES-02887", ICACHE}, /* Spiderman (PAL) */
   {"SLES-02888", ICACHE}, /* Spiderman (PAL) */
   {"SLES-02889", ICACHE}, /* Spiderman (PAL) */
   {"SLES-02890", ICACHE}, /* Spiderman (PAL) */
   {"SLUS-00183", ICACHE}, /* Zero Divide (NTSC-U) */
   {"SLES-03224", ICACHE}, /* Dino Crisis 2 (Italy) */
   {"SLES-03225", ICACHE}, /* Dino Crisis 2 (Spain) */
   {"SLPS-02507", ICACHE}, /* Next Tetris DLX, The (Japan) */

   {"SLPS-01009", LUT_FASTMEM}, /* Lagnacure (NTSC-J) */
   {"SCPS-45120", LUT_FASTMEM}, /* Lagnacure (NTSC-J) */
   {"SLPS-02833", LUT_FASTMEM}, /* Lagnacure [Artdink Best Choice] (NTSC-J) */
   {"SCUS-94243", LUT_FASTMEM}, /* Einhander (NTSC-U) */
   {"SLPS-02878", LUT_FASTMEM}, /* Colin McRae Rally 02 (NTSC-J) */
   {"SLUS-01222", LUT_FASTMEM}, /* Colin McRae Rally 2.0 (NTSC-U) */
   {"SLES-02605", LUT_FASTMEM}, /* Colin McRae Rally 2.0 (PAL) */
   {"SLPM-86943", LUT_FASTMEM}, /* Tony Hawk's Pro Skater [SuperLite 1500 Series] (NTSC-J) */
   {"SLUS-00860", LUT_FASTMEM}, /* Tony Hawk's Pro Skater (NTSC-U) */
   {"SLPM-86429", LUT_FASTMEM}, /* Tony Hawk's Pro Skater (NTSC-J) */
   {"SLES-02908", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 2 (PAL) */
   {"SLES-02909", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 2 (PAL) */
   {"SLES-02910", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 2 (PAL) */
   {"SLPM-86751", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 2 (NTSC-J) */
   {"SLUS-01066", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 2 (NTSC-U) */
   {"SLED-02879", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 2 Demo (PAL) */
   {"SLED-03048", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 2 Demo (PAL) */
   {"SLUS-90086", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 2 Demo (NTSC-U) */
   {"SLES-03645", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 3 (PAL) */
   {"SLES-03646", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 3 (PAL) */
   {"SLES-03647", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 3 (PAL) */
   {"SLUS-01419", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 3 (NTSC-U) */
   {"SLES-03954", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 4 (PAL) */
   {"SLES-03955", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 4 (PAL) */
   {"SLES-03956", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 4 (PAL) */
   {"SLUS-01485", LUT_FASTMEM}, /* Tony Hawk's Pro Skater 4 (NTSC-U) */

   {"SLUS-00546", OLD_AUDIO_HOOK}, /* Formula 1 - Championship Edition (NTSC-U) */
   {"SIPS-60023", OLD_AUDIO_HOOK}, /* Formula 1 '97 (NTSC-J) */

   {"SLUS-00006", NO_PGXP_DEPTH_BUFFER}, /* Tekken (NTSC-U) */
   {"SCES-00005", NO_PGXP_DEPTH_BUFFER}, /* Tekken (PAL) */
   {"SLPS-00040", NO_PGXP_DEPTH_BUFFER}, /* Tekken (NTSC-J) */
   {"SLPS-91005", NO_PGXP_DEPTH_BUFFER}, /* Tekken [PlayStation the Best] (NTSC-J) */
   {"SLUS-00213", NO_PGXP_DEPTH_BUFFER}, /* Tekken 2 (NTSC-U) */
   {"SCES-00255", NO_PGXP_DEPTH_BUFFER}, /* Tekken 2 (PAL) */
   {"SLPS-00300", NO_PGXP_DEPTH_BUFFER}, /* Tekken 2 (NTSC-J) */
   {"SLPS-91055", NO_PGXP_DEPTH_BUFFER}, /* Tekken 2 [PlayStation the Best] (NTSC-J) */
   {"SLUS-00402", NO_PGXP_DEPTH_BUFFER}, /* Tekken 3 (NTSC-U) */
   {"SCES-01237", NO_PGXP_DEPTH_BUFFER}, /* Tekken 3 (PAL) */
   {"SCPS-45213", NO_PGXP_DEPTH_BUFFER}, /* Tekken 3 (NTSC-J/Asia) */
   {"SCPS-45215", NO_PGXP_DEPTH_BUFFER}, /* Tekken 3 (NTSC-J/Asia) */
   {"SLPS-01300", NO_PGXP_DEPTH_BUFFER}, /* Tekken 3 (NTSC-J) */
   {"SLPS-91202", NO_PGXP_DEPTH_BUFFER}, /* Tekken 3 [PlayStation the Best] (NTSC-J) */
   {"SLUS-00240", NO_PGXP_DEPTH_BUFFER}, /* Soul Blade (NTSC-U) */
   {"SCES-00577", NO_PGXP_DEPTH_BUFFER}, /* Soul Blade (PAL) */
   {"SLPS-00545", NO_PGXP_DEPTH_BUFFER}, /* Soul Edge [Limited Edition] (NTSC-J) */
   {"SLPS-00555", NO_PGXP_DEPTH_BUFFER}, /* Soul Edge (NTSC-J) */
   {"SLPS-91168", NO_PGXP_DEPTH_BUFFER}, /* Soul Edge [PlayStation the Best] (NTSC-J) */
   {"SLPS-91454", NO_PGXP_DEPTH_BUFFER} /* Soul Edge [PSone Books] (NTSC-J) */
};

const game_settings_t *game_settings_find(const char *code)
{
   unsigned i;
   for (i = 0; i < sizeof(s_games) / sizeof(s_games[0]); i++)
   {
      if (!strcmp(s_games[i].code, code))
         return &s_settings[s_games[i].settings];
   }
   return NULL;
}

#define USING_RECOMPILER() (g_settings.cpu_execution_mode == CPU_EXECUTION_MODE_RECOMPILER)

/* Sets field to value if the game has the trait, and says so if that changes something. */
#define APPLY_TRAIT(trait, matters, field, value, text) \
   do \
   { \
      if (game->traits & (trait)) \
      { \
         if (matters) \
            strlcat(message, text " ", size); \
         g_settings.field = (value); \
      } \
   } while (0)

void game_settings_apply(const game_settings_t *game, char *message, size_t size)
{
   message[0] = '\0';

   if (game->dma_max_slice_ticks)
      g_settings.dma_max_slice_ticks = game->dma_max_slice_ticks;
   if (game->dma_halt_ticks)
      g_settings.dma_halt_ticks = game->dma_halt_ticks;
   if (game->gpu_max_run_ahead)
      g_settings.gpu_max_run_ahead = game->gpu_max_run_ahead;

   APPLY_TRAIT(TRAIT_FORCE_INTERPRETER, g_settings.cpu_execution_mode != CPU_EXECUTION_MODE_INTERPRETER,
         cpu_execution_mode, CPU_EXECUTION_MODE_INTERPRETER, "CPU interpreter forced by game settings.");
   APPLY_TRAIT(TRAIT_FORCE_SOFTWARE_RENDERER, g_settings.gpu_renderer != GPU_RENDERER_SOFTWARE,
         gpu_renderer, GPU_RENDERER_SOFTWARE, "Software renderer forced by game settings.");
   APPLY_TRAIT(TRAIT_FORCE_SOFTWARE_RENDERER_FOR_READBACKS, g_settings.gpu_renderer != GPU_RENDERER_SOFTWARE && !g_settings.gpu_use_software_renderer_for_readbacks,
         gpu_use_software_renderer_for_readbacks, true, "Using software renderer for readbacks based on game settings.");
   APPLY_TRAIT(TRAIT_FORCE_INTERLACING, g_settings.gpu_disable_interlacing,
         gpu_disable_interlacing, false, "Interlacing forced by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_TRUE_COLOR, g_settings.gpu_true_color,
         gpu_true_color, false, "True color disabled by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_UPSCALING, g_settings.gpu_resolution_scale > 1,
         gpu_resolution_scale, 1, "Upscaling disabled by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_SCALED_DITHERING, g_settings.gpu_scaled_dithering,
         gpu_scaled_dithering, false, "Scaled dithering disabled by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_WIDESCREEN, g_settings.gpu_widescreen_hack,
         gpu_widescreen_hack, false, "Widescreen hack disabled by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_FORCE_NTSC_TIMINGS, g_settings.gpu_force_ntsc_timings,
         gpu_force_ntsc_timings, false, "Forcing NTSC Timings disallowed by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_PGXP, g_settings.gpu_pgxp_enable,
         gpu_pgxp_enable, false, "PGXP geometry correction disabled by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_PGXP_CULLING, g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_culling,
         gpu_pgxp_culling, false, "PGXP culling disabled by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_PGXP_TEXTURE_CORRECTION, g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_texture_correction,
         gpu_pgxp_texture_correction, false, "PGXP perspective corrected textures disabled by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_PGXP_COLOR_CORRECTION, g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_color_correction,
         gpu_pgxp_color_correction, false, "PGXP perspective corrected colors disabled by game settings.");
   APPLY_TRAIT(TRAIT_FORCE_PGXP_VERTEX_CACHE, g_settings.gpu_pgxp_enable && !g_settings.gpu_pgxp_vertex_cache,
         gpu_pgxp_vertex_cache, true, "PGXP vertex cache forced by game settings.");
   APPLY_TRAIT(TRAIT_FORCE_PGXP_CPU_MODE, g_settings.gpu_pgxp_enable && !g_settings.gpu_pgxp_cpu,
         gpu_pgxp_cpu, true, "PGXP CPU mode forced by game settings.");
   APPLY_TRAIT(TRAIT_DISABLE_PGXP_DEPTH_BUFFER, g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_depth_buffer,
         gpu_pgxp_depth_buffer, false, "PGXP Depth Buffer disabled by game settings.");
   APPLY_TRAIT(TRAIT_FORCE_RECOMPILER_MEMORY_EXCEPTIONS, USING_RECOMPILER() && !g_settings.cpu_recompiler_memory_exceptions,
         cpu_recompiler_memory_exceptions, true, "Memory exceptions for recompiler forced by game settings.");
   APPLY_TRAIT(TRAIT_FORCE_RECOMPILER_ICACHE, USING_RECOMPILER() && !g_settings.cpu_recompiler_icache,
         cpu_recompiler_icache, true, "ICache for recompiler forced by game settings.");
   /* Fastmem that is off stays off. */
   if (g_settings.cpu_fastmem_mode == CPU_FASTMEM_MODE_MMAP)
      APPLY_TRAIT(TRAIT_FORCE_RECOMPILER_LUT_FASTMEM, USING_RECOMPILER(),
            cpu_fastmem_mode, CPU_FASTMEM_MODE_LUT, "LUT fastmem for recompiler forced by game settings.");
   APPLY_TRAIT(TRAIT_FORCE_OLD_AUDIO_HOOK, g_settings.audio_fast_hook,
         audio_fast_hook, false, "Old audio hook forced by game settings.");
}

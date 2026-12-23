// TMS5200 speech synthesizer core for DS994a.
// Two halves, joined only by a small frame queue:
//   chip side  (emulated time) - FIFO, status bits, speech ROM, frame parsing
//   synth side (audio time)    - interpolation and lattice filter at 8kHz
#ifndef _TMS5200_H_
#define _TMS5200_H_

#include <nds.h>

#define SPEECH_ROM_SIZE     0x8000      // 32K Speech Binary
#define TMS5200_STATE_SIZE  320         // A bit more than we need but some expansion room

extern u8 SpeechROM[SPEECH_ROM_SIZE];

// TMS5200 (CD2501E) parameter tables, from MAME tms5110r.hxx
static const u8  kEnergy[16] = {0, 1, 2, 3, 4, 6, 8, 11, 16, 23, 33, 47, 63, 85, 114, 0};
static const u8  kPitch[64]  = {0, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 34, 36, 38, 40, 41, 43, 45, 48, 49, 51, 54, 55, 57, 60, 62, 64, 68, 72, 74, 76, 81, 85, 87, 90, 96, 99, 103, 107, 112, 117, 122, 127, 133, 139, 145, 151, 157, 164, 171, 178, 186, 194, 202, 211};
static const u8  kChirp[52]  = {0, 3, 15, 40, 76, 108, 113, 80, 37, 38, 76, 68, 26, 50, 59, 19, 55, 26, 37, 31, 29, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const s16 kK[10][32]  =
{
    {-501, -498, -495, -490, -485, -478, -469, -459, -446, -431, -412, -389, -362, -331, -295, -253, -207, -156, -102, -45, 13, 70, 126, 179, 228, 272, 311, 345, 374, 399, 420, 437},
    {-376, -357, -335, -312, -286, -258, -227, -195, -161, -124, -87, -49, -10, 29, 68, 106, 143, 178, 212, 243, 272, 299, 324, 346, 366, 384, 400, 414, 427, 438, 448, 506},
    {-407, -381, -349, -311, -268, -218, -162, -102, -39, 25, 89, 149, 206, 257, 302, 341},
    {-290, -252, -209, -163, -114, -62, -9, 44, 97, 147, 194, 238, 278, 313, 344, 371},
    {-318, -283, -245, -202, -156, -107, -56, -3, 49, 101, 150, 196, 239, 278, 313, 344},
    {-193, -152, -109, -65, -20, 26, 71, 115, 158, 198, 235, 270, 301, 330, 355, 377},
    {-254, -218, -180, -140, -97, -53, -8, 36, 81, 124, 165, 204, 240, 274, 304, 332},
    {-205, -112, -10, 92, 187, 269, 336, 387},
    {-249, -183, -110, -32, 48, 126, 198, 261},
    {-190, -133, -73, -10, 53, 115, 173, 227},
};

extern void tms5200_reset(void);
extern void tms5200_speak(u32 address);         // Speak from ROM
extern void tms5200_speak_external(void);       // Speak from CPU supplied data
extern void tms5200_fifo_write(u8 data);
extern u8   tms5200_status(void);
extern u8   tms5200_external(void);             // Non-zero: all writes are data
extern u8   tms5200_talking(void);
extern u32  tms5200_address(void);
extern void tms5200_scanline(u32 lines_per_sec);
extern void tms5200_mix(s16 *stereo, int frames);
extern void tms5200_save_state(void *buffer);
extern void tms5200_restore_state(void *buffer);

#endif

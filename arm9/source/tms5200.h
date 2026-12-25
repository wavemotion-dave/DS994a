// TMS5200 speech synthesizer core for DS994a.
// Two halves, joined only by a small frame queue:
//   chip side  (emulated time) - FIFO, status bits, speech ROM, frame parsing
//   synth side (audio time)    - interpolation and lattice filter at 8kHz
#ifndef _TMS5200_H_
#define _TMS5200_H_

#include <nds.h>

#define SPEECH_ROM_SIZE     0x8000              // Bytes of speech ROM (32K). Reads past the end are not backed by data
#define TMS5200_STATE_SIZE  320                 // Buffer size for tms5200_save_state(). Actual use is 288 bytes, the rest
                                                // is expansion room. Grow this if the state structures outgrow it

// ------------------------------------------------------------------------------------
// TMS5200 (CD2501E) parameter tables, from MAME tms5110r.hxx
//
// The speech data does not store filter values directly. Each frame holds small
// indices which select entries from the tables below. These are the values burned
// into the real chip, so do not 'tune' them. kEnergy, kPitch and kK are the targets
// that the synth interpolates toward.
// ------------------------------------------------------------------------------------
// kEnergy: 4-bit energy (loudness) index -> linear gain.
//   Index 0 is a silent frame. Index 15 is the stop code (end of phrase) and maps to 0.
static const u8  kEnergy[16] = {0, 1, 2, 3, 4, 6, 8, 11, 16, 23, 33, 47, 63, 85, 114, 0};
// kPitch: 6-bit pitch index -> pitch period in 8kHz samples (bigger = lower voice).
//   Index 0 (period 0) marks an unvoiced frame which uses noise instead of the chirp.
static const u8  kPitch[64]  = {0, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 34, 36, 38, 40, 41, 43, 45, 48, 49, 51, 54, 55, 57, 60, 62, 64, 68, 72, 74, 76, 81, 85, 87, 90, 96, 99, 103, 107, 112, 117, 122, 127, 133, 139, 145, 151, 157, 164, 171, 178, 186, 194, 202, 211};
// kChirp: one glottal pulse, the excitation for voiced sounds. It restarts every pitch
//   period. Entries are used as signed 8-bit (all are positive here) and the trailing
//   zeros are the quiet gap. Periods longer than 52 samples keep reading the last zero.
static const u8  kChirp[52]  = {0, 3, 15, 40, 76, 108, 113, 80, 37, 38, 76, 68, 26, 50, 59, 19, 55, 26, 37, 31, 29, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
// kK: reflection coefficients for the 10 stage lattice filter (the 'vocal tract').
//   First subscript is the coefficient K1..K10 (as 0..9), second is the index from the
//   speech data. Values are fixed point with 512 = 1.0 (see MMUL in tms5200.c).
//   The index width differs per coefficient: K1-K2 use 5 bits (32 entries), K3-K7 use
//   4 bits (16 entries) and K8-K10 use 3 bits (8 entries). Unused slots are zero.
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

// ------------------------------------------------------------------------------------
// Public interface. 'address', 'data', 'lines_per_sec' etc. are described with the
// function bodies in tms5200.c. The TI command decoding lives in speech.c
// ------------------------------------------------------------------------------------
extern void tms5200_reset(void);                    // Stop any speech and empty the FIFO
extern void tms5200_speak(u32 address);             // Speak from ROM, starting at byte 'address'
extern void tms5200_speak_external(void);           // Speak from CPU supplied data
extern void tms5200_fifo_write(u8 data);            // One byte of Speak External 'data'
extern u8   tms5200_status(void);                   // TS (0x80), BL (0x40) and BE (0x20) bits
extern u8   tms5200_external(void);                 // Non-zero: all writes are data
extern u8   tms5200_talking(void);                  // Non-zero: a phrase is being fetched/parsed
extern u32  tms5200_address(void);                  // Current speech ROM byte address
extern void tms5200_scanline(u32 lines_per_sec);    // Call once per emulated scanline
extern void tms5200_mix(s16 *stereo, int frames);   // Add 'frames' stereo sample pairs into 'stereo'
extern void tms5200_save_state(void *buffer);       // 'buffer' holds TMS5200_STATE_SIZE bytes
extern void tms5200_restore_state(void *buffer);    // 'buffer' as filled by tms5200_save_state()

#endif

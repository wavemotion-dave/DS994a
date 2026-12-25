// =====================================================================================
// Copyright (c) 2023-2026 Dave Bernazzani (wavemotion-dave)
//
// Copying and distribution of this emulator, its source code and associated
// readme files, with or without modification, are permitted in any medium without
// royalty provided this copyright notice is used and wavemotion-dave is thanked profusely.
//
// The DS994a emulator is offered as-is, without any warranty.
//
// Please see the README.md file as it contains much useful info.
// =====================================================================================

// =====================================================================================
// TMS5200 emulation for DS994a. Behavior and tables follow the MAME tms5220.cpp core.
//
// Portions: license BSD-3-Clause, copyright-holders Frank Palazzolo, Aaron Giles,
// Jonathan Gevaryahu, Raphael Nabet, Couriersud and Michael Zapf (MAME).
// Redistribution and use in source and binary forms, with or without modification,
// are permitted provided that: (1) source redistributions keep this notice and the
// disclaimer; (2) binary redistributions reproduce them in the documentation;
// (3) the holders' names are not used to endorse derived products without permission.
// THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES ARE DISCLAIMED.
// IN NO EVENT SHALL THE COPYRIGHT HOLDERS BE LIABLE FOR ANY DAMAGES ARISING FROM THE
// USE OF THIS SOFTWARE.
// =====================================================================================
#include <nds.h>
#include <string.h>
#include "DS99.h"
#include "tms5200.h"

#define QSIZE   8                               // Frame queue depth, 25ms per entry. Must be a power of 2
                                                // because qHead/qTail are wrapped with (QSIZE-1)

// ------------------------------------------------------------------------------------
// One parsed frame of speech (25ms of audio). The chip side produces these and the
// synth side consumes them. Values are indices into the tables in tms5200.h
// ------------------------------------------------------------------------------------
typedef struct
{
    u8 energy, pitch, k[10];                    // energy: 0..15 index into kEnergy (0 = silent, 15 = stop)
                                                // pitch:  0..63 index into kPitch (0 = unvoiced)
                                                // k:      indices into kK for K1..K10
    u8 start;                                   // 1 on the first frame of a new phrase, which tells the synth
                                                // to clear its filter history. 0 otherwise
} Frame_t;

// ------------------------------------------------------------------------------------
// chip: state seen by the TI. It advances in emulated time (CPU writes and
// scanlines) so that the status bits track the speed of the emulated console.
// ------------------------------------------------------------------------------------
static struct               // Chip side
{
    u8  fifo[16];                               // 16 byte Speak External FIFO, used as a ring buffer
    u8  head, count, bits;                      // head:  fifo[] index of the oldest unread byte (0..15)
                                                // count: bytes currently held in the FIFO (0..16)
                                                // bits:  bits already used (0..7) from the head byte, or from
                                                //        the ROM byte at 'address' when speaking from ROM
    u8  external, talking;                      // external: non-zero after Speak External, data comes from
                                                //           fifo[] rather than the speech ROM
                                                // talking:  non-zero while frames are being parsed
    u32 address;                                // ROM byte address of the next data (Speak from ROM only)
    u32 clock;                                  // Frame timer accumulator. Adds 8000 per scanline and a frame
                                                // is due each time it reaches 200 * lines_per_sec
    Frame_t frame;                              // Frame being assembled. Not cleared between frames so indices
                                                // persist across repeat and silent frames
} chip;                                         // Cleared to zero at program start

// Lock free ring of parsed frames between the two halves. qHead and qTail are free
// running counters (never wrapped themselves) so (qHead - qTail) is the fill level.
static Frame_t queue[QSIZE];                    // The frames, slot = counter & (QSIZE-1)
static volatile u32 qHead, qTail;               // qHead: frames ever pushed, written by the emulation only
                                                // qTail: frames ever taken, written by the mixer only

// ------------------------------------------------------------------------------------
// syn: state of the sound generator. It advances in real audio time and is only
// touched by the mixer (and by save/restore). Cleared each time synthesis starts.
// ------------------------------------------------------------------------------------
static struct               // Synth side
{
    s32 energy, pitch, k[10];                   // Current interpolated values (not table indices):
                                                // energy: gain, moving toward kEnergy[target.energy]
                                                // pitch:  period in samples, moving toward kPitch[target.pitch]
                                                // k:      filter coefficients, moving toward kK[][]
    s32 prevEnergy;                             // Energy of the previous sample. The real chip pipeline applies
                                                // energy one sample late
    s32 x[10];                                  // Lattice filter delay line (the backward path history)
    Frame_t target;                             // Frame currently being interpolated toward
    u16 rng, pitchCount;                        // rng:        13 bit LFSR noise source for unvoiced sounds.
                                                //             Must not be zero (seeded with 0x1FFF)
                                                // pitchCount: sample position within the pitch period, which
                                                //             is also the index into kChirp
    u8  active, ip, samp, inhibit;              // active:  non-zero while the synth is producing sound
                                                // ip:      interpolation period, runs 1,2..7,0 in each frame
                                                // samp:    sample within the period (0..24)
                                                // inhibit: hold the old values until ip 0, then jump
    u8  oldSilent, oldUnvoiced;                 // Whether the previous frame was silent / unvoiced, latched
                                                // when the next frame is loaded
    u32 phase;                                  // Resampler position between s0 and s1, 16.16 fixed point
    s32 s0, s1;                                 // The two most recent 8kHz samples (older, newer) which the
                                                // mixer interpolates between
} syn;                                          // Lives in normal RAM along with 'chip' and 'queue'

// ------------------------------------------------------------------------------------
// Chip side
// ------------------------------------------------------------------------------------

// Copy the assembled frame into the queue for the synth
static void PushFrame(void)
{
    if ((qHead - qTail) >= QSIZE) return;   // Audio is way behind... drop it
    queue[qHead & (QSIZE-1)] = chip.frame;
    chip.frame.start = 0;                       // Only reached if queued, so a dropped frame keeps its start flag
    qHead++;
}

// End the phrase (stop code, FIFO ran dry or reset) and leave Speak External mode
static void EndSpeech(void)
{
    if (!chip.talking && !chip.external) return;
    if (chip.talking) {chip.frame.energy = 15; PushFrame();}   // Ramp down to silence
    chip.talking = chip.external = 0;
    chip.count = chip.bits = chip.head = 0;
}

// Begin a new phrase from whichever source 'external' selects
static void StartSpeech(void)
{
    static const u8 idleK[10] = {0,0,0,0, 15,15,15, 7,7,7};  // K indices to start from: entry 0 for K1-K4, the last entry
                                                             // for K5-K10. A new (non-repeat) frame overwrites them
    chip.frame.energy = chip.frame.pitch = 0;
    memcpy(chip.frame.k, idleK, sizeof(idleK));
    chip.frame.start = 1;
    chip.talking = 1;
    chip.clock = 100 * 15720;   // First frame about half a frame from now
}

// ------------------------------------------------------------------------------------
// Fetch the next 'n' bits of speech data. Fields arrive MSB first. Bytes from the FIFO
// are consumed LSB first while speech ROM bytes are consumed MSB first.
// ------------------------------------------------------------------------------------
static u32 ReadBits(int n)
{
    u32 val = 0;                                // Field being assembled, returned to the caller
    while (n--)                                 // n counts down the bits still to read
    {
        u32 byte = 0;                           // Current source byte. Stays 0 if the FIFO is empty
        if (!chip.external)
        {
            byte = (chip.address < SPEECH_ROM_SIZE) ? SPEECH_ROM[chip.address] : 0xFF;  // 0xFF = stop code
        }
        else if (chip.count) byte = chip.fifo[chip.head];

        // FIFO bytes are consumed LSB first, spchrom.bin bytes MSB first
        val = (val << 1) | ((byte >> (chip.external ? chip.bits : 7 - chip.bits)) & 1);

        if (++chip.bits == 8)
        {
            chip.bits = 0;
            if (!chip.external) chip.address++;
            else if (chip.count) {chip.head = (chip.head+1) & 15; chip.count--;}
        }
    }
    return val;
}

#define RANOUT  (chip.external && !chip.count)  // True when Speak External has used up all of the FIFO data
// Read an n bit field into dst. If the FIFO ran dry, end the speech and return from the
// caller. Note this expands to several statements, so always brace it inside a loop or if.
#define FIELD(dst, n)   dst = ReadBits(n); if (RANOUT) {EndSpeech(); return;}

// ------------------------------------------------
// Parse one 25ms frame and hand it to the synth
// ------------------------------------------------
static void StepFrame(void)
{
    static const u8 kbits[10] = {5,5,4,4,4,4,4,3,3,3};  // Width in bits of each K1..K10 field
    u32 rep;                                    // Repeat bit: non-zero means keep the previous K indices

    FIELD(chip.frame.energy, 4);
    if (chip.frame.energy == 15) {EndSpeech(); return;}
    if (chip.frame.energy != 0)
    {
        FIELD(rep, 1);
        FIELD(chip.frame.pitch, 6);
        if (!rep)
        {
            int num = chip.frame.pitch ? 10 : 4;  // K fields present: 10 voiced, 4 unvoiced
            for (int i=0; i<num; i++) {FIELD(chip.frame.k[i], kbits[i]);}  // i: coefficient number
        }
    }
    PushFrame();
}

// ------------------------------------------------------------------------------------
// Stop speaking. Frames already queued are left for the synth to play out, followed
// by the ramp down frame pushed by EndSpeech()
// ------------------------------------------------------------------------------------
void tms5200_reset(void)
{
    EndSpeech();
    chip.count = chip.bits = chip.head = 0;
}

// ------------------------------------------------------------------------------------
// Speak from ROM. 'address' is the byte address in the speech ROM to start from
// ------------------------------------------------------------------------------------
void tms5200_speak(u32 address)
{
    chip.address = address;
    chip.bits = chip.count = 0;
    chip.external = 0;
    StartSpeech();
}

// ------------------------------------------------------------------------------------
// Speak External. Empties the FIFO. Speech does not start until enough data arrives
// ------------------------------------------------------------------------------------
void tms5200_speak_external(void)
{
    chip.head = chip.count = chip.bits = 0;
    chip.talking = 0;
    chip.external = 1;
}

// ------------------------------------------------------------------------------------
// Accept one byte of Speak External 'data' from the CPU
// ------------------------------------------------------------------------------------
void tms5200_fifo_write(u8 data)
{
    // A real console is stalled on a full FIFO... we make room by running a frame early
    while (chip.talking && (chip.count >= 16)) StepFrame();
    if (!chip.external || (chip.count >= 16)) return;

    chip.fifo[(chip.head + chip.count) & 15] = data;
    chip.count++;

    if (!chip.talking && (chip.count > 8)) StartSpeech();   // 9th byte starts speech
}

// ------------------------------------------------------------------------------------
// Status byte: TS = Talk Status, BL = Buffer Low (half empty), BE = Buffer Empty
// ------------------------------------------------------------------------------------
u8 tms5200_status(void)
{
    u8 status = chip.talking ? 0x80 : 0x00;     // Result being built up, bit 7 = TS
    if (chip.count <= 8) status |= 0x40;                // BL
    if (chip.count == 0) status |= 0x20;                // BE
    return status;
}

// Simple accessors for the chip side state
u8  tms5200_external(void) {return chip.external;}
u8  tms5200_talking(void)  {return chip.talking;}
u32 tms5200_address(void)  {return chip.address;}

// ------------------------------------------------------------------------------------
// Called every emulated scanline: one frame each 200/8000 seconds of TI time.
// 'lines_per_sec' is the scanline rate (lines per TV frame * 50 or 60).
// ------------------------------------------------------------------------------------
void tms5200_scanline(u32 lines_per_sec)
{
    if (!chip.talking) return;
    chip.clock += 8000;
    if (chip.clock >= (200 * lines_per_sec))
    {
        chip.clock -= (200 * lines_per_sec);
        StepFrame();
    }
}

// ------------------------------------------------------------------------------------
// Synth side
// ------------------------------------------------------------------------------------
// Load the next target frame and decide whether to interpolate toward it
static void NextFrame(void)
{
    u32 pending = qHead - qTail;                // Frames waiting in the queue

    // Finished the previous frame: its voicing becomes the 'old' voicing
    syn.oldSilent   = (syn.target.energy == 0);
    syn.oldUnvoiced = (syn.target.pitch == 0);

    if (pending)
    {
        // Note: a skipped frame may carry the 'start' flag, which is then lost
        while (pending > 4) {qTail++; pending--;}   // Don't let latency pile up
        syn.target = queue[qTail & (QSIZE-1)];
        qTail++;
    }
    else syn.target.energy = 0;     // Underrun: fade out

    if (syn.target.start)
    {
        syn.energy = syn.pitch = syn.prevEnergy = 0;
        memset(syn.k, 0, sizeof(syn.k));
        memset(syn.x, 0, sizeof(syn.x));
        syn.oldSilent = syn.oldUnvoiced = 1;
        syn.pitchCount = 0;
    }

    u8 silent   = (syn.target.energy == 0);     // New frame is silent (energy index 0)
    u8 unvoiced = (syn.target.pitch == 0);      // New frame is unvoiced (pitch index 0)
    syn.inhibit = (syn.oldUnvoiced != unvoiced) || (syn.oldSilent && !silent) || (syn.oldUnvoiced && silent);
    syn.ip = 1;                                 // Start the new frame at the first interpolation period
}

// ------------------------------------------------------------------------------------
// Move the current values part of the way to the target, once per interpolation period.
// Each step adds (target - current) >> shift, and ip 0 (shift 0) lands on the target.
// ------------------------------------------------------------------------------------
static void Interpolate(void)
{
    static const u8 shift[8] = {0,3,3,3,2,2,1,1};  // Right shift used for each value of ip
    if (syn.inhibit && syn.ip) return;
    int s = shift[syn.ip];                      // Shift for this period

    syn.energy += (kEnergy[syn.target.energy] - syn.energy) >> s;
    syn.pitch  += (kPitch[syn.target.pitch]   - syn.pitch)  >> s;
    for (int i=0; i<10; i++)                    // i: coefficient number
    {
        if ((i >= 4) && (syn.target.pitch == 0)) syn.k[i] = 0;
        else syn.k[i] += (kK[i][syn.target.k[i]] - syn.k[i]) >> s;
    }
}

// ------------------------------------------------------------------------------------
// Fixed point math matching the chip's multiplier, including its overflow behavior.
// WRAP14 wraps v to 14 bits plus sign (-16384..16383). MMUL multiplies coefficient 'a'
// (512 = 1.0) by sample 'b'.
// ------------------------------------------------------------------------------------
#define WRAP14(v)       ((s32)((u32)(v) << 17) >> 17)
#define MMUL(a, b)      (((a) * WRAP14(b)) >> 9)

// ------------------------------------------------------------------------------------
// Generate one 8kHz sample, returned as signed 16 bit (-32768..32752)
// ------------------------------------------------------------------------------------
ITCM_CODE __attribute__ ((noinline)) static s32 Sample(void)
{
    s32 excite, u;                              // excite: input to the filter (noise or chirp)
                                                // u:      signal as it passes through the lattice stages

    if (syn.samp == 0) Interpolate();

    // The voicing of the old frame applies until the last interpolation period
    u8 unvoiced = syn.ip ? syn.oldUnvoiced : (syn.target.pitch == 0);  // Selects noise (1) or chirp (0) for this sample

    syn.rng = (syn.rng << 1) | (((syn.rng >> 12) ^ (syn.rng >> 3) ^ (syn.rng >> 2) ^ syn.rng) & 1);  // Clock the LFSR (taps at bits 12, 3, 2 and 0)
    if (unvoiced) excite = (syn.rng & 1) ? -64 : 64;
    else          excite = (s8)kChirp[syn.pitchCount < 51 ? syn.pitchCount : 51];

    // 10 stage lattice filter
    u = MMUL(syn.prevEnergy, excite * 64);
    for (int i=9; i>=0; i--)                    // i: lattice stage, last to first
    {
        u -= MMUL(syn.k[i], syn.x[i]);
        if (i < 9) syn.x[i+1] = syn.x[i] + MMUL(syn.k[i], u);
    }
    syn.x[0] = u;
    syn.prevEnergy = syn.energy;

    if (++syn.pitchCount >= syn.pitch) syn.pitchCount = 0;

    if (++syn.samp == 25)   // 8 interpolation periods of 25 samples
    {
        syn.samp = 0;
        if (syn.ip == 0)
        {
            if (((syn.target.energy == 0) || (syn.target.energy == 15)) && (qHead == qTail)) syn.active = 0;
            else NextFrame();
        }
        else
        {
            syn.ip = (syn.ip + 1) & 7;
            if ((syn.ip == 0) && syn.inhibit) syn.pitchCount = 0;
        }
    }

    u = WRAP14(u);
    if (u >  2047) u =  2047;
    if (u < -2048) u = -2048;
    return u * 16;
}

// ------------------------------------------------------------------------------------
// Add speech into the 27965Hz stereo stream, up-sampling from 8kHz. The rate must match
// sample_rate in DS99.c or the speech will play at the wrong pitch.
//
// Resample the 8kHz synth output to the DS stream rate with linear interpolation and
// add it to what is already in 'dest' (interleaved left/right). 'frames' is the number
// of stereo pairs. Speech is mixed at half amplitude to leave headroom for the PSG.
// ------------------------------------------------------------------------------------
void tms5200_mix(s16 *dest, int frames)
{
    if (!syn.active)
    {
        u32 pending = qHead - qTail;            // Frames waiting in the queue
        if (!pending) return;                       // Silent: costs nothing
        u8 newest = queue[(qHead-1) & (QSIZE-1)].energy;  // Energy index of the last frame pushed. A stop frame
                                                          // (15) means no more are coming, so start right away
        if ((pending < 2) && (newest != 15)) return;    // Small pre-buffer against jitter
        memset(&syn, 0, sizeof(syn));
        syn.rng = 0x1FFF;
        syn.active = 1;
        NextFrame();
    }

    while (frames--)
    {
        syn.phase += (8000 << 16) / 27965;      // Advance by 8000/27965 of a sample
        if (syn.phase >= 0x10000)
        {
            syn.phase -= 0x10000;
            syn.s0 = syn.s1;
            syn.s1 = syn.active ? Sample() : 0;
        }
        s32 out = (syn.s0 + (((syn.s1 - syn.s0) * (s32)(syn.phase >> 4)) >> 12)) >> 1;  // Interpolated sample at half volume
        for (int c=0; c<2; c++)                 // c: channel, 0 = left, 1 = right
        {
            s32 v = dest[c] + out;              // Mixed result, clipped to 16 bits below
            if (v >  32767) v =  32767;
            if (v < -32768) v = -32768;
            dest[c] = v;
        }
        dest += 2;
    }
}

// ------------------------------------------------------------------------------------
// Save complete TMS5200 state
// 'buffer' must hold TMS5200_STATE_SIZE bytes. Layout: chip, queue, qHead, qTail, syn.
// Note: saveload.c does not currently call this or restore, it just resets the chip.
// Caller must ensure the audio mixer and emulation are not running concurrently.
// SPEECH_ROM[] is not included (it is assumed to remain loaded).
// ------------------------------------------------------------------------------------
void tms5200_save_state(void *buffer)
{
    u8 *p = (u8 *)buffer;                       // Current position in the caller's buffer
    u32 head = qHead;                           // Plain copy of the volatile qHead
    u32 tail = qTail;                           // Plain copy of the volatile qTail

    memcpy(p, &chip, sizeof(chip));
    p += sizeof(chip);

    memcpy(p, queue, sizeof(queue));
    p += sizeof(queue);

    memcpy(p, &head, sizeof(head));
    p += sizeof(head);

    memcpy(p, &tail, sizeof(tail));
    p += sizeof(tail);

    memcpy(p, &syn, sizeof(syn));
}


// ------------------------------------------------------------------------------------
// Restore complete TMS5200 state
// ------------------------------------------------------------------------------------
void tms5200_restore_state(void *buffer)
{
    const u8 *p = (const u8 *)buffer;           // Current position in the caller's buffer
    u32 head, tail;                             // Temporaries for the volatile queue counters

    memcpy(&chip, p, sizeof(chip));
    p += sizeof(chip);

    memcpy(queue, p, sizeof(queue));
    p += sizeof(queue);

    memcpy(&head, p, sizeof(head));
    p += sizeof(head);

    memcpy(&tail, p, sizeof(tail));
    p += sizeof(tail);

    qHead = head;
    qTail = tail;

    memcpy(&syn, p, sizeof(syn));
}

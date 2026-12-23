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
#include "tms5200.h"

#define QSIZE   8           // Frame queue (power of 2)

typedef struct
{
    u8 energy, pitch, k[10];    // Table indices
    u8 start;                   // First frame of a new phrase
} Frame_t;

u8 SpeechROM[SPEECH_ROM_SIZE];

static struct               // Chip side
{
    u8  fifo[16];
    u8  head, count, bits;  // bits = bits already used from the head byte
    u8  external, talking;
    u32 address;            // ROM byte address
    u32 clock;
    Frame_t frame;          // Indices persist across repeat/silence frames
} chip;

static Frame_t queue[QSIZE];
static volatile u32 qHead, qTail;   // Single producer (emulation), single consumer (mixer)

static struct               // Synth side
{
    s32 energy, pitch, k[10];
    s32 prevEnergy;
    s32 x[10];
    Frame_t target;
    u16 rng, pitchCount;
    u8  active, ip, samp, inhibit;
    u8  oldSilent, oldUnvoiced;
    u32 phase;
    s32 s0, s1;
} syn;

// ------------------------------------------------------------------------------------
// Chip side
// ------------------------------------------------------------------------------------
static void PushFrame(void)
{
    if ((qHead - qTail) >= QSIZE) return;   // Audio is way behind... drop it
    queue[qHead & (QSIZE-1)] = chip.frame;
    chip.frame.start = 0;
    qHead++;
}

static void EndSpeech(void)
{
    if (!chip.talking && !chip.external) return;
    if (chip.talking) {chip.frame.energy = 15; PushFrame();}   // Ramp down to silence
    chip.talking = chip.external = 0;
    chip.count = chip.bits = chip.head = 0;
}

static void StartSpeech(void)
{
    static const u8 idleK[10] = {0,0,0,0, 15,15,15, 7,7,7};
    chip.frame.energy = chip.frame.pitch = 0;
    memcpy(chip.frame.k, idleK, sizeof(idleK));
    chip.frame.start = 1;
    chip.talking = 1;
    chip.clock = 100 * 15720;   // First frame about half a frame from now
}

// ------------------------------------------------------------------------------------
// Bits are consumed LSB first from each byte, and fields arrive MSB first
// ------------------------------------------------------------------------------------
static u32 ReadBits(int n)
{
    u32 val = 0;
    while (n--)
    {
        u32 byte = 0;
        if (!chip.external)
        {
            byte = (chip.address < SPEECH_ROM_SIZE) ? SpeechROM[chip.address] : 0xFF;  // 0xFF = stop code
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

#define RANOUT  (chip.external && !chip.count)
#define FIELD(dst, n)   dst = ReadBits(n); if (RANOUT) {EndSpeech(); return;}

// Parse one 25ms frame and hand it to the synth
static void StepFrame(void)
{
    static const u8 kbits[10] = {5,5,4,4,4,4,4,3,3,3};
    u32 rep;

    FIELD(chip.frame.energy, 4);
    if (chip.frame.energy == 15) {EndSpeech(); return;}
    if (chip.frame.energy != 0)
    {
        FIELD(rep, 1);
        FIELD(chip.frame.pitch, 6);
        if (!rep)
        {
            int num = chip.frame.pitch ? 10 : 4;    // Unvoiced frames only send K1-K4
            for (int i=0; i<num; i++) {FIELD(chip.frame.k[i], kbits[i]);}
        }
    }
    PushFrame();
}

void tms5200_reset(void)
{
    EndSpeech();
    chip.count = chip.bits = chip.head = 0;
}

void tms5200_speak(u32 address)
{
    chip.address = address;
    chip.bits = chip.count = 0;
    chip.external = 0;
    StartSpeech();
}

void tms5200_speak_external(void)
{
    chip.head = chip.count = chip.bits = 0;
    chip.talking = 0;
    chip.external = 1;
}

void tms5200_fifo_write(u8 data)
{
    // A real console is stalled on a full FIFO... we make room by running a frame early
    while (chip.talking && (chip.count >= 16)) StepFrame();
    if (!chip.external || (chip.count >= 16)) return;

    chip.fifo[(chip.head + chip.count) & 15] = data;
    chip.count++;

    if (!chip.talking && (chip.count > 8)) StartSpeech();   // 9th byte starts speech
}

u8 tms5200_status(void)
{
    u8 status = chip.talking ? 0x80 : 0x00;             // TS
    if (chip.count <= 8) status |= 0x40;                // BL
    if (chip.count == 0) status |= 0x20;                // BE
    return status;
}

u8  tms5200_external(void) {return chip.external;}
u8  tms5200_talking(void)  {return chip.talking;}
u32 tms5200_address(void)  {return chip.address;}

// ------------------------------------------------------------------------------------
// Called every emulated scanline: one frame each 200/8000 seconds of TI time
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
static void NextFrame(void)
{
    u32 pending = qHead - qTail;

    // Finished the previous frame: its voicing becomes the 'old' voicing
    syn.oldSilent   = (syn.target.energy == 0);
    syn.oldUnvoiced = (syn.target.pitch == 0);

    if (pending)
    {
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

    u8 silent   = (syn.target.energy == 0);
    u8 unvoiced = (syn.target.pitch == 0);
    syn.inhibit = (syn.oldUnvoiced != unvoiced) || (syn.oldSilent && !silent) || (syn.oldUnvoiced && silent);
    syn.ip = 1;
}

static void Interpolate(void)
{
    static const u8 shift[8] = {0,3,3,3,2,2,1,1};
    if (syn.inhibit && syn.ip) return;
    int s = shift[syn.ip];

    syn.energy += (kEnergy[syn.target.energy] - syn.energy) >> s;
    syn.pitch  += (kPitch[syn.target.pitch]   - syn.pitch)  >> s;
    for (int i=0; i<10; i++)
    {
        if ((i >= 4) && (syn.target.pitch == 0)) syn.k[i] = 0;
        else syn.k[i] += (kK[i][syn.target.k[i]] - syn.k[i]) >> s;
    }
}

#define WRAP14(v)       ((s32)((u32)(v) << 17) >> 17)
#define MMUL(a, b)      (((a) * WRAP14(b)) >> 9)

static s32 Sample(void)
{
    s32 excite, u;

    if (syn.samp == 0) Interpolate();

    // The voicing of the old frame applies until the last interpolation period
    u8 unvoiced = syn.ip ? syn.oldUnvoiced : (syn.target.pitch == 0);

    syn.rng = (syn.rng << 1) | (((syn.rng >> 12) ^ (syn.rng >> 3) ^ (syn.rng >> 2) ^ syn.rng) & 1);
    if (unvoiced) excite = (syn.rng & 1) ? -64 : 64;
    else          excite = (s8)kChirp[syn.pitchCount < 51 ? syn.pitchCount : 51];

    // 10 stage lattice filter
    u = MMUL(syn.prevEnergy, excite * 64);
    for (int i=9; i>=0; i--)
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

// Add speech into the 27965Hz stereo stream, up-sampling from 8kHz
void tms5200_mix(s16 *dest, int frames)
{
    if (!syn.active)
    {
        u32 pending = qHead - qTail;
        if (!pending) return;                       // Silent: costs nothing
        u8 newest = queue[(qHead-1) & (QSIZE-1)].energy;
        if ((pending < 2) && (newest != 15)) return;    // Small pre-buffer against jitter
        memset(&syn, 0, sizeof(syn));
        syn.rng = 0x1FFF;
        syn.active = 1;
        NextFrame();
    }

    while (frames--)
    {
        syn.phase += (8000 << 16) / 27965;
        if (syn.phase >= 0x10000)
        {
            syn.phase -= 0x10000;
            syn.s0 = syn.s1;
            syn.s1 = syn.active ? Sample() : 0;
        }
        s32 out = (syn.s0 + (((syn.s1 - syn.s0) * (s32)(syn.phase >> 4)) >> 12)) >> 1;
        for (int c=0; c<2; c++)
        {
            s32 v = dest[c] + out;
            if (v >  32767) v =  32767;
            if (v < -32768) v = -32768;
            dest[c] = v;
        }
        dest += 2;
    }
}

// ------------------------------------------------------------------------------------
// Save complete TMS5200 state
// Caller must ensure the audio mixer and emulation are not running concurrently.
// SpeechROM is not included (it is assumed to remain loaded).
// ------------------------------------------------------------------------------------
void tms5200_save_state(void *buffer)
{
    u8 *p = (u8 *)buffer;
    u32 head = qHead;
    u32 tail = qTail;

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
    const u8 *p = (const u8 *)buffer;
    u32 head, tail;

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

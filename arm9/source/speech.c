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
#include <nds.h>
#include <stdio.h>
#include <string.h>

#include "DS99.h"
#include "DS99mngt.h"
#include "DS99_utils.h"
#include "speech.h"
#include "tms5200.h"
#include "speech_vocab.h"

// The CPU facing side of the TI Speech Synthesizer: command decode and reads.
// The chip itself lives in tms5200.c

Speech_t Speech __attribute__((section(".dtcm")));
static u8 bSpeechRomLoaded = 0;

void SpeechLoadROM(void)
{
    static const char *paths[] = {"/roms/bios/spchrom.bin", "/roms/ti99/spchrom.bin", "spchrom.bin"};
    FILE *fp = NULL;

    memset(SpeechROM, 0x00, sizeof(SpeechROM));
    for (int i=0; (i<3) && !fp; i++) fp = fopen(paths[i], "rb");
    bSpeechRomLoaded = (fp != NULL);
    if (fp)
    {
        fread(SpeechROM, 1, sizeof(SpeechROM), fp);
        fclose(fp);
    }
    else 
    {
        memcpy(SpeechROM, DummySpeechROM, sizeof(DummySpeechROM));
    }
}

void SpeechDataWrite(u8 data)
{
    if (myConfig.sounddriver == 1) return; // Check if the Speech Module is disabled...

    if (tms5200_external()) // Speak External in progress: everything is data
    {
        tms5200_fifo_write(data);
        return;
    }

    u8 command = data & 0x70;
    if (command != 0x40) Speech.nibble = 0;

    switch (command)
    {
        case 0x70:  // Reset
            tms5200_reset();
            Speech.speechState = SS_IDLE;
            Speech.speechAddress = 0;
            break;

        case 0x40:  // Load Address - one nibble at a time, least significant first
            if (tms5200_talking()) break;
            if (Speech.nibble == 0) Speech.speechAddress = 0;
            if (Speech.nibble < 5) Speech.speechAddress |= (u32)(data & 0x0F) << (4 * Speech.nibble++);
            break;

        case 0x10:  // Read Byte
            if (tms5200_talking()) break;
            {
                u32 addr = Speech.speechAddress & 0x3FFFF;
                Speech.speechData = (addr < SPEECH_ROM_SIZE) ? SpeechROM[addr] : 0;
                Speech.speechAddress++;
                Speech.speechState = SS_READDATA;
            }
            break;

        case 0x50:  // Speak from ROM
            if (bSpeechRomLoaded) tms5200_speak(Speech.speechAddress & 0x3FFFF);
            break;

        case 0x60:  // Speak External
            tms5200_speak_external();
            break;

        default:    // Read-and-Branch not yet supported
            break;
    }
}

// Status byte, unless a Read Byte command was just issued
u8 SpeechDataRead(void)
{
    // Check if the speech module is not attached - just return FF in that case...
    if (myConfig.sounddriver == 1) return 0xFF;

    if (Speech.speechState == SS_READDATA)
    {
        Speech.speechState = SS_IDLE;
        return Speech.speechData;
    }

    return tms5200_status();
}

// Called when the TI is reset
void SpeechInit(void)
{
    tms5200_reset();
    memset(&Speech, 0x00, sizeof(Speech));
    Speech.speechState = SS_IDLE;
}

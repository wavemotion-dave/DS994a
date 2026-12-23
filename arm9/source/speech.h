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
#ifndef _SPEECH_H_
#define _SPEECH_H_

enum SPEECH_STATE
{
    SS_IDLE,
    SS_READDATA,
};

// This goes into the .sav file - kept at 16 bytes so older save states still load
typedef struct
{
    u8  speechState;
    u8  speechData;
    u8  nibble;             // Load Address nibble count
    u8  spare;
    u32 speechAddress;
    u32 reserved[2];
} Speech_t;

extern Speech_t Speech;

extern void SpeechDataWrite(u8 data);
extern u8   SpeechDataRead(void);
extern void SpeechInit(void);
extern void SpeechLoadROM(void);

#endif

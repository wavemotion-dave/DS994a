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
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fat.h>
#include <dirent.h>

#include "printf.h"
#include "DS99.h"
#include "CRC32.h"
#include "cpu/tms9900/tms9901.h"
#include "cpu/tms9900/tms9900.h"
#include "DS99mngt.h"
#include "DS99_utils.h"
#include "SAMS.h"
#include "tms5200.h"
#include "disk.h"
#include "pcode.h"
#include "speech.h"
#include "tms5200.h"
#include "lzav.h"

#define TI_SAVE_VER   0x000D        // Change this if the basic format of the .sav file changes. Invalidates older .sav files.

/*********************************************************************************
 * Save the current state - save everything we need to a single .sav file.
 ********************************************************************************/
u8  spare[512] = {0x00};    // We keep some spare bytes so we can use them in the future without changing the structure

static Media_t savedMedia[MEDIA_MAX];

u8 CompressBuffer[128*1024];    // 128K compression buffer... big enough to handle save data.
uint32_t ht[4096];              // 16 KiB hash-table, 32-bit aligned. One copy for lzav use.

static char szFile[MAX_FILENAME_LEN];
extern char tmpBuf[];

void MakeSaveFilename(char *filename)
{
    sprintf(filename,"sav/%s", gpFic[ucGameAct].szName);
    int len = strlen(filename);
    if (filename[len-3] == '.') // In case of .sg or .sc
    {
      filename[len-2] = 's';
      filename[len-1] = 'a';
      filename[len-0] = 'v';
      filename[len+1] = 0;
    }
    else
    {
      filename[len-3] = 's';
      filename[len-2] = 'a';
      filename[len-1] = 'v';
    }
}

void TI99SaveState() 
{
  u32 retVal;
  long pSvg;

  strcpy(tmpBuf,"SAVING...");
  DS_Print(12,0,0,tmpBuf);

  // Change into the last known ROMs directory
  chdir(currentDirROMs);
    
  // Init filename = romname and SAV in place of ROM
  DIR* dir = opendir("sav");
  if (dir) closedir(dir);    // Directory exists... close it out and move on.
  else mkdir("sav", 0777);   // Otherwise create the directory...
  
  MakeSaveFilename(szFile);

  FILE *handle = fopen(szFile, "wb+");  
  if (handle != NULL) 
  {
    // We re-use a 64K chunk of the cart buffer... and restore it later...
    u8 *MemCache = SharedMemBuffer + ((512-64)*1024);
    ARM9_MemCopy((u8*)0x06880000, MemCache, 0x10000);

    // Write Version
    u16 save_ver = TI_SAVE_VER;
    retVal = fwrite(&save_ver, sizeof(u16), 1, handle);
    
    // Save what is currently in the cart and disk slots...
    if (retVal) retVal = fwrite(myMedia,  sizeof(myMedia), 1, handle);
    
    // Write TMS9900 CPU and TMS9901 IO handling memory
    if (retVal) retVal = fwrite(&tms9900, sizeof(tms9900), 1, handle);
    if (retVal) retVal = fwrite(&tms9901, sizeof(tms9901), 1, handle);
      
    // Write SAMS memory indexes
    if (retVal) retVal = fwrite(&theSAMS, sizeof(theSAMS),1, handle); 
      
    // Save TI Memory that might possibly be volatile (anywhere RAM can be located)
    ARM9_MemFill32(MemCache, 0x00000000, 0x10000);
    ARM9_MemCopy(MemCache + 0x0000, MemCPU+0x2000, 0x2000);   // Low RAM area
    ARM9_MemCopy(MemCache + 0x2000, MemCPU+0x6000, 0x2000);   // Could be 'Super Space' cart with RAM
    ARM9_MemCopy(MemCache + 0x4000, MemCPU+0xA000, 0x6000);   // Upper RAM area
    ARM9_MemCopy(MemCache + 0xA000, MemCPU+0x8000,  0x400);   // Main RAM with mirrors
    
    // MemCache[] now contains all of our volatile main RAM areas... write it compressed.
    int max_len = lzav_compress_bound(0x10000);
    int comp_len = lzav_compress_default(MemCache, CompressBuffer, 0x10000, max_len);
    
    if (retVal) retVal = fwrite(&comp_len,         sizeof(comp_len),  1, handle);
    if (retVal) retVal = fwrite(CompressBuffer,    comp_len,          1, handle);

    // Save the Memory Types for each region of memory
    if (retVal) retVal = fwrite(MemType, sizeof(MemType), 1, handle);     
      
    // A few frame counters and sundry other useful bits of info
    if (retVal) retVal = fwrite(&emuActFrames, sizeof(emuActFrames), 1, handle); 
    if (retVal) retVal = fwrite(&timingFrames, sizeof(timingFrames), 1, handle); 
    if (retVal) retVal = fwrite(&alpha_lock,   sizeof(alpha_lock),   1, handle);     
      
    // Save VDP stuff...
    if (retVal) retVal = fwrite(VDP,            sizeof(VDP),            1, handle); 
    if (retVal) retVal = fwrite(&VDPCtrlLatch,  sizeof(VDPCtrlLatch),   1, handle); 
    if (retVal) retVal = fwrite(&VDPStatus,     sizeof(VDPStatus),      1, handle); 
    if (retVal) retVal = fwrite(&FGColor,       sizeof(FGColor),        1, handle); 
    if (retVal) retVal = fwrite(&BGColor,       sizeof(BGColor),        1, handle); 
    if (retVal) retVal = fwrite(&OH,            sizeof(OH),             1, handle); 
    if (retVal) retVal = fwrite(&IH,            sizeof(IH),             1, handle);       
    if (retVal) retVal = fwrite(&ScrMode,       sizeof(ScrMode),        1, handle); 
    if (retVal) retVal = fwrite(&VDPDlatch,     sizeof(VDPDlatch),      1, handle); 
    if (retVal) retVal = fwrite(&VAddr,         sizeof(VAddr),          1, handle); 
    if (retVal) retVal = fwrite(&CurLine,       sizeof(CurLine),        1, handle); 
    if (retVal) retVal = fwrite(&ColTabM,       sizeof(ColTabM),        1, handle); 
    if (retVal) retVal = fwrite(&ChrGenM,       sizeof(ChrGenM),        1, handle); 

    // Compress down the 16K VRAM area to save some space...
    comp_len = lzav_compress_default(VDP_Memory, CompressBuffer, 0x4000, max_len );    
    if (retVal) retVal = fwrite(&comp_len,       sizeof(comp_len),      1, handle);
    if (retVal) retVal = fwrite(CompressBuffer,  comp_len,              1, handle);
    
    pSvg = ChrGen-VDP_Memory;
    if (retVal) retVal = fwrite(&pSvg, sizeof(pSvg),1, handle); 
    pSvg = ChrTab-VDP_Memory;
    if (retVal) retVal = fwrite(&pSvg, sizeof(pSvg),1, handle); 
    pSvg = ColTab-VDP_Memory;
    if (retVal) retVal = fwrite(&pSvg, sizeof(pSvg),1, handle); 
    pSvg = SprGen-VDP_Memory;
    if (retVal) retVal = fwrite(&pSvg, sizeof(pSvg),1, handle); 
    pSvg = SprTab-VDP_Memory;
    if (retVal) retVal = fwrite(&pSvg, sizeof(pSvg),1, handle); 

    // Write PSG sound chips...
    if (retVal) retVal = fwrite(&snti99, sizeof(snti99),1, handle); 
    
    // Write Speech Synth state...
    if (retVal) retVal = fwrite(&Speech, sizeof(Speech),1, handle);

    // Some high-level DISK stuff...
    if (retVal) retVal = fwrite(TICC_REG,               sizeof(TICC_REG),1, handle); 
    if (retVal) retVal = fwrite(&TICC_DIR,              sizeof(TICC_DIR),1, handle); 
    if (retVal) retVal = fwrite(&bDiskDeviceInstalled,  sizeof(bDiskDeviceInstalled),1, handle); 
    if (retVal) retVal = fwrite(&diskSideSelected,      sizeof(diskSideSelected),1, handle); 
    if (retVal) retVal = fwrite(&driveSelected,         sizeof(driveSelected),1, handle); 
    if (retVal) retVal = fwrite(&motorOn,               sizeof(motorOn),1, handle); 

    // Some p-code state vars...
    if (retVal) retVal = fwrite(&pCodeEmulation,        sizeof(pCodeEmulation),1, handle); 
    if (retVal) retVal = fwrite(&pcode_bank,            sizeof(pcode_bank),1, handle); 
    if (retVal) retVal = fwrite(&pcode_visible,         sizeof(pcode_visible),1, handle); 
    if (retVal) retVal = fwrite(&pcode_gromWriteLoHi,   sizeof(pcode_gromWriteLoHi),1, handle); 
    if (retVal) retVal = fwrite(&pcode_gromReadLoHi,    sizeof(pcode_gromReadLoHi),1, handle); 
    if (retVal) retVal = fwrite(&pcode_gromAddress,     sizeof(pcode_gromAddress),1, handle); 

    // Some spare memory we can eat into...
    if (retVal) retVal = fwrite(&spare, 512,1, handle); 
    
    // ---------------------------------------------------------------------------------
    // SAMS memory is huge (1+MB) so we compress in 64K chunks... A SAMS bank is 4K
    // so we simply compress 16 banks at a time. This is fast enough and saves space.
    // ---------------------------------------------------------------------------------
    if (myConfig.machineType >= MACH_TYPE_SAMS_1MB)
    {
        for (int i=0; i < (theSAMS.numBanks / 16); i++)
        {
            // Compress down this 64K chunk of SAMS memory...
            comp_len = lzav_compress_default(MemSAMS + (i * 0x10000), CompressBuffer, 0x10000, max_len);
            if (retVal) retVal = fwrite(&comp_len,           sizeof(comp_len),  1, handle);
            if (retVal) retVal = fwrite(CompressBuffer,      comp_len,          1, handle);
        }
    }

    if (myConfig.cartType == CART_TYPE_PAGEDCRU)
    {
        if (retVal) retVal = fwrite(&super_bank,       sizeof(super_bank),      1, handle); 
        if (retVal) retVal = fwrite(&cart_cru_shadow,  sizeof(cart_cru_shadow), 1, handle); 
    }
        
    if (myConfig.cartType == CART_TYPE_SUPERCART)
    {
        if (retVal) retVal = fwrite(&super_bank,  sizeof(super_bank),           1, handle); 
        if (retVal) retVal = fwrite(&cart_cru_shadow,  sizeof(cart_cru_shadow), 1, handle); 
        if (retVal) retVal = fwrite(&MemCART[MAX_CART_SIZE-0x8000], 0x8000,     1, handle); 
    }
      
    fclose(handle);
    
    // Restore the memory cache we stole...
    ARM9_MemCopy(MemCache, (u8*)0x06880000, 0x10000);    
      
    if (retVal) 
      strcpy(tmpBuf,"OK ");
    else
      strcpy(tmpBuf,"ERR");
    DS_Print(21,0,0,tmpBuf);
    WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;
    DS_Print(12,0,0,"             "); 
    DisplayStatusLine(true);
  }
  else 
  {
    strcpy(tmpBuf,"Error opening SAV file ...");
  }
}


/*********************************************************************************
 * Load the current state - read everything back from the .sav file.
 ********************************************************************************/
void TI99LoadState() 
{
    u32 retVal;
    long pSvg;

    // Change into the last known ROMs directory
    chdir(currentDirROMs);
    
    // Init filename = romname and .SAV in place of ROM
    MakeSaveFilename(szFile);
    
    FILE* handle = fopen(szFile, "rb"); 
    if (handle != NULL) 
    {
        // We re-use a 64K chunk of the cart buffer... and restore it later...
        u8 *MemCache = SharedMemBuffer + ((512-64)*1024);
        ARM9_MemCopy((u8*)0x06880000, MemCache, 0x10000);
        
        strcpy(tmpBuf,"LOADING...");
        DS_Print(10,0,0,tmpBuf);
       
        // Read Version
        u16 save_ver = 0xBEEF;
        retVal = fread(&save_ver, sizeof(u16), 1, handle);
        
        if (save_ver == TI_SAVE_VER)
        {
            // Restore what is currently in the cart and disk slots...
            if (retVal) retVal = fread(savedMedia, sizeof(savedMedia), 1, handle);
            
            // Restore  TMS9900 CPU and TMS9901 IO handling memory
            if (retVal) retVal = fread(&tms9900, sizeof(tms9900), 1, handle);
            if (retVal) retVal = fread(&tms9901, sizeof(tms9901), 1, handle);
              
            // Restore  SAMS memory indexes
            if (retVal) retVal = fread(&theSAMS, sizeof(theSAMS),1, handle); 
                        
            // Ensure we are pointing to the right cart bank in memory
            tms9900.cartBankPtr = MemCART+tms9900.bankOffset;

            // Read back the volatile memory...
            u32 comp_len = 0;
            if (retVal) retVal = fread(&comp_len,               sizeof(comp_len), 1, handle);
            if (retVal) retVal = fread(CompressBuffer,          comp_len,         1, handle);
            (void)lzav_decompress(CompressBuffer, MemCache, comp_len, 0x10000);            
            
            // Restore TI Memory that might possibly be volatile (anywhere RAM can be located)
            ARM9_MemCopy(MemCPU+0x2000, MemCache + 0x0000, 0x2000);   // Low RAM area
            ARM9_MemCopy(MemCPU+0x6000, MemCache + 0x2000, 0x2000);   // Could be 'Super Space' cart with RAM
            ARM9_MemCopy(MemCPU+0xA000, MemCache + 0x4000, 0x6000);   // Upper RAM area
            ARM9_MemCopy(MemCPU+0x8000, MemCache + 0xA000, 0x400);    // Main RAM with mirrors
    
            // Restore the Memory Types for each region of memory
            if (retVal) retVal = fread(MemType, sizeof(MemType), 1, handle);     
            
            // A few frame counters and other sundry bits of info
            if (retVal) retVal = fread(&emuActFrames, sizeof(emuActFrames), 1, handle); 
            if (retVal) retVal = fread(&timingFrames, sizeof(timingFrames), 1, handle); 
            if (retVal) retVal = fread(&alpha_lock,   sizeof(alpha_lock),   1, handle);
            
            // Load VDP stuff...
            if (retVal) retVal = fread(VDP,             sizeof(VDP),            1, handle); 
            if (retVal) retVal = fread(&VDPCtrlLatch,   sizeof(VDPCtrlLatch),   1, handle); 
            if (retVal) retVal = fread(&VDPStatus,      sizeof(VDPStatus),      1, handle); 
            if (retVal) retVal = fread(&FGColor,        sizeof(FGColor),        1, handle); 
            if (retVal) retVal = fread(&BGColor,        sizeof(BGColor),        1, handle); 
            if (retVal) retVal = fread(&OH,             sizeof(OH),             1, handle); 
            if (retVal) retVal = fread(&IH,             sizeof(IH),             1, handle); 
            if (retVal) retVal = fread(&ScrMode,        sizeof(ScrMode),        1, handle); 
            if (retVal) retVal = fread(&VDPDlatch,      sizeof(VDPDlatch),      1, handle); 
            if (retVal) retVal = fread(&VAddr,          sizeof(VAddr),          1, handle); 
            if (retVal) retVal = fread(&CurLine,        sizeof(CurLine),        1, handle); 
            if (retVal) retVal = fread(&ColTabM,        sizeof(ColTabM),        1, handle); 
            if (retVal) retVal = fread(&ChrGenM,        sizeof(ChrGenM),        1, handle); 
            extern void (*RefreshLine)(u8 uY);      RefreshLine = SCR[ScrMode].Refresh;

            // -----------------------------------------------------------------------
            // Restore VDP RAM memory which was saved in a compressed format
            // -----------------------------------------------------------------------
            if (retVal) retVal = fread(&comp_len,               sizeof(comp_len), 1, handle);
            if (retVal) retVal = fread(CompressBuffer,          comp_len,         1, handle);
            (void)lzav_decompress(CompressBuffer, VDP_Memory, comp_len, sizeof(VDP_Memory));
            
            if (retVal) retVal = fread(&pSvg, sizeof(pSvg),1, handle); 
            ChrGen = pSvg + VDP_Memory;
            if (retVal) retVal = fread(&pSvg, sizeof(pSvg),1, handle); 
            ChrTab = pSvg + VDP_Memory;
            if (retVal) retVal = fread(&pSvg, sizeof(pSvg),1, handle); 
            ColTab = pSvg + VDP_Memory;
            if (retVal) retVal = fread(&pSvg, sizeof(pSvg),1, handle); 
            SprGen = pSvg + VDP_Memory;
            if (retVal) retVal = fread(&pSvg, sizeof(pSvg),1, handle); 
            SprTab = pSvg + VDP_Memory;
            
            // Load PSG Sound Stuff
            if (retVal) retVal = fread(&snti99, sizeof(snti99),1, handle);

            // Load Speech Synth state...
            if (retVal) retVal = fread(&Speech, sizeof(Speech),1, handle);
            tms5200_reset();    // Any phrase in progress is not saved
            
            // Load high-level DISK stuff...
            if (retVal) retVal = fread(TICC_REG,  sizeof(TICC_REG),1, handle); 
            if (retVal) retVal = fread(&TICC_DIR, sizeof(TICC_DIR),1, handle); 
            if (retVal) retVal = fread(&bDiskDeviceInstalled, sizeof(bDiskDeviceInstalled),1, handle); 
            if (retVal) retVal = fread(&diskSideSelected, sizeof(diskSideSelected),1, handle); 
            if (retVal) retVal = fread(&driveSelected, sizeof(driveSelected),1, handle); 
            if (retVal) retVal = fread(&motorOn, sizeof(motorOn),1, handle);
            
            // If the disk drive DSR was installed... put it back into the peripheral memory
            if (bDiskDeviceInstalled)
            {
                ARM9_MemCopy(&MemCPU[0x4000], DISK_DSR, 0x2000);
            }

            // Some p-code state vars...
            if (retVal) retVal = fread(&pCodeEmulation,        sizeof(pCodeEmulation),1, handle); 
            if (retVal) retVal = fread(&pcode_bank,            sizeof(pcode_bank),1, handle); 
            if (retVal) retVal = fread(&pcode_visible,         sizeof(pcode_visible),1, handle); 
            if (retVal) retVal = fread(&pcode_gromWriteLoHi,   sizeof(pcode_gromWriteLoHi),1, handle); 
            if (retVal) retVal = fread(&pcode_gromReadLoHi,    sizeof(pcode_gromReadLoHi),1, handle); 
            if (retVal) retVal = fread(&pcode_gromAddress,     sizeof(pcode_gromAddress),1, handle); 
            
            if (pCodeEmulation && pcode_visible)
            {
                pcode_cru_write(0x1F00 >> 1, 1); // Page in the p-code DSR
            }
            
            // Load spare memory for future use
            if (retVal) retVal = fread(&spare, 512,1, handle);
            
            // ---------------------------------------------------------------------------------
            // SAMS memory is huge (1+MB) so we compress in 64K chunks... A SAMS bank is 4K
            // so we simply compress 16 banks at a time. This is fast enough and saves space.
            // ---------------------------------------------------------------------------------
            if (myConfig.machineType >= MACH_TYPE_SAMS_1MB)
            {
                for (int i=0; i < (theSAMS.numBanks / 16); i++)
                {
                    // Restore this 64K chunk of SAMS memory...
                    if (retVal) retVal = fread(&comp_len,               sizeof(comp_len), 1, handle);
                    if (retVal) retVal = fread(CompressBuffer,          comp_len,         1, handle);
                    (void)lzav_decompress(CompressBuffer, MemSAMS + (i * 0x10000), comp_len, 0x10000);
                }
            }
            
            if (myConfig.cartType == CART_TYPE_SUPERCART)
            {
                if (retVal) retVal = fread(&super_bank,  sizeof(super_bank),            1, handle); 
                if (retVal) retVal = fread(&cart_cru_shadow,  sizeof(cart_cru_shadow),  1, handle); 
                if (retVal) retVal = fread(&MemCART[MAX_CART_SIZE-0x8000], 0x8000,      1, handle); 
            }
            
            if (myConfig.cartType == CART_TYPE_PAGEDCRU)
            {
                if (retVal) retVal = fread(&super_bank,  sizeof(super_bank),            1, handle); 
                if (retVal) retVal = fread(&cart_cru_shadow,  sizeof(cart_cru_shadow),  1, handle); 
            }
            
            fclose(handle);
            
            // Restore the memory cache we stole...
            ARM9_MemCopy(MemCache, (u8*)0x06880000, 0x10000);    

            for (u8 slot = 0; slot < MEDIA_MAX; slot++)    // Never trust strings from a file
            {
                savedMedia[slot].filepath[MAX_FILENAME_LEN-1] = 0;
                savedMedia[slot].currdisk[MAX_FILENAME_LEN-1] = 0;
            }
            MediaRestoreDisks(savedMedia); // Put the media back the way we found it...
           
            // Restore the SAMS memory banks as they were... this should get our memory map back properly
            SAMS_cru_write(0x0000, theSAMS.cruSAMS[0]);
            SAMS_cru_write(0x0001, theSAMS.cruSAMS[1]);            
            
            // Fix up transparency
            if (BGColor)
            {
              u8 r = (u8) ((float) TMS9918A_palette[BGColor*3+0]*0.121568f);
              u8 g = (u8) ((float) TMS9918A_palette[BGColor*3+1]*0.121568f);
              u8 b = (u8) ((float) TMS9918A_palette[BGColor*3+2]*0.121568f);
              BG_PALETTE[0] = RGB15(r,g,b);
            }
            else
            {
               BG_PALETTE[0] = RGB15(0x00,0x00,0x00);
            }
        }
        else retVal = 0;
        
        if (retVal) 
          strcpy(tmpBuf,"OK ");
        else
          strcpy(tmpBuf,"ERR");
         DS_Print(19,0,0,tmpBuf);
        
        WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;
        DS_Print(10,0,0,"              ");  
        DisplayStatusLine(true);
      }
      else
      {
        DS_Print(10,0,0,"NO SAVED GAME");
        WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;WAITVBL;
        DS_Print(10,0,0,"             ");  
      }
}

// End of file

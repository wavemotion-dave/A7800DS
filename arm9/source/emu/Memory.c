// ----------------------------------------------------------------------------
//   ___  ___  ___  ___       ___  ____  ___  _  _
//  /__/ /__/ /  / /__  /__/ /__    /   /_   / |/ /
// /    / \  /__/ ___/ ___/ ___/   /   /__  /    /  emulator
//
// ----------------------------------------------------------------------------
// Copyright 2005 Greg Stanton
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program; if not, write to the Free Software
// Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
// ----------------------------------------------------------------------------
// Memory.cpp
// ----------------------------------------------------------------------------

#include "ProSystem.h"
#include "Memory.h"
#include "Maria.h"
#include "Database.h"


// The fast path in memory_Write() assumes no special-cased register lives in 0x40-0x1FF or 0x1800-0x27FF
#define MEM_FASTSAFE(c) (!(((c) >= 0x40 && (c) < 0x200) || ((c) >= 0x1800 && (c) < 0x2800)))
_Static_assert(MEM_FASTSAFE(INPT0) && MEM_FASTSAFE(INPT1) && MEM_FASTSAFE(INPT2) && MEM_FASTSAFE(INPT3) &&
               MEM_FASTSAFE(INPT4) && MEM_FASTSAFE(INPT5) && MEM_FASTSAFE(BACKGRND) && MEM_FASTSAFE(CHARBASE) &&
               MEM_FASTSAFE(AUDC0) && MEM_FASTSAFE(AUDC1) && MEM_FASTSAFE(AUDF0) && MEM_FASTSAFE(AUDF1) &&
               MEM_FASTSAFE(AUDV0) && MEM_FASTSAFE(AUDV1) && MEM_FASTSAFE(WSYNC) && MEM_FASTSAFE(SWCHA) &&
               MEM_FASTSAFE(SWCHB) && MEM_FASTSAFE(TIM1T | 0x8) && MEM_FASTSAFE(TIM8T | 0x8) &&
               MEM_FASTSAFE(TIM64T | 0x8) && MEM_FASTSAFE(T1024T | 0x8) && MEM_FASTSAFE(TIM1T) &&
               MEM_FASTSAFE(TIM8T) && MEM_FASTSAFE(TIM64T) && MEM_FASTSAFE(T1024T),
               "memory_Write() fast path assumes these registers are outside the RAM pages");

byte  memory_ram[MEMORY_SIZE] ALIGN(32) = {0};

byte  maria_cache[32]           __attribute__((section(".dtcm"))) = {0};
u8    is_memory_writable[256]   __attribute__((section(".dtcm")));

// ----------------------------------------------------------------------------
// Pages where memory_Read() must call memory_Read_Slower():
//   0x02xx = RIOT INTIM/INTFLG (0x284-0x287)   0x04xx = POKEY @450 (0x440-0x47F)
//   0x08xx = POKEY @800                         0x40xx = POKEY @4000
// Every other page is a plain memory_ram[] read.  memory_Read() in Memory.h becomes:
//     if (unlikely(memory_read_slow[address >> 8])) return memory_Read_Slower(address);
//     return memory_ram[address];
// ----------------------------------------------------------------------------
u8    memory_read_slow[256] __attribute__((section(".dtcm"))) = { [0x02]=1, [0x04]=1, [0x08]=1, [0x40]=1 };
u32   snes_bit_pos          __attribute__((section(".dtcm"))) = 0;
u8    bHSC_dirty            __attribute__((section(".dtcm"))) = 0;
u8    bINPTCTRL_locked      __attribute__((section(".dtcm"))) = 0;

// ----------------------------------------------------------------------------
// Reset
// ----------------------------------------------------------------------------
void memory_Reset()
{
    uint index;
    for(index = 0x4000; index < MEMORY_SIZE; index++)
    {
        memory_ram[index] = 0xff;
        is_memory_writable[index >> 8] = 0;
    }
    for(index = 0; index < 0x4000; index++)
    {
        memory_ram[index] = 0x00;
        is_memory_writable[index >> 8] = 1;
    }
    
    memset(maria_cache, 0x00, sizeof(maria_cache));

    bHSC_dirty = 0;
    snes_bit_pos = 0;
    bINPTCTRL_locked = 0;
}


// ----------------------------------------------------------------------------
// Read
// ----------------------------------------------------------------------------
ITCM_CODE byte memory_Read_Slower(word address)
{
    extern u8 write_only_pokey_at_4000;

    if(!memory_read_slow[address >> 8]) return memory_ram[address];   // plain RAM/ROM page caught by the coarse mask

    if((address & 0xFFFC) == 0x284)
    {
        if(address & 0x1)
        {
            byte tmp_byte = memory_ram[INTFLG];
            memory_ram[INTFLG] &= 0x7f;
            return tmp_byte;
        }
        else
        {
            memory_ram[INTFLG] &= 0x7f;
            return memory_ram[INTIM];
        }
    }
    else if(myCartInfo.pokeyType)
    {
        if(myCartInfo.pokeyType == POKEY_AT_4000)
        {
            if(((address & 0xFFF0) == 0x4000) && (!write_only_pokey_at_4000)) return pokey_GetRegister(address);
        }
        else
        {
            // Not quite accurate as it will catch anything from 0x440 to 0x4C0 but that's
            // good enough as nothing else should be mapped in this region except POKEY.
            if((address & 0xFFC0) == 0x440) return pokey_GetRegister(0x4000 | (address & 0xF));
            if((address & 0xFFF0) == 0x800) return pokey_GetRegister(0x4000 | (address & 0xF));
        }
    }
    return memory_ram[address];
}

// ----------------------------------------------------------------------------
// Write
// ----------------------------------------------------------------------------
ITCM_CODE void memory_Write(word address, byte data)
{
    extern u32 bg32, maria_charbase;
    extern u8 bg8;

    // ------------------------------------------------------------------------------------------
    // Fast path for the pages that hold nothing but RAM (and its mirrors):
    //     0x0040-0x00FF zero page   0x0120-0x01FF stack   0x1800-0x27FF main RAM
    // None of these can be hit by POKEY or any TIA/MARIA/RIOT write register, so we can skip
    // the POKEY test, the register switch() and the maria_cache test and do exactly what the
    // generic path would have done.  Anything we don't fully handle falls through unchanged.
    // ------------------------------------------------------------------------------------------
    {
        extern byte banksets_memory[];
        extern u16 banksets_mask;
        u32 page = address >> 8;
        if (page <= 1 || (page - 0x18) <= 0x0F)
        {
            if (is_memory_writable[page])
            {
                if(!(address & banksets_mask)) banksets_memory[address] = data;   // same as the generic path

                if (page == 0)
                {
                    if (address >= 0x40)
                    {
                        memory_ram[address] = data;
                        memory_ram[address | 0x2000] = data;                      // Mirror UP
                        return;
                    }
                    // 0x00-0x3F is TIA/MARIA: generic path below
                }
                else if (page == 1)
                {
                    if (address >= 0x120)                                          // 0x100-0x11F mirrors INPTCTRL: generic path
                    {
                        memory_ram[address] = data;
                        if (address >= 0x140) memory_ram[address | 0x2000] = data; // Mirror UP
                        return;
                    }
                }
                else
                {
                    memory_ram[address] = data;
                    if ((page - 0x20) <= 1 && (address & 0xFF) >= 0x40) memory_ram[address & 0x01FF] = data;  // Mirror DOWN
                    return;
                }
            }
        }
    }

    if(unlikely(myCartInfo.pokeyType))
    {
        if(myCartInfo.pokeyType == POKEY_AT_4000)
        {
            if((address & 0xFFF0) == 0x4000)
            {
                pokey_SetRegister(address, data);
                return;
            }
        }
        else
        {
            // Not quite accurate as it will catch anything from 0x440 to 0x4C0 but that's
            // good enough as nothing else should be mapped in this region except POKEY.
            if((address & 0xFFC0) == 0x440)
            {
                pokey_SetRegister(0x4000 | (address & 0x0F), data);
                return;
            }
            if((address & 0xFFF0) == 0x800) // Pokey @800
            {
                pokey_SetRegister(0x4000 | (address & 0x0F), data);
                return;
            }
        }
    }

    if(is_memory_writable[address >> 8])
    {
        // ---------------------------------------------------------------------------------------
        // If this write would be in normal (non bankset) memory, we need to keep the bankset
        // memory up to date as well... This speeds up processing in Maria for banksets handling.
        // ---------------------------------------------------------------------------------------
        extern byte banksets_memory[];
        extern u16 banksets_mask;
        if(!(address & banksets_mask)) banksets_memory[address] = data;

        if (address & 0xF000) // This will catch anything above 0x1000 (HSC, main RAM and Banking RAM)
        {
            // For banking RAM we need to keep the shadow up to date.
            if ((address & 0xC000) == 0x4000)
            {
                extern u8 * shadow_ram;
                shadow_ram[address] = data;

                if(myCartInfo.cardtype == CARTRIDGE_TYPE_FRACTALUS)
                {
                    // Special EXRAM/A8 handling... mirror ram
                    memory_ram[address ^ 0x0100] = data;
                }
                memory_ram[address] = data;
                return;
            }
            else if (address < 0x1800) // HSC RAM - set the dirty bit so we persist the .hsc file in the main loop
            {
                if (memory_ram[address] != data) // Only if the data is actually changed...
                {
                    memory_ram[address] = data;
                    if(address != 0x1007 && (address < 0x17FA)) // Don't count the 'function' address nor the temp score...
                    {
                        bHSC_dirty = 1;
                    }
                }
                return;
            }
        }
        else // Below 0x1000
        {
            if((address & 0xFFE0) == 0x460) return; // XM/Yamaha is mapped into 460 - 47F... do not respond to it as we are not XM capable (yet)
            
            // ---------------------------------------------------------------------
            // Until we are 'locked' into a mode, address range 0x00 to 0x1f
            // (overlapping the TIA) will respond as write-only register INPTCTRL
            // ---------------------------------------------------------------------
            if((address & 0xFCFF) <= 0x1f)
            {
                if(!bINPTCTRL_locked)
                {
                    if(data & 0x04) cartridge_Store();
                    else bios_Store();
                }
                if(data & 0x01) bINPTCTRL_locked = 1;
            }
        }

        switch(address)
        {
            case INPT0:
                break;
            case INPT1:
                break;
            case INPT2:
                break;
            case INPT3:
                break;
            case INPT4:
                break;
            case INPT5:
                break;
            case BACKGRND:
                memory_ram[BACKGRND] = data;
                bg8 = data;
                bg32 = data | (data << 8) | (data << 16) | (data << 24);
                break;
            case CHARBASE:
                memory_ram[CHARBASE] = data;
                maria_charbase = data;
                break;
            case AUDC0:
                tia_audc[0] = data & 15;
                tia_MemoryChannel(0);
                break;
            case AUDC1:
                tia_audc[1] = data & 15;
                tia_MemoryChannel(1);
                break;
            case AUDF0:
                tia_audf[0] = data & 31;
                tia_MemoryChannel(0);
                break;
            case AUDF1:
                tia_audf[1] = data & 31;
                tia_MemoryChannel(1);
                break;
            case AUDV0:
                tia_audv[0] = (data & 15) << 2;
                tia_MemoryChannel(0);
                break;
            case AUDV1:
                tia_audv[1] = (data & 15) << 2;
                tia_MemoryChannel(1);
                break;
            case WSYNC:
                memory_ram[WSYNC] = true;
                riot_and_wsync |= 0x01;
                break;
            case SWCHB:
                /*gdement:  Writing here actually writes to DRB inside the RIOT chip.
                            This value only indirectly affects output of SWCHB.*/
                riot_SetDRB(data);
                break;
            case SWCHA:
                if(myCartInfo.cardctrl1 == SNES)
                {
                    extern byte riot_dra;
                    if((data & 0x20) != (riot_dra & 0x20)) // Change of Latch state
                    {
                        snes_bit_pos = 0;
                        if(snes_adaptor & (1 << snes_bit_pos)) memory_ram[INPT4] |= 0x80;
                        else memory_ram[INPT4] &= 0x7F;
                    }
                    if((data & 0x10) != (riot_dra & 0x10)) // Change of Clock state
                    {
                        if(data & 0x10) // Clock going High
                        {
                            snes_bit_pos++;
                        }
                        else // Clock going low
                        {
                            if(snes_bit_pos >= 17) snes_bit_pos = 0;
                            if(snes_adaptor & (1 << snes_bit_pos)) memory_ram[INPT4] |= 0x80;
                            else memory_ram[INPT4] &= 0x7F;
                        }
                    }
                }
                riot_SetDRA(data);
                break;
            case TIM1T:
            case TIM1T | 0x8:
                riot_SetTimer(TIM1T, data);
                break;
            case TIM8T:
            case TIM8T | 0x8:
                riot_SetTimer(TIM8T, data);
                break;
            case TIM64T:
            case TIM64T | 0x8:
                riot_SetTimer(TIM64T, data);
                break;
            case T1024T:
            case T1024T | 0x8:
                riot_SetTimer(T1024T, data);
                break;
            default:
                memory_ram[address] = data;

                // --------------------------------------------------------
                // Handle the RAM mirrors that the 7800 presents...
                //
                // 0x2040 - 0x20FF  RAM block 0 is a mirror of 0x0040-00FF
                // 0x2140 - 0x21FF  RAM block 1 is a mirror of 0x0140-01FF
                // --------------------------------------------------------
                if (!(address & 0xFE00)) // Below 0x200
                {
                    if ((address & 0xFF) >= 0x40)
                    {
                        memory_ram[address | 0x2000] = data; // Mirror UP
                    }
                }
                else if (address & 0x2000) // Above 0x2000
                {
                    if (address < 0x2200) // at or below 0x21FF
                    {
                        if ((address & 0xFF) >= 0x40)
                        {
                            memory_ram[address & 0x01FF] = data; // Mirror DOWN
                        }
                    }
                }
                break;
        }
        
        if ((address & 0xFFC0) == 0) // Below 64 bytes?
        {
            if (address & 0x20) // But above 32
            {
                if (address & 3) maria_cache[address & 0x1F] = data;
                else maria_cache[address & 0x1F] = bg8;
            }
        }
    }
    else
    {
        cartridge_Write(address, data);
    }
}

// ----------------------------------------------------------------------------
// WriteROM
// ----------------------------------------------------------------------------
ITCM_CODE void memory_WriteROM(word address, u32 size, const byte * data)
{
    memcpy(&memory_ram[address], data, size);
    memset(&is_memory_writable[address >> 8], 0x00, size >> 8);
}

// ----------------------------------------------------------------------------
// WriteROMFast (assumes is_memory_writable[] already set properly)
// size is already in multiples of 8x u32 dwords (32 bytes)
// ----------------------------------------------------------------------------
ITCM_CODE void memory_WriteROMFast(word address, u32 size, const u32 * data)
{
    uint64_t *ramPtr = (uint64_t *) & memory_ram[address];
    uint64_t *dataPtr = (uint64_t *) data;
    u32 size2 = size;
    do {
        *ramPtr++ = *dataPtr++;
        *ramPtr++ = *dataPtr++;
        *ramPtr++ = *dataPtr++;
        *ramPtr++ = *dataPtr++;
    }
    while(--size2);
}

// ----------------------------------------------------------------------------
// ClearROM
// ----------------------------------------------------------------------------
void memory_ClearROM(word address, word size)
{
    memset( & memory_ram[address], 0x00, size);
    memset( & is_memory_writable[address >> 8], 0xFF, size >> 8);
}

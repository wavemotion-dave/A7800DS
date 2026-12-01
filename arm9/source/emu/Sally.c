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
// Sally.cpp
// ----------------------------------------------------------------------------
#include "Sally.h"
#include "ProSystem.h"

byte sally_a __attribute__((section(".dtcm"))) = 0;
byte sally_x __attribute__((section(".dtcm"))) = 0;
byte sally_y __attribute__((section(".dtcm"))) = 0;
uint sally_p __attribute__((section(".dtcm"))) = 0;
uint sally_s __attribute__((section(".dtcm"))) = 0;

static PCUnion sally_pc      __attribute__((section(".dtcm"))) = {0};
static PCUnion sally_address __attribute__((section(".dtcm")));
static uint sally_cyclesX4   __attribute__((section(".dtcm")));
byte last_illegal_opcode     __attribute__((section(".dtcm"))) = 0;

// Lazy N/Z: sally_p only holds C,V,D,I,B,T.  The N and Z flags live in sally_nz:
//   Z = ((sally_nz & 0xFF) == 0)      N = ((sally_nz & 0x180) != 0)
// For almost every instruction sally_nz is simply the result byte (0..255), so bit 7 is N.
// Bit 8 only exists so BIT/PLP/RTI can express N and Z independently of each other.
static uint sally_nz         __attribute__((section(".dtcm"))) = 1;

#define _fC 0x01
#define _fZ 0x02
#define _fI 0x04
#define _fD 0x08
#define _fB 0x10
#define _fT 0x20
#define _fV 0x40
#define _fN 0x80

typedef struct {
  word H;
  word L;
} Vector;

static const Vector SALLY_RES __attribute__((section(".dtcm"))) = {65533, 65532};
static const Vector SALLY_NMI __attribute__((section(".dtcm"))) = {65531, 65530};
static const Vector SALLY_IRQ __attribute__((section(".dtcm"))) = {65535, 65534}; 

// Cycle table assumes jump is taken - the Sally_Branch() handler will back off 4 cycles if needed
static byte SALLY_CYCLESX4[256] __attribute__((section(".dtcm"))) = 
{
	7*4,6*4,0*4,0*4,0*4,3*4,5*4,0*4,3*4,2*4,2*4,2*4,0*4,4*4,6*4,0*4,    //00
	3*4,5*4,0*4,0*4,0*4,4*4,6*4,0*4,2*4,4*4,0*4,0*4,0*4,4*4,7*4,0*4,    //10
	6*4,6*4,0*4,0*4,3*4,3*4,5*4,0*4,4*4,2*4,2*4,2*4,4*4,4*4,6*4,0*4,    //20
	3*4,5*4,0*4,0*4,0*4,4*4,6*4,0*4,2*4,4*4,0*4,0*4,0*4,4*4,7*4,0*4,    //30
	6*4,6*4,0*4,0*4,0*4,3*4,5*4,0*4,3*4,2*4,2*4,2*4,3*4,4*4,6*4,0*4,    //40
	3*4,5*4,0*4,0*4,0*4,4*4,6*4,0*4,2*4,4*4,0*4,0*4,0*4,4*4,7*4,0*4,    //50
	6*4,6*4,0*4,0*4,0*4,3*4,5*4,0*4,4*4,2*4,2*4,0*4,5*4,4*4,6*4,0*4,    //60
	3*4,5*4,0*4,0*4,0*4,4*4,6*4,0*4,2*4,4*4,0*4,0*4,0*4,4*4,7*4,0*4,    //70
	0*4,6*4,0*4,6*4,3*4,3*4,3*4,3*4,2*4,0*4,2*4,0*4,4*4,4*4,4*4,4*4,    //80
	3*4,6*4,0*4,0*4,4*4,4*4,4*4,4*4,2*4,5*4,2*4,0*4,0*4,5*4,0*4,0*4,    //90
	2*4,6*4,2*4,6*4,3*4,3*4,3*4,3*4,2*4,2*4,2*4,0*4,4*4,4*4,4*4,4*4,    //A0
	3*4,5*4,0*4,5*4,4*4,4*4,4*4,4*4,2*4,4*4,2*4,0*4,4*4,4*4,4*4,4*4,    //B0
	2*4,6*4,0*4,8*4,3*4,3*4,5*4,5*4,2*4,2*4,2*4,0*4,4*4,4*4,6*4,6*4,    //C0
	3*4,5*4,0*4,8*4,0*4,4*4,6*4,6*4,2*4,4*4,0*4,7*4,0*4,4*4,7*4,7*4,    //D0
	2*4,6*4,0*4,0*4,3*4,3*4,5*4,0*4,2*4,2*4,2*4,0*4,4*4,4*4,6*4,0*4,    //E0
	3*4,5*4,0*4,0*4,0*4,4*4,6*4,0*4,2*4,4*4,0*4,0*4,0*4,4*4,7*4,0*4     //F0
};


// For when you know it's an opcode or operand and, therefore, just a normal RAM/ROM fetch
#define memory_Read_Fast(addr) memory_ram[(addr)]

// ----------------------------------------------------------------------------
// Push
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_Push(byte data) 
{
  memory_Write(sally_s | 256, data); // This could also write one of the mirrors...
  //memory_ram[sally_s | 256] = data;
  sally_s--;
}

// ----------------------------------------------------------------------------
// Pop
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) byte sally_Pop( ) 
{
  sally_s++;
  return memory_ram[sally_s | 256];
}

// ----------------------------------------------------------------------------
// Flags
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) __attribute__((always_inline)) void sally_Flags(byte data) 
{
  sally_nz = data;   // byte parameter guarantees a clean 0..255 value
}

// CMP/CPX/CPY: C = (reg >= data), N/Z come from the difference
static inline __attribute__((always_inline)) __attribute__((always_inline)) void sally_Compare(byte reg, byte data)
{
  sally_p  = (sally_p & ~_fC) | (reg >= data);
  sally_nz = (byte)(reg - data);
}

// Rebuild the real P register (only needed for PHP/BRK/NMI)
static inline __attribute__((always_inline)) uint sally_GetP(void)
{
  uint nz = sally_nz;
  return (sally_p & ~(_fN | _fZ)) | ((nz & 0x180) ? _fN : 0) | ((nz & 0xFF) ? 0 : _fZ);
}

// Load a real P register (PLP/RTI) - exact for every combination of N and Z
static inline __attribute__((always_inline)) void sally_SetP(uint v)
{
  sally_p  = v & ~(_fN | _fZ);
  sally_nz = ((v & _fN) ? 0x100 : 0) | ((v & _fZ) ? 0 : 1);
}


// ----------------------------------------------------------------------------
// Branch
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_Branch(uint branch)
{
    if (likely(branch))
    {
        s32 offset = (signed char)sally_address.b.l;
        u32 oldpc = sally_pc.w;

        sally_pc.w = oldpc + offset;

        sally_cyclesX4 += 4 + ((((oldpc ^ sally_pc.w) & 0x100) != 0) << 2);
    }
    else
    {
        sally_cyclesX4 -= 4;
    }
}

// ----------------------------------------------------------------------------
// Delay
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) __attribute__((always_inline)) void sally_Delay(byte delta) {
  if (((word)sally_address.b.l + (word)delta) & 0xFF00) sally_cyclesX4 += 4;
}

// ----------------------------------------------------------------------------
// Absolute
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_Absolute( ) {
  sally_address.w = memory_Read_Fast(sally_pc.w++);
  sally_address.b.h = memory_Read_Fast(sally_pc.w++);
}

// ----------------------------------------------------------------------------
// AbsoluteX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_AbsoluteX( ) {
  sally_address.w = memory_Read_Fast(sally_pc.w++);
  sally_address.b.h = memory_Read_Fast(sally_pc.w++);
  sally_address.w += sally_x;
}

// ----------------------------------------------------------------------------
// AbsoluteY
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_AbsoluteY( ) {
  sally_address.w = memory_Read_Fast(sally_pc.w++);
  sally_address.b.h = memory_Read_Fast(sally_pc.w++);
  sally_address.w += sally_y;
}

// ----------------------------------------------------------------------------
// Immediate
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_Immediate( ) {
  sally_address.w = sally_pc.w++;
}

// ----------------------------------------------------------------------------
// Indirect
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_Indirect( ) {
  lpair base;
  base.w = memory_Read_Fast(sally_pc.w++);
  base.b.h = memory_Read_Fast(sally_pc.w++);
  sally_address.w = memory_Read(base.w);
  sally_address.b.h = memory_Read(base.w + 1);
}

// ----------------------------------------------------------------------------
// IndirectX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_IndirectX( ) {
  sally_address.w = memory_Read_Fast(sally_pc.w++) + sally_x;
  sally_address.b.h = memory_Read_Fast(sally_address.b.l + 1);
  sally_address.b.l = memory_Read_Fast(sally_address.b.l);
}

// ----------------------------------------------------------------------------
// IndirectY
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_IndirectY( ) {
  sally_address.w = memory_Read_Fast(sally_pc.w++);
  sally_address.b.h = memory_Read_Fast(sally_address.b.l + 1);
  sally_address.b.l = memory_Read_Fast(sally_address.b.l);
  sally_address.w += sally_y;
}

// ----------------------------------------------------------------------------
// Relative
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_Relative( ) {
  sally_address.w = memory_Read_Fast(sally_pc.w++);
}

// ----------------------------------------------------------------------------
// Zero Page
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_ZeroPage( ) {
  sally_address.w = memory_Read_Fast(sally_pc.w++);
}

// ----------------------------------------------------------------------------
// ZeroPageX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_ZeroPageX( ) {
  sally_address.w = memory_Read_Fast(sally_pc.w++);
  sally_address.b.l += sally_x;
}

// ----------------------------------------------------------------------------
// ZeroPageY
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_ZeroPageY( ) {
  sally_address.w = memory_Read_Fast(sally_pc.w++);
  sally_address.b.l += sally_y;
}

// ----------------------------------------------------------------------------
// ADC
// ----------------------------------------------------------------------------
ITCM_CODE static void sally_ADC( ) {
  byte data = memory_Read(sally_address.w);
  if(sally_p & _fD) {
    word al = (sally_a & 15) + (data & 15) + (sally_p & _fC);
    word ah = (sally_a >> 4) + (data >> 4);

    if(al > 9) {
      al += 6;
      ah++;
    }

    uint nz = (sally_a + data + (sally_p & _fC)) ? 1 : 0;   // Z (same test as before)

    if((ah & 8) != 0) nz |= 0x100;                           // N
    sally_nz = nz;

    if(~(sally_a ^ data) & ((ah << 4) ^ sally_a) & 128) {
      sally_p |= _fV;
    }
    else {
      sally_p &= ~_fV;
    }

    if(ah > 9) {
      ah += 6;
    }

    if(ah > 15) {
      sally_p |= _fC;      
    }
    else {
      sally_p &= ~_fC;
    }

    sally_a = (ah << 4) | (al & 15);
  }
  else {
    lpair temp;
    temp.w = sally_a + data + (sally_p & _fC);

    if(temp.b.h) {
      sally_p |= _fC;
    }
    else {
      sally_p &= ~_fC;
    }
        
    if(~(sally_a ^ data) & (sally_a ^ temp.b.l) & 128) {
      sally_p |= _fV;
    }
    else {
      sally_p &= ~_fV;
    }
        
    sally_Flags(temp.b.l);
    sally_a = temp.b.l;
  }
}

// ----------------------------------------------------------------------------
// AND
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_AND( ) {
  sally_a &= memory_Read(sally_address.w);
  sally_Flags(sally_a);
}

// ----------------------------------------------------------------------------
// ASLA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_ASLA( ) {
  if(sally_a & 128) {
    sally_p |= _fC;
  }
  else {
    sally_p &= ~_fC;
  }

  sally_a <<= 1;
  sally_Flags(sally_a);
}

// ----------------------------------------------------------------------------
// ASL
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_ASL( ) {
  byte data = memory_Read(sally_address.w);
    
  if(data & 128) {
    sally_p |= _fC;
  }
  else {
    sally_p &= ~_fC;
  }

  data <<= 1;
  memory_Write(sally_address.w, data);
  sally_Flags(data);
}

// ----------------------------------------------------------------------------
// BCC
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BCC( ) {
  sally_Branch(!(sally_p & _fC));
}

// ----------------------------------------------------------------------------
// BCS
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BCS( ) {
  sally_Branch(sally_p & _fC);
}

// ----------------------------------------------------------------------------
// BEQ
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BEQ( ) {
  sally_Branch(!(sally_nz & 0xFF));
}

// ----------------------------------------------------------------------------
// BIT
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BIT( ) {
  byte data = memory_Read(sally_address.w);
  sally_p  = (sally_p & ~_fV) | (data & _fV);
  sally_nz = ((data & sally_a) ? 1 : 0) | ((data & _fN) << 1);   // Z from data&A, N (bit 8) from data bit 7
}

// ----------------------------------------------------------------------------
// BMI
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BMI( ) {
  sally_Branch(sally_nz & 0x180);
}

// ----------------------------------------------------------------------------
// BNE
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BNE( ) {
  sally_Branch(sally_nz & 0xFF);
}

// ----------------------------------------------------------------------------
// BPL
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BPL( ) {
  sally_Branch(!(sally_nz & 0x180));
}

// ----------------------------------------------------------------------------
// BRK
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BRK( ) {
  sally_pc.w++;
  sally_p |= _fB;
    
  sally_Push(sally_pc.b.h);
  sally_Push(sally_pc.b.l);
  sally_Push(sally_GetP());

  sally_p |= _fI;
  sally_pc.b.l = memory_ram[SALLY_IRQ.L];
  sally_pc.b.h = memory_ram[SALLY_IRQ.H];
}

// ----------------------------------------------------------------------------
// BVC
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BVC( ) {
  sally_Branch(!(sally_p & _fV));
}

// ----------------------------------------------------------------------------
// BVS
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_BVS( ) {
  sally_Branch(sally_p & _fV);
}

// ----------------------------------------------------------------------------
// CLC
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_CLC( ) {
  sally_p &= ~_fC;
}

// ----------------------------------------------------------------------------
// CLD
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_CLD( ) {
  sally_p &= ~_fD;
}

// ----------------------------------------------------------------------------
// CLI
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_CLI( ) {
  sally_p &= ~_fI;
}

// ----------------------------------------------------------------------------
// CLV
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_CLV( ) {
  sally_p &= ~_fV;
}

// ----------------------------------------------------------------------------
// CMP
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) __attribute__((always_inline)) void sally_CMP( ) {
  sally_Compare(sally_a, memory_Read(sally_address.w));
}

// ----------------------------------------------------------------------------
// CPX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_CPX( ) {
  sally_Compare(sally_x, memory_Read(sally_address.w));
}

// ----------------------------------------------------------------------------
// CPY
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_CPY( ) {
  sally_Compare(sally_y, memory_Read(sally_address.w));
}

// ----------------------------------------------------------------------------
// DEC
// ----------------------------------------------------------------------------
static void sally_DEC( ) {
  byte data = memory_Read(sally_address.w);
  memory_Write(sally_address.w, --data);
  sally_Flags(data);
}

// ----------------------------------------------------------------------------
// DEX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_DEX( ) {
  sally_Flags(--sally_x);
}

// ----------------------------------------------------------------------------
// DEY
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_DEY( ) {
  sally_Flags(--sally_y);
}

// ----------------------------------------------------------------------------
// EOR
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_EOR( ) {
  sally_a ^= memory_Read(sally_address.w);
  sally_Flags(sally_a);
}

// ----------------------------------------------------------------------------
// INC
// ----------------------------------------------------------------------------
static void sally_INC( ) {
  byte data = memory_Read(sally_address.w);
  memory_Write(sally_address.w, ++data);
  sally_Flags(data);
}

// ----------------------------------------------------------------------------
// INX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_INX( ) {
  sally_Flags(++sally_x);
}

// ----------------------------------------------------------------------------
// INY
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_INY( ) {
  sally_Flags(++sally_y);
}

// ----------------------------------------------------------------------------
// JMP
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_JMP( ) {
  sally_pc = sally_address;
}

// ----------------------------------------------------------------------------
// JSR
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_JSR( ) {
  sally_pc.w--;
  sally_Push(sally_pc.b.h);
  sally_Push(sally_pc.b.l);
    
  sally_pc = sally_address;
}

// ----------------------------------------------------------------------------
// LDA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) __attribute__((always_inline)) void sally_LDA( ) {
  sally_a = memory_Read(sally_address.w);
  sally_Flags(sally_a);
}

// Same as sally_LDA() above but when you know we are in basic memory_ram[]
static inline __attribute__((always_inline)) __attribute__((always_inline)) void sally_LDA_fast( ) { 
  sally_a = memory_Read_Fast(sally_address.w);
  sally_Flags(sally_a);
}


// ----------------------------------------------------------------------------
// LDX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_LDX( ) {
  sally_x = memory_Read(sally_address.w);
  sally_Flags(sally_x);
}

// Same as sally_LDX() above but when you know we are in basic memory_ram[]
static inline __attribute__((always_inline)) void sally_LDX_fast( ) {
  sally_x = memory_Read_Fast(sally_address.w);
  sally_Flags(sally_x);
}

// ----------------------------------------------------------------------------
// LDY
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_LDY( ) {
  sally_y = memory_Read(sally_address.w);
  sally_Flags(sally_y);
}

// Same as sally_LDY() above but when you know we are in basic memory_ram[]
static inline __attribute__((always_inline)) void sally_LDY_fast( ) {
  sally_y = memory_Read_Fast(sally_address.w);
  sally_Flags(sally_y);
}

// ----------------------------------------------------------------------------
// LSRA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_LSRA( ) {
  sally_p &= ~_fC;
  sally_p |= sally_a & 1;
    
  sally_a >>= 1;
  sally_Flags(sally_a);
}

// ----------------------------------------------------------------------------
// LSR
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_LSR( ) {
  byte data = memory_Read(sally_address.w);
    
  sally_p &= ~_fC;
  sally_p |= data & 1;

  data >>= 1;
  memory_Write(sally_address.w, data);
  sally_Flags(data);
}

// ----------------------------------------------------------------------------
// NOP
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_NOP( ) {
}

// ----------------------------------------------------------------------------
// ORA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_ORA( ) {
  sally_a |= memory_Read(sally_address.w);
  sally_Flags(sally_a);
}

// ----------------------------------------------------------------------------
// PHA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_PHA( ) {
  sally_Push(sally_a);    
}

// ----------------------------------------------------------------------------
// PHP
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_PHP( ) {
  sally_Push(sally_GetP());
}

// ----------------------------------------------------------------------------
// PLA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_PLA( ) {
  sally_a = sally_Pop( );
  sally_Flags(sally_a);
}

// ----------------------------------------------------------------------------
// PLP
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_PLP( ) {
  sally_SetP(sally_Pop( ));
}

// ----------------------------------------------------------------------------
// ROLA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_ROLA( ) {
  byte temp = sally_p;

  if(sally_a & 128) {
    sally_p |= _fC;  
  }
  else {
    sally_p &= ~_fC;
  }

  sally_a <<= 1;
  sally_a |= temp & _fC;
  sally_Flags(sally_a);
}

// ----------------------------------------------------------------------------
// ROL
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_ROL( ) {
  byte data = memory_Read(sally_address.w);
  byte temp = sally_p;
    
  if(data & 128) {
    sally_p |= _fC;
  }
  else {
    sally_p &= ~_fC;
  }

  data <<= 1;
  data |= temp & 1;
  memory_Write(sally_address.w, data);
  sally_Flags(data);
}

// ----------------------------------------------------------------------------
// RORA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_RORA( ) {
  byte temp = sally_p;

  sally_p &= ~_fC;
  sally_p |= sally_a & 1;
    
  sally_a >>= 1;
  if(temp & _fC) {
    sally_a |= 128;
  }
    
  sally_Flags(sally_a);
}

// ----------------------------------------------------------------------------
// ROR
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_ROR( ) {
  byte data = memory_Read(sally_address.w);
  byte temp = sally_p;
    
  sally_p &= ~_fC;
  sally_p |= data & 1;

  data >>= 1;
  if(temp & 1) {
     data |= 128;
  }

  memory_Write(sally_address.w, data);
  sally_Flags(data);
}

// ----------------------------------------------------------------------------
// RTI
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_RTI( ) {
  sally_SetP(sally_Pop( ));
  sally_pc.b.l = sally_Pop( );
  sally_pc.b.h = sally_Pop( );
}

// ----------------------------------------------------------------------------
// RTS
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_RTS( ) {
  sally_pc.b.l = sally_Pop( );
  sally_pc.b.h = sally_Pop( );
  sally_pc.w++;
}

// ----------------------------------------------------------------------------
// SBC
// ----------------------------------------------------------------------------
ITCM_CODE static void sally_SBC( ) {
  byte data = memory_Read(sally_address.w);

  if(sally_p & _fD) {
    word al = (sally_a & 15) - (data & 15) - !(sally_p & _fC);
    word ah = (sally_a >> 4) - (data >> 4);
        
    if(al > 9) {
      al -= 6;
      ah--;
    }

    if(ah > 9) {
      ah -= 6;
    }
    
    lpair temp;
    temp.w = sally_a - data - !(sally_p & _fC);

    if(!temp.b.h) {
      sally_p |= _fC;
    }
    else {
      sally_p &= ~_fC;
    }
                
    if((sally_a ^ data) & (sally_a ^ temp.b.l) & 128) {
      sally_p |= _fV;
    }
    else {
      sally_p &= ~_fV;      
    }

    sally_Flags(temp.b.l);
    sally_a = (ah << 4) | (al & 15);
  }
  else {
    lpair temp;
    temp.w = sally_a - data - !(sally_p & _fC);
        
    if(!temp.b.h) {
      sally_p |= _fC;
    }
    else {
      sally_p &= ~_fC;
    }
                
    if((sally_a ^ data) & (sally_a ^ temp.b.l) & 128) {
      sally_p |= _fV;
    }
    else {
      sally_p &= ~_fV;
    }
        
    sally_Flags(temp.b.l);
    sally_a = temp.b.l;
  }
}

// ----------------------------------------------------------------------------
// SEC
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_SEC( ) {
  sally_p |= _fC;  
}

// ----------------------------------------------------------------------------
// SED
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_SED( ) {
  sally_p |= _fD;
}

// ----------------------------------------------------------------------------
// SEI
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_SEI( ) {
  sally_p |= _fI;
}

// ----------------------------------------------------------------------------
// STA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_STA( ) {
  memory_Write(sally_address.w, sally_a);
}

// ----------------------------------------------------------------------------
// STX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_STX( ) {
  memory_Write(sally_address.w, sally_x);
}

// ----------------------------------------------------------------------------
// STY
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_STY( ) {
  memory_Write(sally_address.w, sally_y);
}

// ----------------------------------------------------------------------------
// TAX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_TAX( ) {
  sally_x = sally_a;
  sally_Flags(sally_x);
}

// ----------------------------------------------------------------------------
// TAY
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_TAY( ) {
  sally_y = sally_a;
  sally_Flags(sally_y);
}

// ----------------------------------------------------------------------------
// TSX
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_TSX( ) {
  sally_x = sally_s;
  sally_Flags(sally_x);
}

// ----------------------------------------------------------------------------
// TXA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_TXA( ) {
  sally_a = sally_x;
  sally_Flags(sally_a);
}

// ----------------------------------------------------------------------------
// TXS
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_TXS( ) {
  sally_s = sally_x;
}

// ----------------------------------------------------------------------------
// TYA
// ----------------------------------------------------------------------------
static inline __attribute__((always_inline)) void sally_TYA( ) {
  sally_a = sally_y;
  sally_Flags(sally_a);
}


static inline __attribute__((always_inline)) void sally_SAX( ) {
    sally_STA();    
    sally_STX();
}


static inline __attribute__((always_inline)) void sally_DCP( ) {
    sally_DEC();    
    sally_CMP();
}

// ----------------------------------------------------------------------------
// Reset
// ----------------------------------------------------------------------------
void sally_Reset( ) {
  sally_a = 0;
  sally_x = 0;
  sally_y = 0;
  sally_p = _fT;
  sally_nz = 1;   // N clear, Z clear
  sally_s = 0;
  sally_pc.w = 0;
  last_illegal_opcode = 0;
}

// ----------------------------------------------------------------------------
// ExecuteRES
// ----------------------------------------------------------------------------
uint sally_ExecuteRES( ) {
  sally_p = _fI | _fT;
  sally_nz = 0;   // Z set, N clear
  sally_pc.b.l = memory_ram[SALLY_RES.L];
  sally_pc.b.h = memory_ram[SALLY_RES.H];
  return 6;
}

// ----------------------------------------------------------------------------
// ExecuteNMI
// ----------------------------------------------------------------------------
uint sally_ExecuteNMI( ) {
  sally_Push(sally_pc.b.h);
  sally_Push(sally_pc.b.l);
  sally_p &= ~_fB;
  sally_Push(sally_GetP());
  sally_p |= _fI;
  sally_pc.b.l = memory_ram[SALLY_NMI.L];
  sally_pc.b.h = memory_ram[SALLY_NMI.H];
  return 7;
}

extern uint prosystem_cycles;

ITCM_CODE void sally_Execute(unsigned int cycles )  
{
      __label__ 
    l_0x00, l_0x01, l_0x02, l_0x03, l_0x04, l_0x05, l_0x06, l_0x07, l_0x08,
    l_0x09, l_0x0a, l_0x0b, l_0x0c, l_0x0d, l_0x0e, l_0x0f, l_0x10, l_0x11,
    l_0x12, l_0x13, l_0x14, l_0x15, l_0x16, l_0x17, l_0x18, l_0x19, l_0x1a,
    l_0x1b, l_0x1c, l_0x1d, l_0x1e, l_0x1f, l_0x20, l_0x21, l_0x22, l_0x23,
    l_0x24, l_0x25, l_0x26, l_0x27, l_0x28, l_0x29, l_0x2a, l_0x2b, l_0x2c,
    l_0x2d, l_0x2e, l_0x2f, l_0x30, l_0x31, l_0x32, l_0x33, l_0x34, l_0x35,
    l_0x36, l_0x37, l_0x38, l_0x39, l_0x3a, l_0x3b, l_0x3c, l_0x3d, l_0x3e,
    l_0x3f, l_0x40, l_0x41, l_0x42, l_0x43, l_0x44, l_0x45, l_0x46, l_0x47,
    l_0x48, l_0x49, l_0x4a, l_0x4b, l_0x4c, l_0x4d, l_0x4e, l_0x4f, l_0x50,
    l_0x51, l_0x52, l_0x53, l_0x54, l_0x55, l_0x56, l_0x57, l_0x58, l_0x59,
    l_0x5a, l_0x5b, l_0x5c, l_0x5d, l_0x5e, l_0x5f, l_0x60, l_0x61, l_0x62,
    l_0x63, l_0x64, l_0x65, l_0x66, l_0x67, l_0x68, l_0x69, l_0x6a, l_0x6b,
    l_0x6c, l_0x6d, l_0x6e, l_0x6f, l_0x70, l_0x71, l_0x72, l_0x73, l_0x74,
    l_0x75, l_0x76, l_0x77, l_0x78, l_0x79, l_0x7a, l_0x7b, l_0x7c, l_0x7d,
    l_0x7e, l_0x7f, l_0x80, l_0x81, l_0x82, l_0x83, l_0x84, l_0x85, l_0x86,
    l_0x87, l_0x88, l_0x89, l_0x8a, l_0x8b, l_0x8c, l_0x8d, l_0x8e, l_0x8f,
    l_0x90, l_0x91, l_0x92, l_0x93, l_0x94, l_0x95, l_0x96, l_0x97, l_0x98,
    l_0x99, l_0x9a, l_0x9b, l_0x9c, l_0x9d, l_0x9e, l_0x9f, l_0xa0, l_0xa1,
    l_0xa2, l_0xa3, l_0xa4, l_0xa5, l_0xa6, l_0xa7, l_0xa8, l_0xa9, l_0xaa,
    l_0xab, l_0xac, l_0xad, l_0xae, l_0xaf, l_0xb0, l_0xb1, l_0xb2, l_0xb3,
    l_0xb4, l_0xb5, l_0xb6, l_0xb7, l_0xb8, l_0xb9, l_0xba, l_0xbb, l_0xbc,
    l_0xbd, l_0xbe, l_0xbf, l_0xc0, l_0xc1, l_0xc2, l_0xc3, l_0xc4, l_0xc5,
    l_0xc6, l_0xc7, l_0xc8, l_0xc9, l_0xca, l_0xcb, l_0xcc, l_0xcd, l_0xce,
    l_0xcf, l_0xd0, l_0xd1, l_0xd2, l_0xd3, l_0xd4, l_0xd5, l_0xd6, l_0xd7,
    l_0xd8, l_0xd9, l_0xda, l_0xdb, l_0xdc, l_0xdd, l_0xde, l_0xdf, l_0xe0,
    l_0xe1, l_0xe2, l_0xe3, l_0xe4, l_0xe5, l_0xe6, l_0xe7, l_0xe8, l_0xe9,
    l_0xea, l_0xeb, l_0xec, l_0xed, l_0xee, l_0xef, l_0xf0, l_0xf1, l_0xf2,
    l_0xf3, l_0xf4, l_0xf5, l_0xf6, l_0xf7, l_0xf8, l_0xf9, l_0xfa, l_0xfb,
    l_0xfc, l_0xfd, l_0xfe, l_0xff;

    static void* a_jump_table[256] __attribute__((section(".dtcm"))) = 
    {
        &&l_0x00, &&l_0x01, &&l_0x02, &&l_0x03, &&l_0x04, &&l_0x05, &&l_0x06, &&l_0x07, &&l_0x08,
        &&l_0x09, &&l_0x0a, &&l_0x0b, &&l_0x0c, &&l_0x0d, &&l_0x0e, &&l_0x0f, &&l_0x10, &&l_0x11,
        &&l_0x12, &&l_0x13, &&l_0x14, &&l_0x15, &&l_0x16, &&l_0x17, &&l_0x18, &&l_0x19, &&l_0x1a,
        &&l_0x1b, &&l_0x1c, &&l_0x1d, &&l_0x1e, &&l_0x1f, &&l_0x20, &&l_0x21, &&l_0x22, &&l_0x23,
        &&l_0x24, &&l_0x25, &&l_0x26, &&l_0x27, &&l_0x28, &&l_0x29, &&l_0x2a, &&l_0x2b, &&l_0x2c,
        &&l_0x2d, &&l_0x2e, &&l_0x2f, &&l_0x30, &&l_0x31, &&l_0x32, &&l_0x33, &&l_0x34, &&l_0x35,
        &&l_0x36, &&l_0x37, &&l_0x38, &&l_0x39, &&l_0x3a, &&l_0x3b, &&l_0x3c, &&l_0x3d, &&l_0x3e,
        &&l_0x3f, &&l_0x40, &&l_0x41, &&l_0x42, &&l_0x43, &&l_0x44, &&l_0x45, &&l_0x46, &&l_0x47,
        &&l_0x48, &&l_0x49, &&l_0x4a, &&l_0x4b, &&l_0x4c, &&l_0x4d, &&l_0x4e, &&l_0x4f, &&l_0x50,
        &&l_0x51, &&l_0x52, &&l_0x53, &&l_0x54, &&l_0x55, &&l_0x56, &&l_0x57, &&l_0x58, &&l_0x59,
        &&l_0x5a, &&l_0x5b, &&l_0x5c, &&l_0x5d, &&l_0x5e, &&l_0x5f, &&l_0x60, &&l_0x61, &&l_0x62,
        &&l_0x63, &&l_0x64, &&l_0x65, &&l_0x66, &&l_0x67, &&l_0x68, &&l_0x69, &&l_0x6a, &&l_0x6b,
        &&l_0x6c, &&l_0x6d, &&l_0x6e, &&l_0x6f, &&l_0x70, &&l_0x71, &&l_0x72, &&l_0x73, &&l_0x74,
        &&l_0x75, &&l_0x76, &&l_0x77, &&l_0x78, &&l_0x79, &&l_0x7a, &&l_0x7b, &&l_0x7c, &&l_0x7d,
        &&l_0x7e, &&l_0x7f, &&l_0x80, &&l_0x81, &&l_0x82, &&l_0x83, &&l_0x84, &&l_0x85, &&l_0x86,
        &&l_0x87, &&l_0x88, &&l_0x89, &&l_0x8a, &&l_0x8b, &&l_0x8c, &&l_0x8d, &&l_0x8e, &&l_0x8f,
        &&l_0x90, &&l_0x91, &&l_0x92, &&l_0x93, &&l_0x94, &&l_0x95, &&l_0x96, &&l_0x97, &&l_0x98,
        &&l_0x99, &&l_0x9a, &&l_0x9b, &&l_0x9c, &&l_0x9d, &&l_0x9e, &&l_0x9f, &&l_0xa0, &&l_0xa1,
        &&l_0xa2, &&l_0xa3, &&l_0xa4, &&l_0xa5, &&l_0xa6, &&l_0xa7, &&l_0xa8, &&l_0xa9, &&l_0xaa,
        &&l_0xab, &&l_0xac, &&l_0xad, &&l_0xae, &&l_0xaf, &&l_0xb0, &&l_0xb1, &&l_0xb2, &&l_0xb3,
        &&l_0xb4, &&l_0xb5, &&l_0xb6, &&l_0xb7, &&l_0xb8, &&l_0xb9, &&l_0xba, &&l_0xbb, &&l_0xbc,
        &&l_0xbd, &&l_0xbe, &&l_0xbf, &&l_0xc0, &&l_0xc1, &&l_0xc2, &&l_0xc3, &&l_0xc4, &&l_0xc5,
        &&l_0xc6, &&l_0xc7, &&l_0xc8, &&l_0xc9, &&l_0xca, &&l_0xcb, &&l_0xcc, &&l_0xcd, &&l_0xce,
        &&l_0xcf, &&l_0xd0, &&l_0xd1, &&l_0xd2, &&l_0xd3, &&l_0xd4, &&l_0xd5, &&l_0xd6, &&l_0xd7,
        &&l_0xd8, &&l_0xd9, &&l_0xda, &&l_0xdb, &&l_0xdc, &&l_0xdd, &&l_0xde, &&l_0xdf, &&l_0xe0,
        &&l_0xe1, &&l_0xe2, &&l_0xe3, &&l_0xe4, &&l_0xe5, &&l_0xe6, &&l_0xe7, &&l_0xe8, &&l_0xe9,
        &&l_0xea, &&l_0xeb, &&l_0xec, &&l_0xed, &&l_0xee, &&l_0xef, &&l_0xf0, &&l_0xf1, &&l_0xf2,
        &&l_0xf3, &&l_0xf4, &&l_0xf5, &&l_0xf6, &&l_0xf7, &&l_0xf8, &&l_0xf9, &&l_0xfa, &&l_0xfb,
        &&l_0xfc, &&l_0xfd, &&l_0xfe, &&l_0xff 
    };
    byte data_cmp;

  while (prosystem_cycles<cycles) 
  {
    register byte sally_opcode;
    sally_opcode = memory_ram[sally_pc.w++];
    sally_cyclesX4 = SALLY_CYCLESX4[sally_opcode];
  
    goto *a_jump_table[sally_opcode];
  
    l_0x00:
      sally_BRK( ); 
      goto next_inst;

    l_0x01:
      sally_IndirectX( ); 
      sally_ORA( ); 
      goto next_inst;
    
    l_0x05:
      sally_ZeroPage( );  
      sally_ORA( ); 
      goto next_inst;

    l_0x06: 
      sally_ZeroPage( );
      sally_ASL( );
      goto next_inst;

    l_0x08: 
      sally_PHP( );
      goto next_inst;

    l_0x09: 
      sally_Immediate( ); 
      sally_ORA( ); 
      goto next_inst;        

    l_0x0a: 
      sally_ASLA( ); 
      goto next_inst;        

    l_0x0d: 
      sally_Absolute( );  
      sally_ORA( ); 
      goto next_inst;

    l_0x0e: 
      sally_Absolute( );  
      sally_ASL( ); 
      goto next_inst;

    l_0x10: 
      sally_Relative( );
      sally_BPL( );
      goto next_inst;        

    l_0x11: 
      sally_IndirectY( ); 
      sally_ORA( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0x15: 
      sally_ZeroPageX( ); 
      sally_ORA( ); 
      goto next_inst;

    l_0x16: 
      sally_ZeroPageX( ); 
      sally_ASL( ); 
      goto next_inst;

    l_0x18: 
      sally_CLC( );
      goto next_inst;

    l_0x19: 
      sally_AbsoluteY( ); 
      sally_ORA( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0x1d: 
      sally_AbsoluteX( ); 
      sally_ORA( ); 
      sally_Delay(sally_x); 
      goto next_inst;

    l_0x1e: 
      sally_AbsoluteX( ); 
      sally_ASL( ); 
      goto next_inst;

    l_0x20: 
      sally_Absolute( );  
      sally_JSR( ); 
      goto next_inst;

    l_0x21: 
      sally_IndirectX( );
      sally_AND( );
      goto next_inst;

    l_0x24: 
      sally_ZeroPage( );
      sally_BIT( );
      goto next_inst;

    l_0x25: 
      sally_ZeroPage( );
      sally_AND( ); 
      goto next_inst;

    l_0x26: 
      sally_ZeroPage( );
      sally_ROL( );
      goto next_inst;

    l_0x28:
      sally_PLP( );
      goto next_inst;

    l_0x29:
      sally_Immediate( );
      sally_AND( );
      goto next_inst;

    l_0x2a: 
      sally_ROLA( );
      goto next_inst;

    l_0x2c: 
      sally_Absolute( );
      sally_BIT( );
      goto next_inst;

    l_0x2d: 
      sally_Absolute( );
      sally_AND( );
      goto next_inst;

    l_0x2e: 
      sally_Absolute( );
      sally_ROL( );
      goto next_inst;

    l_0x30:
      sally_Relative( );
      sally_BMI( );
      goto next_inst;

    l_0x31: 
      sally_IndirectY( );
      sally_AND( );
      sally_Delay(sally_y);
      goto next_inst;

    l_0x35: 
      sally_ZeroPageX( ); 
      sally_AND( ); 
      goto next_inst;

    l_0x36: 
      sally_ZeroPageX( ); 
      sally_ROL( ); 
      goto next_inst;

    l_0x38: 
      sally_SEC( );
      goto next_inst;

    l_0x39: 
      sally_AbsoluteY( );
      sally_AND( );
      sally_Delay(sally_y);
      goto next_inst;

    l_0x3d: 
      sally_AbsoluteX( ); 
      sally_AND( );
      sally_Delay(sally_x);
      goto next_inst;

    l_0x3e: 
      sally_AbsoluteX( );
      sally_ROL( );
      goto next_inst;

    l_0x40: 
      sally_RTI( );
      goto next_inst;

    l_0x41: 
      sally_IndirectX( ); 
      sally_EOR( ); 
      goto next_inst;

    l_0x45: 
      sally_ZeroPage( );
      sally_EOR( );
      goto next_inst;

    l_0x46: 
      sally_ZeroPage( );
      sally_LSR( );
      goto next_inst;

    l_0x48: 
      sally_PHA( );
      goto next_inst;

    l_0x49: 
      sally_Immediate( ); 
      sally_EOR( ); 
      goto next_inst;  
    
    l_0x4a: 
      sally_LSRA( ); 
      goto next_inst; 
    
    l_0x4c: 
      sally_Absolute( );  
      sally_JMP( ); 
      goto next_inst;

    l_0x4d: 
      sally_Absolute( );  
      sally_EOR( ); 
      goto next_inst;

    l_0x4e: 
      sally_Absolute( );
      sally_LSR( );
      goto next_inst;

    l_0x50: 
      sally_Relative( );
      sally_BVC( );
      goto next_inst;

    l_0x51: 
      sally_IndirectY( ); 
      sally_EOR( ); 
      sally_Delay(sally_y); 
      goto next_inst;      

    l_0x55: 
      sally_ZeroPageX( ); 
      sally_EOR( ); 
      goto next_inst;

    l_0x56: 
      sally_ZeroPageX( ); 
      sally_LSR( ); 
      goto next_inst;

    l_0x58: 
      sally_CLI( );
      goto next_inst;

    l_0x59: 
      sally_AbsoluteY( ); 
      sally_EOR( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0x5d: 
      sally_AbsoluteX( ); 
      sally_EOR( ); 
      sally_Delay(sally_x); 
      goto next_inst;

    l_0x5e: 
      sally_AbsoluteX( ); 
      sally_LSR( ); 
      goto next_inst;

    l_0x60: 
      sally_RTS( );
      goto next_inst;

    l_0x61: 
      sally_IndirectX( ); 
      sally_ADC( ); 
      goto next_inst;

    l_0x65: 
      sally_ZeroPage( );
      sally_ADC( ); 
      goto next_inst;

    l_0x66: 
      sally_ZeroPage( );  
      sally_ROR( ); 
      goto next_inst;

    l_0x68: 
      sally_PLA( );
      goto next_inst;

    l_0x69: 
      sally_Immediate( ); 
      sally_ADC( ); 
      goto next_inst;

    l_0x6a: 
      sally_RORA( ); 
      goto next_inst;

    l_0x6c: 
      sally_Indirect( );
      sally_JMP( ); 
      goto next_inst;

    l_0x6d: 
      sally_Absolute( );
      sally_ADC( ); 
      goto next_inst;
    
    l_0x6e: 
      sally_Absolute( );  
      sally_ROR( ); 
      goto next_inst;

    l_0x70: 
      sally_Relative( );  
      sally_BVS( );
      goto next_inst;

    l_0x71: 
      sally_IndirectY( ); 
      sally_ADC( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0x75: 
      sally_ZeroPageX( ); 
      sally_ADC( ); 
      goto next_inst;

    l_0x76: 
      sally_ZeroPageX( ); 
      sally_ROR( ); 
      goto next_inst;

    l_0x78: 
      sally_SEI( );
      goto next_inst;

    l_0x79: 
      sally_AbsoluteY( ); 
      sally_ADC( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0x7d: 
      sally_AbsoluteX( ); 
      sally_ADC( ); 
      sally_Delay(sally_x); 
      goto next_inst;

    l_0x7e: 
      sally_AbsoluteX( ); 
      sally_ROR( ); 
      goto next_inst;

    l_0x81: 
      sally_IndirectX( ); 
      sally_STA( ); 
      goto next_inst;

    l_0x84: 
      memory_Write(memory_ram[sally_pc.w++], sally_y);
      //sally_ZeroPage( );  
      //sally_STY( ); 
      goto next_inst;

    l_0x85:
      memory_Write(memory_ram[sally_pc.w++], sally_a);
      //sally_ZeroPage( );  
      //sally_STA( ); 
      goto next_inst;

    l_0x86: 
      memory_Write(memory_ram[sally_pc.w++], sally_x);
      //sally_ZeroPage( );  
      //sally_STX( ); 
      goto next_inst;

    l_0x88: 
      sally_DEY( );
      goto next_inst;

    l_0x8a: 
      sally_TXA( );
      goto next_inst;

    l_0x8c: 
      sally_Absolute( );  
      sally_STY( ); 
      goto next_inst;

    l_0x8d: 
      sally_Absolute( );  
      sally_STA( ); 
      goto next_inst;

    l_0x8e: 
      sally_Absolute( );  
      sally_STX( ); 
      goto next_inst;

    l_0x90: 
      sally_Relative( );
      sally_BCC( );
      goto next_inst;

    l_0x91: 
      sally_IndirectY( ); 
      sally_STA( ); 
      goto next_inst;

    l_0x94: 
      sally_ZeroPageX( ); 
      sally_STY( ); 
      goto next_inst;

    l_0x95:
      sally_ZeroPageX( ); 
      sally_STA( ); 
      goto next_inst;

    l_0x96: 
      sally_ZeroPageY( ); 
      sally_STX( ); 
      goto next_inst;

    l_0x98: 
      sally_TYA( );
      goto next_inst;

    l_0x99: 
      sally_AbsoluteY( ); 
      sally_STA( ); 
      goto next_inst;

    l_0x9a: 
      sally_TXS( );
      goto next_inst;

    l_0x9d: 
      sally_AbsoluteX( ); 
      sally_STA( ); 
      goto next_inst;

    l_0xa0: 
      sally_Immediate( ); 
      sally_LDY_fast( ); 
      goto next_inst;

    l_0xa1: 
      sally_IndirectX( ); 
      sally_LDA( ); 
      goto next_inst;

    l_0xa2: 
      sally_Immediate( ); 
      sally_LDX_fast( ); 
      goto next_inst;

    l_0xa4: 
      sally_y = memory_Read_Fast(memory_Read_Fast(sally_pc.w++)); // Skip the intermediate set of sally_address to save a few CPU cycles
      sally_Flags(sally_y);
      goto next_inst;

    l_0xa5:
      sally_a = memory_Read_Fast(memory_Read_Fast(sally_pc.w++)); // Skip the intermediate set of sally_address to save a few CPU cycles
      sally_Flags(sally_a);      
      goto next_inst;

    l_0xa6: 
      sally_x = memory_Read_Fast(memory_Read_Fast(sally_pc.w++)); // Skip the intermediate set of sally_address to save a few CPU cycles
      sally_Flags(sally_x);
      goto next_inst;

    l_0xa8: 
      sally_TAY( );
      goto next_inst;

    l_0xa9: 
      sally_Immediate( ); 
      sally_LDA_fast( ); 
      goto next_inst;

    l_0xaa: 
      sally_TAX( );
      goto next_inst;

    l_0xac: 
      sally_Absolute( );  
      sally_LDY( ); 
      goto next_inst;

    l_0xad: 
      sally_Absolute( );  
      sally_LDA( ); 
      goto next_inst;

    l_0xae: 
      sally_Absolute( );  
      sally_LDX( ); 
      goto next_inst;

    l_0xb0: 
      sally_Relative( );  
      sally_BCS( );
      goto next_inst;

    l_0xb1: 
      sally_IndirectY( ); 
      sally_LDA( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0xb4: 
      sally_ZeroPageX( ); 
      sally_LDY_fast( ); 
      goto next_inst;

    l_0xb5: 
      sally_ZeroPageX( ); 
      sally_LDA_fast( ); 
      goto next_inst;

    l_0xb6: 
      sally_ZeroPageY( ); 
      sally_LDX_fast( ); 
      goto next_inst;

    l_0xb8: 
      sally_CLV( );
      goto next_inst;

    l_0xb9: 
      sally_AbsoluteY( ); 
      sally_LDA( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0xba: 
      sally_TSX( );
      goto next_inst;

    l_0xbc: 
      sally_AbsoluteX( ); 
      sally_LDY( ); 
      sally_Delay(sally_x); 
      goto next_inst;

    l_0xbd: 
      sally_AbsoluteX( ); 
      sally_LDA( ); 
      sally_Delay(sally_x);
      goto next_inst;

    l_0xbe: 
      sally_AbsoluteY( ); 
      sally_LDX( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0xc0: 
      sally_Immediate( ); 
      sally_CPY( ); 
      goto next_inst;

    l_0xc1: 
      sally_IndirectX( ); 
      //sally_CMP( ); 
      data_cmp = memory_Read(sally_address.w);
      sally_Compare(sally_a, data_cmp);
      goto next_inst;

    l_0xc4: 
      sally_ZeroPage( );  
      sally_CPY( ); 
      goto next_inst;

    l_0xc5: 
      sally_ZeroPage( );  
      //sally_CMP( ); 
      data_cmp = memory_Read_Fast(sally_address.w);
      sally_Compare(sally_a, data_cmp);
      goto next_inst;

    l_0xc6: 
      sally_ZeroPage( );  
      sally_DEC( ); 
      goto next_inst;

    l_0xc8: 
      sally_INY( );
      goto next_inst;

    l_0xc9: 
      sally_Immediate( ); 
      //sally_CMP( ); 
      data_cmp = memory_Read_Fast(sally_address.w);
      sally_Compare(sally_a, data_cmp);
      goto next_inst;

    l_0xca: 
      sally_DEX( );
      goto next_inst;

    l_0xcc: 
      sally_Absolute( );  
      sally_CPY( ); 
      goto next_inst;

    l_0xcd: 
      sally_Absolute( );  
      //sally_CMP( ); 
      data_cmp = memory_Read(sally_address.w);
      sally_Compare(sally_a, data_cmp);
      goto next_inst;

    l_0xce: 
      sally_Absolute( );  
      sally_DEC( ); 
      goto next_inst;

    l_0xd0: 
      sally_Relative( );  
      sally_BNE( );
      goto next_inst;          

    l_0xd1: 
      sally_IndirectY( ); 
      //sally_CMP( ); 
      data_cmp = memory_Read(sally_address.w);
      sally_Compare(sally_a, data_cmp);
      sally_Delay(sally_y); 
      goto next_inst;

    l_0xd5: 
      sally_ZeroPageX( ); 
      //sally_CMP( ); 
      data_cmp = memory_Read_Fast(sally_address.w);
      sally_Compare(sally_a, data_cmp);
      goto next_inst;

    l_0xd9: 
      sally_AbsoluteY( ); 
      //sally_CMP( ); 
      data_cmp = memory_Read(sally_address.w);
      sally_Compare(sally_a, data_cmp);
      sally_Delay(sally_y); 
      goto next_inst;

    l_0xdd: 
      sally_AbsoluteX( ); 
      //sally_CMP( ); 
      data_cmp = memory_Read(sally_address.w);
      sally_Compare(sally_a, data_cmp);
      sally_Delay(sally_x); 
      goto next_inst;

    l_0xd6: 
      sally_ZeroPageX( ); 
      sally_DEC( ); 
      goto next_inst;

    l_0xd8: 
      sally_CLD( );
      goto next_inst;

    l_0xde: 
      sally_AbsoluteX( ); 
      sally_DEC( ); 
      goto next_inst;

    l_0xe0: 
      sally_Immediate( ); 
      sally_CPX( ); 
      goto next_inst;

    l_0xe1: 
      sally_IndirectX( ); 
      sally_SBC( ); 
      goto next_inst;

    l_0xe4: 
      sally_ZeroPage( );  
      sally_CPX( ); 
      goto next_inst;

    l_0xe5: 
      sally_ZeroPage( );  
      sally_SBC( ); 
      goto next_inst;

    l_0xe6: 
      sally_ZeroPage( );  
      sally_INC( ); 
      goto next_inst;

    l_0xe8: 
      sally_INX( );
      goto next_inst;

    l_0xe9: 
      sally_Immediate( ); 
      sally_SBC( ); 
      goto next_inst;

    l_0xea:
      sally_NOP( );
      goto next_inst;

    l_0xec: 
      sally_Absolute( );  
      sally_CPX( ); 
      goto next_inst;

    l_0xed: 
      sally_Absolute( );  
      sally_SBC( ); 
      goto next_inst;

    l_0xee: 
      sally_Absolute( );  
      sally_INC( ); 
      goto next_inst;

    l_0xf0: 
      sally_Relative( );
      sally_BEQ( );
      goto next_inst;

    l_0xf1: 
      sally_IndirectY( ); 
      sally_SBC( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0xf5: 
      sally_ZeroPageX( ); 
      sally_SBC( ); 
      goto next_inst;

    l_0xf6: 
      sally_ZeroPageX( ); 
      sally_INC( ); 
      goto next_inst;

    l_0xf8: 
      sally_SED( );
      goto next_inst;

    l_0xf9: 
      sally_AbsoluteY( ); 
      sally_SBC( ); 
      sally_Delay(sally_y); 
      goto next_inst;

    l_0xfd: 
      sally_AbsoluteX( ); 
      sally_SBC( ); 
      sally_Delay(sally_x); 
      goto next_inst;

    l_0xfe: 
      sally_AbsoluteX( ); 
      sally_INC( ); 
      goto next_inst;

    l_0x4b:
      sally_Immediate();
      sally_AND();
      sally_LSRA();
      goto next_inst;
    
    l_0x0b:
    l_0x2b:
      sally_Immediate();
      sally_AND();
      if (sally_a & 128) {
        sally_p |= _fC;
      }
      else {
        sally_p = (sally_p & ~_fC);
      }    
      goto next_inst;
      
// --------------------------------------------------------------------------------------------------
// Here starts the "undocumented" aka "illegal" OP Codes... but they are stable and sometimes used!
// --------------------------------------------------------------------------------------------------
    l_0xa3:
      sally_IndirectX( ); 
      sally_LDA( ); 
      sally_LDX( ); 
      goto next_inst;

    l_0xb3:
      sally_IndirectY( ); 
      sally_LDA( ); 
      sally_LDX( ); 
      goto next_inst;

    l_0xaf:
      sally_Absolute( ); 
      sally_LDA( ); 
      sally_LDX( ); 
      goto next_inst;

    l_0xbf:
      sally_AbsoluteY( ); 
      sally_LDA( ); 
      sally_LDX( ); 
      goto next_inst;
      
    l_0xa7:
      sally_ZeroPage( ); 
      sally_LDA_fast( ); 
      sally_LDX_fast( ); 
      goto next_inst;

    l_0xb7:
      sally_ZeroPageY( ); 
      sally_LDA_fast( ); 
      sally_LDX_fast( ); 
      goto next_inst;
      
    l_0x87:
      sally_ZeroPage( ); 
      sally_SAX( );
      goto next_inst;

    l_0x97:
      sally_ZeroPageY( ); 
      sally_SAX( );
      goto next_inst;

    l_0x83:
      sally_IndirectX( ); 
      sally_SAX( );
      goto next_inst;

    l_0x8f:
      sally_Absolute( ); 
      sally_SAX( );
      goto next_inst;
      
    l_0xc7:
      sally_ZeroPage( ); 
      sally_DCP( );
      goto next_inst;

    l_0xd7:
      sally_ZeroPageX( ); 
      sally_DCP( );
      goto next_inst;
      
    l_0xc3:
      sally_IndirectX( ); 
      sally_DCP( );
      goto next_inst;
      
    l_0xd3:
      sally_IndirectY( ); 
      sally_DCP( );
      goto next_inst;

    l_0xcf:
      sally_Absolute( ); 
      sally_DCP( );
      goto next_inst;

    l_0xdf:
      sally_AbsoluteX( ); 
      sally_DCP( );
      goto next_inst;

    l_0xdb:
      sally_AbsoluteY( ); 
      sally_DCP( );
      goto next_inst;
     
l_0xff:
l_0xfc:
l_0xfb:
l_0xfa:
l_0xf7:
l_0xf4:
l_0xf3:
l_0xf2:
l_0xef:
l_0xeb:
l_0xe7:
l_0xe3:
l_0xe2:
l_0xdc:
l_0xda:
l_0xd4:
l_0xd2:
l_0xcb:
l_0xc2:
l_0xbb:
l_0xb2:
l_0xab:
l_0x9f:
l_0x9e:
l_0x9c:
l_0x9b:
l_0x93:
l_0x92:
l_0x8b:
l_0x89:
l_0x82:
l_0x80:
l_0x7f:
l_0x7c:
l_0x7b:
l_0x7a:
l_0x77:
l_0x74:
l_0x73:
l_0x72:
l_0x6f:
l_0x6b:
l_0x67:
l_0x64:
l_0x63:
l_0x62:
l_0x5f:
l_0x5c:
l_0x5b:
l_0x5a:
l_0x57:
l_0x54:
l_0x53:
l_0x52:
l_0x4f:
l_0x47:
l_0x44:
l_0x43:
l_0x42:
l_0x3f:
l_0x3c:
l_0x3b:
l_0x3a:
l_0x37:
l_0x34:
l_0x33:
l_0x32:
l_0x2f:
l_0x27:
l_0x23:
l_0x22:
l_0x1f:
l_0x1c:
l_0x1b:
l_0x1a:
l_0x17:
l_0x14:
l_0x13:
l_0x12:
l_0x0f:
l_0x0c:
l_0x07:
l_0x04:
l_0x03:
l_0x02:
    last_illegal_opcode = sally_opcode;
next_inst:
    prosystem_cycles += sally_cyclesX4;
    if (riot_and_wsync)
    {
        if (riot_and_wsync & 1)   // Will only write true here if cartridge_uses_wsync is true in Memory.c
        {
          prosystem_cycles = CYCLES_PER_SCANLINE;              // And reset back to a full line of cycles
          memory_ram[WSYNC] = false;                           // Clear the wsync flag - game can set this again on the next scanline
          riot_and_wsync &= 0xFE;                              // reset the wsync bit
          break;                                               // And we're out...
        }
        else
        {
          riot_UpdateTimer(sally_cyclesX4 >> 2);
        }
    }
  }
}

// End of file

//
// Copyright(C) 1993-1996 Id Software, Inc.
// Copyright(C) 1999 id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
// Copyright(C) 2005-2014 Simon Howard
// Copyright(C) 2026 Kay "Kaito" Sinclaire
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// DESCRIPTION:
//  [AP] BOOM and MBF extended and generalized linedef specials
//

#ifndef __P_EXTSPEC__
#define __P_EXTSPEC__

//
// Generalized special ranges and flags
// 

#define GSP_REPEATABLE        0x0001 // Trigger type xR if set, x1 if not

// Trigger type; shared among all generalized line types.
#define GSP_TRIGGER_MASK      0x0006
#define GSP_TRIGGER_WALK      0x0000 // W1-WR, walkover
#define GSP_TRIGGER_SWITCH    0x0002 // S1-SR, player use activated
#define GSP_TRIGGER_GUN       0x0004 // G1-GR, hitscan activated
#define GSP_TRIGGER_PUSH      0x0006 // P1-PR, or D1-DR, manual activation

// Speed settings; shared among all generalized line types.
// Exact meaning of each speed setting is not shared, though
#define GSP_SPEED_MASK        0x0018
#define GSP_SPEED_SLOW        0x0000
#define GSP_SPEED_NORMAL      0x0008
#define GSP_SPEED_FAST        0x0010
#define GSP_SPEED_TURBO       0x0018

//
// The valid range for each special line type:
//  - Starts at GSP_**_START
//  - Ends at either the next section's GSP_**_START, or GSP_END
//
// Flags in each section are only valid for specials within that range.
//

// ---------------------------------

#define GSP_CR_START          0x2F80 // CRusher 


#define GSP_CR_MONSTERS       0x0020 // Monsters can use this action

#define GSP_CR_SILENT         0x0040 // Crusher makes no noise at all

// ---------------------------------

#define GSP_ST_START          0x3000 // STairs


#define GSP_ST_MONSTERS       0x0020 // Monsters can use this action

#define GSP_ST_STEP           0x00C0 // Height increase with each new step
#define GSP_ST_STEP_4         0x0000
#define GSP_ST_STEP_8         0x0040
#define GSP_ST_STEP_16        0x0080
#define GSP_ST_STEP_24        0x00C0

#define GSP_ST_DIR_UP         0x0100

#define GSP_ST_IGNORETEX      0x0200

// ---------------------------------

#define GSP_LI_START          0x3400 // LIft


#define GSP_LI_MONSTERS       0x0020 // Monsters can use this action

#define GSP_LI_DELAY_MASK     0x00C0
#define GSP_LI_DELAY_SHORT    0x0000 // 35 tics
#define GSP_LI_DELAY_NORMAL   0x0040 // 105 tics (PLATWAIT)
#define GSP_LI_DELAY_LONG     0x0080 // 175 ticks
#define GSP_LI_DELAY_VERYLONG 0x00C0 // 350 ticks

#define GSP_LI_TARGET_MASK    0x0300
#define GSP_LI_TARGET_LOWEST  0x0000 // Lowest neighboring floor
#define GSP_LI_TARGET_NEAREST 0x0100 // Nearest neighboring floor
#define GSP_LI_TARGET_LOCEIL  0x0200 // Lowest neighboring ceiling
#define GSP_LI_TARGET_ENDLESS 0x0300 // Perpetually goes between lowest and highest floors

// ---------------------------------

#define GSP_LD_START          0x3800 // Locked Door


#define GSP_LD_STAYOPEN       0x0020 // Stays open if set, waits to close if not

#define GSP_LD_LOCK_MASK      0x01C0
#define GSP_LD_LOCK_ANY       0x0000 // Any key, doesn't matter what
#define GSP_LD_LOCK_REDCARD   0x0040 // Red keycard
#define GSP_LD_LOCK_BLUCARD   0x0080 // Blue keycard
#define GSP_LD_LOCK_YELCARD   0x00C0 // Yellow keycard
#define GSP_LD_LOCK_REDSKULL  0x0100 // Red skull key
#define GSP_LD_LOCK_BLUSKULL  0x0140 // Blue skull key
#define GSP_LD_LOCK_YELSKULL  0x0180 // Yellow skull key
#define GSP_LD_LOCK_ALL       0x01C0 // All 6 (or 3) keys

#define GSP_LD_COMBINEKEYS    0x0200 // Like color keys combined if set (like vanilla doors)

// ---------------------------------

#define GSP_DR_START          0x3C00 // DooR


#define GSP_DR_KIND_MASK      0x0060
#define GSP_DR_KIND_OPENCLOSE 0x0000
#define GSP_DR_KIND_OPEN      0x0020
#define GSP_DR_KIND_CLOSEOPEN 0x0040
#define GSP_DR_KIND_CLOSE     0x0060

#define GSP_DR_MONSTERS       0x0080 // Monsters can use this action

#define GSP_DR_DELAY_MASK     0x0300
#define GSP_DR_DELAY_SHORT    0x0000 // 35 tics
#define GSP_DR_DELAY_NORMAL   0x0100 // 150 tics (VDOORWAIT)
#define GSP_DR_DELAY_LONG     0x0200 // 300 tics (VDOORWAIT*2)
#define GSP_DR_DELAY_VERYLONG 0x0300 // 1050 tics (VDOORwAIT*7)

// ---------------------------------

#define GSP_CL_START          0x4000 // CeiLing


#define GSL_CL_TARGET_MASK    0x0380
#define GSP_CL_TARGET_HICEIL  0x0000 // Move to highest adjacent ceiling
#define GSP_CL_TARGET_LOCEIL  0x0080 // Move to lowest adjacent ceiling
#define GSP_CL_TARGET_NEXT    0x0100 // Move to next adjacent ceiling
#define GSP_CL_TARGET_HIFLOOR 0x0180 // Move to highest neighboring floor
#define GSP_CL_TARGET_FLOOR   0x0200 // Move to floor
#define GSP_CL_TARGET_TEXTURE 0x0280 // Move by shortest texture
#define GSP_CL_TARGET_24      0x0300 // Move by 24 units
#define GSP_CL_TARGET_32      0x0380 // Move by 32 units

// ---------------------------------

#define GSP_FL_START          0x6000 // FLoor


#define GSP_FL_TARGET_MASK    0x0380
#define GSP_FL_TARGET_HIFLOOR 0x0000 // Move to highest adjacent floor
#define GSP_FL_TARGET_LOFLOOR 0x0080 // Move to lowest adjacent floor
#define GSP_FL_TARGET_NEXT    0x0100 // Move to next adjacent floor
#define GSP_FL_TARGET_LOCEIL  0x0180 // Move to lowest neighboring ceiling
#define GSP_FL_TARGET_CEIL    0x0200 // Move to ceiling
#define GSP_FL_TARGET_TEXTURE 0x0280 // Move by shortest texture
#define GSP_FL_TARGET_24      0x0300 // Move by 24 units
#define GSP_FL_TARGET_32      0x0380 // Move by 32 units

// ---------------------------------

// FC: Flags shared by Floors and Ceilings

#define GSP_FC_MODELHEIGHT    0x0020 // If change mask is nonzero
#define GSP_FC_MONSTERS       0x0020 // If change mask is zero

#define GSP_FC_DIR_UP         0x0040

#define GSP_FC_CHANGE_MASK    0x0C00
#define GSP_FC_CHANGE_NONE    0x0000 // No change to target sector
#define GSP_FC_CHANGE_TXZERO  0x0400 // Copy texture from model, zero special
#define GSP_FC_CHANGE_TXONLY  0x0800 // Copy texture from model, no change to special
#define GSP_FC_CHANGE_FULL    0x0C00 // Copy texture and special from model

#define GSP_FC_CRUSH          0x1000

// ---------------------------------

#define GSP_START             0x2F80
#define GSP_END               0x8000


typedef int (* linefunc_t)( line_t* );

int EV_DoGenDoor( line_t *line );
int EV_DoGenLockedDoor( line_t *line );

linefunc_t P_GetGeneralizedLineFunc( mobj_t *thing, line_t *line );

#endif // __P_EXTSPEC__

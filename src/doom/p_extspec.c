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

#include "z_zone.h"
#include "doomdef.h"
#include "dstrings.h"
#include "sounds.h"

#include "deh_main.h"
#include "s_sound.h"
#include "p_local.h"
#include "p_spec.h"
#include "p_extspec.h"


//
// The following are all thinker creation functions that should be passed to
// EV_AddGenThinker. They should all return positive if a thinker was made.
//

//
// EV_AddGenDoorThinker -- Basic doors
//
static int EV_AddGenDoorThinker( sector_t* sec, line_t *line )
{
    vldoor_t* door;

    if (sec->specialdata)
        return 0;

    door = Z_Malloc (sizeof(*door), PU_LEVSPEC, 0);
    P_AddThinker (&door->thinker);
    sec->specialdata = door;

    door->thinker.function.acp1 = (actionf_p1) T_VerticalDoor;
    door->sector = sec;

    switch (line->special & GSP_SPEED_MASK)
    {
        default:
        case GSP_SPEED_SLOW:   door->speed = VDOORSPEED;     break;
        case GSP_SPEED_NORMAL: door->speed = VDOORSPEED * 2; break;
        case GSP_SPEED_FAST:   door->speed = VDOORSPEED * 4; break;
        case GSP_SPEED_TURBO:  door->speed = VDOORSPEED * 8; break;
    }
    switch (line->special & GSP_DR_DELAY_MASK)
    {
        default:
        case GSP_DR_DELAY_SHORT:    door->topwait = 35;            break;
        case GSP_DR_DELAY_NORMAL:   door->topwait = VDOORWAIT;     break;
        case GSP_DR_DELAY_LONG:     door->topwait = VDOORWAIT * 2; break;
        case GSP_DR_DELAY_VERYLONG: door->topwait = VDOORWAIT * 7; break;
    }

    int blazing = (door->speed > VDOORSPEED * 2);
    switch (line->special & GSP_DR_KIND_MASK)
    {
        case GSP_DR_KIND_OPENCLOSE:
            door->direction = 1;
            door->topheight = P_FindLowestCeilingSurrounding(sec);
            door->topheight -= 4*FRACUNIT;
            if (door->topheight != sec->ceilingheight)
                S_StartSound(&door->sector->soundorg, blazing ? sfx_bdopn : sfx_doropn);
            door->type = blazing ? vld_blazeRaise : vld_normal;
            break;
        case GSP_DR_KIND_OPEN:
            door->direction = 1;
            door->topheight = P_FindLowestCeilingSurrounding(sec);
            door->topheight -= 4*FRACUNIT;
            if (door->topheight != sec->ceilingheight)
                S_StartSound(&door->sector->soundorg, blazing ? sfx_bdopn : sfx_doropn);
            door->type = blazing ? vld_blazeOpen : vld_open;
            break;
        case GSP_DR_KIND_CLOSEOPEN:
            door->topheight = sec->ceilingheight;
            door->direction = -1;
            // [crispy] fix door-closing sound playing, even when door is already closed (repeatable walkover trigger)
            if (door->sector->ceilingheight - door->sector->floorheight > 0 || !crispy->soundfix)
                S_StartSound(&door->sector->soundorg, blazing ? sfx_bdcls : sfx_dorcls);
            door->type = blazing ? vld_blazeCloseOpen : vld_closeOpen;
            break;
        case GSP_DR_KIND_CLOSE:
            door->topheight = P_FindLowestCeilingSurrounding(sec);
            door->topheight -= 4*FRACUNIT;
            door->direction = -1;
            // [crispy] fix door-closing sound playing, even when door is already closed (repeatable walkover trigger)
            if (door->sector->ceilingheight - door->sector->floorheight > 0 || !crispy->soundfix)
                S_StartSound(&door->sector->soundorg, blazing ? sfx_bdcls : sfx_dorcls);
            door->type = blazing ? vld_blazeClose : vld_close;
            break;
        default:
            break;
    }
    return 1;
}

//
// EV_AddGenLockedDoorThinker -- Key locked doors
//
static int EV_AddGenLockedDoorThinker( sector_t *sec, line_t *line )
{
    vldoor_t* door;

    if (sec->specialdata)
        return 0;

    door = Z_Malloc (sizeof(*door), PU_LEVSPEC, 0);
    P_AddThinker (&door->thinker);
    sec->specialdata = door;

    door->thinker.function.acp1 = (actionf_p1) T_VerticalDoor;
    door->sector = sec;
    door->topwait = VDOORWAIT;
    door->topheight = P_FindLowestCeilingSurrounding(sec);
    door->topheight -= 4*FRACUNIT;
    door->direction = 1;

    switch (line->special & GSP_SPEED_MASK)
    {
        default:
        case GSP_SPEED_SLOW:   door->speed = VDOORSPEED;     break;
        case GSP_SPEED_NORMAL: door->speed = VDOORSPEED * 2; break;
        case GSP_SPEED_FAST:   door->speed = VDOORSPEED * 4; break;
        case GSP_SPEED_TURBO:  door->speed = VDOORSPEED * 8; break;
    }

    if (door->speed > VDOORSPEED * 2)
    {
        door->type = (line->special & GSP_LD_STAYOPEN) ? vld_blazeOpen : vld_blazeRaise;
        if (door->topheight != sec->ceilingheight)
            S_StartSound(&door->sector->soundorg, sfx_bdopn);
    }
    else
    {
        door->type = (line->special & GSP_LD_STAYOPEN) ? vld_open : vld_normal;
        if (door->topheight != sec->ceilingheight)
            S_StartSound(&door->sector->soundorg, sfx_doropn);
    }
    return 1;
}


//
// EV_AddGenThinker
// Checks the trigger mask for the line and calls the specified function on all
// appropriate sectors. Returns true if any thinkers were added
//
static int EV_AddGenThinker( line_t *line, int (*addthinkfunc)(sector_t*, line_t*) )
{
    int rtn = 0;
    if ((line->special & GSP_TRIGGER_MASK) == GSP_TRIGGER_PUSH)
    {
        if (line->backsector)
            rtn |= addthinkfunc(line->backsector, line);
    }
    else
    {
        int secnum = -1;
        while ((secnum = P_FindSectorFromLineTag(line, secnum)) >= 0)
            rtn |= addthinkfunc(&sectors[secnum], line);
    }
    return rtn;
}


//
// These are the functions that P_GetGeneralizedLineFunc will return.
//

int EV_DoGenDoor( line_t *line )
{
    return EV_AddGenThinker(line, EV_AddGenDoorThinker);
}

int EV_DoGenLockedDoor( line_t *line )
{
    return EV_AddGenThinker(line, EV_AddGenLockedDoorThinker);
}


//
// P_CanUnlockGeneralizedDoor
// Checks if the player has the appropriate cards.
// Displays a message on the HUD if keys are missing.
//
static inline int P_CanUnlockGeneralizedDoor( line_t *line, player_t *player )
{
    const char *lock_message = NULL;

    // does this line special distinguish between skulls and keys?
    const int skulliscard = (line->special & GSP_LD_COMBINEKEYS);

    // determine for each case of lock type if player's keys are adequate
    switch (line->special & GSP_LD_LOCK_MASK)
    {
        case GSP_LD_LOCK_ANY:
            if (!player->cards[it_redcard] && !player->cards[it_redskull] &&
                !player->cards[it_bluecard] && !player->cards[it_blueskull] &&
                !player->cards[it_yellowcard] && !player->cards[it_yellowskull])
            {
                lock_message = PD_ANY;
            }
            break;
        case GSP_LD_LOCK_REDCARD:
            if (!player->cards[it_redcard] && (!skulliscard || !player->cards[it_redskull]))
            {
                lock_message = skulliscard ? PD_REDK : PD_REDC;
                // [crispy] blinking key or skull in the status bar
                player->tryopen[it_redcard] = KEYBLINKTICS;
            }
            break;
        case GSP_LD_LOCK_BLUCARD:
            if (!player->cards[it_bluecard] && (!skulliscard || !player->cards[it_blueskull]))
            {
                lock_message = skulliscard ? PD_BLUEK : PD_BLUEC;
                // [crispy] blinking key or skull in the status bar
                player->tryopen[it_bluecard] = KEYBLINKTICS;
            }
            break;
        case GSP_LD_LOCK_YELCARD:
            if (!player->cards[it_yellowcard] && (!skulliscard || !player->cards[it_yellowskull]))
            {
                lock_message = skulliscard ? PD_YELLOWK : PD_YELLOWC;
                // [crispy] blinking key or skull in the status bar
                player->tryopen[it_yellowcard] = KEYBLINKTICS;
            }
            break;
        case GSP_LD_LOCK_REDSKULL:
            if (!player->cards[it_redskull] && (!skulliscard || !player->cards[it_redcard]))
            {
                lock_message = skulliscard ? PD_REDK : PD_REDS;
                // [crispy] blinking key or skull in the status bar
                player->tryopen[it_redcard] = KEYBLINKTICS;
            }
            break;
        case GSP_LD_LOCK_BLUSKULL:
            if (!player->cards[it_blueskull] && (!skulliscard || !player->cards[it_bluecard]))
            {
                lock_message = skulliscard ? PD_BLUEK : PD_BLUES;
                // [crispy] blinking key or skull in the status bar
                player->tryopen[it_bluecard] = KEYBLINKTICS;
            }
            break;
        case GSP_LD_LOCK_YELSKULL:
            if (!player->cards[it_yellowskull] && (!skulliscard || !player->cards[it_yellowcard]))
            {
                lock_message = skulliscard ? PD_YELLOWK : PD_YELLOWS;
                // [crispy] blinking key or skull in the status bar
                player->tryopen[it_yellowcard] = KEYBLINKTICS;
            }
            break;
        case GSP_LD_LOCK_ALL:
            if (!skulliscard)
            {
                if (!player->cards[it_redcard] || !player->cards[it_redskull] ||
                    !player->cards[it_bluecard] || !player->cards[it_blueskull] ||
                    !player->cards[it_yellowcard] || !player->cards[it_yellowskull])
                {
                    lock_message = PD_ALL6;
                    // [crispy] blinking key or skull in the status bar
                    player->tryopen[it_bluecard] = KEYBLINKTICS;
                    player->tryopen[it_redcard] = KEYBLINKTICS;
                    player->tryopen[it_yellowcard] = KEYBLINKTICS;
                }
            }
            else
            {
                // [AP] Deliberate compatibility break: Allowing the player to permanently
                // lock themselves out of a key door by obtaining a YSK is problematic
                if ((!player->cards[it_redcard] && !player->cards[it_redskull]) ||
                    (!player->cards[it_bluecard] && !player->cards[it_blueskull]) ||
                    (!player->cards[it_yellowcard] && !player->cards[it_yellowskull]))
                {
                    lock_message = PD_ALL3;
                    // [crispy] blinking key or skull in the status bar
                    player->tryopen[it_bluecard] = KEYBLINKTICS;
                    player->tryopen[it_redcard] = KEYBLINKTICS;
                    player->tryopen[it_yellowcard] = KEYBLINKTICS;
                }
            }
            break;
    }

    if (lock_message != NULL)
    {
        player->message = DEH_String(lock_message);
        // [NS] Locked door sound.
        S_StartSoundOptional(crispy->soundfix ? player->mo : NULL, sfx_locked, sfx_oof);
        return false;
    }
    return true;
}


//
// P_GetGeneralizedLineFunc
// Returns an appropriate function to call based on the given line, taking into
// account what triggered it. Returns NULL if the trigger should be ignored.
// Undefined behavior if line->special is not in the generalized special range.
//
linefunc_t P_GetGeneralizedLineFunc( mobj_t *thing, line_t *line )
{
    if (line->special >= GSP_FL_START)
        return NULL;

    if (line->special >= GSP_CL_START)
        return NULL;

    if (line->special >= GSP_DR_START)
    {
        if (!thing->player)
        {
            if (!(line->special & GSP_DR_MONSTERS))
                return NULL; // monsters disallowed from this door
            if (line->flags & ML_SECRET) // they can't open secret doors either
                return NULL;
        }
        return EV_DoGenDoor;
    }

    if (line->special >= GSP_LD_START)
    {
        if (!thing->player)
            return NULL; // monsters disallowed from unlocking doors
        if (!P_CanUnlockGeneralizedDoor(line, thing->player))
            return NULL;
        return EV_DoGenLockedDoor;
    }

    if (line->special >= GSP_LI_START)
        return NULL;

    if (line->special >= GSP_ST_START)
        return NULL;

    if (line->special >= GSP_CR_START)
        return NULL;

    // Outside of generalized line range?
    return NULL;
}

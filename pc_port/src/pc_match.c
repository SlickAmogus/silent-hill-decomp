/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The match from the opening alley, as a light the player can take out:
 * with the flashlight off and no weapon in hand, a double tap of the light
 * button lights it (a single tap is the flashlight, half a second later). It is the alley's own pieces (the raised right arm, the
 * flame in the hand, a small warm light), put on top of the room's
 * flashlight-on lighting. The strike animation itself is part of the alley
 * map's animation set and exists nowhere else, so here the arm is raised
 * directly. */
#include <stdlib.h>

#include "game.h"

#include "bodyprog/bodyprog.h"
#include "bodyprog/gfx/map_effects.h"
#include "bodyprog/gfx/world.h"
#include "bodyprog/player.h"
#include "bodyprog/screen/screen_data.h"
#include "main/fileinfo.h"
#include "bodyprog/sound/sound_system.h"
#include "pc_ui_sound.h"
#include "pc_config.h"
#include "sh_log.h"

extern int    Pc_ScriptOwnsShot(void);
extern short* Pc_SfxOverride_DiscTone(int fileIdx, int prog, int tone, int note, int* outCount, int* outRate);

/* The light button decides what it was once it has been held for the first
 * of these, or let go for the second: until then a second tap can still make it the match,
 * and the flashlight stays off. */
#define MATCH_DECIDE_TIME  Q12(0.5f)
#define MATCH_RELEASE_TIME Q12(0.25f)
/* The flame's texture is read when the match is taken out; the flame and its
 * light wait this long so they never show the page before it has arrived. */
#define MATCH_LIGHT_DELAY Q12(0.3f)

static int s_lit      = 0;
static int s_pending  = 0; /* a tap is waiting to become the flashlight or the match */
static int s_released = 0; /* the waiting tap's button has been let go */
static s32 s_tapTimer = 0; /* time held, then time since it was let go */
static s32 s_litTime  = 0;
/* How far the arm is raised, 0..1: it comes up as the match is taken out and
 * goes down as it is put out, instead of jumping (the strike animation exists
 * only in the alley). */
#define MATCH_ARM_UP   Q12(0.3f)
#define MATCH_ARM_DOWN Q12(0.3f)
static s32 s_armW     = 0;

/* The strike is a sound of the alley's bank alone: in any other map its number
 * names whatever that map's bank holds in its place. It is read from the
 * alley's bank on the disc instead, and played outside the game's voices. */
static void Match_StrikeSound(void)
{
    static PcUiSound* s_snd    = NULL;
    static int        s_tried  = 0;
    const s_VabInfo*  info     = &g_Vab_InfoTable[Sfx_Unk1356 - Sfx_Base];

    if (!s_tried)
    {
        int    count = 0, rate = 0;
        short* pcm;

        s_tried = 1;
        pcm     = Pc_SfxOverride_DiscTone(FILE_SND_MEP000_VAB, info->vab_progIdx_2 & 0xFF, info->audioVabIdx,
                                          info->noteIdx_4, &count, &rate);
        if (pcm != NULL)
        {
            s_snd = PcUiSound_FromPcm(pcm, count, rate);
            free(pcm);
        }
        SH_DBG("[MATCH] strike sound: %d samples at %d Hz%s", count, rate, (s_snd != NULL) ? "" : " (none)");
    }
    PcUiSound_PlayGain(s_snd, 0.5f * (float)g_GameWork.config.volumeSe / (float)OPT_SOUND_VOLUME_MAX);
}

/* ---- Lights in a room that has none of its own ---------------------------
 * A room the game lights itself (the town by day, a lit ward) gives the same
 * lighting for flashlight off and on, and turns the flashlight off every
 * frame. Here such a room gets a flashlight-on state made from its own: the
 * room as it is, with the lamp added. The flashlight is still off on the way
 * in; it stays on only once the player has turned it on there. */
static s_MapEffectsInfo s_litRoomOn;
static int              s_litRoomHeld = 0;

/* Off unless asked for (daytime_flashlight, console: daytimelight): the lit
 * rooms have no lamp lighting of their own, and what is made here for them is
 * a plain brightening. */
static int LitRoom_Enabled(void)
{
    return g_PcConfig.daytimeFlashlight != 0;
}

const s_MapEffectsInfo* Pc_LitRoom_OnPreset(const s_MapEffectsInfo* room)
{
    if (!LitRoom_Enabled())
        return room;
    s_litRoomOn = *room;
    s_litRoomOn.field_0.s_field_0.field_0 |= (1 << 1) | (1 << 2) | (1 << 4);
    s_litRoomOn.field_4 = Q12(0.7f);
    return &s_litRoomOn;
}

/* The flashlight was turned on by hand in a lit room: the game's own
 * switch-off there stands down. */
int Pc_LitRoom_LightHeld(void)
{
    return s_litRoomHeld && LitRoom_Enabled();
}

static int LitRoom_HasFlashlight(void)
{
    int i;

    for (i = 0; i < INV_ITEM_COUNT_MAX; i++)
    {
        if (g_SavegamePtr->items[i].id_0 == InvItemId_Flashlight)
            return 1;
    }
    return 0;
}

/* Whether the light button may switch the flashlight where the player stands. */
int Pc_LitRoom_FlashlightAllowed(void)
{
    return !g_SysWork.field_2388.isFlashlightUnavailable_16 || (LitRoom_Enabled() && LitRoom_HasFlashlight());
}

/* After the light button switched the flashlight. */
void Pc_LitRoom_NoteFlashlight(void)
{
    s_litRoomHeld = g_SysWork.field_2388.isFlashlightUnavailable_16 && Game_FlashlightIsOn();
}

static void Match_FlashlightOn(void)
{
    if (!Pc_LitRoom_FlashlightAllowed())
        return;
    Game_TurnFlashlightOn();
    Pc_LitRoom_NoteFlashlight();
}

static int Match_Possible(void)
{
    if (g_SavegamePtr->equippedWeapon != InvItemId_Unequipped)
        return 0;
    /* The opening: Harry strikes his first match in the alley, by the game's
     * own hand, and has none out before it. */
    if (g_SavegamePtr->mapIdx == MapIdx_MAP0_S00)
        return 0;
    if (g_SysWork.field_2388.isFlashlightUnavailable_16 && !LitRoom_Enabled())
        return 0;
    /* PAL keeps the flame where the sewer and resort water texture lives. */
    if (g_GameRegion == Region_EUR && g_WorldGfxWork.mapInfo != NULL && g_WorldGfxWork.mapInfo->waterZones != NULL)
        return 0;
    return 1;
}

/* Anything that takes the player out of the room as they were standing in it:
 * a door, another map, a movie, a save point, a scripted scene, the game over.
 * The flame's texture page and the room's lighting do not outlive those, and a
 * scene poses the arm itself. The menus, a message and the pause leave it lit. */
static int Match_SceneChange(void)
{
    switch (g_SysWork.sysState)
    {
        case SysState_Fmv:
        case SysState_LoadOverlay:
        case SysState_LoadRoom:
        case SysState_SaveMenu0:
        case SysState_SaveMenu1:
        case SysState_EventCallback:
        case SysState_GameOver:
            return 1;
        default:
            break;
    }
    return g_SysWork.playerWork.extra.state >= PlayerState_Unk51;
}

static void Match_PutOut(int flashlightOn)
{
    s_lit = 0;
    g_SysWork.enablePlayerMatchAnim = false;
    /* A lit room is left as it was before the match: flashlight off. */
    if (flashlightOn && !g_SysWork.field_2388.isFlashlightUnavailable_16)
        Game_TurnFlashlightOn();
}

/* A game was started or loaded: nothing of the last one is in hand. The
 * flashlight is left as the save has it. */
void Pc_Match_Reset(void)
{
    s_lit     = 0;
    s_pending = 0;
    s_armW    = 0;
    s_litTime = 0;
}

int Pc_Match_Lit(void)
{
    return s_lit;
}

/* The flame is burning: it is drawn and it is the light. */
int Pc_Match_Burning(void)
{
    return s_lit && s_litTime >= MATCH_LIGHT_DELAY;
}

/* The light button was pressed in a room where it works. Returns 1 when the
 * press was the match's and the flashlight toggle must not run. */
int Pc_Match_OnLightButton(void)
{
    if (s_lit)
    {
        Match_PutOut(1);
        return 1;
    }
    /* Turning the flashlight off is at once, as is turning it on where no
     * match can be taken out (a weapon in hand). */
    if (Game_FlashlightIsOn() || !Match_Possible())
    {
        s_pending = 0;
        return 0;
    }
    if (s_pending)
    {
        s_pending = 0;
        s_lit     = 1;
        s_litTime = 0;
        GameFs_FlameGfxLoad();
        Match_StrikeSound();
        SH_DBG("[MATCH] lit");
        return 1;
    }
    s_pending  = 1;
    s_released = 0;
    s_tapTimer = 0;
    return 1;
}

/* The waiting tap: it becomes the flashlight when no second tap came. */
static void Match_PendingUpdate(void)
{
    const int held = (g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.light) != 0;

    if (Game_FlashlightIsOn() || g_SysWork.playerWork.player.health <= Q12(0.0f))
    {
        s_pending = 0;
        return;
    }
    if (!held && !s_released)
    {
        s_released = 1;
        s_tapTimer = 0;
    }
    s_tapTimer += g_DeltaTimeRaw;
    if (s_tapTimer >= (s_released ? MATCH_RELEASE_TIME : MATCH_DECIDE_TIME) || !Match_Possible())
    {
        s_pending = 0;
        Match_FlashlightOn();
    }
}

/* The weight the held-light arm pose is applied with, Q12, eased. The game's
 * own use of it (the alley) is always whole. */
s32 Pc_Match_ArmWeight(void)
{
    s32 t;

    if (!s_lit && s_armW <= 0)
        return g_SysWork.enablePlayerMatchAnim ? Q12(1.0f) : 0;
    t = s_armW;
    return Q12_MULT(Q12_MULT(t, t), Q12(3.0f) - 2 * t);
}

void Pc_Match_Update(void)
{
    if (s_pending && Match_SceneChange())
    {
        /* The tap was a flashlight tap unless a second one came in time. */
        s_pending = 0;
        Match_FlashlightOn();
    }
    if (s_pending)
        Match_PendingUpdate();
    /* Off again in the next lit room, and whenever the room is a dark one. */
    if (!g_SysWork.field_2388.isFlashlightUnavailable_16 || Match_SceneChange() || !Game_FlashlightIsOn())
        s_litRoomHeld = 0;
    if (s_lit)
        s_armW = MIN(Q12(1.0f), s_armW + (s32)(((s64)g_DeltaTimeRaw << 12) / MATCH_ARM_UP));
    else if (s_armW > 0)
        s_armW = MAX(0, s_armW - (s32)(((s64)g_DeltaTimeRaw << 12) / MATCH_ARM_DOWN));
    if (!s_lit)
        return;
    if (!Match_Possible() || Pc_ScriptOwnsShot() || Match_SceneChange() ||
        g_SysWork.playerWork.player.health <= Q12(0.0f))
    {
        SH_DBG("[MATCH] out");
        Match_PutOut(g_SysWork.playerWork.player.health > Q12(0.0f));
        return;
    }
    if (Game_FlashlightIsOn())
    {
        Match_PutOut(0);
        return;
    }
    s_litTime += g_DeltaTimeRaw;
    g_SysWork.enablePlayerMatchAnim = true;
}

/* The room's flashlight-on lighting as the match gives it: the alley's own
 * numbers (preset 10 against a flashlight preset), a weaker and warmer light
 * with the flame drawn and no lens flare. */
void Pc_Match_Lighting(s_StructUnk3* out, const s_StructUnk3* flashlightOn)
{
    s_MapEffectsInfo* e;

    *out = *flashlightOn;
    e    = &out->effectsInfo_0;
    e->field_0.s_field_0.field_0 = (e->field_0.s_field_0.field_0 & ~(1 << 4)) | (1 << 3);
    e->field_4       = (q3_12)(((s32)e->field_4 * 5) / 13);
    e->worldTintR_8  = Q12_MULT(e->worldTintR_8, Q12(1.0f));
    e->worldTintG_A  = Q12_MULT(e->worldTintG_A, Q12(0.8f));
    e->worldTintB_C  = Q12_MULT(e->worldTintB_C, Q12(0.6f));
    out->flashlightLensFlareIntensity_2C = Q12(0.0f);
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The match from the opening alley, as a light the player can take out:
 * with the flashlight off and no weapon in hand, a double tap of the light
 * button lights it. It is the alley's own pieces (the raised right arm, the
 * flame in the hand, a small warm light), put on top of the room's
 * flashlight-on lighting. The strike animation itself is part of the alley
 * map's animation set and exists nowhere else, so here the arm is raised
 * directly. */
#include "game.h"

#include "bodyprog/bodyprog.h"
#include "bodyprog/gfx/map_effects.h"
#include "bodyprog/gfx/world.h"
#include "bodyprog/screen/screen_data.h"
#include "main/fileinfo.h"
#include "sh_log.h"

extern int  Pc_ScriptOwnsShot(void);
extern void func_8005DC1C(e_SfxId sfxId, const VECTOR3* pos, q23_8 vol, s32 soundType);

#define MATCH_TAP_WINDOW Q12(0.4f)
/* The flame's texture is read when the match is taken out; the flame and its
 * light wait this long so they never show the page before it has arrived. */
#define MATCH_LIGHT_DELAY Q12(0.3f)

static int s_lit      = 0;
static s32 s_tapTimer = 0; /* time left in which a second tap lights the match */
static s32 s_litTime  = 0;

static int Match_Possible(void)
{
    if (g_SavegamePtr->equippedWeapon != InvItemId_Unequipped)
        return 0;
    if (g_SysWork.field_2388.isFlashlightUnavailable_16)
        return 0;
    /* PAL keeps the flame where the sewer and resort water texture lives. */
    if (g_GameRegion == Region_EUR && g_WorldGfxWork.mapInfo != NULL && g_WorldGfxWork.mapInfo->waterZones != NULL)
        return 0;
    return 1;
}

static void Match_PutOut(int flashlightOn)
{
    s_lit = 0;
    g_SysWork.enablePlayerMatchAnim = false;
    if (flashlightOn)
        Game_TurnFlashlightOn();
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
    if (s_tapTimer > 0 && Game_FlashlightIsOn() && Match_Possible())
    {
        s_tapTimer = 0;
        s_lit      = 1;
        s_litTime  = 0;
        Game_TurnFlashlightOff();
        GameFs_FlameGfxLoad();
        func_8005DC1C(Sfx_Unk1356, &g_SysWork.playerWork.player.position, Q8(0.5f), 0);
        SH_DBG("[MATCH] lit");
        return 1;
    }
    s_tapTimer = Game_FlashlightIsOn() ? 0 : MATCH_TAP_WINDOW;
    return 0;
}

void Pc_Match_Update(void)
{
    if (s_tapTimer > 0)
        s_tapTimer -= g_DeltaTimeRaw;
    if (!s_lit)
        return;
    if (!Match_Possible() || Pc_ScriptOwnsShot() || g_SysWork.playerWork.player.health <= Q12(0.0f))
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

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Camera / control-style system — see control_style.h.
 *
 * Replaces the old debug-only Numpad-2 TPS toggle. The active style comes from
 * config (control_style), is toggled in-game by the rebindable Change-Camera
 * action (key_change_cam / pad_change_cam) without allow_debug_controls, and is
 * persisted back to config. The registry is published (control_styles) on boot
 * so the launcher lists exactly what this build supports. */
#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/sys/joy.h"
#include "sh_log.h"
#include "pc_config.h"
#include "pc_bind_input.h"
#include "control_style.h"
#include <PsyX/PsyX_public.h> /* PsyX_LookupGameControllerMapping / RawControllerBindHeld */

#include <SDL.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

int g_ControlStyle = ControlStyle_Classic;
int g_OtsSide      = 1; /* +1 = right shoulder, -1 = left */
int g_PcFpsCam     = 0; /* 1 = First Person camera active (a subset of g_DebugThirdPersonCam) */

/* Set when entering TPS/OTS from classic so the orbit camera reseeds behind Harry
 * (read + cleared in Pc_TpsCamera_Apply) instead of popping from a stale pose. */
int g_TpsCamNeedsReset = 0;

/* Runtime "TPS camera active" flag the camera + player_control code already
 * read. Driven (mirrored) by g_ControlStyle so those read sites stay unchanged.
 * Set for both TPS and OTS (OTS is TPS with a lateral offset). */
extern int g_DebugThirdPersonCam;

static const struct { const char* id; const char* label; } g_ControlStyles[] = {
    { "classic", "Classic (Default)" },
    { "tps",     "Thirdperson Shooter" },
    { "ots",     "Over the Shoulder" },
    { "fps",     "First Person" },
};

int Pc_ControlStyleCount(void)
{
    return (int)(sizeof(g_ControlStyles) / sizeof(g_ControlStyles[0]));
}

const char* Pc_ControlStyleId(int idx)
{
    if (idx < 0 || idx >= Pc_ControlStyleCount()) return "";
    return g_ControlStyles[idx].id;
}

const char* Pc_ControlStyleLabel(int idx)
{
    if (idx < 0 || idx >= Pc_ControlStyleCount()) return "";
    return g_ControlStyles[idx].label;
}

static void Pc_ControlStyleApply(int style)
{
    int wasTps = g_DebugThirdPersonCam;

    if (style < 0 || style >= Pc_ControlStyleCount())
        style = ControlStyle_Classic;

    g_ControlStyle        = style;
    g_DebugThirdPersonCam = (style == ControlStyle_Tps || style == ControlStyle_Ots ||
                             style == ControlStyle_Fps);
    g_PcFpsCam            = (style == ControlStyle_Fps);

    /* Swap the active control scheme (classic vs alternate-camera binds) to match
     * the new camera mode; the input layer picks up the new mappings next frame. */
    {
        extern void Pc_ApplyActiveControlScheme(void);
        Pc_ApplyActiveControlScheme();
    }

    /* Entering TPS/OTS from classic: reseed the orbit camera (yaw/pitch/zoom/
     * shoulder) so it starts behind Harry rather than snapping to a stale pose.
     * Not flagged on tps<->ots so cycling between them doesn't jerk the view. */
    if (!wasTps && g_DebugThirdPersonCam)
        g_TpsCamNeedsReset = 1;
}

void Pc_ControlStyleSet(int style)
{
    if (style < 0 || style >= Pc_ControlStyleCount())
        style = ControlStyle_Classic;

    Pc_ControlStyleApply(style);

    /* Persist so the choice survives a restart and the launcher reflects it.
     * Mouse capture is managed per-frame in Pc_ControlStyleUpdate. */
    PcConfig_SaveKeyValue("control_style", Pc_ControlStyleId(style));
}

void Pc_ControlStyleCycle(void)
{
    const int next = (g_ControlStyle + 1) % Pc_ControlStyleCount();

    Pc_ControlStyleSet(next);
    SH_DBG_ECHO("[CTRLSTYLE] Change Camera -> %s", Pc_ControlStyleId(next));
}

/* Publish "id:Label|id:Label|..." so the launcher dropdown lists this build's
 * styles. */
static void Pc_ControlStylePublish(void)
{
    char list[256];
    int  i, n, len = 0;

    n = Pc_ControlStyleCount();
    list[0] = '\0';
    for (i = 0; i < n && len < (int)sizeof(list) - 1; i++)
    {
        int w = snprintf(list + len, sizeof(list) - (size_t)len, "%s%s:%s",
                         (i > 0) ? "|" : "", g_ControlStyles[i].id, g_ControlStyles[i].label);
        if (w < 0) break;
        len += w;
    }
    if (len > (int)sizeof(list) - 1) len = (int)sizeof(list) - 1;
    list[len] = '\0';

    PcConfig_SaveKeyValue("control_styles", list);
}

void Pc_ControlStyleInit(void)
{
    int style = g_PcConfig.controlStyle;
    if (style < 0 || style >= Pc_ControlStyleCount())
        style = ControlStyle_Classic;

    g_ControlStyle        = style;
    g_DebugThirdPersonCam = (style == ControlStyle_Tps || style == ControlStyle_Ots ||
                             style == ControlStyle_Fps);
    g_PcFpsCam            = (style == ControlStyle_Fps);

    /* Apply the control scheme (classic vs alternate-camera) matching the saved
     * camera style now that g_DebugThirdPersonCam is known. */
    {
        extern void Pc_ApplyActiveControlScheme(void);
        Pc_ApplyActiveControlScheme();
    }

    Pc_ControlStylePublish();

    SH_DBG("[CTRLSTYLE] active=%s, %d styles published",
           Pc_ControlStyleId(style), Pc_ControlStyleCount());
}

/* PC port: the Change-Camera PAD bind is read from the PHYSICAL controller via
 * SDL (PsyX_RawControllerBindHeld below + PsyX_LookupGameControllerMapping),
 * NOT the keyboard-merged PSX pad word. The keyboard's bind is the separate
 * key_change_cam read from the keyboard. This keeps the two input sources
 * independent: a keyboard key mapped to the same PSX button (e.g. [ / ] = L3/R3)
 * no longer triggers a controller-only action like the camera switch. */
extern int PsyX_RawControllerBindHeld(int buttonOrAxis);

/* "Mouse1".."Mouse5" -> SDL mouse button number (else 0 = it's a key). */
static int SwapShoulder_MouseButton(const char* name)
{
    if (!name) return 0;
    if ((name[0] == 'M' || name[0] == 'm') && (name[1] == 'o' || name[1] == 'O') &&
        (name[2] == 'u' || name[2] == 'U') && (name[3] == 's' || name[3] == 'S') &&
        (name[4] == 'e' || name[4] == 'E'))
    {
        switch (atoi(name + 5))
        {
            case 1: return SDL_BUTTON_LEFT;
            case 2: return SDL_BUTTON_RIGHT;
            case 3: return SDL_BUTTON_MIDDLE;
            case 4: return SDL_BUTTON_X1;
            case 5: return SDL_BUTTON_X2;
        }
    }
    return 0;
}

/* An alternate camera's scheme has Sidestep on the keys beside Move Up/Down
 * (A and D by default) and Turn somewhere else (the arrows), so outside
 * gameplay Sidestep Left/Right stand in for Left and Right. They stop being
 * the shoulder buttons they are bound to while they do: those flip pages and
 * screens in the options menus, and one key would move the cursor and flip
 * the page together. The classic scheme is left alone. */
unsigned int Pc_ControlStyle_MenuHeld(unsigned int held)
{
    extern int                Pc_ConsoleIsOpen(void);
    extern int                g_PcQuickOptionsActive;
    const s_ControllerConfig* cfg = &g_GameWorkPtr->config.controllerConfig;

    if (!g_DebugThirdPersonCam)
        return held;
    if (g_GameWork.gameState == GameState_InGame && g_SysWork.sysState == SysState_Gameplay &&
        !Pc_ConsoleIsOpen() && !g_PcQuickOptionsActive)
        return held;

    if (held & cfg->stepLeft)
        held = (held & ~(unsigned int)cfg->stepLeft) | ControllerFlag_DpadLeft;
    if (held & cfg->stepRight)
        held = (held & ~(unsigned int)cfg->stepRight) | ControllerFlag_DpadRight;
    return held;
}

void Pc_ControlStyle_ReapplyBinds(void)
{
    extern void Pc_ApplyActiveControlScheme(void);

    Pc_ApplyActiveControlScheme();
}

void Pc_ControlStyleUpdate(void)
{
    static SDL_Scancode scCam[2] = { SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN };
    static int          scPad[2] = { -1, -1 }; /* [scheme] SDL_GameControllerButton, -1 = unbound */
    static int          resolved = 0; /* g_PcBindsGen + 1 when resolved */
    static int          prevKey  = 0;
    static int          prevPad  = 0;

    extern int g_PcConsoleInputActive;
    extern int Pc_ConsoleIsOpen(void);
    extern int g_PcQuickOptionsActive;
    extern int g_DebugCamEnabled;

    const Uint8* keys;
    int          curKey, curPad;
    int          inGameplay;
    int          wantCapture;

    /* Resolve BOTH schemes once; index by the live camera mode each frame so a
     * classic<->altcam switch takes effect immediately. */
    if (resolved != g_PcBindsGen + 1)
    {
        const ControlScheme* sc[2];
        int i;
        sc[0] = &g_PcConfig.classic;
        sc[1] = &g_PcConfig.altcam;
        for (i = 0; i < 2; i++)
        {
            scCam[i] = (SDL_Scancode)BindInput_Code(sc[i]->keyChangeCam);
            scPad[i] = (sc[i]->padChangeCam[0])
                           ? (int)PsyX_LookupGameControllerMapping(sc[i]->padChangeCam, SDL_CONTROLLER_BUTTON_INVALID)
                           : SDL_CONTROLLER_BUTTON_INVALID;
        }
        resolved = g_PcBindsGen + 1;
    }

    inGameplay = (g_GameWork.gameState == GameState_InGame &&
                  g_SysWork.sysState   == SysState_Gameplay &&
                  !Pc_ConsoleIsOpen() && !g_PcQuickOptionsActive);

    keys   = SDL_GetKeyboardState(NULL);
    {
        int sch = g_DebugThirdPersonCam ? 1 : 0; /* which scheme's Change-Camera bind is live */
        curKey = keys ? BindInput_CodeHeld((int)scCam[sch]) : 0;
        curPad = PsyX_RawControllerBindHeld(scPad[sch]); /* physical controller only */
    }

    /* Edge-toggle the active style — gameplay only. */
    if (inGameplay && ((curKey && !prevKey) || (curPad && !prevPad)))
        Pc_ControlStyleCycle();
    prevKey = curKey;
    prevPad = curPad;

    /* Menus, the map, subtitles and messages answer to the scheme of the camera
     * in use, the one the bind panel shows. They used to drop to the classic
     * scheme outside gameplay, so a player on an alternate camera had to bind
     * both schemes alike (issue #166). Mouse-look is held to gameplay below,
     * and the menus already discount mouse-bound buttons where the cursor
     * takes the click. */

    /* Swap the OTS shoulder side (default middle mouse) — gameplay + OTS only. */
    {
        static SDL_Scancode scSwap   = SDL_SCANCODE_UNKNOWN;
        static int          mbSwap   = 0;
        static int          padSwap  = SDL_CONTROLLER_BUTTON_INVALID;
        static int          swapRes  = 0; /* g_PcBindsGen + 1 when resolved */
        static int          prevSwap = 0;
        int                 curSwap  = 0;

        if (swapRes != g_PcBindsGen + 1)
        {
            mbSwap = SwapShoulder_MouseButton(g_PcConfig.keySwapShoulder);
            scSwap = (mbSwap == 0) ? SDL_GetScancodeFromName(g_PcConfig.keySwapShoulder) : SDL_SCANCODE_UNKNOWN;
            padSwap = (g_PcConfig.padSwapShoulder[0])
                          ? (int)PsyX_LookupGameControllerMapping(g_PcConfig.padSwapShoulder, SDL_CONTROLLER_BUTTON_INVALID)
                          : SDL_CONTROLLER_BUTTON_INVALID;
            swapRes = g_PcBindsGen + 1;
        }

        if (mbSwap != 0)
            curSwap = (SDL_GetMouseState(NULL, NULL) & SDL_BUTTON(mbSwap)) != 0;
        else if (keys && scSwap != SDL_SCANCODE_UNKNOWN)
            curSwap = keys[scSwap];
        if (PsyX_RawControllerBindHeld(padSwap))
            curSwap = 1;

        /* Thirdperson borrows the shoulder-swap bind too when tps_ots_aim is on —
         * it uses the OTS framing while aiming, so the player needs to be able to
         * pick the shoulder there as well. */
        if (inGameplay && curSwap && !prevSwap &&
            (g_ControlStyle == ControlStyle_Ots ||
             (g_ControlStyle == ControlStyle_Tps && g_PcConfig.tpsOtsAim)))
        {
            g_OtsSide = -g_OtsSide;
            SH_DBG("[CTRLSTYLE] OTS shoulder: %s", g_OtsSide > 0 ? "right" : "left");
        }
        prevSwap = curSwap;
    }

    /* Backspace: cycle the alternate-camera (TPS/OTS) aim crosshair — gameplay
     * only. Steps off -> cross (+) -> dot -> circle -> dashes -> off, driving
     * g_PcConfig.crosshair + crosshairStyle, the same gates the draw checks. */
    {
        static const char* const s_chNames[] = { "cross (+)", "dot", "circle", "dashes" };
        static int prevCh = 0;
        int        curCh  = (keys) ? keys[SDL_SCANCODE_BACKSPACE] : 0;
        if (inGameplay && curCh && !prevCh)
        {
            if (!g_PcConfig.crosshair)
            {
                g_PcConfig.crosshair      = 1;
                g_PcConfig.crosshairStyle = 0;
            }
            else if (g_PcConfig.crosshairStyle < 3)
            {
                g_PcConfig.crosshairStyle++;
            }
            else
            {
                g_PcConfig.crosshair = 0;
            }
            SH_DBG_ECHO("[CTRLSTYLE] Crosshair: %s",
                        !g_PcConfig.crosshair ? "off"
                                              : s_chNames[g_PcConfig.crosshairStyle & 3]);
        }
        prevCh = curCh;
    }

    /* Capture the mouse only while actually playing in TPS/OTS — free cursor in
     * menus / pause / console, and also while a cursor-driven puzzle is on screen
     * (those are separate 2D screens; the mouse should drive the puzzle cursor,
     * not the 3D camera, regardless of the active camera mode). */
    {
        extern int Pc_MouseCursor_PuzzleActive(void);
        extern int Pc_LocMarker_WantsCursor(void);
        wantCapture = ((g_DebugThirdPersonCam || g_DebugCamEnabled) && inGameplay && !Pc_MouseCursor_PuzzleActive() &&
                       !Pc_LocMarker_WantsCursor());
    }
#if defined(SH_IOS) || defined(__ANDROID__) || defined(__EMSCRIPTEN__)
    /* The glass is not a mouse. Touch look comes through pc_touch, and on
     * Android relative mode asks the view for pointer capture. */
    {
        extern int Pc_Touch_IsDrivingInput(void);

        if (Pc_Touch_IsDrivingInput())
            wantCapture = 0;
    }
#endif
    if ((SDL_GetRelativeMouseMode() == SDL_TRUE) != (wantCapture != 0))
    {
        SDL_SetRelativeMouseMode(wantCapture ? SDL_TRUE : SDL_FALSE);
        /* Drain any accumulated relative motion on the capture transition so the
         * first TPS/OTS frame doesn't jerk the camera by the cursor's menu travel. */
        SDL_GetRelativeMouseState(NULL, NULL);
        /* Leaving relative mode hands the pointer back, so re-apply the window
         * confinement it was standing in for (GitHub #87). */
        PsyX_UpdateMouseConfinement();
    }
}

/* Is any SDL game controller attached? Used by the title screen to decide
 * whether a button hint should name the pad bind as well as the key one. Not a
 * "which device is active" signal -- SDL has no cheap answer for that -- so
 * callers that need one show both binds and let the player read the relevant
 * half. */
int Pc_ControllerAttached(void)
{
    int i;
    int n = SDL_NumJoysticks();

    for (i = 0; i < n; i++)
    {
        if (SDL_IsGameController(i))
        {
            return 1;
        }
    }
    return 0;
}

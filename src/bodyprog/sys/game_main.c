#include "game.h"

#ifdef SH_PC_PORT
#include "sh_log.h"
#include "pc_config.h"
#include "xa_player.h"
#include "pc_msg_voice.h"
#include "pc_dark_harry.h"
#include "pc_pause_menu.h"
#include <SDL_timer.h>
#include <math.h>
extern void PsyX_EndScene(void);
extern void PsyX_UpdateInput(void);
extern float g_PsyX_FogColor[3];
extern int g_PcHorPlusEnabled;
extern int g_PsxSkipFramebufferStore;
extern int g_PcAllowDebugControls;
int g_PcMapScreenActive = 0; /* set while paper-map overlay is displayed */
extern int  g_PsyX_FrameInterp;
extern void PsyX_FrameInterp_CaptureWorld(const short* rot, const int* trans, int worldValid, int tickHz);
extern void PsyX_FrameInterp_SetActors(const int* xyz, const int* ids, int count);

/* 1 once this frame's Gfx_InGameDraw has submitted the world. The fog-colored
 * clear is only correct on a frame that actually drew the world behind it; on a
 * frame that drew nothing it IS the visible image, which is the grey flash. */
int g_PcWorldDrawnThisFrame = 0;
/* How often MainLoop is producing frames right now, for frame
 * interpolation: it has to know how long a tick lasts to space the frames
 * it adds. 0 = uncapped. */
static int s_PcFrameTickHz = 0;

/* The framing the WORLD was last actually drawn with. HUD elements that lay
 * themselves out earlier in the frame than the world is submitted (the minimap
 * does, in Pc_MinimapUpdate) must follow this rather than the live
 * g_PcHorPlusEnabled: that global is also driven to 0 for 2D screens, so a
 * menu frame made the minimap re-lay-out for 4:3 and visibly snap back on the
 * next world frame. Latched only where the world is submitted, so menus and
 * transitions cannot move it. */
int g_PcWorldHorPlus = 0;

/* What the per-frame gate decided, i.e. the framing the 2D UI pass (OT2) wants.
 * The world pass asserts Hor+ for itself at submission, which is right for the
 * world but must NOT leak into the UI: on the frame the inventory opens, both
 * passes run, and the UI -- authored for a 320-wide frame -- came out squished
 * toward the centre when drawn through the widened world ortho. OT0 and OT2 are
 * separate GsDrawOt calls, so each can use its own value. */
int g_PcHorPlusGate = 0;
/* Set by a freeze-frame state (pause, map messages) when it hands control back,
 * instead of dropping g_PsxPresentLastFrame on the spot. See the release below. */
int g_PcFreezeReleasePending = 0;
/* Set by open_main when a blocking FMV returns. The movie's whole runtime lands
 * in the next frame's dt; the game clock never ran during it on PSX either, so
 * it must not become cutscene catch-up debt. */
int g_PcFmvClockDiscard = 0;

/* [SLOWFRAME] phase clocks. A stall report needs to say WHICH part of the frame
 * took the time -- "worst=9470ms" in [PERF] separates a stall from slow
 * rendering and then stops being useful. Stamped at five fixed points in the
 * loop and read back only on a frame over the threshold, so this costs five
 * SDL_GetTicks calls a frame and prints nothing on a healthy run. */
static unsigned int s_sfTop, s_sfUpdStart, s_sfUpdEnd, s_sfFsqEnd, s_sfSwapEnd;
#include <stdio.h>
#include <SDL_scancode.h>
#include <SDL_mouse.h>
extern u8 g_WorldEnvWork[];
#define PC_WorldEnvWork (*(s_WorldEnvWork*)g_WorldEnvWork)
#include "bodyprog/view/vw_main.h"
#include "bodyprog/view/structs.h"
extern VC_WORK vcWork;
extern void vcGetNowCamPos(VECTOR3* cam_pos);
extern void vcGetNowWatchPos(VECTOR3* watch_pos);
extern const unsigned char* g_sdlKeyboardState;
#include "dbg_overlay.h"
#include "map_registry.h"
#include "texpack_lazy.h"
#endif
#include <psyq/libetc.h>

#include "bodyprog/bodyprog.h"
#include "bodyprog/demo.h"
#include "bodyprog/events/events_main.h"
#include "bodyprog/screen/background_draw.h"
#include "bodyprog/screen/screen_data.h"
#include "bodyprog/screen/screen_draw.h"
#include "bodyprog/screen/screen_fade.h"
#include "bodyprog/screen/vsync.h"
#include "bodyprog/sys/joy.h"
#include "bodyprog/text/text_draw.h"
#include "bodyprog/math/math.h"
#include "bodyprog/collision/ray.h"
#include "bodyprog/memcard.h"
#include "bodyprog/sound/sound_system.h"
#include "screens/b_konami/b_konami.h"
#include "control_style.h"

#include "bodyprog/memcard.h"
#include "bodyprog/sys/game_main.h"
#include "screens/stream/stream.h"
#include "screens/options.h"
#include "screens/credits/credits.h"
#include "screens/saveload.h"
#include "screens/b_konami/b_konami.h"
#include "bodyprog/game_boot/game_load.h"
#include "bodyprog/item_screens.h"
#include "screens/saveload.h"


// ========================================
// GLOBAL VARIABLES
// ========================================

s32 g_Demo_FrameCount = 0;
s32 g_WarmBootTimer = 0;

// ========================================
// STATIC VARIABLES
// ========================================

static s32 g_PrevVBlanks = 0;

#ifdef SH_PC_PORT
/* Packet buffer corruption detection canaries */
/* With preloading, up to ~25 chunks render (5x5 grid around player).
 * Each chunk uses ~40KB of primitives. 25 * 40 = 1MB. 2MB gives headroom.
 * Whole-town mode submits the whole in-view cone (~60+ chunks) at once, so the
 * arena is enlarged and the whole-map submit budget (bodyprog_80040B74.c) is
 * sized well under it — the old 1.2MB budget was throttling the draw set to ~19
 * chunks. 16MB fits ~400 chunks; normal play still uses <2MB. */
#define PC_PKTBUF_SIZE (16 * 1024 * 1024)
#define PC_CANARY_SIZE 64
#define PC_CANARY_VAL  0xDE
static PACKET* s_PcPacketBufs[2] = { NULL, NULL };
static PACKET* s_PcPacketBufEnds[2] = { NULL, NULL };

/* Bytes of primitives the frame's state update wrote: how much the frame
 * draws, which is what set the console's frame time (xa_seek_model.c). */
int g_PcFramePacketBytes = 0;

/* Exposes the active packet arena's end so the wide-LM drawer (pc_wide_lm_draw.c)
 * can bounds-check every emit — the GsOUT_PACKET_P arena has no emit-time guard,
 * and a dense modded model can emit far more prims than any stock walker. */
PACKET* Pc_PacketBuf_End(void)
{
    return s_PcPacketBufEnds[g_ActiveBufferIdx];
}
#endif

// Audio task for `SD_Call` meant to load base VAB audios.
static u16 g_baseVabAudiosTaskId[] = {
   160,
   162,
   0
};

static void (*g_GameStateUpdateFuncs[])(void) = {
    GameState_Boot_Update,
    GameState_KonamiLogo_Update,
    GameState_KcetLogo_Update,
    GameState_MovieIntroFadeIn_Update,
    GameState_AutoLoadSavegame_Update,
    GameState_MovieIntroAlternate_Update,
    GameState_MovieIntro_Update,
    GameState_MainMenu_Update,
    GameState_LoadSavegameScreen_Update,
    GameState_MovieOpening_Update,
    GameState_LoadMapScreen_Update,
    GameState_InGame_Update,
    GameState_MapEvent_Update,
    GameState_ExitMovie_Update,
    GameState_ItemScreens_Update,
    GameState_PaperMapScreen_Update, // idx 15 = GameState_PaperMapScreen; merge mis-set this to LoadMapScreen_Update -> black map + spawn-reset teleport to (0,0,0)
    GameState_LoadSavegameScreen_Update,
    GameState_DebugMoviePlayer_Update,
    GameState_Options_Update,
    GameState_LoadStatusScreen_Update,
    GameState_LoadMapScreen_Update,
    GameState_Unk15_Update
};

// ========================================
// DEBUG CAMERA (PC PORT)
// ========================================

#ifdef SH_PC_PORT
int g_DebugCamEnabled = 0;  /* 0 = normal camera, 1 = debug camera */
int g_DebugFogDisabled = 0; /* 0 = fog normal, 1 = fog forced off (debug cam only) */
int g_DebugNoWallCollision = 0;  /* 0 = wall collision on, 1 = walk through walls */
int g_PcGodMode = 0;             /* 1 = god mode: no combat damage + health held full. ONE shared flag toggled by the `god` console cmd AND debug key 7, so turning it off either way fully disables it. */
int g_PcInfiniteAmmo = 0;        /* 1 = firing does not spend ammo. Suppresses the two decrements and lets an empty clip fire; never writes to the inventory, so no round is ever added or removed. */
int g_DebugNoFloorCollision = 0; /* 0 = floor collision on, always on (toggle removed) */
int g_DebugThirdPersonCam = 0;   /* 0 = game camera, 1 = static third-person follow cam */
int g_DebugNoTarget = 0;         /* 0 = normal AI detection, 1 = enemies ignore Harry */
/* Quick options fast-forward TOGGLE. Separate from PsyCross's
 * g_skipSwapInterval, which the Ctrl+F5 hold owns and clears on key-up:
 * sharing one variable would let a key release cancel a menu toggle. The
 * game clock speeds up when EITHER is set. */
int g_PcFastForward = 0;
int g_DebugAnimKfView = 0;       /* 1 = freeze Harry's whole skeleton on g_DebugAnimKf for keyframe inspection */
int g_DebugAnimKf = 588;         /* absolute keyframe index posed while g_DebugAnimKfView is on (588 = gun-forward) */
int g_DebugAnimKfMax = 0;        /* keyframeCount of Harry's active anim header, published by Player_Update for the inspector panel */
int g_DebugAnimPlaying = 0;      /* 1 = loop the selected keyframe range (P) instead of freezing on one frame */
int g_DebugAnimKfStart = 0;      /* selected loop range start (absolute keyframe) */
int g_DebugAnimKfEnd   = 0;      /* selected loop range end (absolute keyframe) */
s32 g_DebugAnimRate    = Q12(15.0f); /* loop playback rate (q19_12 kf/sec @30fps); copied from the source anim when constant */
int g_DebugViewNpcSlot = -1;     /* keyframe viewer target: -1 = Harry, else g_SysWork.npcs[] slot */
int g_DebugAnimPlayGen = 0;      /* bumped on each play (re)start so the loop cursor re-seeds */
s32 g_TpsCamYaw = 0;             /* TPS orbit yaw (Q12), independent from Harry's body */
/* Pixels of mouse travel the look code has seen, accumulated for the life of
 * the process. Read by pc_dark_harry.c, which must NOT call
 * SDL_GetRelativeMouseState itself -- the call in Pc_TpsCamera_Apply is the
 * only place gameplay drains the accumulator, so a second reader would eat the
 * camera's own motion. A running total rather than a per-frame flag, because a
 * flag would sit latched at "moved" on every frame that code does not run (the
 * classic camera, where the mouse steers nothing at all). */
unsigned g_PcMouseLookTravel = 0;
s32 g_TpsCamPitch = 0;           /* TPS orbit pitch (Q12) */
/* Camera eye + forward (unit Q12) published each frame by Pc_TpsCamera_Apply for
 * free-aim: the aim ray is cast from g_TpsCamPos along g_TpsCamFwd (screen-center
 * reticle == camera forward). Read by Player_CombatUpdate. */
VECTOR3 g_TpsCamPos = { 0, 0, 0 };
VECTOR3 g_TpsCamFwd = { 0, 0, Q12(1.0f) };
/* First-person camera eye offset in Harry's local frame (vx=right, vy=up [Y-up
 * is negative], vz=forward), rotated by his BODY yaw each frame to place the eye
 * between his arms. Captured via the L cam-pos log key or the numpad tuner. */
extern int g_PcFpsCam;
VECTOR3 g_PcFpsOffset = { -29, -6836, 919 }; /* FPS eye BASELINE in Harry's BODY frame (all weapons); vx=right, vy=up(neg), vz=forward. Head-follow sway rides on top. */
VECTOR3 g_PcAltCamViewFwd = { 0, 0, 4096 }; /* TPS/OTS view-forward, WORLD space Q12, for the flashlight_follow_aim beam */
VECTOR3 g_PcFpsViewFwd = { 0, 0, 4096 };     /* FPS view-forward, WORLD space Q12; published each FPS frame for the head-mounted flashlight */
VECTOR3 g_PcFpsEyePos  = { 0, 0, 0 };        /* FPS eye WORLD pos (Q19.12); flashlight origin in FPS */
VECTOR3 g_PcFlashlightShadowWorld = { 0, 0, 0 }; /* physical flashlight WORLD pos (Q19.12), captured before the FPS eye-override; drives the shadow-map light so FPS shadows match third person */
/* FPS melee arm-clearance dolly (Pc_TpsCamera_Apply): smoothed pull distance, and
 * the "head visible" publish read by world_draw.c — once the dolly is genuinely
 * behind Harry's head, the head draws again so the pulled-back swing reads as a
 * brief third-person beat instead of a headless body. */
static s32 s_FpsSwingPull   = 0; /* Q12 */
int g_PcFpsSwingHeadShow = 0;
/* Published each FPS frame for the KP_5 tuner log: the running head-sway reference
 * (== idle-mean head-local once settled) and the instantaneous head-local. Logging
 * the settled ref at idle gives the constant needed to bake a FIXED sway reference. */
VECTOR3 g_PcFpsHeadRefDbg   = { 0, 0, 0 };
VECTOR3 g_PcFpsHeadLocalDbg = { 0, 0, 0 };
/* Which device last drove the aim/look: 0 = mouse, 1 = controller. Sticky (holds
 * the last device while look input is momentarily idle). Read by Pc_AimAssistFind
 * to pick a mouse-light vs controller-strong (auto-aim) assist window. */
int g_PcAimDevice = 0;
int g_SH_PostFireTrace = 0;      /* Frames remaining of verbose post-fire main-loop tracing */
int g_SH_AlwaysMlTrace = 0;      /* 1 = unconditional ML_TRACE every frame; flip to 0 once silent crashes are diagnosed */
int g_DebugUnlockFps = 0;        /* 0 = fps_cap from config, 1 = uncapped (debug toggle) */
static int g_DebugCamInited = 0;
static int g_DebugCamTogglePrev = 0; /* for edge detection on toggle key */
static int g_DebugFogTogglePrev = 0;
static VECTOR3 g_DebugCamPos;
static VECTOR3 g_DebugCamLookAt;
static q3_12 g_DebugCamAngleY = 0;
static q3_12 g_DebugCamAngleX = 0; /* pitch/tilt: positive = look down, negative = look up */


/* FPS eye position actually applied this frame; read by the L-key re-log so its
 * LOCAL OFFSET reflects the live first-person camera. */
static VECTOR3       g_PcCamAppliedPos    = {0, 0, 0};
static int           g_PcCamAppliedValid  = 0;

/* TPS orbit camera application. Promoted out of the debug-only path: runs
 * whenever the TPS control style is active (g_DebugThirdPersonCam, mirrored
 * from g_ControlStyle), with or without allow_debug_controls. Mouse delta
 * orbits the camera around Harry; body-yaw follow + movement live in
 * player_control.c's TPS branch. */
/* True while a scripted scene owns the screen. The alternate cameras (TPS/OTS/FPS)
 * must stand down for these — otherwise the follow/eye camera overrides the scripted
 * shot and the scene plays from the wrong place (Harry's sewer ladder descent being
 * the obvious one). Standing down does NOT freeze the view: vcMoveAndSetCamera has
 * already placed the game's own camera this frame, so skipping our override simply
 * lets that camera through.
 *
 * A letterboxed cinematic is unambiguous. Everything else is a scene only when the
 * script drives BOTH the camera and Harry — neither half is sufficient alone:
 *
 *  - The camera flags alone (VC_USER_CAM_F / VC_USER_WATCH_F, raised by
 *    vcUserCamTarget / vcUserWatchTarget) are also raised by the maps' own boss and
 *    region cameras during ORDINARY gameplay. map7_s03 re-raises them every single
 *    frame of the final boss fight, so keying on them alone would leave the alternate
 *    camera dead for that entire fight.
 *
 *  - g_Player_DisableControl alone (Player_ControlFreeze) is raised by every text box
 *    and every item pickup, which freeze Harry but never touch the camera. Keying on
 *    it alone would pop the view to the classic angle and back on every memo and
 *    every item taken — Event_ItemTake freezes at EventState_Initialize, several
 *    frames before Gfx_PickupItemAnimate pauses the world, so there is a live window.
 *
 * Both together hold exactly for the scripted scenes: the sewer descent, the DMS
 * cutscenes, the scripted camera moves.
 *
 * SysState_ReadMessage is excluded outright — examining a memo is never a scene, not
 * even in the few areas whose region camera happens to hold the camera flags up
 * during gameplay. control_style.c makes the same carve-out. */
extern u8 g_Player_DisableControl; /* bodyprog/player.h */

/* Non-static: the per-vertex flashlight override (bodyprog_80055028.c) gates
 * its FPS-eye aim on this too, so the flashlight follows the FPS eye only when
 * the FPS camera is actually the view (not during scripted scenes/cutscenes). */
int Pc_ScriptOwnsScene(void)
{
    if ((g_SysWork.sysFlags & SysFlag_CutsceneActive) ||
        g_SysWork.cutsceneBorderState != CutsceneBorderState_None)
        return 1;

    /* States the PLAYER opened, not a script: reading a message, examining an
     * item, the inventory / map / options / save screens, pause. They all freeze
     * control, and the room-entry camera leaves VC_USER_* raised for the whole
     * room, so the test below saw "a script owns the view" and stood the
     * alternate camera down -- a one-frame snap to the classic camera on the way
     * into and out of every examine and every menu. A real cutscene is caught by
     * the branch above, so nothing here can hide one. */
    switch (g_SysWork.sysState)
    {
        case SysState_ReadMessage:
        case SysState_StatusMenu:
        case SysState_MapScreen:
        case SysState_OptionsMenu:
        case SysState_SaveMenu0:
        case SysState_SaveMenu1:
        case SysState_GamePaused:
            return 0;

        default:
            break;
    }

    /* The inventory is a gameState change, not a lingering sysState: on its entry
     * tick SysState_StatusMenu_Update sets gameState = GameState_LoadStatusScreen
     * and immediately bounces sysState BACK to Gameplay. The switch above was
     * therefore live for almost no time, and that frame fell through to the test
     * below -- which is true, because opening the menu freezes control while the
     * room-entry camera still has VC_USER_* raised. That is the one classic-camera
     * frame on the way into the inventory. Pause and the map screen stay in their
     * own sysState, which is why neither of them shows it. */
    switch (g_GameWork.gameState)
    {
        case GameState_LoadStatusScreen:
        case GameState_InventoryScreen:
        case GameState_LoadMapScreen:
        case GameState_PaperMapScreen:
        case GameState_SaveScreen:
        case GameState_OptionScreen:
            return 0;

        default:
            break;
    }

    return (vcWork.flags & (VC_USER_CAM_F | VC_USER_WATCH_F)) && g_Player_DisableControl;
}

/* Pc_ScriptOwnsScene, minus the post-load fade-in of a room/area transition.
 *
 * The camera cares only about who is DRIVING the view, and during a transition
 * the script genuinely is (the third branch trips on every single door: the
 * room-entry camera raises the camera flags while control is still frozen).
 * Overrides that change the LOOK of the frame need the narrower question --
 * "is an authored shot on screen?" -- because the camera a transition hands
 * back is the ordinary room camera the player is about to play under. Dropping
 * the per-pixel flashlight's whole-scene dim across that boundary would flash
 * the room's brightness on the frame control returns, twice per door.
 *
 * Letterboxed cinematics stay scenes even while they fade, so the first branch
 * of Pc_ScriptOwnsScene is answered before the fade is consulted. Deliberately
 * derived from the one predicate instead of being spelled out again: a second
 * independent notion of "in a cutscene" is how the camera and the lighting end
 * up standing down on different frames. */
int Pc_ScriptOwnsShot(void)
{
    if ((g_SysWork.sysFlags & SysFlag_CutsceneActive) ||
        g_SysWork.cutsceneBorderState != CutsceneBorderState_None)
        return 1;

    if ((g_Screen_FadeStatus & 0x7) >= ScreenFadeState_FadeInStart)
        return 0;

    return Pc_ScriptOwnsScene();
}

/* Alternate-camera FOV (degrees of horizontal FOV on the 4:3 frame): override the
 * GTE projection distance ONLY during interactive alternate-camera gameplay. FPS
 * uses fps_fov, Thirdperson and Over-the-Shoulder use tps_fov. Menus, cutscenes,
 * scripted scenes and the Classic fixed cameras always keep the game's own
 * projection. H = 160 / tan(fov/2).
 *
 * The game's own projection distance in gameplay is g_GameWork.gsScreenHeight, and
 * gameplay runs PROGRESSIVE — Screen_Init(SCREEN_WIDTH, false) — so H is 224, not
 * 240. On the 320-wide frame that is a true horizontal FOV of 2*atan(160/224) =
 * 71.1 deg, which is why both fps_fov and tps_fov default to 71.1: they map back to
 * H = 224, the exact value vcExecCamera already set this frame, so the defaults are
 * a genuine no-op. Do NOT use 67.4 (H = 240) — that is the interlaced height and is
 * narrower than the game's real gameplay FOV.
 *
 * Called on BOTH exits of Pc_TpsCamera_Apply, including the stand-down path: the
 * restore has to run even when the camera body is skipped, or the FOV stays
 * clamped onto the scripted shot for the whole scene. */
static int Pc_AltCamStateOk(void);

#ifdef SH_PC_PORT
/* Screens that may run at the user's fps cap instead of the hard one-vblank wait
 * every non-gameplay state takes.
 *
 * Deliberately a short list rather than "anything that isn't gameplay". These
 * are the screens with nothing running underneath them: no animation stepping,
 * no DMS, no world simulation — just a cursor and some 2D. The INVENTORY is
 * excluded on purpose even though it looks like a menu: it spins live item
 * models and rides the same carousel timing gameplay does. Cutscenes are
 * excluded twice over — they never reach here, and Pc_ScriptOwnsShot clamps
 * them to 60 inside the pacing block anyway.
 *
 * menu_fps_unlock = 0 puts all of it back. */
static int Pc_ScreenFpsUnlocked(void)
{
    extern int Pc_MouseCursor_PuzzleActive(void);

    if (!g_PcConfig.menuFpsUnlock)
    {
        return 0;
    }

    switch (g_GameWork.gameState)
    {
        case GameState_MainMenu:
        case GameState_OptionScreen:
        case GameState_PaperMapScreen:
            return 1;

        case GameState_InGame:
            /* In-game options and the map screen only; the inventory
               (SysState_StatusMenu) is intentionally absent. */
            if (g_SysWork.sysState == SysState_OptionsMenu ||
                g_SysWork.sysState == SysState_MapScreen)
            {
                return 1;
            }
            break;

        default:
            break;
    }

    /* Cursor puzzles run over a frozen world and already scale their cursor by
     * dt, so they are safe to let loose. */
    return Pc_MouseCursor_PuzzleActive() ? 1 : 0;
}
#endif

static void Pc_CameraFov_Update(int standDown)
{
    static int s_fovApplied = 0;
    float      fov          = 0.0f;

    /* Apply the alt-cam FOV whenever the alt camera BODY is active this frame. The
     * caller passes the decision it made rather than re-testing Pc_ScriptOwnsScene:
     * the two must agree, and they did not during a room transition in first person,
     * where the camera keeps the FPS eye (fpsSnapThroughLoad) but the FOV dropped to
     * the game projection for the whole fade-in. Restricting to SysState_Gameplay
     * would be wrong for the same reason: examine (SysState_ReadMessage) and item
     * pickup keep the alt camera rendering, so pinning the FOV there pops it. */
    /* Item pickup stands the FOV down to the game's own projection. Unlike
     * examine (ReadMessage, world live -> removing FOV would pop the view),
     * Gfx_PickupItemAnimate PAUSES the world: OT0 holds only the item model over
     * a frozen backdrop, so the only thing reprojected is the item itself. With
     * the alt-cam FOV applied, the picked-up item was scaled/positioned by
     * fps_fov/tps_fov (reported). Standing down draws it at the exact projection
     * the pickup animation was authored for, and because the backdrop is frozen
     * the player's view does not change at all. */
    {
        extern int g_PcPickupItemActive;
        if (g_PcPickupItemActive)
            standDown = 1;
    }

    if (Pc_AltCamStateOk() && !standDown)
    {
        if (g_PcFpsCam)
            fov = g_PcConfig.fpsFov;
        else if (g_ControlStyle == ControlStyle_Ots)
            fov = g_PcConfig.otsFov;
        else if (g_ControlStyle == ControlStyle_Tps)
            fov = g_PcConfig.tpsFov;
    }

    if (fov > 0.0f)
    {
        /* Float tan + round-to-nearest so a default tps_fov (71.1) lands on EXACTLY
         * H = 224 = gsScreenHeight, i.e. the projection the game already had. */
        float t = tanf(fov * (3.14159265f / 360.0f));
        s32   h = (t > 0.001f) ? (s32)((160.0f / t) + 0.5f) : g_GameWork.gsScreenHeight;
        if (h < 16)  h = 16;
        if (h > 512) h = 512;
        SetGeomScreen(h);
        s_fovApplied = 1;
    }
    else if (s_fovApplied)
    {
        /* Restore the game's CURRENT projection, not the gameplay default: on
         * the first frame of a letterboxed cutscene the border zoom ramp
         * (cutscene_border.c vcChangeProjectionValue) may already own
         * geom_screen_dist, and vcExecCamera applied it earlier this frame --
         * writing gsScreenHeight here stomped that value for one frame. In
         * plain gameplay geom_screen_dist == gsScreenHeight, so this write is
         * value-identical there. */
        SetGeomScreen(vcWork.geom_screen_dist);
        s_fovApplied = 0;
    }
}

/* gameStates the alternate camera must keep being applied on. InGame is the
 * obvious one; the inventory ALSO matters because SysState_StatusMenu_Update
 * switches gameState to LoadStatusScreen while the world is still being drawn
 * (no BgmStatusFlag_Pause), so gating purely on InGame stopped applying the alt
 * camera for that frame and the world appeared through the game's own classic
 * camera -- the one-frame snap on opening the inventory. */
static int Pc_AltCamStateOk(void)
{
    return g_GameWork.gameState == GameState_InGame ||
           g_GameWork.gameState == GameState_LoadStatusScreen ||
           g_GameWork.gameState == GameState_InventoryScreen;
}

static void Pc_TpsCamera_Apply(void)
{
    /* An attract demo is a recording of the stock game; the player is not
     * driving, so an orbit camera has nothing to steer and would only misframe
     * shots the demo was authored around. */
    if (g_SysWork.sysFlags & SysFlag_DemoActive)
    {
        Pc_CameraFov_Update(1);
        return;
    }

    /* Hand the camera back to the game whenever a script owns the scene. */
    if (Pc_ScriptOwnsScene())
    {
        /* Exception: the post-load fade-in of a room/area transition is not a
         * scripted scene -- Pc_ScriptOwnsScene only trips its third branch there
         * (camera flags + frozen control). In first person, standing down lets the
         * vanilla third-person camera ease in from its stale position, which reads
         * as the eye floating toward Harry's body out of a void. The FPS eye is
         * computed fresh from Harry's already-placed head, so applying it here snaps
         * straight in with no drift. Only during the actual fade-in (masked status
         * FadeInStart/FadeInSteps) and never for a real cutscene, so scripted camera
         * moves and cutscenes still stand down normally. */
        int fpsSnapThroughLoad =
            g_PcFpsCam &&
            (g_Screen_FadeStatus & 0x7) >= ScreenFadeState_FadeInStart &&
            !(g_SysWork.sysFlags & SysFlag_CutsceneActive) &&
            g_SysWork.cutsceneBorderState == CutsceneBorderState_None;

        if (!fpsSnapThroughLoad)
        {
            Pc_CameraFov_Update(1);
            return;
        }
    }

    #define TP_DIST         Q12(2.5f)    /* orbit radius from Harry */
    #define TP_HEIGHT       Q12(-1.4f)   /* base lift above Harry (Y-up = negative) */
    #define TP_LOOKAT_OFS   Q12(-0.85f)  /* Y offset for look target (Harry's chest) */
    #define TP_MOUSE_SENS     6          /* Q12 units per pixel for yaw */
    #define TP_PITCH_SENS     2          /* Q12 units per pixel for pitch */
    #define TP_STICK_DEADZONE 24         /* right-stick deadzone (of 128) */
    #define TP_STICK_YAW      40         /* per-30fps-frame yaw at full deflection */
    #define TP_STICK_PITCH    28         /* per-30fps-frame pitch at full deflection */
    #define TP_DIST_AIM       Q12(1.3f)  /* aim orbit radius at the 100% (default) zoom */
    /* Full-scale (200%) aim zoom pulls TWICE as far in as TP_DIST_AIM: the slider is
     * linear from TP_DIST (0%) to TP_DIST_AIM_MAX (200%), so 100% (the default) lands
     * exactly on TP_DIST_AIM (the original zoom). = 2*1.3 - 2.5 = Q12(0.1). */
    #define TP_DIST_AIM_MAX   (2 * TP_DIST_AIM - TP_DIST)

    s_SubCharacter* tp_hr = &g_SysWork.playerWork.player;
    int             isAiming;
    /* FPS head-follow: body-local head-bone offset captured on FPS entry, used to
     * isolate the idle-animation SWAY so the eye rides Harry's head, not his root. */
    static VECTOR3  s_fpsHeadRef;
    static int      s_fpsHeadRefValid = 0;
    /* FPS head-LOOK follow: the head bone's animated ROTATION (relative to the
     * body), low-passed to null its rest orientation so only the sway/lean turns
     * the view. Layered on top of the mouse look below. */
    static q3_12    s_fpsHeadYawRef   = 0;
    static q3_12    s_fpsHeadPitchRef = 0;
    static int      s_fpsHeadRotValid = 0;

    /* Zoom + OTS offset follow the AIM state only — NOT firing/attacking. Gating
     * on g_Player_IsAttacking too made the camera jarringly zoom in whenever the
     * player fired a shot, swung a melee weapon, or activated/examined something
     * (Cross) without aiming. The zoom is lerped below, so dropping it doesn't
     * snap during an aimed shot (isAiming stays held).
     * Also OR the raw aim-input flag: combat-state churn during rapid fire can
     * blip isAiming false for a frame, which visibly popped the zoom out even
     * though the player never released the aim button. */
    { extern u16 g_Player_IsAiming;
      isAiming = g_SysWork.playerCombat.isAiming || g_Player_IsAiming; }

    /* Aim zoom: ease the orbit distance in while aiming a gun, so the shot lines
     * up better. tps_aim_zoom config gates it (on by default). */
    /* Closest the orbit may sit to the pivot. TP_DIST_AIM_MAX is as near as the
     * game's own dolly ever goes, so it is the right floor: with both sliders at
     * +200 the two offsets would otherwise compound to a NEGATIVE radius and put
     * the camera through Harry and out the other side. */
#define TP_DIST_MIN TP_DIST_AIM_MAX
    static s32 s_tpDist = TP_DIST;
    static s32 s_otsOff  = 0;   /* camera lateral (X) offset ease; reset on mode entry */
    static s32 s_otsOffY = 0;   /* camera vertical (Y) offset ease */
    {
        extern int g_TpsCamNeedsReset;
        if (g_TpsCamNeedsReset)
        {
            /* First frame after entering TPS/OTS from classic: seed the orbit
             * behind Harry's current facing and clear the eased zoom/shoulder so
             * nothing pops in from the previous third-person session. */
            g_TpsCamNeedsReset = 0;
            g_TpsCamYaw   = tp_hr->rotation.vy;
            g_TpsCamPitch = 0;
            s_tpDist      = TP_DIST;
            s_otsOff      = 0;
            s_otsOffY     = 0;
        }
        /* tps_aim_zoom_amount scales how far in the dolly goes: 0% leaves the
         * camera at TP_DIST (no zoom), 100% (the default) lands on TP_DIST_AIM (the
         * original zoom), 200% goes all the way to TP_DIST_AIM_MAX (twice as far
         * in). Linear across the whole range. */
        int   ots      = (g_ControlStyle == ControlStyle_Ots);
        float zoomPctF = ots ? g_PcConfig.otsAimZoom  : g_PcConfig.tpsAimZoom;
        float restPctF = ots ? g_PcConfig.otsRestZoom : g_PcConfig.tpsRestZoom;
        s32 pct     = (s32)(zoomPctF + (zoomPctF < 0.0f ? -0.5f : 0.5f));
        s32 restPct = (s32)(restPctF + (restPctF < 0.0f ? -0.5f : 0.5f));
        s32 step    = TP_DIST - TP_DIST_AIM_MAX; /* the full dolly travel */
        s32 restDist;
        s32 aimDist;
        s32 target;

        if (pct < -200) pct = -200;
        if (pct >  200) pct =  200;
        if (restPct < -200) restPct = -200;
        if (restPct >  200) restPct =  200;

        /* The RESTING distance, on the same axis and the same scale as the aim
         * dolly: 0% (the default) is the original TP_DIST, so this is a no-op
         * until someone moves it. Widening the FOV to get closer flattens the
         * depth cues; moving the camera does not, which is the point of it. */
        restDist = TP_DIST - ((step * restPct) / 200);

        /* Negative = pull the aim camera BACK past the rest distance (wider view);
         * +200 = as close as the dolly goes. Measured FROM the resting distance,
         * which is what "0 = no zoom (rest distance)" has always meant -- with
         * rest at its default this is the original expression unchanged. */
        aimDist = restDist - ((step * pct) / 200);

        /* Never let either end reach the pivot: at the extremes of both sliders
         * the two offsets compound, and a non-positive orbit radius puts the
         * camera inside Harry. */
        if (restDist < TP_DIST_MIN) restDist = TP_DIST_MIN;
        if (aimDist  < TP_DIST_MIN) aimDist  = TP_DIST_MIN;

        target  = isAiming ? aimDist : restDist;
        s_tpDist += (target - s_tpDist) >> 3;
    }

    /* Mouse + right stick: orbit the camera, decoupled from Harry's body. */
    {
        int mdx = 0, mdy = 0;
        s32 dPitch;
        s32 rx, ry;
        /* Console open: hold the camera perfectly still so the frozen frame shows
         * the exact view you were looking at. Still drain the relative-mouse
         * accumulator (below) so the view doesn't jump when the console closes. */
        extern int g_PcConsoleInputActive;
        extern int g_PcQuickOptionsActive;
        /* A presented freeze-frame (pickup prompt, map message, pause) is a
         * frozen view too: turning the camera under it moved the world the
         * player then came back to. */
        extern int g_PsxPresentLastFrame;
        int frozen = g_PcConsoleInputActive || g_PcQuickOptionsActive || g_PsxPresentLastFrame;

        SDL_GetRelativeMouseState(&mdx, &mdy);
        if (frozen) { mdx = 0; mdy = 0; }
        {
            extern int Pc_Touch_OwnsMouse(void);
            if (Pc_Touch_OwnsMouse()) { mdx = 0; mdy = 0; }
        }
        g_PcMouseLookTravel += (unsigned)((mdx < 0 ? -mdx : mdx) + (mdy < 0 ? -mdy : mdy));
        /* Mouse-RIGHT (mdx>0) → += yaw → view rotates right.
         * Mouse-UP (mdy<0) → pitch up by default; invert_mouse_y flips it. */
        {
            float ms = g_PcConfig.mouseSensitivity; /* 0.1..4.0, default 1.0 */
            g_TpsCamYaw   += (s32)(mdx * TP_MOUSE_SENS * ms);
            dPitch         = (s32)(mdy * TP_PITCH_SENS * ms);
        }
        g_TpsCamPitch += g_PcConfig.invertMouseY ? dPitch : -dPitch;

        /* Right stick (controller look parity). 0..255 centered at 128;
         * deadzone, then accumulate frame-rate-scaled. ry>0 = stick down →
         * look down by default; invert_controller_y flips it. */
        rx = (s32)g_Controller0->analogController.rightX - 128;
        ry = (s32)g_Controller0->analogController.rightY - 128;
        if (frozen) { rx = 0; ry = 0; }
        if (rx > -TP_STICK_DEADZONE && rx < TP_STICK_DEADZONE) rx = 0;
        if (ry > -TP_STICK_DEADZONE && ry < TP_STICK_DEADZONE) ry = 0;
        if (rx != 0 || ry != 0) {
            float cs   = g_PcConfig.controllerSensitivity; /* 0.1..4.0, default 1.0 */
            s32 sYaw   = TIMESTEP_SCALE_30_FPS(g_DeltaTime, (s32)(((rx * TP_STICK_YAW)   >> 7) * cs));
            s32 sPitch = TIMESTEP_SCALE_30_FPS(g_DeltaTime, (s32)(((ry * TP_STICK_PITCH) >> 7) * cs));
            g_TpsCamYaw   += sYaw;
            g_TpsCamPitch += g_PcConfig.invertControllerY ? sPitch : -sPitch;
        }

        /* Touch drag-look, in picture-height units: a drag the height of the
         * picture turns 180 degrees. Pitch is gentler, as with the mouse. */
        #define TP_TOUCH_YAW   Q12_ANGLE(180.0f)
        #define TP_TOUCH_PITCH Q12_ANGLE(110.0f)
        {
            extern int Pc_Touch_TakeLook(float* dx, float* dy);
            float      tdx, tdy;

            if (Pc_Touch_TakeLook(&tdx, &tdy) && !frozen)
            {
                float ts = g_PcConfig.touchLookSensitivity;
                s32   tPitch;

                if (ts <= 0.0f)
                    ts = 1.0f;
                g_TpsCamYaw   += (s32)(tdx * TP_TOUCH_YAW * ts);
                tPitch         = (s32)(tdy * TP_TOUCH_PITCH * ts);
                g_TpsCamPitch += g_PcConfig.invertControllerY ? tPitch : -tPitch;
                /* The controller's magnetic aim assist: a fingertip is no
                 * more precise than a thumbstick. */
                g_PcAimDevice = 1;
            }
        }

        /* Gyro aim, as a position change like the touch drag: the view turns
         * as far as the phone does at sensitivity 1. Drained every tick so a
         * turn made while gated off or frozen is not banked for later. Not
         * flipped by invert_controller_y: tilting the phone up is looking up. */
        {
            extern int Pc_Gyro_TakeLook(float* yaw, float* pitch);
            float      gYaw, gPitch;

            if (Pc_Gyro_TakeLook(&gYaw, &gPitch) && !frozen &&
                (g_PcConfig.gyroAim == 2 || isAiming))
            {
                const float toQ12 = 4096.0f / 6.2831853f;
                const float gs    = g_PcConfig.gyroSensitivity;

                g_TpsCamYaw   += (s32)(gYaw * toQ12 * gs);
                g_TpsCamPitch += (s32)(gPitch * toQ12 * gs);
                g_PcAimDevice  = 1;
            }
        }

        /* Sticky aim-device detection for aim-assist: mouse motion -> mouse;
         * else any stick deflection (right = look, left = move) -> controller. */
        {
            s32 lx = (s32)g_Controller0->analogController.leftX - 128;
            s32 ly = (s32)g_Controller0->analogController.leftY - 128;
            if (mdx != 0 || mdy != 0)
                g_PcAimDevice = 0;
            else if (rx != 0 || ry != 0 ||
                     lx > TP_STICK_DEADZONE || lx < -TP_STICK_DEADZONE ||
                     ly > TP_STICK_DEADZONE || ly < -TP_STICK_DEADZONE)
                g_PcAimDevice = 1;
        }

        g_TpsCamYaw = Q12_ANGLE_NORM_U(g_TpsCamYaw + Q12_ANGLE(360.0f));
        /* Look-down stops at 50 degrees so the orbit doesn't rise far over
         * Harry's head. */
        if (g_PcFpsCam) {
            /* First-person: allow looking down at the legs / up toward the sky,
             * but stay short of straight up/down so the forward vector + the
             * ratan2 in Vw_SetLookAtMatrix don't degenerate. */
            if (g_TpsCamPitch < -Q12_ANGLE(82.0f)) g_TpsCamPitch = -Q12_ANGLE(82.0f);
            if (g_TpsCamPitch >  Q12_ANGLE(82.0f)) g_TpsCamPitch =  Q12_ANGLE(82.0f);

            /* Yaw limit: you can mouse-look from straight-left to straight-right
             * (±90°) of Harry's BODY yaw, but not past his shoulders. When
             * moving or aiming the body snaps to the camera (player_control), so
             * the ±90° window rides along and turning is free; it only bites
             * while standing still — then the body catches up when you move. */
            {
                s32 yd = Math_AngleNormalizeSigned(g_TpsCamYaw - tp_hr->rotation.vy);
                if (yd >  Q12_ANGLE(90.0f))
                    g_TpsCamYaw = Q12_ANGLE_NORM_U(tp_hr->rotation.vy + Q12_ANGLE(90.0f) + Q12_ANGLE(360.0f));
                else if (yd < -Q12_ANGLE(90.0f))
                    g_TpsCamYaw = Q12_ANGLE_NORM_U(tp_hr->rotation.vy - Q12_ANGLE(90.0f) + Q12_ANGLE(360.0f));
            }
        } else {
            if (g_TpsCamPitch < -Q12_ANGLE(50.0f)) g_TpsCamPitch = -Q12_ANGLE(50.0f);
            if (g_TpsCamPitch >  Q12_ANGLE(50.0f)) g_TpsCamPitch =  Q12_ANGLE(50.0f);
        }
    }

    /* forward = (sin(yaw)*cos(pitch), -sin(pitch), cos(yaw)*cos(pitch))  Q12.
     * PSX -Y=up convention: pitch>0 (look up) → forward.y negative. */
    {
        /* First-person head-LOOK: fold Harry's animated head-bone rotation into
         * the view direction so the camera turns with his idle sway / melee lean
         * even when the mouse is still — the mouse look is layered on top. The
         * head bone's world orientation already contains the body yaw (it's a
         * child of the body), so express its forward relative to the body yaw to
         * get the head's local turn, then low-pass a reference to null the DC
         * rest orientation (same >>8 / tau ~4s as the position-sway ref below) so
         * the view rests neutral and only the sway/lean delta turns it. The
         * head-local +Z column is used as face-forward: for YAW this is exact
         * under any rest axis (a Y-rotation shifts every horizontal vector's yaw
         * equally, and the constant axis offset is removed by the reference). */
        s32 rearOfs;
        s32 viewYaw;
        s32 viewPitch = g_TpsCamPitch;
        /* Rear Look (held bind): swing the orbit 180 so the camera sits in front of
         * Harry and looks back past him. TPS/OTS only; FPS forces 0 (byte-identical). */
        {
            extern int g_PcRearLookActive;
            rearOfs = (g_PcRearLookActive && !g_PcFpsCam) ? Q12_ANGLE(180.0f) : 0;
        }
        viewYaw = g_TpsCamYaw + rearOfs;
        if (g_PcFpsCam && g_PcConfig.immersiveFpsHeadTracking)
        {
            const MATRIX* hm  = &g_SysWork.playerBoneCoords[HarryBone_Head].workm;
            s32   fX   = hm->m[0][2]; /* head-local +Z rotated to world, Q12 */
            s32   fY   = hm->m[1][2];
            s32   fZ   = hm->m[2][2];
            s32   hmag = SquareRoot0(SQUARE(fX) + SQUARE(fZ));
            q3_12 headYawW   = ratan2(fX, fZ);
            q3_12 headPitchW = ratan2(-fY, hmag);
            q3_12 headYawL   = Math_AngleNormalizeSigned(headYawW - tp_hr->rotation.vy);

            if (!s_fpsHeadRotValid)
            {
                if (g_GameWork.gameState == GameState_InGame &&
                    g_SysWork.sysState   == SysState_Gameplay)
                {
                    s_fpsHeadYawRef   = headYawL;
                    s_fpsHeadPitchRef = headPitchW;
                    s_fpsHeadRotValid = 1;
                }
            }
            else
            {
                s32 dYaw, dPitch, gain;

                /* Settle delay: Harry's idle head sway begins the instant he stops,
                 * so locking the view onto it immediately feels aggressive. Ease
                 * the follow in over a few seconds of standing still — the body
                 * animates normally, only the CAMERA's response is delayed. Any
                 * movement resets the timer; the reference keeps low-passing so the
                 * delta stays small when the gain finally rises (no pop). */
                #define FPS_LOOK_DELAY_MS 1500u  /* fully off for this long after stopping */
                #define FPS_LOOK_RAMP_MS  3500u  /* fully on by here (ramp over the gap) */
                {
                    static Uint32 s_lastMoveMs = 0;
                    Uint32 now   = SDL_GetTicks();
                    extern int Pc_AltCamMoveInput(void);
                    int    moving = Pc_AltCamMoveInput();
                    Uint32 still;
                    if (moving) s_lastMoveMs = now;
                    still = now - s_lastMoveMs;
                    if (still <= FPS_LOOK_DELAY_MS)      gain = 0;
                    else if (still >= FPS_LOOK_RAMP_MS)  gain = Q12(1.0f);
                    else gain = (s32)(((s64)(still - FPS_LOOK_DELAY_MS) << 12) /
                                      (FPS_LOOK_RAMP_MS - FPS_LOOK_DELAY_MS));
                }
                #undef FPS_LOOK_DELAY_MS
                #undef FPS_LOOK_RAMP_MS

                s_fpsHeadYawRef   += Math_AngleNormalizeSigned(headYawL   - s_fpsHeadYawRef)   >> 8;
                s_fpsHeadPitchRef += Math_AngleNormalizeSigned(headPitchW - s_fpsHeadPitchRef) >> 8;

                dYaw   = Math_AngleNormalizeSigned(headYawL   - s_fpsHeadYawRef);
                dPitch = Math_AngleNormalizeSigned(headPitchW - s_fpsHeadPitchRef);
                viewYaw   += (s32)(((s64)dYaw   * gain) >> 12);
                viewPitch += (s32)(((s64)dPitch * gain) >> 12);

                /* Safety: keep the composed pitch short of straight up/down so the
                 * ratan2 in Vw_SetLookAtMatrix doesn't degenerate. */
                if (viewPitch >  Q12_ANGLE(87.0f)) viewPitch =  Q12_ANGLE(87.0f);
                if (viewPitch < -Q12_ANGLE(87.0f)) viewPitch = -Q12_ANGLE(87.0f);
            }
        }
        else
        {
            /* Immersive head-tracking off (or non-FPS): re-seed the sway
             * reference next time it's enabled so the view doesn't jerk from a
             * stale frozen reference. */
            s_fpsHeadRotValid = 0;
        }

        s32 sy = Math_Sin(viewYaw);
        s32 cy = Math_Cos(viewYaw);
        s32 sp = Math_Sin(viewPitch);
        s32 cp = Math_Cos(viewPitch);

        s32 fwdX = (s32)((s64)sy * cp >> 12);
        s32 fwdY = -sp;
        s32 fwdZ = (s32)((s64)cy * cp >> 12);

        VECTOR3 tpCamPos, tpLookAt;
        s32     anchorY;
        #define TP_LOOKAT_DIST Q12(25.0f)

        if (!g_PcFpsCam)
        {
            s_fpsHeadRefValid = 0; /* re-capture the head-sway baseline on next FPS entry */
            s_fpsHeadRotValid = 0; /* re-seed the head-LOOK baseline on next FPS entry */
            s_FpsSwingPull       = 0; /* a stale pulled state would flash the head interior on FPS re-entry */
            g_PcFpsSwingHeadShow = 0;
        }

        if (g_PcFpsCam)
        {
            /* First-person: eye = Harry's root + the local between-the-arms offset,
             * rotated by Harry's BODY yaw (rotation.vy) — the SAME frame the L-key
             * logs the offset in, so a captured value reproduces the spot exactly
             * and each numpad axis is a fixed straight-line nudge (no orbit).
             * lookAt = eye + forward (forward still uses camYaw/pitch below — the
             * view direction is the mouse, the eye POSITION rides the body). */
            s32     eyeYaw = tp_hr->rotation.vy;
            s32     sYaw   = Math_Sin(eyeYaw);
            s32     cYaw   = Math_Cos(eyeYaw);
            VECTOR3 eyeLocal = g_PcFpsOffset;

            /* Head-follow: ride Harry's animated head bone so the view breathes and
             * sways with his idle animation instead of his body sliding out from
             * under a root-anchored eye. Take the head bone's body-local offset (its
             * world pos, Q8->Q12, inverse-rotated by body yaw), subtract the value
             * captured on FPS entry to isolate just the SWAY, and add it to the
             * tuned eye offset — so the baseline stays exactly the tuned spot. */
            {
                s32     hdx = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_Head].workm.t[0]) - tp_hr->position.vx;
                s32     hdy = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_Head].workm.t[1]) - tp_hr->position.vy;
                s32     hdz = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_Head].workm.t[2]) - tp_hr->position.vz;
                VECTOR3 headLocal;
                headLocal.vx = (s32)(((s64)hdx * cYaw - (s64)hdz * sYaw) >> 12);
                headLocal.vz = (s32)(((s64)hdx * sYaw + (s64)hdz * cYaw) >> 12);
                headLocal.vy = hdy;

                /* Seed the sway reference from settled gameplay (not the load/spawn
                 * pose), THEN low-pass it toward the head's running mean every frame.
                 * A FROZEN reference stays biased by whatever single pose it captured
                 * (never the idle mean), so the resting eye is off by a constant that
                 * differs per install — the recurring "FPS camera is off on a fresh
                 * install" bug. A TRACKING reference always re-centres, so the eye's
                 * resting position converges to the tuned baseline deterministically
                 * on every install; fast head motion (walk/turn/idle sway) still shows
                 * through, only the slow DC drift is removed. The time constant must
                 * stay WELL above the ~0.5-0.7s melee aim/swing lean, or the reference
                 * tracks the lean and cancels it — the eye must ride the head fully
                 * through an aim/swing. >>8 (tau ~4s @60fps) passes the lean and idle
                 * breathing while still nulling multi-second drift. */
                if (!s_fpsHeadRefValid)
                {
                    if (g_GameWork.gameState == GameState_InGame &&
                        g_SysWork.sysState   == SysState_Gameplay)
                    {
                        s_fpsHeadRef      = headLocal;
                        s_fpsHeadRefValid = 1;
                    }
                }
                else
                {
                    s_fpsHeadRef.vx += (headLocal.vx - s_fpsHeadRef.vx) >> 8;
                    s_fpsHeadRef.vy += (headLocal.vy - s_fpsHeadRef.vy) >> 8;
                    s_fpsHeadRef.vz += (headLocal.vz - s_fpsHeadRef.vz) >> 8;
                }

                if (s_fpsHeadRefValid)
                {
                    eyeLocal.vx += headLocal.vx - s_fpsHeadRef.vx;
                    eyeLocal.vy += headLocal.vy - s_fpsHeadRef.vy;
                    eyeLocal.vz += headLocal.vz - s_fpsHeadRef.vz;
                }

                {
                    extern VECTOR3 g_PcFpsHeadRefDbg, g_PcFpsHeadLocalDbg;
                    g_PcFpsHeadRefDbg   = s_fpsHeadRef;
                    g_PcFpsHeadLocalDbg = headLocal;
                }
            }

            tpCamPos.vx = tp_hr->position.vx + (s32)((s64)eyeLocal.vz * sYaw >> 12)
                                             + (s32)((s64)eyeLocal.vx * cYaw >> 12);
            tpCamPos.vz = tp_hr->position.vz + (s32)((s64)eyeLocal.vz * cYaw >> 12)
                                             - (s32)((s64)eyeLocal.vx * sYaw >> 12);
            tpCamPos.vy = tp_hr->position.vy + eyeLocal.vy;

            /* Melee arm clearance: with the eye in the head, raise/swing poses put
             * Harry's forearms right across the camera. Dolly the eye straight back
             * along the view axis by how much the nearest forearm/hand bone crowds
             * it — the camera backs off as the arms come up and eases home as the
             * swing carries them away, self-timed for every weapon's animation.
             * Gated to melee/unarmed attack input (guns don't raise into the face);
             * proximity keeps it inert while the arms are down. A ray toward the
             * pulled position keeps the dolly out of level geometry behind the eye. */
            {
                #define SWING_PULL_NEAR Q12(0.55f) /* arm distance where the dolly starts */
                #define SWING_PULL_WALL Q12(0.15f) /* keep-out margin from level geometry */
                /* Dolly cap is player-tunable (View & Aspect page / config
                 * fps_melee_swing, 0..1 world units); 0 disables the pullback. */
                const s32 swingPullMax = (s32)(g_PcConfig.fpsMeleeSwing * 4096.0f);
                s32 target = 0;

                if (g_SysWork.playerCombat.weaponAttack != NO_VALUE &&
                    g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                {
                    static const u8 ARM_BONES[4] = { HarryBone_LeftForearm, HarryBone_LeftHand,
                                                     HarryBone_RightForearm, HarryBone_RightHand };
                    s32 minDist = 0x7FFFFFFF;
                    s32 i;

                    for (i = 0; i < 4; i++)
                    {
                        const MATRIX* bm = &g_SysWork.playerBoneCoords[ARM_BONES[i]].workm;
                        s32 dx = Q8_TO_Q12(bm->t[0]) - tpCamPos.vx;
                        s32 dy = Q8_TO_Q12(bm->t[1]) - tpCamPos.vy;
                        s32 dz = Q8_TO_Q12(bm->t[2]) - tpCamPos.vz;
                        s32 d  = SquareRoot0(SQUARE(dx) + SQUARE(dy) + SQUARE(dz));
                        if (d < minDist) minDist = d;
                    }

                    if (minDist < SWING_PULL_NEAR)
                    {
                        /* 1.5x gain: bone origins (elbow/wrist) sit past the mesh
                         * surface that actually fills the view. */
                        target = (SWING_PULL_NEAR - minDist) + ((SWING_PULL_NEAR - minDist) >> 1);
                        if (target > swingPullMax) target = swingPullMax;
                    }
                }

                /* Ease: quick to extend (beat the raise), gentler to come home.
                 * Snap the tail so the timestep-scaled integer step can't stall. */
                {
                    s32 d = target - s_FpsSwingPull;
                    s_FpsSwingPull += TIMESTEP_SCALE_30_FPS(g_DeltaTime, (d > 0) ? (d >> 1) : (d >> 2));
                    d = target - s_FpsSwingPull;
                    if (d < 0) d = -d;
                    if (d < 24) s_FpsSwingPull = target;
                }

                /* Head visibility follows the ACTUAL dolly distance, not the swing
                 * state: below the threshold the camera is still inside the head.
                 * Hysteresis so it can't flicker around the edge. */
                if (s_FpsSwingPull > Q12(0.32f))
                    g_PcFpsSwingHeadShow = 1;
                else if (s_FpsSwingPull < Q12(0.22f))
                    g_PcFpsSwingHeadShow = 0;

                if (s_FpsSwingPull > 0)
                {
                    s32 pull = s_FpsSwingPull;
                    s_RayTrace pullTrace;
                    VECTOR3    back;
                    back.vx = tpCamPos.vx - (s32)((s64)(pull + SWING_PULL_WALL) * fwdX >> 12);
                    back.vy = tpCamPos.vy - (s32)((s64)(pull + SWING_PULL_WALL) * fwdY >> 12);
                    back.vz = tpCamPos.vz - (s32)((s64)(pull + SWING_PULL_WALL) * fwdZ >> 12);
                    if (Ray_TraceQuery(&pullTrace, &tpCamPos, &back) && pullTrace.hasHit)
                    {
                        s32 safe = pullTrace.hitDistance - SWING_PULL_WALL;
                        if (safe < 0)    safe = 0;
                        if (safe < pull) pull = safe;
                    }
                    tpCamPos.vx -= (s32)((s64)pull * fwdX >> 12);
                    tpCamPos.vy -= (s32)((s64)pull * fwdY >> 12);
                    tpCamPos.vz -= (s32)((s64)pull * fwdZ >> 12);
                }
                #undef SWING_PULL_NEAR
                #undef SWING_PULL_WALL
            }

            g_PcCamAppliedPos   = tpCamPos;
            g_PcCamAppliedValid = 1;
            /* Publish the view-forward (world Q12) + eye pos so the flashlight can
             * aim where the player looks, from the eye, in FPS — see func_800554C4. */
            g_PcFpsViewFwd.vx = fwdX;
            g_PcFpsViewFwd.vy = fwdY;
            g_PcFpsViewFwd.vz = fwdZ;
            g_PcFpsEyePos     = tpCamPos;
            tpLookAt.vx = tpCamPos.vx + (s32)((s64)TP_LOOKAT_DIST * fwdX >> 12);
            tpLookAt.vy = tpCamPos.vy + (s32)((s64)TP_LOOKAT_DIST * fwdY >> 12);
            tpLookAt.vz = tpCamPos.vz + (s32)((s64)TP_LOOKAT_DIST * fwdZ >> 12);
        }
        else
        {
            /* Camera D units BACK along forward, lifted by TP_HEIGHT */
            tpCamPos.vx = tp_hr->position.vx - (s32)((s64)s_tpDist * fwdX >> 12);
            tpCamPos.vy = tp_hr->position.vy - (s32)((s64)s_tpDist * fwdY >> 12) + TP_HEIGHT;
            tpCamPos.vz = tp_hr->position.vz - (s32)((s64)s_tpDist * fwdZ >> 12);

            /* lookAt projects FAR ahead (anti-jitter), Y-anchored to Harry's chest
             * so the screen-center crosshair lands on him, biased by pitch. */
            anchorY     = tp_hr->position.vy + TP_LOOKAT_OFS;
            tpLookAt.vx = tpCamPos.vx + (s32)((s64)TP_LOOKAT_DIST * fwdX >> 12);
            tpLookAt.vy = anchorY     + (s32)((s64)TP_LOOKAT_DIST * fwdY >> 12);
            tpLookAt.vz = tpCamPos.vz + (s32)((s64)TP_LOOKAT_DIST * fwdZ >> 12);
            g_PcAltCamViewFwd.vx = fwdX;
            g_PcAltCamViewFwd.vy = fwdY;
            g_PcAltCamViewFwd.vz = fwdZ;
        }
        #undef TP_LOOKAT_DIST

        /* Over-the-Shoulder: shift the camera + look target laterally so Harry
         * sits to one side; more while aiming. g_OtsSide (middle-mouse) flips it.
         *
         * tps_ots_aim (on by default) gives plain Thirdperson the same shoulder
         * framing WHILE AIMING ONLY: its resting offset is 0, so the camera eases
         * over Harry's shoulder as he raises the gun and back to centre as he
         * lowers it. The branch is entered every frame in that mode — not only
         * while aiming — precisely so s_otsOff can ease both ways instead of
         * snapping. With the option off, Thirdperson never enters it and the
         * camera stays centred exactly as before. */
        /* Camera position offset: lateral (X, along the right vector; g_OtsSide and
         * Rear Look flip the shoulder) and vertical (Y). Each camera has a rest and
         * an aim target the view eases between. Defaults reproduce the old
         * OTS_OFFSET (0.55) / OTS_OFFSET_AIM (0.9): OTS rests over the shoulder, TPS
         * rests centred and only swings to its aim offset when tps_ots_aim is on.
         * All four (rest/aim X/Y) are player-tunable per mode (View & Aspect page).
         * FPS is excluded -- its eye is already at Harry's head. */
        if (!g_PcFpsCam)
        {
            s32 restX, restY, aimX, aimY;
            if (g_ControlStyle == ControlStyle_Ots)
            {
                restX = g_PcConfig.otsRestX; restY = g_PcConfig.otsRestY;
                aimX  = g_PcConfig.otsAimX;  aimY  = g_PcConfig.otsAimY;
            }
            else
            {
                restX = g_PcConfig.tpsRestX; restY = g_PcConfig.tpsRestY;
                if (g_PcConfig.tpsOtsAim) { aimX = g_PcConfig.tpsAimX; aimY = g_PcConfig.tpsAimY; }
                else                      { aimX = restX;              aimY = restY; }
            }
            {
                s32 rX = Math_Cos(g_TpsCamYaw + rearOfs);   /* right vector = (cos yaw, -sin yaw); +rearOfs flips the shoulder with Rear Look */
                s32 rZ = -Math_Sin(g_TpsCamYaw + rearOfs);
                s32 targetX = (isAiming ? aimX : restX) * g_OtsSide; /* g_OtsSide flips X only */
                s32 targetY = (isAiming ? aimY : restY);
                s32 ox, oz;
                s_otsOff  += (targetX - s_otsOff)  >> 3;
                s_otsOffY += (targetY - s_otsOffY) >> 3;
                ox = (s32)((s64)s_otsOff * rX >> 12);
                oz = (s32)((s64)s_otsOff * rZ >> 12);
                tpCamPos.vx += ox; tpCamPos.vz += oz; tpCamPos.vy += s_otsOffY;
                tpLookAt.vx += ox; tpLookAt.vz += oz; tpLookAt.vy += s_otsOffY;
            }
        }

#ifdef SH_PC_PORT
        /* Third-person camera-wall collision: keep the eye from clipping through
         * level geometry. Cast from Harry's head out to the computed eye; on a wall
         * hit, pull the eye in along that line to just short of the wall. TPS/OTS
         * only — the FPS eye already sits at Harry's head.
         *
         * The pivot sits at HEAD height, not the chest look-anchor. Pulling the eye
         * toward the chest dropped it to waist level against a close wall and framed
         * Harry's back/backside — the "ass camera", worst on room entry where the
         * persisted orbit aims the eye straight into the wall behind him. From the
         * head anchor the eye instead stays level with his head as it comes in, and
         * the look target is lifted toward the head in step with the pull (lookRaiseY)
         * so the close shot centers on his head rather than tilting down at his chest.
         * At the full orbit distance the lift is 0, so the normal framing is unchanged.
         *
         * The pull-in is computed whenever we are not in FPS, into aimEye. With
         * tps_camera_collision = 1 (default) it also becomes the render eye. With 0 the
         * render eye keeps its full orbit distance and is allowed through geometry —
         * what that option asks for — and aimEye survives only to keep the free-aim ray
         * out of the wall (see the publish below). */
        VECTOR3 aimEye = tpCamPos;
        s32     lookRaiseY = 0;   /* upward look-target lift toward the head, applied with the pull-in */
        if (!g_PcFpsCam)
        {
            #define CAM_COLL_MARGIN Q12(0.25f)
            #define CAM_COLL_MIN    Q12(0.35f)
            #define TP_HEAD_OFS     Q12(-1.55f)  /* Harry's head height above his root (Y-up = negative) */
            s_RayTrace camTrace;
            VECTOR3    pivot;
            s32        headAnchorY = tp_hr->position.vy + TP_HEAD_OFS;
            pivot.vx = tp_hr->position.vx;
            pivot.vy = headAnchorY;
            pivot.vz = tp_hr->position.vz;

            if (Ray_TraceQuery(&camTrace, &pivot, &tpCamPos) && camTrace.hasHit)
            {
                s32 dx  = tpCamPos.vx - pivot.vx;
                s32 dy  = tpCamPos.vy - pivot.vy;
                s32 dz  = tpCamPos.vz - pivot.vz;
                s32 ax  = dx >> 6, ay = dy >> 6, az = dz >> 6;
                s32 full = SquareRoot0(SQUARE(ax) + SQUARE(ay) + SQUARE(az)) << 6;
                if (full > 0 && camTrace.hitDistance < full)
                {
                    s32 safe = camTrace.hitDistance - CAM_COLL_MARGIN;
                    s32 frac;
                    s32 pullT;
                    if (safe < CAM_COLL_MIN) { safe = CAM_COLL_MIN; }
                    frac = (s32)(((s64)safe << 12) / full);
                    aimEye.vx = pivot.vx + (s32)(((s64)dx * frac) >> 12);
                    aimEye.vy = pivot.vy + (s32)(((s64)dy * frac) >> 12);
                    aimEye.vz = pivot.vz + (s32)(((s64)dz * frac) >> 12);

                    /* pullT: 0 at the full orbit distance, 1 when pulled to the
                     * minimum. Lift the look target from the chest anchor toward the
                     * head by that fraction, so the framing rises with the eye. */
                    pullT = Q12(1.0f) - frac;
                    if (pullT < 0)         pullT = 0;
                    if (pullT > Q12(1.0f)) pullT = Q12(1.0f);
                    lookRaiseY = (s32)(((s64)(headAnchorY - anchorY) * pullT) >> 12);
                }
            }
            #undef CAM_COLL_MARGIN
            #undef CAM_COLL_MIN
            #undef TP_HEAD_OFS

            if (g_PcConfig.tpsCameraCollision)
            {
                tpCamPos     = aimEye;
                tpLookAt.vy += lookRaiseY;
            }
        }

        /* Publish the camera eye + forward for free-aim (set AFTER the OTS lateral
         * offset so the eye matches the rendered view). The aim ray in
         * Player_CombatUpdate is cast from g_TpsCamPos along g_TpsCamFwd.
         *
         * Forward must be the ACTUAL view direction (render eye -> lookAt), NOT the raw
         * orbit forward (fwdX/Y/Z): tpLookAt.vy is anchored to Harry's chest, so the
         * screen-center ray has a different PITCH than the orbit forward. Publishing
         * the orbit forward made the aim ray (and the bullet) miss screen-center
         * vertically. unit(lookAt - eye) passes through the reticle at every depth. */
        g_TpsCamPos = tpCamPos;
        {
            s32 dx  = tpLookAt.vx - tpCamPos.vx;
            s32 dy  = tpLookAt.vy - tpCamPos.vy;
            s32 dz  = tpLookAt.vz - tpCamPos.vz;
            s32 ax  = dx >> 6, ay = dy >> 6, az = dz >> 6; /* avoid SQUARE overflow */
            s32 mag = SquareRoot0(SQUARE(ax) + SQUARE(ay) + SQUARE(az));
            if (mag > 0)
            {
                g_TpsCamFwd.vx = (s32)(((s64)ax << 12) / mag);
                g_TpsCamFwd.vy = (s32)(((s64)ay << 12) / mag);
                g_TpsCamFwd.vz = (s32)(((s64)az << 12) / mag);
            }
            else
            {
                g_TpsCamFwd.vx = fwdX;
                g_TpsCamFwd.vy = fwdY;
                g_TpsCamFwd.vz = fwdZ;
            }
        }

        /* tps_camera_collision = 0: the render eye is allowed through walls, but the
         * shot must not be. Player_CombatUpdate traces this ray against level geometry
         * with a DOUBLE-SIDED surface test, so an origin sitting behind a wall hits
         * that wall first and flips the shot ~180 degrees back into it — Harry would
         * fire backwards whenever he backed into a corner.
         *
         * Slide the origin forward ALONG THE VIEW LINE by however far the pull-in would
         * have moved the eye. Using the pulled-in point itself as the origin is wrong:
         * the pull runs along pivot->eye, which is ~11 degrees off the view direction
         * (tpLookAt.vy is anchored to Harry's chest, not to the eye) and is measured
         * from an un-shifted pivot, so it also cancels part of the OTS shoulder offset.
         * That point is off the reticle line, and a ray from it is PARALLEL to the line
         * the player is aiming along — a constant miss at every range. Projecting the
         * displacement onto g_TpsCamFwd keeps origin and reticle collinear.
         *
         * No-op when collision is on (aimEye == tpCamPos) and in FPS (block skipped). */
        if (!g_PcFpsCam && !g_PcConfig.tpsCameraCollision)
        {
            s32 dx = aimEye.vx - tpCamPos.vx;
            s32 dy = aimEye.vy - tpCamPos.vy;
            s32 dz = aimEye.vz - tpCamPos.vz;
            s64 t  = ((s64)dx * g_TpsCamFwd.vx +
                      (s64)dy * g_TpsCamFwd.vy +
                      (s64)dz * g_TpsCamFwd.vz) >> 12; /* Q12 distance along the view line */
            if (t > 0)
            {
                g_TpsCamPos.vx = tpCamPos.vx + (s32)((t * g_TpsCamFwd.vx) >> 12);
                g_TpsCamPos.vy = tpCamPos.vy + (s32)((t * g_TpsCamFwd.vy) >> 12);
                g_TpsCamPos.vz = tpCamPos.vz + (s32)((t * g_TpsCamFwd.vz) >> 12);
            }
        }
#endif
        Vw_SetLookAtMatrix(&tpCamPos, &tpLookAt);
        vwSetViewInfo();
    }

    Pc_CameraFov_Update(0);

    #undef TP_DIST
    #undef TP_DIST_AIM
    #undef TP_DIST_AIM_MAX
    #undef TP_HEIGHT
    #undef TP_LOOKAT_OFS
    #undef TP_MOUSE_SENS
    #undef TP_PITCH_SENS
    #undef TP_STICK_DEADZONE
    #undef TP_STICK_YAW
    #undef TP_STICK_PITCH
    #undef TP_TOUCH_YAW
    #undef TP_TOUCH_PITCH
}

/* Auto-repeat with acceleration for the keyframe-inspector , / . keys: steps
 * once on the press edge, then after a short delay repeats at an accelerating
 * rate, ramping from ~4/s up to a 10/s top speed the longer the key is held.
 * pressMs/lastMs are per-key static timers. Returns 1 on the frames it fires. */
static int Kf_HoldRepeat(int cur, int prev, Uint32* pressMs, Uint32* lastMs)
{
    Uint32 now = SDL_GetTicks();

    if (cur && !prev) { /* fresh press: fire immediately */
        *pressMs = now;
        *lastMs  = now;
        return 1;
    }
    if (cur && prev) { /* held */
        Uint32 held = now - *pressMs;
        if (held >= 350) { /* initial delay before auto-repeat kicks in */
            int interval = 250 - (int)((held - 350) / 10); /* 250ms -> 100ms over ~1.5s */
            if (interval < 100) interval = 100;            /* 100ms = 10/s top speed */
            if ((now - *lastMs) >= (Uint32)interval) {
                *lastMs = now;
                return 1;
            }
        }
    }
    return 0;
}

/* ---- Free camera (Numpad * / quick options "Free camera") -------------
 * Photo-mode style: mouse look, W/A/S/D move, E/Q up/down, wheel speed,
 * Shift fast, Ctrl slow, Space steady, comma cruise, H hides the controls
 * panel (pc_freecam_hud.c). Harry stays where he is (his pad input is
 * swallowed while it is on, see the pad-suppression block in MainLoop). Moving
 * him is not offered: chunk streaming, texture claims and the whole-map
 * outdoor gate all key off his cell, so relocating him mid-flight dropped
 * large parts of the town. Shared by the key and the quick options
 * row, and applied on every early-return path of DebugCamera_Update so it also
 * works with debug keys off and holds its view while the quick options /
 * console are open. */
#define FC_MOVE_SPEED  640  /* Q12 units per 60 fps frame at x1 (~9u/s) */
#define FC_VERT_SPEED  384
#define FC_MOUSE_YAW   6    /* Q12 angle units per mouse pixel */
#define FC_MOUSE_PITCH 4
/* Controller look tuning for the free camera; mirrors the TPS cam's
 * TP_STICK_* so both cameras feel the same on a pad. */
#define FC_STICK_DEADZONE 24
#define FC_STICK_YAW      40
#define FC_STICK_PITCH    28
#define FC_PITCH_MAX   900  /* ~79 degrees either way */
/* Ease times (seconds) toward the wanted velocity / look rate. Free flight
 * stays responsive; steady is long enough to hide hand jitter on a pan. */
#define FC_EASE_MOVE   0.12f
#define FC_EASE_STEADY 0.60f
#define FC_EASE_LOOK   0.25f
#define FC_STEADY_MUL  0.25f
#define FC_SPEED_MIN   (1.0f / 32.0f)
#define FC_SPEED_MAX   32.0f

/* Read by the controls panel (pc_freecam_hud.c). */
int   g_PcFreeCamHudHidden = 0;
int   g_PcFreeCamSteady    = 0;
int   g_PcFreeCamCruise    = 0;
float g_PcFreeCamSpeedMul  = 1.0f;

static float         s_fcVel[3];      /* Q12 units per second */
static float         s_fcCruiseVel[3];
static float         s_fcYaw, s_fcPitch; /* fractional shadows of g_DebugCamAngleY/X */
static float         s_fcLookVel[2];
static float         s_fcTrackYaw, s_fcTrackPitch;
static unsigned char s_fcKeyPrev[2];

void Pc_FreeCam_Set(int on)
{
    on = on ? 1 : 0;
    if (on == g_DebugCamEnabled)
        return;
    g_DebugCamEnabled = on;
    if (on) {
        extern int  g_PsyX_WheelNotches;
        extern void Pc_FreeCamHud_Preload(void);
        /* Start from the current camera so switching on is seamless. */
        vcGetNowCamPos(&g_DebugCamPos);
        g_DebugCamAngleY = g_SysWork.cameraAngleY;
        g_DebugCamAngleX = 0;
        g_DebugCamInited = 1;
        s_fcYaw   = (float)(g_DebugCamAngleY & 0xFFF);
        s_fcPitch = 0.0f;
        memset(s_fcVel, 0, sizeof(s_fcVel));
        memset(s_fcLookVel, 0, sizeof(s_fcLookVel));
        /* Held keys must be released before they toggle anything. */
        memset(s_fcKeyPrev, 1, sizeof(s_fcKeyPrev));
        g_PcFreeCamCruise   = 0;
        g_PcFreeCamSteady   = 0;
        g_PsyX_WheelNotches = 0;
        Pc_FreeCamHud_Preload();
        SDL_GetRelativeMouseState(NULL, NULL); /* drop travel accumulated before capture */
        /* Fog off by default. Outdoors the fog wall sits a few units past
         * Harry, so a camera that flies anywhere useful is already behind it
         * and the whole world renders as flat fog colour -- the grey void.
         * Numpad . turns it back on when the fog itself is what you want to
         * look at. */
        g_DebugFogDisabled = 1;
        SH_DBG_ECHO("[FREECAM] on -- controls panel bottom-left, H hides it");
    } else {
        g_SysWork.playerWork.player.model.anim.flags |= AnimFlag_Visible;
        g_SysWork.playerWork.extra.model.anim.flags |= AnimFlag_Visible;
        SH_DBG_ECHO("[FREECAM] off");
    }
}

static int Pc_FreeCam_KeyEdge(const unsigned char* ks, int sc, int slot)
{
    int cur = ks[sc] != 0;
    int hit = cur && !s_fcKeyPrev[slot];
    s_fcKeyPrev[slot] = (unsigned char)cur;
    return hit;
}

static void Pc_FreeCam_Input(void)
{
    extern int           g_PsyX_WheelNotches;
    const unsigned char* ks = g_sdlKeyboardState;
    int   mdx = 0, mdy = 0, moving = 0, i, notches;
    float ms  = g_PcConfig.mouseSensitivity;
    float dt, dYaw, dPitch, speed, vspeed, k;
    float yawR, pitchR, fwd[3], right[3], wish[3] = { 0.0f, 0.0f, 0.0f }, vert = 0.0f, target[3];

    if (!ks)
        return;

    dt = (float)g_DeltaTime / 4096.0f;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;

    if (Pc_FreeCam_KeyEdge(ks, SDL_SCANCODE_H, 0))
        g_PcFreeCamHudHidden ^= 1;
    if (Pc_FreeCam_KeyEdge(ks, SDL_SCANCODE_COMMA, 1)) {
        g_PcFreeCamCruise ^= 1;
        memcpy(s_fcCruiseVel, s_fcVel, sizeof(s_fcVel));
    }

    /* Steady locks the travel direction where it was when Space went down, so
     * a dolly stays on its line while the look pans. */
    if (ks[SDL_SCANCODE_SPACE] && !g_PcFreeCamSteady) {
        s_fcTrackYaw   = s_fcYaw;
        s_fcTrackPitch = s_fcPitch;
    }
    g_PcFreeCamSteady = ks[SDL_SCANCODE_SPACE] != 0;

    notches = g_PsyX_WheelNotches;
    g_PsyX_WheelNotches = 0;
    for (; notches > 0; notches--) g_PcFreeCamSpeedMul *= 1.25f;
    for (; notches < 0; notches++) g_PcFreeCamSpeedMul /= 1.25f;
    if (g_PcFreeCamSpeedMul < FC_SPEED_MIN) g_PcFreeCamSpeedMul = FC_SPEED_MIN;
    if (g_PcFreeCamSpeedMul > FC_SPEED_MAX) g_PcFreeCamSpeedMul = FC_SPEED_MAX;
    /* Snap near 1 so the panel can read x1.00 again after scrolling back. */
    if (g_PcFreeCamSpeedMul > 0.99f && g_PcFreeCamSpeedMul < 1.01f) g_PcFreeCamSpeedMul = 1.0f;

    SDL_GetRelativeMouseState(&mdx, &mdy);
    {
        /* The location marker leaves the pointer free for clicking; the look
         * is on the right mouse button there. */
        extern int Pc_LocMarker_WantsCursor(void);
        if (Pc_LocMarker_WantsCursor())
            mdx = mdy = 0;
    }
    dYaw   = (float)mdx * FC_MOUSE_YAW * ms;
    /* AngleX positive = looking down; mouse up (mdy < 0) looks up. */
    dPitch = (float)mdy * FC_MOUSE_PITCH * ms * (g_PcConfig.invertMouseY ? -1.0f : 1.0f);

    /* Controller look (right stick), parity with the alt-camera scheme in
     * Pc_TpsCamera_Apply: same deadzone, controller sensitivity, invert flag
     * and 30fps time-scale, so the free camera reads identically to the TPS
     * cam. Adds on top of the mouse, exactly as the TPS path does. */
    if (g_Controller0)
    {
        s32 rx = (s32)g_Controller0->analogController.rightX - 128;
        s32 ry = (s32)g_Controller0->analogController.rightY - 128;
        if (rx > -FC_STICK_DEADZONE && rx < FC_STICK_DEADZONE) rx = 0;
        if (ry > -FC_STICK_DEADZONE && ry < FC_STICK_DEADZONE) ry = 0;
        if (rx != 0 || ry != 0)
        {
            float cs = g_PcConfig.controllerSensitivity;
            dYaw   += (float)TIMESTEP_SCALE_30_FPS(g_DeltaTime, (s32)(((rx * FC_STICK_YAW)   >> 7) * cs));
            dPitch += (float)TIMESTEP_SCALE_30_FPS(g_DeltaTime, (s32)(((ry * FC_STICK_PITCH) >> 7) * cs)) *
                      (g_PcConfig.invertControllerY ? -1.0f : 1.0f);
        }
    }

    if (g_PcFreeCamSteady && dt > 0.0f) {
        k = 1.0f - expf(-dt / FC_EASE_LOOK);
        s_fcLookVel[0] += (dYaw   * FC_STEADY_MUL / dt - s_fcLookVel[0]) * k;
        s_fcLookVel[1] += (dPitch * FC_STEADY_MUL / dt - s_fcLookVel[1]) * k;
        dYaw   = s_fcLookVel[0] * dt;
        dPitch = s_fcLookVel[1] * dt;
    } else {
        s_fcLookVel[0] = (dt > 0.0f) ? dYaw / dt : 0.0f;
        s_fcLookVel[1] = (dt > 0.0f) ? dPitch / dt : 0.0f;
    }
    s_fcYaw += dYaw;
    while (s_fcYaw >= 4096.0f) s_fcYaw -= 4096.0f;
    while (s_fcYaw < 0.0f)     s_fcYaw += 4096.0f;
    s_fcPitch += dPitch;
    if (s_fcPitch >  FC_PITCH_MAX) s_fcPitch =  FC_PITCH_MAX;
    if (s_fcPitch < -FC_PITCH_MAX) s_fcPitch = -FC_PITCH_MAX;
    g_DebugCamAngleY = (s32)s_fcYaw & 0xFFF;
    g_DebugCamAngleX = (s32)s_fcPitch;

    speed = (float)FC_MOVE_SPEED * 60.0f * g_PcFreeCamSpeedMul;
    if (ks[SDL_SCANCODE_LSHIFT] || ks[SDL_SCANCODE_RSHIFT]) speed *= 4.0f;
    if (ks[SDL_SCANCODE_LCTRL]) speed *= 0.25f;
    /* R1 = fast (Shift), L1 = slow (Ctrl). */
    if (g_Controller0 && (g_Controller0->heldBtnFlags & ControllerFlag_R1)) speed *= 4.0f;
    if (g_Controller0 && (g_Controller0->heldBtnFlags & ControllerFlag_L1)) speed *= 0.25f;
    if (g_PcFreeCamSteady) speed *= FC_STEADY_MUL;
    vspeed = speed * ((float)FC_VERT_SPEED / (float)FC_MOVE_SPEED);

    /* Fly along the view direction: forward carries the pitch too (+Y is down). */
    yawR   = (g_PcFreeCamSteady ? s_fcTrackYaw   : s_fcYaw)   * (6.2831853f / 4096.0f);
    pitchR = (g_PcFreeCamSteady ? s_fcTrackPitch : s_fcPitch) * (6.2831853f / 4096.0f);
    fwd[0]   = sinf(yawR) * cosf(pitchR);
    fwd[1]   = sinf(pitchR);
    fwd[2]   = cosf(yawR) * cosf(pitchR);
    right[0] = cosf(yawR);
    right[1] = 0.0f;
    right[2] = -sinf(yawR);

    {
        float f = (float)((ks[SDL_SCANCODE_W] != 0) - (ks[SDL_SCANCODE_S] != 0));
        float r = (float)((ks[SDL_SCANCODE_D] != 0) - (ks[SDL_SCANCODE_A] != 0));
        vert = (float)(((ks[SDL_SCANCODE_Q] || ks[SDL_SCANCODE_C]) != 0) - (ks[SDL_SCANCODE_E] != 0));

        /* Controller move (left stick) + R2/L2 vertical, scaled by deflection
         * so a light push creeps. Stick up (ly<0) = forward. */
        if (g_Controller0)
        {
            s32 lx = (s32)g_Controller0->analogController.leftX - 128;
            s32 ly = (s32)g_Controller0->analogController.leftY - 128;
            if (lx > -FC_STICK_DEADZONE && lx < FC_STICK_DEADZONE) lx = 0;
            if (ly > -FC_STICK_DEADZONE && ly < FC_STICK_DEADZONE) ly = 0;
            f += (float)-ly / 128.0f;
            r += (float)lx / 128.0f;
            if (g_Controller0->heldBtnFlags & ControllerFlag_R2) vert -= 1.0f;
            if (g_Controller0->heldBtnFlags & ControllerFlag_L2) vert += 1.0f;
        }
        for (i = 0; i < 3; i++)
            wish[i] = fwd[i] * f + right[i] * r;
        moving = (f != 0.0f || r != 0.0f || vert != 0.0f);
    }
    for (i = 0; i < 3; i++)
        target[i] = wish[i] * speed;
    target[1] += vert * vspeed;

    /* Cruise holds the last velocity; any move input re-aims it. */
    if (g_PcFreeCamCruise) {
        if (moving)
            memcpy(s_fcCruiseVel, target, sizeof(target));
        memcpy(target, s_fcCruiseVel, sizeof(target));
    }

    k = (dt > 0.0f) ? 1.0f - expf(-dt / (g_PcFreeCamSteady ? FC_EASE_STEADY : FC_EASE_MOVE)) : 0.0f;
    for (i = 0; i < 3; i++)
        s_fcVel[i] += (target[i] - s_fcVel[i]) * k;
    g_DebugCamPos.vx += (s32)(s_fcVel[0] * dt);
    g_DebugCamPos.vy += (s32)(s_fcVel[1] * dt);
    g_DebugCamPos.vz += (s32)(s_fcVel[2] * dt);
}

static void Pc_FreeCam_Apply(void)
{
    s32 sinY    = Math_Sin(g_DebugCamAngleY);
    s32 cosY    = Math_Cos(g_DebugCamAngleY);
    s32 forward = (s32)((s64)20480 * Math_Cos(g_DebugCamAngleX) >> 12);

    g_DebugCamLookAt.vx = g_DebugCamPos.vx + (s32)((s64)forward * sinY >> 12);
    g_DebugCamLookAt.vy = g_DebugCamPos.vy + (s32)((s64)20480 * Math_Sin(g_DebugCamAngleX) >> 12);
    g_DebugCamLookAt.vz = g_DebugCamPos.vz + (s32)((s64)forward * cosY >> 12);

    Vw_SetLookAtMatrix(&g_DebugCamPos, &g_DebugCamLookAt);
    vwSetViewInfo();
}

void DebugCamera_Update(void)
{
    #define DBG_CAM_MOVE_SPEED 128   /* Q12(0.03125) — slow enough to dial in the FPS-cam spot */
    #define DBG_CAM_TURN_SPEED 6
    #define DBG_CAM_VERT_SPEED 64

    if (!g_sdlKeyboardState) return;
#ifdef SH_PC_PORT
    /* Master gate for all dev/cheat keys (numpad cam, top-row digits, give-
     * weapon cheats, kill-Harry, noclip, etc.). Off unless allow_debug_controls
     * is set in config. */
    {
        extern int g_PcAllowDebugControls;
        if (!g_PcAllowDebugControls) {
            /* The free camera is a user feature (quick options row), so it
             * flies with the dev keys off too. */
            if (g_DebugCamEnabled && g_GameWork.gameState == GameState_InGame) {
                Pc_FreeCam_Input();
                Pc_FreeCam_Apply();
                return;
            }
            /* TPS is a normal (non-debug) camera now: apply it even with dev
             * keys off, then skip the dev-key handlers below. Classic just
             * lets the game camera stand. */
            if (Pc_AltCamStateOk() && !g_DebugCamEnabled && g_DebugThirdPersonCam)
                Pc_TpsCamera_Apply();
            return;
        }
    }
    /* Console input mode: typed characters land on the same top-row keys the
     * debug binds use (0-9, -, =), and the controller suppression doesn't
     * cover these direct SDL reads — block them all while typing. */
    {
        extern int g_PcConsoleInputActive;
        extern int g_PcQuickOptionsActive;
        if (g_PcConsoleInputActive || g_PcQuickOptionsActive) {
            /* Keep the alternate (TPS/OTS/FPS) camera applied while the console
             * is open, so the frozen frame shows the exact view you were looking
             * at instead of snapping back to the default game camera. The look
             * input is held still inside Pc_TpsCamera_Apply (frozen), so the
             * angle doesn't drift while you type. */
            if (g_DebugCamEnabled && g_GameWork.gameState == GameState_InGame) {
                /* Hold the free camera's view (no input) under the panel. */
                Pc_FreeCam_Apply();
                return;
            }
            /* Panel open but the game left InGame (load, death, warm reset):
             * fall through to the gate below so the free camera is ended
             * properly instead of being held across the transition. The free
             * cam toggle lives in this very panel, so this is the common path. */
            if (g_DebugCamEnabled)
                Pc_FreeCam_Set(0);
            if (Pc_AltCamStateOk() && !g_DebugCamEnabled && g_DebugThirdPersonCam)
                Pc_TpsCamera_Apply();
            return;
        }
    }
#endif
    if (g_GameWork.gameState != GameState_InGame)
    {
#ifdef SH_PC_PORT
        /* Leaving the game (death, warm reset, menus) ends the free camera. */
        if (g_DebugCamEnabled)
            Pc_FreeCam_Set(0);
#endif
#ifdef SH_PC_PORT
        /* With allow_debug_controls on, the two early-return blocks above are
         * skipped and the alternate camera is applied further down (past this
         * gate). The inventory hands gameState to LoadStatusScreen while the
         * world is STILL being drawn, so this return stopped applying it for
         * that frame and the world rendered through the game's classic camera --
         * the one-frame snap. Apply the camera here too, but keep the debug-key
         * handlers below gated on InGame as before. */
        if (Pc_AltCamStateOk() && !g_DebugCamEnabled && g_DebugThirdPersonCam)
            Pc_TpsCamera_Apply();
#endif
        return;
    }

    /* (Esc warm-reboot / title quit moved to DbgOverlay_Update so it works without
     * debug controls and in every game state, including the title menu.) */

    /* Numpad *: toggle debug camera on/off (edge-triggered) */
    {
        int cur = g_sdlKeyboardState[SDL_SCANCODE_KP_MULTIPLY];
        if (cur && !g_DebugCamTogglePrev)
            Pc_FreeCam_Set(!g_DebugCamEnabled);
        g_DebugCamTogglePrev = cur;
    }

    /* Fog toggle moved to main loop (runs after game sets fog params) */


    /* Numpad 1: (unbound — collision toggle moved to top-row 0) */

    /* (Third-person camera toggle moved out of debug controls: it's now the
     * rebindable Change-Camera action / control_style config, handled every
     * frame by Pc_ControlStyleUpdate.) */

    /* Kill Harry moved to the `kill` console command (was number key 1). */



    /* Keyframe inspector scrub. The viewer itself is a Quick Options > Debug
     * row now (the K key is gone); , / . step the keyframe down / up while it
     * is on. Used to find the
     * exact authored pose index for the aim shim (e.g. the gun-forward frame).
     * The actual pose override + clamp to the anim header's keyframe count live
     * in Player_Update (player_control.c); here we just drive the index. */
    {
        static int    prevComma = 0, prevPeriod = 0;
        static Uint32 commaPress = 0, commaLast = 0, periodPress = 0, periodLast = 0;
        int curComma  = g_sdlKeyboardState[SDL_SCANCODE_COMMA];
        int curPeriod = g_sdlKeyboardState[SDL_SCANCODE_PERIOD];
        if (g_DebugAnimKfView) {
            /* Hold , / . to scroll, accelerating up to 10/s the longer it's held.
             * Any manual scrub also stops loop playback. */
            if (Kf_HoldRepeat(curComma, prevComma, &commaPress, &commaLast)) {
                if (g_DebugAnimKf > 0) g_DebugAnimKf--;
                g_DebugAnimPlaying = 0;
            }
            if (Kf_HoldRepeat(curPeriod, prevPeriod, &periodPress, &periodLast)) {
                g_DebugAnimKf++;
                g_DebugAnimPlaying = 0;
            }
            /* Echo on a fresh tap or on release (the landed frame) only — the amber
             * panel is the live readout, so a held fast-scroll doesn't spam the log. */
            if ((curComma && !prevComma) || (curPeriod && !prevPeriod) ||
                (!curComma && prevComma) || (!curPeriod && prevPeriod)) {
                SH_DBG_ECHO("[DEBUG] KF %d", g_DebugAnimKf);
            }
        }
        prevComma  = curComma;
        prevPeriod = curPeriod;
    }

    /* - / + while the inspector is on: cycle the play-as character. The swap
     * sticks after the viewer is turned off, so this is the quick way to pick
     * who to play as. */
    {
        extern int Pc_ConsoleIsOpen(void);
        static int prevMinus = 0, prevPlus = 0;
        int curMinus = g_sdlKeyboardState[SDL_SCANCODE_MINUS] || g_sdlKeyboardState[SDL_SCANCODE_KP_MINUS];
        int curPlus  = g_sdlKeyboardState[SDL_SCANCODE_EQUALS] || g_sdlKeyboardState[SDL_SCANCODE_KP_PLUS];
        if (g_DebugAnimKfView && !Pc_ConsoleIsOpen()) {
            int step = 0;
            if (curMinus && !prevMinus) step = -1;
            if (curPlus && !prevPlus)   step = 1;
            if (step != 0) {
                extern int         Pc_PlayAs_Cycle(int step);
                extern const char* Pc_PlayAs_Label(int idx);
                int idx = Pc_PlayAs_Cycle(step);
                Sd_PlaySfx(Sfx_MenuConfirm, 0, 64);
                SH_DBG_ECHO("[PLAYAS] %s", Pc_PlayAs_Label(idx));
            }
        }
        prevMinus = curMinus;
        prevPlus  = curPlus;
    }


    /* `/` while the inspector is on: cycle the equipped weapon's UPPER-BODY anims
     * (HARRY_BASE_ANIM_INFOS entries 56..75 = anim indices 28..37: aim / fire /
     * recoil / reload — these are overwritten per equipped weapon by
     * GameFs_WeaponInfoUpdate, so EQUIP THE WEAPON FIRST). Jumps straight to the
     * next weapon-anim start keyframe so you land on the gun/aim poses instead of
     * stepping through every base movement anim. The base movement anims sit at
     * lower keyframes — reach them by scrubbing , / . . If no weapon anims are
     * loaded (unarmed), `/` falls back to cycling ALL anim starts. */
    {
        static int prevSlash = 0;
        int curSlash = g_sdlKeyboardState[SDL_SCANCODE_SLASH];
        if (curSlash && !prevSlash && g_DebugAnimKfView) {
            int i, lo, hi, haveWeaponAnims = 0;
            int best    = -1;   /* smallest start keyframe strictly above current */
            int wrapMin = -1;   /* smallest start keyframe overall (for wrap)      */
            for (i = 56; i < 76; i++) {
                if (HARRY_BASE_ANIM_INFOS[i].startKeyframeIdx >= 0) { haveWeaponAnims = 1; break; }
            }
            lo = haveWeaponAnims ? 56 : 0;
            hi = haveWeaponAnims ? 76 : 256;
            for (i = lo; i < hi; i++) {
                int sk = HARRY_BASE_ANIM_INFOS[i].startKeyframeIdx;
                if (sk < 0) continue; /* NO_VALUE blend entries */
                if (wrapMin < 0 || sk < wrapMin) wrapMin = sk;
                if (sk > g_DebugAnimKf && (best < 0 || sk < best)) best = sk;
            }
            if (best < 0) best = wrapMin;
            if (best >= 0) {
                g_DebugAnimKf = best;
                g_DebugAnimPlaying = 0;
                SH_DBG_ECHO("[DEBUG] / %s anim start: KF %d",
                            haveWeaponAnims ? "weapon" : "base", g_DebugAnimKf);
            }
        }
        prevSlash = curSlash;
    }

    /* N while the inspector is on: cycle the viewed character among Harry (-1)
     * and the loaded NPCs (g_SysWork.npcs slots with a real charaId). Resets the
     * keyframe + stops playback so scrubbing restarts in the new target's space. */
    {
        static int prevN = 0;
        int curN = g_sdlKeyboardState[SDL_SCANCODE_N];
        if (curN && !prevN && g_DebugAnimKfView) {
            int i, next = -1;
            for (i = g_DebugViewNpcSlot + 1; i < NPC_COUNT_MAX; i++) {
                if (g_SysWork.npcs[i].model.charaId != Chara_None &&
                    g_SysWork.npcs[i].model.charaId != Chara_Padlock) { next = i; break; }
            }
            g_DebugViewNpcSlot = next;
            g_DebugAnimPlaying = 0;
            if (next < 0) {
                g_DebugAnimKf = 588;
                SH_DBG_ECHO("[DEBUG] N: view Harry (KF %d)", g_DebugAnimKf);
            } else {
                g_DebugAnimKf = 0;
                SH_DBG_ECHO("[DEBUG] N: view NPC slot %d (chara %d)", next,
                            (int)g_SysWork.npcs[next].model.charaId);
            }
        }
        prevN = curN;
    }

    /* P while the inspector is on: PLAY — loop the anim that contains the current
     * keyframe, from the active target's table: Harry's HARRY_BASE_ANIM_INFOS, or
     * a viewed NPC's own baseAnimInfos. Press again to stop; , / . or / resume
     * manual scrubbing. The looping pose is driven in Player_Update / Game_NpcUpdate. */
    {
        static int prevP = 0;
        int curP = g_sdlKeyboardState[SDL_SCANCODE_P];
        if (curP && !prevP && g_DebugAnimKfView) {
            if (!g_DebugAnimPlaying) {
                s_AnimInfo* tbl = HARRY_BASE_ANIM_INFOS;
                int count = 76, i, lo = -1, hi = -1;
                s32 rate = Q12(15.0f);
                if (g_DebugViewNpcSlot >= 0 && g_DebugViewNpcSlot < NPC_COUNT_MAX) {
                    s_SubCharacter* npc = &g_SysWork.npcs[g_DebugViewNpcSlot];
                    tbl   = (npc->model.charaId != Chara_None) ? npc->model.anim.baseAnimInfos : NULL;
                    count = 64; /* NPC tables carry no runtime length: cap + validate */
                }
                for (i = 0; tbl != NULL && i < count; i++) {
                    s32 sk = tbl[i].startKeyframeIdx;
                    s32 ek = tbl[i].endKeyframeIdx;
                    if (tbl[i].playbackFunc == NULL) continue;
                    if (sk < 0 || ek <= sk || ek >= 2048) continue;
                    if (g_DebugAnimKf >= sk && g_DebugAnimKf <= ek) {
                        lo = sk; hi = ek;
                        rate = tbl[i].hasVariableDuration ? Q12(15.0f) : tbl[i].duration.constant;
                        break;
                    }
                }
                if (lo >= 0) {
                    g_DebugAnimKfStart = lo;
                    g_DebugAnimKfEnd   = hi;
                    g_DebugAnimRate    = rate;
                    g_DebugAnimPlayGen++;
                    g_DebugAnimPlaying = 1;
                    SH_DBG_ECHO("[DEBUG] P: play loop [%d..%d] rate=%d", lo, hi, (int)rate);
                } else {
                    SH_DBG_ECHO("[DEBUG] P: no loopable anim contains KF %d", g_DebugAnimKf);
                }
            } else {
                g_DebugAnimPlaying = 0;
                SH_DBG_ECHO("[DEBUG] P: play stopped (KF %d)", g_DebugAnimKf);
            }
        }
        prevP = curP;
    }

    /* L: log the FPS eye offset to bake into g_PcFpsOffset.
     * In FPS mode the eye = g_PcFpsOffset (baseline) + live head-sway, so logging
     * the swaying EYE would bake the sway in and it re-adds every session (the
     * "always off by the same amount" bug). Log the stable BASELINE the numpad
     * edits instead — pasting it converges. With the debug cam, there is no
     * baseline, so fall back to the flown-to eye position in Harry's body frame. */
    {
        static int prevL = 0;
        int curL = g_sdlKeyboardState[SDL_SCANCODE_L];
        extern int g_PcLocationMarker; /* the texture tool logs with L */
        if (curL && !prevL && !g_PcLocationMarker) {
            if (g_PcFpsCam && !g_DebugCamEnabled) {
                SH_DBG_ECHO("[FPSCAM] g_PcFpsOffset = { %d, %d, %d }  (baseline; paste to bake)",
                            (int)g_PcFpsOffset.vx, (int)g_PcFpsOffset.vy, (int)g_PcFpsOffset.vz);
            } else {
                s_SubCharacter* hr = &g_SysWork.playerWork.player;
                VECTOR3 cam = g_DebugCamEnabled ? g_DebugCamPos : g_PcCamAppliedPos;
                s32 dx = cam.vx - hr->position.vx;
                s32 dy = cam.vy - hr->position.vy;
                s32 dz = cam.vz - hr->position.vz;
                s32 sy = Math_Sin(hr->rotation.vy);
                s32 cy = Math_Cos(hr->rotation.vy);
                s32 localX = (s32)(((s64)dx * cy - (s64)dz * sy) >> 12);
                s32 localZ = (s32)(((s64)dx * sy + (s64)dz * cy) >> 12);
                SH_DBG_ECHO("[FPSCAM] cam=(%d,%d,%d) harry=(%d,%d,%d) bodyYaw=%d  -> LOCAL OFFSET { %d, %d, %d }",
                            cam.vx, cam.vy, cam.vz, hr->position.vx, hr->position.vy, hr->position.vz,
                            (int)hr->rotation.vy, localX, dy, localZ);
            }
        }
        prevL = curL;
    }

    /* Cheat enforcement moved to MainLoop (Pc_CheatsEnforce): everything
     * above this point is gated on allow_debug_controls, but god mode and
     * no-target are user-facing quick options rows. */

    /* Room-enter logging + Numpad 3 rescue-Y teleport.
     *
     * On room-index transition, snapshot Harry's current Y as the rescue
     * target. Numpad 3 teleports vy back to that snapshot. We deliberately
     * do NOT continuously refresh on fallSpeed==0 — fallSpeed momentarily
     * hits 0 mid-fall (after collision detection fails and Harry teleports
     * to a fall-through position), which would overwrite the safe Y with
     * the very Y we want to escape from. The room-enter snapshot is the
     * authoritative "last known good ground Y" and only updates on actual
     * room boundaries. */
    {
        static s32 _lastSafeY      = 0;
        static int _haveSafeY      = 0;
        static s8  _prevRoomIdx    = -1;
        static s8  _prevMapId      = -1;
        static int prevKp3         = 0;

        if (g_GameWork.gameState == GameState_InGame) {
            VECTOR3*  p   = &g_SysWork.playerWork.player.position;
            s_SubCharacter* pl = &g_SysWork.playerWork.player;
            s8 curRoom    = g_SavegamePtr->mapRoomIdx;
            s8 curMap     = g_SavegamePtr->mapIdx;

            /* Snapshot rescue Y on map or room change. */
            if (curMap != _prevMapId || curRoom != _prevRoomIdx) {
                _lastSafeY = p->vy;
                _haveSafeY = 1;
                _prevMapId   = curMap;
                _prevRoomIdx = curRoom;
            }

            /* Numpad 3 (edge-detect): teleport vy to last safe Y AND push
             * Harry backward Q12(2.5f) world units in the direction he came
             * from (opposite of facing). Without the X/Z push he'd land on
             * the same broken floor spot and immediately fall again — log
             * showed exactly that, vy 32768 → -608 → 32768 → -608 looping. */
            int curKp3 = g_sdlKeyboardState[SDL_SCANCODE_KP_3];
            /* FPS-cam eye tuner owns KP_3 (yaw fine-turn); don't also fire the
             * fall-recovery teleport there. */
            if (curKp3 && !prevKp3 && _haveSafeY && !g_PcFpsCam) {
                s32 oldY = p->vy;
                s32 oldX = p->vx;
                s32 oldZ = p->vz;
                s32 facing = pl->rotation.vy;
                s32 sinV = Math_Sin(facing);
                s32 cosV = Math_Cos(facing);
                s32 pushDist = Q12(2.5f);
                /* Log the FALL position before teleporting — user uses this
                 * to capture where Harry landed (= broken floor spot). Pair
                 * with HARRY POSITION LOGGED (Numpad .) which captures the
                 * spot where the fall STARTED. Use a unique searchable tag.
                 *
                 * Also probe collision at the current XZ to expose the slope
                 * angles (field_4=X-slope, field_6=Z-slope) and the IPD
                 * ground-validity count (field_8). groundH=Q12(8) means the
                 * IPD cell returned the void-ground sentinel — Harry is over
                 * a hole/missing collision data. */
                {
                    s_CollisionSurface _fallColl;
                    Collision_SurfaceGet(&_fallColl, oldX, oldZ);
                    SH_DBG("HARRY FALL POSITION mapId=%d roomIdx=%d pos=(%ld,%ld,%ld) yaw=%d groundH=%ld slopeX=%d slopeZ=%d validPts=%d voidCell=%d",
                        (int)g_SavegamePtr->mapIdx,
                        (int)g_SavegamePtr->mapRoomIdx,
                        (long)oldX, (long)oldY, (long)oldZ,
                        (int)facing,
                        (long)_fallColl.groundHeight,
                        (int)_fallColl.tiltAngleX, (int)_fallColl.tiltAngleZ,
                        (int)_fallColl.groundType,
                        (int)(_fallColl.groundHeight == Q12(8.0f)));
                }
                p->vy = _lastSafeY;
                pl->fallSpeed = 0;
                /* Push backward — sin/cos give forward direction, subtract. */
                p->vx -= (s32)((s64)sinV * pushDist >> 12);
                p->vz -= (s32)((s64)cosV * pushDist >> 12);
            }
            prevKp3 = curKp3;
        }
    }

    /* F-key debug hotkeys removed: F4 (handgun) was freezing controls and
     * the test map already has knife + pistol pickups, so the bindings
     * are unnecessary here. Re-add when an in-progress later-map test
     * needs an item that isn't in the world yet. */



    /* If free-fly debug cam is off */
    if (!g_DebugCamEnabled) {
        /* TPS orbit camera (when the TPS control style is active). Body-yaw
         * follow + movement live in player_control.c's TPS branch. */
        if (g_DebugThirdPersonCam) {
            Pc_TpsCamera_Apply();
        }
        return;
    }

    Pc_FreeCam_Input();
    Pc_FreeCam_Apply();

    #undef DBG_CAM_MOVE_SPEED
    #undef DBG_CAM_TURN_SPEED
    #undef DBG_CAM_VERT_SPEED
}
#endif

// ========================================
// MAINLOOP
// ========================================

void GameState_Boot_Update(void) // 0x80032D1C
{
    s32 gameState;
    s32 VabAudioTaskId;

    switch (g_GameWork.gameStateSteps[0])
    {
        case 0:
            g_GameWork.background2dColor.r = 0;
            g_GameWork.background2dColor.g = 0;
            g_GameWork.background2dColor.b = 0;

            Screen_Init(SCREEN_WIDTH, false);
            g_SysWork.counters_1C[1]              = 0;
            g_GameWork.gameStateSteps[1] = 0;
            g_GameWork.gameStateSteps[2] = 0;
            g_GameWork.gameStateSteps[0]++;
            break;

        case 1:
            if (!Sd_AudioStreamingCheck())
            {
                VabAudioTaskId = g_baseVabAudiosTaskId[g_GameWork.gameStateSteps[1]];
                if (VabAudioTaskId != 0)
                {
                    SD_Call(VabAudioTaskId);
                    g_GameWork.gameStateSteps[1]++;
                }
                else
                {
                    g_SysWork.counters_1C[1]              = 0;
                    g_GameWork.gameStateSteps[1] = 0;
                    g_GameWork.gameStateSteps[2] = 0;
                    g_GameWork.gameStateSteps[0]++;
                }
            }
            break;

        case 2:
#ifdef SH_PC_PORT
            /* PSX uploads the 8x8 atlas from main() (main.c:222 via g_MainImg1);
             * the PC build drops that translation unit for main_pc.c, so the page
             * Text_Debug_Draw samples was empty and every label it draws -- the
             * controller-config action names -- rendered as nothing. Queued here
             * rather than in the warning screen because this state runs even with
             * skip_intros set. The TIM has no CLUT block; its palette is baked into
             * its own bottom row.
             *
             * MUST stay ahead of the FONT16 queue below. The two overlap by
             * design: this atlas covers VRAM (256..319, 496..511) and FONT16's
             * 16-entry CLUT sits at (304, 511), inside its last row. That is
             * deliberate PSX packing -- those halfwords are glyph cells 56..63,
             * which Text_Debug_Draw's toupper() can never index -- but it only
             * works if FONT16's palette is written LAST. Queued after it, this
             * atlas overwrote the menu font's palette and every string drawn
             * through Gfx_StringDraw came out solid magenta. */
            {
                static const s_FsImageDesc FONT8_ATLAS_IMG = {
                    .tPage = { 0, 20 },
                    .u     = 0,
                    .v     = 240,
                    .clutX = 0,
                    .clutY = 0
                };

                Fs_QueueStartReadTim(FILE_1ST_FONT8NOC_TIM, FS_BUFFER_1, &FONT8_ATLAS_IMG);
            }
#endif
            Fs_QueueStartReadTim(FILE_1ST_FONT16_TIM, FS_BUFFER_1, &g_Font16AtlasImg);
            Fs_QueueStartReadTim(FILE_1ST_KONAMI_TIM, FS_BUFFER_1, &g_KonamiLogoImg);
#ifdef SH_PC_PORT

            if (g_PcConfig.skipIntros) {
                /* Replicate all loads that b_konami.c/b_kcet.c normally handle during logo display */
                WorldGfx_HarryCharaLoad();
                GameFs_BgItemLoad();
                GameFs_BgEtcGfxLoad(); /* snow/rain/particle textures (BG_ETC.TIM → VRAM tPage 12) */
                Map_EffectTexturesLoad(NO_VALUE);
                Fs_QueueStartRead(FILE_ANIM_HB_BASE_ANM, FS_BUFFER_0);
                GameFs_TitleGfxLoad();
            }
#endif
            ScreenFade_Start(true, false, false);
            g_GameWork.gameStateSteps[0]++;
            break;

        case 3:
            if (ScreenFade_IsFinished())
            {
                Fs_QueueWaitForEmpty();

                gameState = g_GameWork.gameState;

                g_SysWork.counters_1C[0] = 0;
                g_SysWork.counters_1C[1] = 0;

                g_GameWork.gameStateSteps[1] = 0;
                g_GameWork.gameStateSteps[2] = 0;

                SysWork_StateSetNext(SysState_Gameplay);

                g_GameWork.gameStateSteps[0] = gameState;
#ifdef SH_PC_PORT
                if (g_PcConfig.skipIntros) {
                    /* Normally called by b_konami.c; must happen before MainMenu */
                    Settings_RestoreDefaults();
                    g_GameWork.gameState = GameState_MainMenu;
                } else
#endif
                g_GameWork.gameState        = gameState + 1;
                g_GameWork.gameStatePrev    = gameState;
                g_GameWork.gameStateSteps[0] = 0;
            }
            break;
    }

    func_80033548();
#ifndef SH_PC_PORT
    /* g_MainImg0 is the 2ZANKO_E "violent images" warning (descriptor identical to
     * warning_screen.c's s_WarnImg, same VRAM). On PSX the boot state IS the warning
     * screen; on PC the warning is a separate pre-loop pass (Pc_PlayWarningScreen), so
     * re-drawing the same VRAM image here just flashed the warning a SECOND time
     * (snaps in 4:3-pillarboxed, then fades out). Boot clears to black (background2dColor=0)
     * without it, so the hand-off to the Konami logo stays clean. */
    Screen_BackgroundImgDraw(&g_MainImg0);
#endif
    func_80089090(1);
}

#ifdef SH_PC_PORT
/* Provided by libgs_stub.c — gives the bounds of any subroot OT registered
 * via GsSortOt(subroot, root). The pickup-screen pipeline registers
 * g_OrderingTable1 as a subroot of g_OrderingTable0; its bucket nodes
 * live in storage outside our packet-buffer + OT0-array windows and
 * MUST be accepted as valid chain pointers by the OT0 sanitizer below,
 * otherwise the chain is truncated mid-walk and the picked-up item
 * disappears. */
extern void GsSortOt_GetSubrootBounds(uintptr_t* lo, uintptr_t* hi);
#endif

/* Upper bound on a user-space pointer. 0x7FFF'FFFF'FFFF is a WINDOWS fact: it
 * is where its user address space ends. Android's allocator (Scudo) hands back
 * heap pointers like 0xB400007AE07C4070, and arm64 additionally permits the top
 * byte to carry pointer tags, so on that platform every legitimate primitive
 * looked like a wild pointer here. This walk does not merely skip such a node —
 * it TRUNCATES the chain at it — so the first world primitive ended the OT and
 * every map draw after it was discarded before GsDrawOt ever saw it. No crash,
 * no log, no geometry: the in-game world rendered as nothing while characters
 * and 2D (reached through other buckets) drew normally.
 *
 * The identical ceiling existed in PsyCross's ParsePrimitivesLinkedList and was
 * fixed there; these are the remaining copies. The low check still earns its
 * keep, and the bounded node counters below are what stop a runaway chain. */
#if defined(_WIN32)
#define SH_OT_PTR_CEILING ((uintptr_t)0x7FFFFFFFFFFF)
#else
#define SH_OT_PTR_CEILING (UINTPTR_MAX)
#endif

/* OT entries visited by the sanitize walk this reporting period. Outside the
 * platform #if on purpose -- it is diagnostics, not a pointer bound. */
unsigned g_ShOtWalk = 0;

#ifdef SH_PC_PORT
/* Per-phase frame timing, reusing the trace points MainLoop already has at each
 * major step. Six draws a frame at 150ms says the cost is not rendering, and
 * every counter that could be read from outside (draws, VRAM uploads, OT walk,
 * file loads, log volume) came back clean -- so the only way left to find it is
 * to time the phases from inside. Tags are string literals, so identity compare
 * is enough to bucket them. */
#define ML_MAX_TAGS 24
static const char* s_mlTag[ML_MAX_TAGS];
static unsigned    s_mlMs[ML_MAX_TAGS];
static int         s_mlTagCount = 0;
static unsigned    s_mlPrevMs   = 0;
static int         s_mlPrevIdx  = -1;

static void Ml_Trace(const char* tag)
{
    unsigned now = (unsigned)SDL_GetTicks();
    int      i;

    if (s_mlPrevIdx >= 0)
        s_mlMs[s_mlPrevIdx] += (now - s_mlPrevMs);

    for (i = 0; i < s_mlTagCount; i++)
    {
        if (s_mlTag[i] == tag)
            break;
    }

    if (i == s_mlTagCount)
    {
        if (s_mlTagCount < ML_MAX_TAGS)
        {
            s_mlTag[s_mlTagCount] = tag;
            s_mlTagCount++;
        }
        else
        {
            i = -1;
        }
    }

    s_mlPrevIdx = i;
    s_mlPrevMs  = now;
}

/* Worst phases since the last call, then reset. */
static void Ml_TraceReport(unsigned frames)
{
    int i, k;

    for (k = 0; k < 4; k++)
    {
        int best = -1;

        for (i = 0; i < s_mlTagCount; i++)
        {
            if (s_mlMs[i] > 0 && (best < 0 || s_mlMs[i] > s_mlMs[best]))
                best = i;
        }

        if (best < 0)
            break;

        SH_DBG("[PHASE] %-24s %6u ms total  %.1f ms/frame",
               s_mlTag[best], s_mlMs[best],
               frames ? (double)s_mlMs[best] / (double)frames : 0.0);
        s_mlMs[best] = 0;
    }

    for (i = 0; i < s_mlTagCount; i++)
        s_mlMs[i] = 0;
}
#endif /* SH_PC_PORT -- phase timing */

/* ---- world GTE anchor ------------------------------------------------------
 * Console vertical anchor. Disassembled 2026-08-29: GsInit3D (0x8009543C)
 * computes POSITION = (HWD0/2, VWD0/2) = (160, 112) and GsSetDrawBuffOffset
 * adds the draw buffer's VRAM origin, so console's OFY is 112 plus wherever
 * the back buffer sits; the +8 here compensates for how PsyCross carries that
 * origin instead, validated on screen (and re-validated after the GsIDMATRIX2
 * fix). The knobs (vshift/cutshift) are deltas ON TOP of the anchor.
 *
 * One implementation, two consumers:
 *  - Gfx_InGameDraw asserts this at the MOMENT the world is projected. The
 *    end-of-frame assert in MainLoop lands one frame late by construction
 *    (the state update projects everything before it runs), and any 0<->8
 *    transition leaked one world frame at the stale value -- the 8-row upward
 *    flick on every common-pickup confirm.
 *  - MainLoop's assert still runs every frame as the baseline every OTHER
 *    projection inherits (the pickup item pass, menus, item screens), with
 *    the take-screen zero exemption applied there and only there.
 *
 * Branch semantics (moved verbatim from the old in-loop block):
 *  - Gameplay, no pickup: cutscenes take base+cutshift; every gameplay camera
 *    takes base+vshift (one offset for ALL camera types -- the fixed/chase
 *    split made framing jump between camera types); the result is HELD.
 *  - Any other InGame state renders the world too (examine, door, inventory,
 *    pause) and must not jump, so it returns the held value -- EXCEPT during
 *    a cutscene/letterbox, which owns its framing (the alley-match-scene bars
 *    fault, 161b950d4): those take base+cutshift so the world stays under the
 *    2D bars.
 *  - Outside InGame, the clean baseline. */
#define PC_GTE_BASE_OFY 8
static s32 s_heldWorldOfy = PC_GTE_BASE_OFY;

s32 Pc_WorldAnchorOfy(void)
{
    extern int   g_PsxCutsceneActive;
    extern float g_PsxCutsceneVShift;
    extern float g_PsxWorldVShift;
    extern int   g_PcPickupItemActive;

    if (g_GameWork.gameState == GameState_InGame &&
        g_SysWork.sysState == SysState_Gameplay &&
        !g_PcPickupItemActive)
    {
        s32 ofy = PC_GTE_BASE_OFY;

        if (g_PsxCutsceneActive)
        {
            ofy = PC_GTE_BASE_OFY + (s32)g_PsxCutsceneVShift;
        }
        else if (!g_DebugThirdPersonCam)
        {
            ofy = PC_GTE_BASE_OFY + (s32)g_PsxWorldVShift;
        }
        s_heldWorldOfy = ofy;
        return ofy;
    }

    if (g_GameWork.gameState == GameState_InGame)
    {
        if (g_PsxCutsceneActive ||
            g_SysWork.cutsceneBorderState != CutsceneBorderState_None)
        {
            return PC_GTE_BASE_OFY + (s32)g_PsxCutsceneVShift;
        }
        return s_heldWorldOfy;
    }

    return PC_GTE_BASE_OFY;
}

#ifdef SH_PC_PORT
/* The quick menu zeroes g_Controller0->heldBtnFlags after it reads them so
 * nothing underneath reacts, but Joy_ControllerDataUpdate derives the next
 * frame's clicked edges from that same field as "previous held". Zeroed, a
 * key that stayed down read as a fresh press every frame: one Enter became
 * one confirm per frame, 31 error beeps at once on a maxed volume row, and
 * a page step per frame that only looked right because 31 mod 5 pages is 1.
 * Carry the real held state across so the pad update sees the true edge. */
static s32 s_pcQoHeldStash      = 0;
static int s_pcQoHeldStashValid = 0;
#endif

void MainLoop(void) // 0x80032EE0
{
    #define TICKS_PER_SECOND_MIN (TICKS_PER_SECOND / 4)
    #define H_BLANKS_PER_SECOND  15780
    #define H_BLANKS_PER_TICK    (H_BLANKS_PER_SECOND / TICKS_PER_SECOND) // 263

    #define H_BLANKS_TO_SEC_CONVERSION_FACTOR ((float)Q12(1.0f) / (float)H_BLANKS_PER_SECOND)             // 0.25956907477f
    #define H_BLANKS_PER_FRAME_MIN            (H_BLANKS_PER_SECOND / TICKS_PER_SECOND_MIN)                // 1052
    #define H_BLANKS_Q12_TO_SEC_SCALE         (s32)(H_BLANKS_TO_SEC_CONVERSION_FACTOR * (float)Q12(1.0f)) // 1063
    #define H_BLANKS_GRAVITY_SCALE            Q12(9.8f * H_BLANKS_TO_SEC_CONVERSION_FACTOR)               // 10419
    #define V_BLANKS_MAX                      4

    s32 vBlanks;
    s32 vCount;
    s32 vCountCopy;
    s32 interval;

    // Initialize engine.
    GsInitVcount();
    MemCard_SysInit();
    MemCard_SysInit2();
    MemCard_InitStatus();
    Joy_Init();
    VSyncCallback(&Screen_VSyncCallback);

    // NTSC-J moves these calls into the `HP_SAFE1`/`S__SAFE2` anti-modchip overlays,
    // likely to make sure those overlays wouldn't be patched out by pirates.
#if !VERSION_REGION_IS(NTSCJ)
    InitGeom();
    ItemScreen_TmdGsFCallInit();
#ifdef SH_PC_PORT
    /* Skip vibration init - requires PadInfoMode which may crash without real pad */
#else
    func_800890B8();
#endif
#endif

    SD_Init();

#ifdef SH_PC_PORT
    /* SD_Init -> SdInit -> SpuInit -> ResetCallback clears the VSync callback.
     * Re-register it after SD_Init to ensure the callback stays active. */
    VSyncCallback(&Screen_VSyncCallback);

    /* PC graphic-content warning. Runs after all subsystem inits
     * (GsInitVcount, MemCard, Joy, InitGeom, SD_Init) so it shares
     * the same boot pipeline as Konami/KCET — no perceptible delay
     * between warning and the next state. Hor+ OFF so the PsyCross
     * 2D ortho is (0, disp.w, disp.h, 0) — fb 0..640 maps to the
     * full window with no margin, and our quads at fb 0..640
     * stretch edge-to-edge. With hor+ ON the ortho would expand to
     * [-margin, disp.w+margin], leaving the quads inside the inner
     * 4:3 portion (white margin visible on the sides). Per-frame
     * gate at line 1371 reasserts the InGame-only rule once the
     * main loop starts. */
    {
        extern int g_PcHorPlusEnabled;
        extern void Pc_PlayWarningScreen(void);
        const int prevHor = g_PcHorPlusEnabled;
        g_PcHorPlusEnabled = 0;
        Pc_PlayWarningScreen();
        g_PcHorPlusEnabled = prevHor;
    }
#endif
    // Run game.
    while (true)
    {
#ifdef SH_PC_PORT
        /* Android has the window surface while the app is backgrounded. SDL
         * has un-made the GL context current on this thread for the duration,
         * and game code reaches GL through DrawSync, so nothing below may run
         * until it is back. Pump events, yield, try again. */
        {
            extern int  g_PsyX_AppPaused;
            extern void PsyX_PauseIdle(void);

            if (g_PsyX_AppPaused)
            {
                PsyX_PauseIdle();
                continue;
            }
        }
#endif
        g_TickCount++;

#ifdef SH_PC_PORT
        s_sfTop = (unsigned int)SDL_GetTicks();

        /* PsyCross requires explicit input polling — on PSX this happens
         * via hardware interrupt during VBlank. */
        PsyX_UpdateInput();

        /* Claim the quick options glyph atlas on the first frame the GL context
         * exists, long before a map load churns framebuffer targets. Allocated
         * later it can be handed a recycled texture name that a framebuffer
         * object still refers to, and that pass then renders the scene into the
         * menu's glyphs. See Pc_QuickOptions_PreloadGL. */
        {
            extern void Pc_QuickOptions_PreloadGL(void);
            static int s_qoPreloaded = 0;
            if (!s_qoPreloaded) { s_qoPreloaded = 1; Pc_QuickOptions_PreloadGL(); }
        }
        DbgOverlay_Update();

        /* Randomizer: per-area monster placement, entry-door relock timer.
         * No-op unless a run is live. */
        {
            extern void Pc_Rando_Update(void);
            Pc_Rando_Update();
        }
        {
            extern void Pc_RandoLua_OnUpdate(void);
            Pc_RandoLua_OnUpdate();
        }
#endif
        // Update input.
        Joy_ReadP1();
        Demo_ControllerDataUpdate();
#ifdef SH_PC_PORT
        if (s_pcQoHeldStashValid)
        {
            g_Controller0->heldBtnFlags = s_pcQoHeldStash;
            s_pcQoHeldStashValid        = 0;
        }
#endif
        Joy_ControllerDataUpdate();

#ifdef SH_PC_PORT
        /* Console input mode: suppress controller input HERE, after the pad
         * parse refills g_Controller0 and before game logic reads it — zeroing
         * later in the loop gets overwritten by the next frame's parse before
         * any consumer sees it. Swallow extends past input mode until the
         * submit/exit keys release, so Enter can't leak into the game as
         * Start. */
        /* Quick options overlay (F9): hand it this frame's pad edges, then
         * swallow them so nothing underneath reacts. Same spot as the console
         * suppression below, for the same reason -- later zeroing is
         * overwritten by the next parse before any consumer sees it. */
        /* Per-frame cheat enforcement. This lives in MainLoop, NOT in
         * DebugCamera_Update: that function returns early unless
         * allow_debug_controls is set, so both of these silently did
         * nothing for anyone who had not enabled debug controls -- while
         * still being offered as quick options rows.
         *
         * CharaFlag_Unk4 is the flag enemies test before committing to an
         * attack (stalker, groaner, creeper, hanged scratcher, air
         * screamer), and groaner also uses it to break off a chase. It is
         * normally a TIMED state: player_control.c counts timer_110 up
         * while it is set and clears the flag once the timer passes its
         * limit. Setting the flag alone therefore kept expiring, so the
         * cheat only held for part of each second and enemies still
         * attacked. Hold the timer at zero so it cannot run out. */
        {
            extern int g_PcGodMode;
            extern int g_DebugNoTarget;
            extern int g_PcFastForward;
            /* Fast-forward must not survive Harry dying -- running the death
             * and game-over sequence at speed is disorienting and easy to
             * leave switched on by accident. Checked outside the InGame
             * guard below so it still clears once the state has moved on. */
            if (g_PcFastForward &&
                (g_SysWork.playerWork.player.health <= Q12(0.0f) ||
                 g_SysWork.sysState == SysState_GameOver))
            {
                g_PcFastForward = 0;
            }
            if (g_GameWork.gameState == GameState_InGame) {
                if (g_PcGodMode)
                    g_SysWork.playerWork.player.health = Q12(100.0f);
                /* Mirror the toggle into PsyCross's vsync-skip flag so the
                 * frame pacing and the game clock agree on one source. */
                { extern int g_skipSwapInterval; g_skipSwapInterval = g_PcFastForward ? 1 : 0; }
                if (g_DebugNoTarget) {
                    g_SysWork.playerWork.player.flags |= CharaFlag_Unk4;
                    g_SysWork.playerWork.player.properties.player.timer_110 = Q12(0.0f);
                }
            }
        }

        {
            extern int Pc_EscapeOwnedByOverlay(void);
            if (Pc_EscapeOwnedByOverlay()) {
                g_Controller0->heldBtnFlags      &= ~ControllerFlag_Start;
                g_Controller0->clickedBtnFlags   &= ~ControllerFlag_Start;
                g_Controller0->releasedBtnFlags  &= ~ControllerFlag_Start;
                g_Controller0->pulsedBtnFlags    &= ~ControllerFlag_Start;
                g_Controller0->pulsedGuiBtnFlags &= ~ControllerFlag_Start;
            }
        }
        /* Ahead of the quick menu, which reads this frame's pad edges: the Enter
         * that submitted a console command reached it there as a Start click,
         * and after `charmenu` that click opened the models of the row under the
         * cursor in Character Select (Harry's). */
        {
            extern int g_PcConsoleInputActive;
            extern int g_PcConsoleSwallowInput;
            if (g_PcConsoleInputActive || g_PcConsoleSwallowInput) {
                /* Release the swallow only when BOTH the raw SDL keys and the
                 * parsed pad are clear of the submit/exit keystroke. The
                 * keyboard→pad emulation lags the SDL array by a frame, so an
                 * SDL-only check lets the final Enter through: with prev-held
                 * zeroed, the stale Start parses as a fresh click edge and
                 * fires a menu action. */
                int swallowRelease =
                    !g_PcConsoleInputActive &&
                    g_sdlKeyboardState != NULL &&
                    !g_sdlKeyboardState[SDL_SCANCODE_RETURN] &&
                    !g_sdlKeyboardState[SDL_SCANCODE_GRAVE] &&
                    !(g_Controller0->heldBtnFlags & ControllerFlag_Start);
                if (swallowRelease) {
                    g_PcConsoleSwallowInput = 0;
                } else {
                    g_Controller0->heldBtnFlags      = 0;
                    g_Controller0->clickedBtnFlags   = 0;
                    g_Controller0->releasedBtnFlags  = 0;
                    g_Controller0->pulsedBtnFlags    = 0;
                    g_Controller0->pulsedGuiBtnFlags = 0;
                    g_Controller0->sticks_20.rawData_0 = 0;
                    g_Controller0->sticks_24.rawData_0 = 0;
                }
            }
        }

        {
            extern int  g_PcQuickOptionsActive;
            extern void Pc_QuickOptions_Update(int, int, int, int, int, int, int, int);
            extern void Pc_QuickOptions_Close(void);
            /* A demo counts as "not the player's game" here for the same
             * reason the toggle refuses to open during one: the recorded input
             * it replays drives the panel's rows. */
            if (g_PcQuickOptionsActive &&
                (g_GameWork.gameState != GameState_InGame ||
                 (g_SysWork.sysFlags & SysFlag_DemoActive)))
                Pc_QuickOptions_Close();
            if (g_PcQuickOptionsActive) {
                const s_ControllerConfig* cc = &g_GameWorkPtr->config.controllerConfig;
                /* The panel reads the mouse itself, so a mouse button that is
                 * ALSO bound to a PSX button (key_cross = Mouse1 is common)
                 * reached it twice: one left click activated the row under the
                 * pointer and then, as Cross, "confirm" on the selected row --
                 * after a Next page click that was a row on the NEW page, and
                 * everywhere else a double activation. Pad bits the mouse is
                 * producing right now are dropped here; keyboard and controller
                 * presses of the same buttons still count. */
                extern unsigned int Pc_MouseCursor_BoundPadBits(void);
                const u32 pcMouseBits = Pc_MouseCursor_BoundPadBits();
                const u32 pcQoHeld    = g_Controller0->heldBtnFlags    & ~pcMouseBits;
                const u32 pcQoClicked = g_Controller0->clickedBtnFlags & ~pcMouseBits;
                Pc_QuickOptions_Update(
                    (pcQoHeld    & (ControllerFlag_LStickUp    | ControllerFlag_DpadUp))    != 0,
                    (pcQoHeld    & (ControllerFlag_LStickDown  | ControllerFlag_DpadDown))  != 0,
                    (pcQoHeld    & (ControllerFlag_LStickLeft  | ControllerFlag_DpadLeft))  != 0,
                    (pcQoHeld    & (ControllerFlag_LStickRight | ControllerFlag_DpadRight)) != 0,
                    (pcQoClicked & (cc->enter | cc->action))  != 0,
                    (pcQoClicked & (cc->cancel | cc->option)) != 0,
                    (pcQoClicked & ControllerFlag_R1) != 0,
                    (pcQoClicked & ControllerFlag_L1) != 0);
                s_pcQoHeldStash      = g_Controller0->heldBtnFlags;
                s_pcQoHeldStashValid = 1;
                g_Controller0->heldBtnFlags      = 0;
                g_Controller0->clickedBtnFlags   = 0;
                g_Controller0->releasedBtnFlags  = 0;
                g_Controller0->pulsedBtnFlags    = 0;
                g_Controller0->pulsedGuiBtnFlags = 0;
            }
        }
        {
            /* Essential QoL Mods (pc_qol_mods.c): the first-boot offer on the
             * title, and the mod list opened from the platform options. While
             * it is up it owns the pad, like the quick options above. */
            extern int Pc_QolMods_Frame(int, int, int, int, int, int, int);
            extern unsigned int Pc_MouseCursor_BoundPadBits(void);
            const s_ControllerConfig* cc = &g_GameWorkPtr->config.controllerConfig;
            const u32 pcQmMouse   = Pc_MouseCursor_BoundPadBits();
            /* Press edges, not the auto-repeat pulse: with a few rows the
             * repeat (and a stick resting just past its deadzone) skipped
             * several entries per push. */
            const u32 pcQmPulsed  = g_Controller0->clickedBtnFlags & ~pcQmMouse;
            const u32 pcQmClicked = g_Controller0->clickedBtnFlags & ~pcQmMouse;
            if (Pc_QolMods_Frame(
                    g_GameWork.gameState == GameState_MainMenu && !(g_SysWork.sysFlags & SysFlag_DemoActive),
                    (pcQmPulsed  & (ControllerFlag_LStickUp    | ControllerFlag_DpadUp))    != 0,
                    (pcQmPulsed  & (ControllerFlag_LStickDown  | ControllerFlag_DpadDown))  != 0,
                    (pcQmPulsed  & (ControllerFlag_LStickLeft  | ControllerFlag_DpadLeft))  != 0,
                    (pcQmPulsed  & (ControllerFlag_LStickRight | ControllerFlag_DpadRight)) != 0,
                    (pcQmClicked & (cc->enter | cc->action)) != 0,
                    (pcQmClicked & cc->cancel) != 0)) {
                /* The next pad update derives its press edges from heldBtnFlags,
                 * so zeroing it alone made a held key a fresh press every frame:
                 * the window raced through rows. Same stash as the quick menu. */
                s_pcQoHeldStash      = g_Controller0->heldBtnFlags;
                s_pcQoHeldStashValid = 1;
                g_Controller0->heldBtnFlags      = 0;
                g_Controller0->clickedBtnFlags   = 0;
                g_Controller0->releasedBtnFlags  = 0;
                g_Controller0->pulsedBtnFlags    = 0;
                g_Controller0->pulsedGuiBtnFlags = 0;
            }
        }
        /* Free camera: Harry is frozen in place and W/A/S/D fly the camera
         * (the alt-cam scheme walks with the same keys), so none of his pad
         * input may reach the game. */
        /* A save load or map load ends the free camera. DebugCamera_Update only
         * runs in the world update, so its own off-path never sees these
         * states, and the camera (with Harry riding it) survived the reload. */
        if (g_DebugCamEnabled &&
            (g_GameWork.gameState == GameState_MainMenu || g_GameWork.gameState == GameState_LoadSavegameScreen ||
             g_GameWork.gameState == GameState_MainLoadScreen || g_GameWork.gameState == GameState_AutoLoadSavegame ||
             g_GameWork.gameState == GameState_LoadMapScreen))
            Pc_FreeCam_Set(0);
        {
            extern int g_PcQuickOptionsActive;
            if (g_DebugCamEnabled && !g_PcQuickOptionsActive) {
                g_Controller0->heldBtnFlags      = 0;
                g_Controller0->clickedBtnFlags   = 0;
                g_Controller0->releasedBtnFlags  = 0;
                g_Controller0->pulsedBtnFlags    = 0;
                g_Controller0->pulsedGuiBtnFlags = 0;
            }
        }

        {
            extern int g_PcPauseSwallowInput;
            if (g_PcPauseSwallowInput) {
                const s_ControllerConfig* cc = &g_GameWorkPtr->config.controllerConfig;
                const u32 resumeBits = cc->enter | cc->action | cc->cancel | cc->pause | ControllerFlag_Start;
                int mouseDown = (SDL_GetMouseState(NULL, NULL) &
                                 (SDL_BUTTON(SDL_BUTTON_LEFT) | SDL_BUTTON(SDL_BUTTON_RIGHT))) != 0;
                extern unsigned int Pc_MouseCursor_BoundPadBits(void);
                /* At least two frames: the emulated pad still carries the
                 * click the frame after the SDL button is up. */
                if (g_PcPauseSwallowInput++ > 2 && !mouseDown &&
                    !(g_Controller0->heldBtnFlags & (resumeBits | Pc_MouseCursor_BoundPadBits()))) {
                    g_PcPauseSwallowInput = 0;
                } else {
                    g_Controller0->heldBtnFlags      = 0;
                    g_Controller0->clickedBtnFlags   = 0;
                    g_Controller0->releasedBtnFlags  = 0;
                    g_Controller0->pulsedBtnFlags    = 0;
                    g_Controller0->pulsedGuiBtnFlags = 0;
                }
            }
        }

        /* Quick Save (F6) / Quick Load (F8) — always on, not debug-gated. */
        {
            extern void Pc_QuickSaveLoadUpdate(void);
            Pc_QuickSaveLoadUpdate();
        }

        /* Change Camera (F9 / R3): toggle control style; manages TPS mouse
         * capture. Always on, not debug-gated. */
        {
            extern void Pc_ControlStyleUpdate(void);
            Pc_ControlStyleUpdate();
        }

        /* Bound PC actions: Cycle Weapons + Quick Heal + Quick Turn request (reload
         * is pulled by the combat FSM). Keyboard + controller, edge-detected. */
        {
            extern void Pc_ExtraActionsUpdate(void);
            Pc_ExtraActionsUpdate();
        }

        /* Rear Look (held): set g_PcRearLookActive for the TPS/OTS camera + head. */
        {
            extern void Pc_RearLookUpdate(void);
            Pc_RearLookUpdate();
        }

        /* Hero light: re-derived each frame, as it drops out while the
         * flashlight is lit unless hero_light_flashlight keeps it. */
        {
            extern void Pc_PpLit_Apply(void);
            Pc_PpLit_Apply();
        }

        /* "Disable D-pad for movement" applies ONLY during gameplay, so the D-pad
         * still navigates menus / inventory / the map. Re-evaluated every frame.
         * The quick options overlay (and the controls panel it opens) sits on
         * top of gameplay without leaving SysState_Gameplay, so it is excluded
         * by name. */
        {
            extern int g_cfg_disableDpadMovement;
            extern int g_PcQuickOptionsActive;
            g_cfg_disableDpadMovement =
                (g_PcConfig.disableDpadMovement &&
                 g_GameWork.gameState == GameState_InGame &&
                 g_SysWork.sysState   == SysState_Gameplay &&
                 !g_PcQuickOptionsActive) ? 1 : 0;
        }

        /* Mouse cursor: drive free-cursor puzzles + the main menu from the mouse.
         * Runs after the controller is built and before the state update reads
         * it, so puzzle-cursor injection lands this frame. */
        {
            extern void Pc_MouseCursor_FrameUpdate(void);
            Pc_MouseCursor_FrameUpdate();
        }

        /* Console `fmv`: once the fade-out it started lands, this blocks in
         * FMV_Play and fades back in afterwards. */
        {
            extern void Pc_ConsoleFmvUpdate(void);
            extern void Pc_ConsoleGpuBenchUpdate(void);
            Pc_ConsoleFmvUpdate();
            Pc_ConsoleGpuBenchUpdate();
        }

#endif

        if (MainLoop_ShouldWarmReset() == 2)
        {
            Game_WarmBoot();
            continue;
        }

        g_ActiveBufferIdx = GsGetActiveBuff();

#ifdef SH_PC_PORT
        /* PC primitives are larger than PSX (8-byte pointers, bigger structs).
         * The original 128KB packet buffer overflows when rendering 2+ characters.
         * Allocate 512KB per buffer from heap instead of fixed PSX temp memory.
         * Extra 64 bytes of canary at the end for corruption detection. */
        if (!s_PcPacketBufs[0]) {
            s_PcPacketBufs[0] = (PACKET*)calloc(1, PC_PKTBUF_SIZE + PC_CANARY_SIZE);
            s_PcPacketBufs[1] = (PACKET*)calloc(1, PC_PKTBUF_SIZE + PC_CANARY_SIZE);
            s_PcPacketBufEnds[0] = s_PcPacketBufs[0] + PC_PKTBUF_SIZE;
            s_PcPacketBufEnds[1] = s_PcPacketBufs[1] + PC_PKTBUF_SIZE;
            memset(s_PcPacketBufEnds[0], PC_CANARY_VAL, PC_CANARY_SIZE);
            memset(s_PcPacketBufEnds[1], PC_CANARY_VAL, PC_CANARY_SIZE);
        }
        GsOUT_PACKET_P = s_PcPacketBufs[g_ActiveBufferIdx];
#else
        if (g_GameWork.gameState == GameState_MainLoadScreen ||
            g_GameWork.gameState == GameState_InGame)
        {
            GsOUT_PACKET_P = (PACKET*)(TEMP_MEMORY_ADDR + (g_ActiveBufferIdx << 17));
        }
        else if (g_GameWork.gameState == GameState_InventoryScreen)
        {
            GsOUT_PACKET_P = (PACKET*)(TEMP_MEMORY_ADDR + (g_ActiveBufferIdx * 40000));
        }
        else
        {
            GsOUT_PACKET_P = (PACKET*)(TEMP_MEMORY_ADDR + (g_ActiveBufferIdx << 15));
        }
#endif

        GsClearOt(0, 0, &g_OrderingTable0[g_ActiveBufferIdx]);
        GsClearOt(0, 0, &g_OrderingTable2[g_ActiveBufferIdx]);

        g_SysWork.bgmStatusFlags = BgmStatusFlag_None;

#ifdef SH_PC_PORT
        /* Cleared each frame; Gfx_PickupItemAnimate re-arms it while a world
         * item-pickup model is on screen. See the OT0 force-item-depth bracket
         * and the freeze-frame release below. */
        { extern int g_PcPickupItemActive; g_PcPickupItemActive = 0; }
        /* Same lifecycle for the full-screen puzzle depth flag (map5_s01 lock
         * draw re-arms it while the puzzle is on screen). */
        { extern int g_PcPuzzleItemDepth; g_PcPuzzleItemDepth = 0; }
        /* Re-armed by the single Gfx_InGameDraw call site during this frame's
         * state update, and read by the clear-color choice further down. */
        g_PcWorldDrawnThisFrame = 0;
#endif

        // Call update function for current GameState.
#ifdef SH_PC_PORT
        s_sfUpdStart = (unsigned int)SDL_GetTicks();
#endif
        g_GameStateUpdateFuncs[g_GameWork.gameState]();
#ifdef SH_PC_PORT
        s_sfUpdEnd           = (unsigned int)SDL_GetTicks();
        g_PcFramePacketBytes = (int)(GsOUT_PACKET_P - s_PcPacketBufs[g_ActiveBufferIdx]);
        /* The touch overlay, for EVERY game state, drawn right after the state
         * that owns the frame has queued its own prims.
         *
         * It used to be called from GameState_InGame_Update alone, which is why
         * the map and the save screen each looked like a fresh softlock: both
         * are their own gameState, so Tc_Mode picked the right mode and built
         * the right button and nothing was ever drawn. Fixing those one screen
         * at a time was chasing the symptom -- any state that is not InGame had
         * the same hole, and the next one added would have had it too.
         *
         * Cheap where it does nothing: Tc_Mode returns OFF for states with no
         * touch affordance and Pc_Touch_Draw leaves immediately. */
        { extern void Pc_Touch_Draw(void); Pc_Touch_Draw(); }
#endif
#ifdef SH_PC_PORT
        if (g_GameWork.gameState == GameState_InGame) {
            /* Packet-arena overrun check.
             *
             * This used to compute the answer and throw it away — both arms
             * were `if (!canaryOk) { }` — so the one condition that produces
             * BOTH of the port's worst-looking artifact families was detected
             * and never reported. Overrunning this arena writes packets over
             * ones already linked into OT0, which reads on screen as
             * primitives with garbage vertices (wedges anchored to whatever was
             * drawn near them, streaking to the frame edge), garbage tpage/clut
             * (bands of unrelated texture), and objects that simply are not
             * drawn because their packet was overwritten before DrawOTag walked
             * it. Reported repeatedly against Nowhere with no way to confirm.
             *
             * Reported once per session per buffer so a long session cannot
             * flood the log, plus the high-water mark, which is the number that
             * says how close a machine is running to the 16MB. */
            {
                PACKET*         pktStart = s_PcPacketBufs[g_ActiveBufferIdx];
                ptrdiff_t       pktUsed  = GsOUT_PACKET_P - pktStart;
                static ptrdiff_t s_pktPeak;
                static int      s_pktPeakLogged;
                static int      s_canaryReported[2];
                int             b;

                if (pktUsed > s_pktPeak)
                {
                    s_pktPeak = pktUsed;
                }

                for (b = 0; b < 2; b++)
                {
                    PACKET* end = s_PcPacketBufEnds[b];
                    int     i;

                    for (i = 0; i < PC_CANARY_SIZE; i++)
                    {
                        if (end[i] != PC_CANARY_VAL)
                        {
                            if (!s_canaryReported[b])
                            {
                                s_canaryReported[b] = 1;
                                SH_WARN("[PKTARENA] buffer %d OVERRUN — packets past the %d-byte arena "
                                        "(this frame used %ld, peak %ld). Expect garbage or missing "
                                        "geometry; map %d",
                                        b, PC_PKTBUF_SIZE, (long)pktUsed, (long)s_pktPeak,
                                        (int)g_SavegamePtr->mapIdx);
                            }
                            break;
                        }
                    }
                }

                /* One line when the arena first passes half, so a log shows the
                 * headroom even on a session that never actually overruns. */
                if (!s_pktPeakLogged && s_pktPeak > (PC_PKTBUF_SIZE / 2))
                {
                    s_pktPeakLogged = 1;
                    SH_LOG("[PKTARENA] high-water %ld of %d bytes (map %d)",
                           (long)s_pktPeak, PC_PKTBUF_SIZE, (int)g_SavegamePtr->mapIdx);
                }
            }
        }
#endif

#ifdef SH_PC_PORT
        /* Flashlight shadow master gate: the light-POV depth pre-pass runs on
         * every frame the world was submitted this tick, and only those. The
         * old sysState/fade test dropped shadows on live-rendered frames that
         * are not plain gameplay (examine, the item-pickup tick, door fades,
         * menu transition ticks), and the whole scene popped brighter there.
         * The white flash that test was written against was the pass leaving
         * blending off for the subtractive fade tile; PsyCross re-arms blend
         * state after the pass now, and a batch without casters no longer runs
         * the pass at all, so the positive "world drawn" signal is enough. */
        {
            extern int g_PsyX_ShadowsAllowed;
            g_PsyX_ShadowsAllowed = g_PcWorldDrawnThisFrame;
        }
        {
            extern void Pc_Rt_FrameUpdate(void);
            extern void Pc_LocMarker_Frame(void);
            Pc_Rt_FrameUpdate();
            Pc_LocMarker_Frame();
        }

        /* Release the freeze-frame the instant the world item-pickup ends
         * (Gfx_PickupItemAnimate stops re-arming g_PcPickupItemActive), so live
         * gameplay rendering resumes. The item pass held g_PsxPresentLastFrame
         * to show the frozen room behind the isolated model. */
        {
            extern int g_PcPickupItemActive;
            extern int g_PsxPresentLastFrame;
            static int s_pcPickupWas = 0;
            if (s_pcPickupWas && !g_PcPickupItemActive)
                g_PsxPresentLastFrame = 0;
            s_pcPickupWas = g_PcPickupItemActive;

            /* Deferred release of the pause / map-message freeze. Those handlers
             * set BgmStatusFlag_Pause at the top of their tick, which gates the
             * whole world draw off for that entire tick, and SysWork_StateSetNext
             * writes sysState immediately but the new state's handler only runs
             * next tick. Dropping the freeze inside the handler therefore left one
             * frame with no world behind it and no capture presented: the bare
             * fog-colored clear users saw as a grey flash on leaving pause or the
             * "I don't have a map" / "too dark" messages. Hold the freeze until a
             * tick that actually drew something. */
            if (g_PcFreezeReleasePending &&
                (g_GameWork.gameState != GameState_InGame ||
                 !(g_SysWork.bgmStatusFlags & BgmStatusFlag_Pause)))
            {
                g_PsxPresentLastFrame    = 0;
                g_PcFreezeReleasePending = 0;
            }

            /* Nothing on the title side can legitimately hold the freeze: every
             * holder (pause, the map-screen messages, the world item pickup)
             * runs under InGame or MapEvent and re-arms it per tick. Leaving one
             * of those states by a route that is not its own exit -- a warm reset
             * out of pause or "I don't have a map", backing out of the load
             * screen to the menu, an ending handing off to the title -- left the
             * latch set with no holder to release it, and PsyX_BeginScene went on
             * re-presenting the captured gameplay frame under the whole title
             * screen. */
            if (g_PsxPresentLastFrame && g_GameWork.gameState <= GameState_MainLoadScreen)
            {
                g_PsxPresentLastFrame    = 0;
                g_PcFreezeReleasePending = 0;
            }

            /* Pause -> OPTION holds the frozen frame through SysState_OptionsMenu's
             * fade; once the options, save or load screen takes over, the held
             * capture must not be presented under it. */
            if (Pc_PauseMenu_ReturnPending() && g_GameWork.gameState != GameState_InGame)
            {
                g_PsxPresentLastFrame = 0;
            }

            /* Back from a screen the pause menu opened. Every one of them returns
             * through Game_StateSetNext, which leaves sysState at Gameplay. Taken
             * here, on the screen's last tick, so neither the next tick's hooks
             * above (quick save, mouse-look grab, extra actions) nor InGame's
             * Gameplay branch ever see Gameplay. Not on the way out: Pause ->
             * OPTION fades in SysState_OptionsMenu, and SAVE/LOAD leave InGame
             * on the same tick. */
            if (g_GameWork.gameState == GameState_InGame &&
                g_SysWork.sysState == SysState_Gameplay &&
                Pc_PauseMenu_TakeReturn())
            {
                SysWork_StateSetNext(SysState_GamePaused);
            }

            /* A load that went through, or the way back to the title: nothing is
             * coming back to the pause menu. Not the load screen itself (it sits
             * below MainLoadScreen), whose cancel still returns there. */
            if (g_GameWork.gameState == GameState_MainLoadScreen ||
                g_GameWork.gameState == GameState_MainMenu)
            {
                Pc_PauseMenu_Reset();
            }
            Pc_PauseMenu_AwayUpdate();
        }
#endif

        Demo_Update();
        Demo_GameRandSeedSet();

        if (MainLoop_ShouldWarmReset() == 2)
        {
            Game_WarmBoot();
            continue;
        }

#ifdef SH_PC_PORT
#define ML_TRACE(tag) Ml_Trace(tag)
#else
#define ML_TRACE(tag) ((void)0)
#endif
#ifdef SH_PC_PORT
        /* The radio interference loop must never survive into the front end.
         * Game_WarmBoot stops it, but that only covers a demo that times out --
         * a demo that ends on its own, or any other route back to the title,
         * skips it and the static rides into the menus.
         *
         * Stop it on any transition OUT of gameplay instead. That is the
         * invariant that actually holds (no gameplay, no radio), rather than
         * one more individual path. One-shot per state change, so it costs a
         * comparison per frame. */
        {
            extern void Game_RadioSoundStop(void);
            static s32 s_pcPrevGameState = -1;

            if ((s32)g_GameWork.gameState != s_pcPrevGameState)
            {
                s_pcPrevGameState = (s32)g_GameWork.gameState;

                if (g_GameWork.gameState != GameState_InGame)
                    Game_RadioSoundStop();
            }
        }
#endif
        ML_TRACE("Screen_FadeUpdate");
        Screen_FadeUpdate();
#ifdef SH_PC_PORT
        /* Quick Heal green pulse — full-screen additive tile into OT2, same window as
         * the fade. Self-gated on its timer (no-op when not healing). */
        {
            extern void Pc_HealFlashUpdate(void);
            extern void Pc_LowHealthGlowUpdate(void);
            Pc_HealFlashUpdate();
            Pc_LowHealthGlowUpdate(); /* optional low-health red edge pulse, same window */

            /* Minimap: load the area's paper-map TIM here (game side) when it
             * changes — the Fs queue must not be touched from the GL hook that
             * draws it. Self-gated on g_PcConfig.minimap. */
            { extern void Pc_MinimapUpdate(void); Pc_MinimapUpdate(); }

            { extern void Sh_LogPeriodicFlush(void); Sh_LogPeriodicFlush(); }

            /* Achievement toast: pull its fonts and sound off disk here for the
             * same reason as the minimap above. The draw runs in the GL hook,
             * so loading them there landed on the post-cutscene map transition
             * and hung the load. Self-gates after the first call. */
            { extern void Pc_RaToast_Preload(void); Pc_RaToast_Preload(); }

            /* RetroAchievements: dispatch finished server calls and evaluate
             * the achievement set. Placed after the game-state update so the
             * frame's world state is settled; self-gated to live gameplay and
             * to being signed in. */
            { extern void Pc_Ra_Update(void); Pc_Ra_Update(); }
            {
                extern int  Pc_CharaSelect_IsOpen(void);
                extern void Pc_CharaSelect_Draw(void);
                if (Pc_CharaSelect_IsOpen() && g_GameWork.gameState == GameState_InGame)
                    Pc_CharaSelect_Draw();
            }

            /* Gameplay plugins: per-frame hooks after the frame's game state is
             * settled. Both are no-op loops over zero plugins unless the user
             * enabled enable_plugins and dropped DLLs in plugins/. */
            {
                extern void Pc_Plugins_OnUpdate(void);
                extern void Pc_Plugins_OnRender(void);
                Pc_Plugins_OnUpdate();
                Pc_Plugins_OnRender();
            }
        }
#endif
        ML_TRACE("MemCard_Update");
        MemCard_Update();
        ML_TRACE("Sd_TaskPoolExecute");
        Sd_TaskPoolExecute();
#ifdef SH_PC_PORT
        /* PC-only: drain queued loader task in one frame instead of one
         * sub-state per frame (kills the 15s warning→Konami pause).
         * Helper lives in sd_call.c because g_Sd_TaskPool /
         * g_Sd_AudioStreamingStates are static there. */
        Sd_TaskPoolDrain();
        XaPlayer_Update();
        Pc_MsgVoice_Update();
        Pc_DarkHarry_Update(); /* easter egg, pc_dark_harry.c */
        Pc_FogFloorFrameEnd();
        if (g_PcConfig.fpsDisplay)
        {
            /* The counter's font is read here, never from the draw hook
             * (pc_ra_toast.c explains why); a no-op after the first call. */
            extern void Pc_FreeCamHud_Preload(void);
            Pc_FreeCamHud_Preload();
        }
#endif

#ifdef SH_PC_PORT
        /* PSX gates Fs_QueueUpdate on audio streaming because the disc
         * laser can only do one thing at a time — reading file data and
         * streaming XA from CD share the same hardware. On PC the
         * "disc" is a regular file (and XA streams from separate .XA
         * files via xa_player.c), so reads and audio operations don't
         * compete. The gate is not just unnecessary on PC, it's
         * actively harmful: any audio-task-pool stall (a CD command not
         * yet stubbed in PsyCross, a state-machine bug) blocks the
         * file queue, which in turn blocks inventory opening
         * (Fs_QueueChunksLoad never returns true), room transitions,
         * and DMS chunk loads. Tick the queue every frame on PC. */
        ML_TRACE("Fs_QueueUpdate");
        Fs_QueueUpdate();
        s_sfFsqEnd = (unsigned int)SDL_GetTicks();
#else
        if (!Sd_AudioStreamingCheck())
        {
            ML_TRACE("Fs_QueueUpdate");
            Fs_QueueUpdate();
        }
        s_sfFsqEnd = (unsigned int)SDL_GetTicks();
#endif

        ML_TRACE("func_80089128");
        func_80089128();
        ML_TRACE("func_8008D78C");
        func_8008D78C(); // Camera update?
        ML_TRACE("DrawSync");
        DrawSync(SyncMode_Wait);
        ML_TRACE("VSync-begin");
        // Handle V sync.
        if (g_SysWork.sysFlags & SysFlag_DemoActive)
        {
            ML_TRACE("VSync-flag2_1-branch");
            vBlanks   = VSync(SyncMode_Count);
            g_VBlanks = vBlanks - g_PrevVBlanks;

            Demo_PresentIntervalUpdate();

            interval      = g_Demo_VideoPresentInterval;
            g_PrevVBlanks = vBlanks;

            if (interval < g_IntervalVBlanks)
            {
                interval = g_IntervalVBlanks;
            }

            do
            {
                VSync(SyncMode_Wait);
                g_VBlanks++;
                g_PrevVBlanks++;
            }
            while (g_VBlanks < interval);

            g_UncappedVBlanks = g_VBlanks;
            g_VBlanks         = MIN(g_VBlanks, 4);

            vCount     = g_Demo_VideoPresentInterval * H_BLANKS_PER_TICK;
            vCountCopy = g_UncappedVBlanks * H_BLANKS_PER_TICK;
            g_VBlanks  = g_Demo_VideoPresentInterval;
        }
        else
        {
#ifdef SH_PC_PORT
            if (g_SysWork.sysState != SysState_Gameplay && !Pc_ScreenFpsUnlocked())
#else
            if (g_SysWork.sysState != SysState_Gameplay)
#endif
            {
                ML_TRACE("VSync-nonGameplay");
                g_VBlanks     = VSync(SyncMode_Count) - g_PrevVBlanks;
                g_PrevVBlanks = VSync(SyncMode_Count);
                ML_TRACE("VSync-Wait");
                VSync(SyncMode_Wait);
                ML_TRACE("VSync-Wait-done");
#ifdef SH_PC_PORT
                s_PcFrameTickHz = 60;
                /* Backstop that makes the wait above a real one-per-frame gate.
                 * In-game cutscenes run here (SysState_EventCallback), and this
                 * single wait is the whole reason they cannot exceed 60. But
                 * PsyX_WaitForTimestep keeps ONE static of "when did I last
                 * wait", shared with every other VSync caller in the frame, so
                 * a wait somewhere else can satisfy it and this one returns
                 * immediately — the scene then runs at whatever the machine
                 * does. Wait on the loop's own count instead, which nothing
                 * else can consume. No-op whenever the wait above did its job.
                 *
                 * Fast-forward is exempt: holding it through a scene is the
                 * point of the key, and it drives the counter itself. */
                {
                    extern int g_PcFastForward;

                    if (!g_PcFastForward)
                    {
                        const s32    target   = g_PrevVBlanks + 1;
                        const Uint32 deadline = SDL_GetTicks() + 50; /* never hang on a stalled counter */

                        while (VSync(SyncMode_Count) < target && SDL_GetTicks() < deadline)
                        {
                            VSync(SyncMode_Wait);
                        }
                    }
                }
#endif
            }
            else
            {
                ML_TRACE("VSync-gameplay");
                if (!ScreenFade_IsNone())
                {
                    VSync(SyncMode_Wait);
                }

                g_VBlanks     = VSync(SyncMode_Count) - g_PrevVBlanks;
                g_PrevVBlanks = VSync(SyncMode_Count);

#ifdef SH_PC_PORT
                /* Compute effective vblank interval from fps_cap config and debug toggle.
                 * Only override the game's own g_IntervalVBlanks when fully in gameplay —
                 * menu sub-states (map, items, pause text) set g_IntervalVBlanks=1 themselves
                 * and must not be overridden, or they drop to 30fps while overlays are open.
                 *
                 * Priority: vsync+refresh_rate > debug unlock > fps_cap > game default.
                 * VBlank timer ticks at 60Hz; for <= 60fps use vblank waits (effectiveMin).
                 * For > 60fps (120, 240) use SDL high-precision timer since vblank
                 * granularity is 16.67ms and can't express sub-frame intervals. */
                {
                    static Uint64 s_lastFrameTime = 0;
                    int effectiveMin = g_IntervalVBlanks;
                    int screenUnlocked = Pc_ScreenFpsUnlocked();
                    s_PcFrameTickHz = (g_IntervalVBlanks > 0) ? (60 / g_IntervalVBlanks) : 0;
                    if (g_GameWork.gameState == GameState_InGame || screenUnlocked)
                    {
                        int effectiveFps;

                        /* vsync + explicit refresh rate: let the display pacing be the cap */
                        /* ...unless frames are being interpolated: then the
                         * display rate is reached by the added frames and the
                         * game keeps its own cap. */
                        if (g_PcConfig.vsync != 0 && g_PcConfig.refreshRate > 0 && !g_PsyX_FrameInterp)
                            effectiveFps = g_PcConfig.refreshRate;
                        else if (g_DebugUnlockFps || g_PcConfig.fpsCap == 0)
                            effectiveFps = 0; /* uncapped */
                        else
                            effectiveFps = g_PcConfig.fpsCap;

                        /* Menus, map and puzzle screens have no simulation to pace,
                         * so the fps cap may only RAISE them above the old hard 60fps
                         * floor (120/240/uncapped), never drag them below it. Following
                         * a sub-60 cap (e.g. 30) down made the menus laggy for no
                         * benefit (reported). Real gameplay keeps its exact cap. */
                        if (screenUnlocked && effectiveFps > 0 && effectiveFps < 60)
                            effectiveFps = 60;

                        /* Scripted shots never run above 60. Animation, DMS
                         * stepping and the FX pacing were authored against a
                         * fixed step, and this project has a documented desync
                         * class from cutscenes running at other rates.
                         *
                         * The cap is overwhelmingly already in force and NOT from
                         * here: a scene runs under SysState_EventCallback, which
                         * takes the branch above, and that branch's single
                         * VSync(SyncMode_Wait) per pass is a hard ~59.94Hz gate
                         * (PsyX_WaitForTimestep(1) blocks until one vblank tick
                         * has elapsed since the previous call). This clamp covers
                         * the frames of a scene that DO land in the gameplay
                         * branch — chiefly the letterbox ramp, which outlives the
                         * event state — and pins the intent so a later change to
                         * the state branch above cannot silently unlock cutscenes.
                         *
                         * Stateless: recomputed from the predicate every frame, so
                         * a skipped scene, a load, a death or a scene that ends
                         * early restores the user's cap on the very next frame
                         * with nothing to unwind. */
                        /* Pc_ScriptOwnsScene, not Pc_ScriptOwnsShot: the Shot
                         * form drops the post-load fade of a room transition on
                         * purpose, because that is about how a FRAME LOOKS. For
                         * pacing the question is only "is an authored scene
                         * running", and those fade frames were the one part of a
                         * scripted shot still free to run at 240. */
                        if (Pc_ScriptOwnsScene() &&
                            (effectiveFps <= 0 || effectiveFps > 60))
                            effectiveFps = 60;

                        s_PcFrameTickHz = (effectiveFps > 0) ? effectiveFps : 0;

                        if (effectiveFps <= 0)
                        {
                            effectiveMin = 0; /* uncapped: don't wait */
                        }
                        else if (effectiveFps > 60 || (60 % effectiveFps) != 0)
                        {
                            /* High fps (120, 240) or a cap that doesn't divide 60
                             * (e.g. 45, 40): SDL timer — the vblank loop can only
                             * express whole-vblank multiples, so 60/fps integer
                             * division silently turned 31..59 into a 60fps cap. */
                            Uint64 freq = SDL_GetPerformanceFrequency();
                            Uint64 targetTicks = freq / (Uint64)effectiveFps;
                            if (s_lastFrameTime == 0)
                                s_lastFrameTime = SDL_GetPerformanceCounter();
                            Uint64 elapsed = SDL_GetPerformanceCounter() - s_lastFrameTime;
                            if (elapsed < targetTicks)
                            {
                                Uint64 remainMs = ((targetTicks - elapsed) * 1000) / freq;
                                if (remainMs > 2) SDL_Delay((Uint32)(remainMs - 1));
                                while (SDL_GetPerformanceCounter() - s_lastFrameTime < targetTicks) {}
                            }
                            s_lastFrameTime = SDL_GetPerformanceCounter();
                            effectiveMin = 0; /* SDL timing handled it */
                        }
                        else if (effectiveFps >= 60)
                            effectiveMin = 1; /* 60fps: 1 vblank per frame */
                        else
                            effectiveMin = 60 / effectiveFps; /* e.g. 30→2, 20→3 */
                    }

                    if (effectiveMin > 0 || s_lastFrameTime == 0)
                        s_lastFrameTime = 0; /* reset SDL timer when not in use */

                    while (g_VBlanks < effectiveMin)
                    {
                        VSync(SyncMode_Wait);
                        g_VBlanks++;
                        g_PrevVBlanks++;
                    }
                }
#else
                while (g_VBlanks < g_IntervalVBlanks)
                {
                    VSync(SyncMode_Wait);
                    g_VBlanks++;
                    g_PrevVBlanks++;
                }
#endif
            }

            // Update V blanks.
            g_UncappedVBlanks = g_VBlanks;
#ifdef SH_PC_PORT
            /* The cap is 4 vblanks. A machine that cannot hold ~15fps therefore
             * credits the clock less time than really passed, and everything
             * driven by it -- screen fades, cutscene animation and DMS line
             * pacing, menu transitions -- runs proportionally slow. Streamed
             * voice audio is unaffected because it plays in real time, so the
             * signature is a cutscene whose lines sound perfect with stretched
             * silence between them.
             *
             * Relax it whenever the player is NOT in control. The cap exists to
             * stop a slow frame handing PHYSICS an oversized step; in
             * cutscenes, menus, message screens and the map the player is
             * frozen and there is nothing to integrate. Interactive gameplay
             * keeps the original 4 exactly, so movement and collision are
             * untouched.
             *
             * A machine holding 15fps+ never reaches the cap and sees no
             * change at all; this only becomes visible on hardware that was
             * already struggling. */
            if (g_GameWork.gameState != GameState_InGame ||
                g_SysWork.sysState != SysState_Gameplay)
                g_VBlanks = MIN(g_VBlanks, 16);
            else
                g_VBlanks = MIN(g_VBlanks, V_BLANKS_MAX);
#else
            g_VBlanks         = MIN(g_VBlanks, V_BLANKS_MAX);
#endif

#ifdef SH_PC_PORT
            /* [PERF] wall-clock frame telemetry, one line per ~256 frames.
             * Remote perf reports need numbers: avg/worst frame time separates
             * "GPU genuinely slow" from a pacing/stall pathology, and
             * vblanks-per-frame exposes vsync quantization (10fps = 6/frame). */
            {
                static Uint32 s_perfLastMs = 0, s_perfAccumMs = 0, s_perfWorstMs = 0;
                static u32    s_perfFrames = 0, s_perfVbAccum = 0;
                static int    s_perfEarly = 0;
                /* The same phases as [SLOWFRAME], summed over the window, so an
                 * area that is slow throughout says whether the game (update)
                 * or the GPU (present, sync) is holding it back. */
                static u32    s_perfPhase[6], s_perfPhaseFrames;
                Uint32        perfNowMs = SDL_GetTicks();
                if (s_perfLastMs != 0)
                {
                    Uint32 dt = perfNowMs - s_perfLastMs;
                    s_perfAccumMs += dt;
                    if (dt > s_perfWorstMs)
                        s_perfWorstMs = dt;

                    /* Where a stalled frame actually went. The phases tile the
                     * whole interval between two samples of this point, in loop
                     * order: the previous iteration's buffer swap, the rest of
                     * that iteration, this one's input/top-of-frame work, the
                     * game-state update (world submission included), the file
                     * queue pump, and the DrawSync + vsync pacing that ends the
                     * frame. Whichever one carries the milliseconds names the
                     * culprit. Capped, and silent on a healthy frame. */
                    {
                        static int s_slowLogged = 0;

                        if (dt >= 150 && s_sfSwapEnd != 0 && s_slowLogged < 200)
                        {
                            s_slowLogged++;
                            SH_DBG("[SLOWFRAME] total=%ums present=%u tail=%u top=%u update=%u fsq=%u sync=%u | gameState=%d sysState=%d",
                                   (unsigned)dt,
                                   (unsigned)(s_sfSwapEnd  - (unsigned int)s_perfLastMs),
                                   (unsigned)(s_sfTop      - s_sfSwapEnd),
                                   (unsigned)(s_sfUpdStart - s_sfTop),
                                   (unsigned)(s_sfUpdEnd   - s_sfUpdStart),
                                   (unsigned)(s_sfFsqEnd   - s_sfUpdEnd),
                                   (unsigned)((unsigned int)perfNowMs - s_sfFsqEnd),
                                   (int)g_GameWork.gameState, (int)g_SysWork.sysState);
                        }
                    }
                    if (s_sfSwapEnd != 0 && s_sfSwapEnd >= (unsigned int)s_perfLastMs && s_sfTop >= s_sfSwapEnd &&
                        s_sfUpdStart >= s_sfTop && s_sfUpdEnd >= s_sfUpdStart && s_sfFsqEnd >= s_sfUpdEnd &&
                        (unsigned int)perfNowMs >= s_sfFsqEnd)
                    {
                        s_perfPhase[0] += s_sfSwapEnd - (unsigned int)s_perfLastMs;
                        s_perfPhase[1] += s_sfTop - s_sfSwapEnd;
                        s_perfPhase[2] += s_sfUpdStart - s_sfTop;
                        s_perfPhase[3] += s_sfUpdEnd - s_sfUpdStart;
                        s_perfPhase[4] += s_sfFsqEnd - s_sfUpdEnd;
                        s_perfPhase[5] += (unsigned int)perfNowMs - s_sfFsqEnd;
                        s_perfPhaseFrames++;
                    }
                    s_perfVbAccum += (u32)g_UncappedVBlanks;
                    /* A 30-second window, not 256 frames: at 240 fps the frame count
                     * logged every second and was the third-largest source in the log. */
                    s_perfFrames++;
                    /* A stretch of slow frames reports without waiting out the
                     * window: once as it starts, so the frames before it do not
                     * dilute it, then every few seconds while it lasts. Sessions
                     * that hit one tend to end before 30 seconds of it pass. */
                    {
                        static int s_slowStreak = 0, s_slowReports = 0;

                        s_slowStreak = (dt >= 50) ? s_slowStreak + 1 : 0;
                        s_perfEarly  = 0;
                        if (s_slowReports < 16 && (s_slowStreak == 20 || (s_slowStreak > 20 && s_perfAccumMs >= 4000)))
                        {
                            s_slowReports++;
                            s_perfEarly = 1;
                        }
                    }
                    if (s_perfAccumMs >= 30000 || s_perfEarly)
                    {
                        {
                        /* Per-frame GPU work, alongside the timing. A full VRAM
                         * upload is 1MB and cannot be batched away; if uploads
                         * approach the frame count, that -- not pixel fill -- is
                         * what a low-end device is spending its time on. */
                        extern unsigned g_PsyX_VramUploads, g_PsyX_DrawCalls, g_PsyX_OtNodes;
                        extern unsigned g_PsyX_MsParse, g_PsyX_MsSubmit, g_PsyX_OtPrims;
                        /* gameState/sysState included so a sample can be told
                         * apart at a glance: "menus are slow" is unanswerable
                         * when every sample looks alike. g_ShOtWalk counts the
                         * per-frame ordering-table sanitize walk, which scales
                         * with OT SIZE -- 2D screens use a far bigger table than
                         * gameplay, so if that is the cost it shows up here and
                         * nowhere else. */
                        SH_DBG("[PERF2] gs=%d ss=%d vram_uploads=%u draws=%u otwalk=%u otnodes=%u over %lu frames (%.0f draws/frame, %.0f otnodes/frame)",
                               (int)g_GameWork.gameState, (int)g_SysWork.sysState,
                               g_PsyX_VramUploads, g_PsyX_DrawCalls, g_ShOtWalk, g_PsyX_OtNodes,
                               (unsigned long)s_perfFrames,
                               (double)g_PsyX_DrawCalls / (double)s_perfFrames,
                               (double)g_PsyX_OtNodes   / (double)s_perfFrames);
                        g_PsyX_VramUploads = 0;
                        g_PsyX_DrawCalls   = 0;
                        g_ShOtWalk         = 0;
                        g_PsyX_OtNodes     = 0;
                        SH_DBG("[PERF3] parse=%ums submit=%ums prims=%u (%.1f ms parse/frame, %.1f ms submit/frame, %.0f prims/frame)",
                               g_PsyX_MsParse, g_PsyX_MsSubmit, g_PsyX_OtPrims,
                               (double)g_PsyX_MsParse  / (double)s_perfFrames,
                               (double)g_PsyX_MsSubmit / (double)s_perfFrames,
                               (double)g_PsyX_OtPrims  / (double)s_perfFrames);
                        g_PsyX_MsParse = g_PsyX_MsSubmit = g_PsyX_OtPrims = 0;
                        {
                            /* [PERF4] Splits submit into the three things it can
                             * be, so the fix is not guessed: CPU state setup,
                             * the draw calls themselves, and the one vertex
                             * upload. Plus how much GL state really changed. */
                            extern unsigned g_PsyX_UsVbo, g_PsyX_UsState, g_PsyX_UsDraw;
                            extern unsigned g_PsyX_ShaderSw, g_PsyX_TexBinds,
                                            g_PsyX_OrthoUp, g_PsyX_ScissorSet;
                            const double f = (double)s_perfFrames;

                            SH_DBG("[PERF4] vbo=%.2f state=%.2f draw=%.2f ms/frame | "
                                   "shaderSw=%.0f texBind=%.0f ortho=%.0f scissor=%.0f per frame",
                                   (double)g_PsyX_UsVbo   / (f * 1000.0),
                                   (double)g_PsyX_UsState / (f * 1000.0),
                                   (double)g_PsyX_UsDraw  / (f * 1000.0),
                                   (double)g_PsyX_ShaderSw / f,
                                   (double)g_PsyX_TexBinds / f,
                                   (double)g_PsyX_OrthoUp / f,
                                   (double)g_PsyX_ScissorSet / f);
                            g_PsyX_UsVbo = g_PsyX_UsState = g_PsyX_UsDraw = 0;
                            g_PsyX_ShaderSw = g_PsyX_TexBinds = 0;
                            g_PsyX_OrthoUp = g_PsyX_ScissorSet = 0;
                        }
                        Ml_TraceReport((unsigned)s_perfFrames);
                    }
                    SH_DBG("[PERF] avg=%.1fms (%.1f fps) worst=%lums vblanks/frame=%.2f over %lu frames",
                               (double)s_perfAccumMs / s_perfFrames,
                               1000.0 * s_perfFrames / (double)s_perfAccumMs,
                               (unsigned long)s_perfWorstMs,
                               (double)s_perfVbAccum / s_perfFrames,
                               (unsigned long)s_perfFrames);
                        if (s_perfPhaseFrames > 0)
                        {
                            extern double g_PsyX_GpuMsSum;
                            extern int    g_PsyX_GpuMsCount;
                            double n = (double)s_perfPhaseFrames;
                            /* gpu: GPU time from one swap to the next (desktop GL only, -1
                             * elsewhere). It includes any wait for the game's commands, so
                             * it reads as GPU-bound only when well above update. */
                            SH_DBG("[PERF]   per frame: present=%.1f tail=%.1f top=%.1f update=%.1f fsq=%.1f sync=%.1f gpu=%.1f ms | mapIdx %d",
                                   s_perfPhase[0] / n, s_perfPhase[1] / n, s_perfPhase[2] / n, s_perfPhase[3] / n,
                                   s_perfPhase[4] / n, s_perfPhase[5] / n,
                                   g_PsyX_GpuMsCount > 0 ? g_PsyX_GpuMsSum / g_PsyX_GpuMsCount : -1.0,
                                   g_SavegamePtr != NULL ? (int)g_SavegamePtr->mapIdx : -1);
                        }
                        {
                            /* What the frames asked of the renderer: many draws or
                             * binds point at submission, a high cover at fill (a few
                             * triangles painted over the screen again and again). */
                            extern unsigned int g_PsxPerfSplits, g_PsxPerfBinds, g_PsxPerfFilterSets, g_PsxPerfTris;
                            extern unsigned int g_PsxPerfBigTris, g_PsxPerfCharaVerts, g_PsxPerfFrames;
                            extern double       g_PsxPerfCover, g_PsxPerfCoverWorst;
                            extern int          g_PsxUsePgxp, g_cfg_textureFilter;

                            if (g_PsxPerfFrames > 0)
                            {
                                double n = (double)g_PsxPerfFrames;
                                SH_DBG("[PERF]   drawn per frame: draws=%.0f binds=%.0f filter-sets=%.0f world tris=%.0f chara verts=%.0f "
                                       "cover=%.1fx (worst frame %.1fx) oversize tris=%.1f | pgxp=%d filter=%d pplight=%d hero=%d fl=%d",
                                       g_PsxPerfSplits / n, g_PsxPerfBinds / n, g_PsxPerfFilterSets / n, g_PsxPerfTris / n,
                                       g_PsxPerfCharaVerts / n, g_PsxPerfCover / n, g_PsxPerfCoverWorst, g_PsxPerfBigTris / n,
                                       g_PsxUsePgxp, g_cfg_textureFilter, g_PcConfig.perPixelLighting, g_PcConfig.heroLight,
                                       g_PcConfig.flashlightMode);
                            }
                            /* Out of video memory reads exactly like a GPU that is too
                             * slow, and nothing drawn explains it; this is the only
                             * figure that tells the two apart. */
                            {
                                extern void HiresOverride_VramReport(int* totalMb, int* freeMb, int* packMb);
                                int vTotal = 0, vFree = 0, vPack = 0;

                                HiresOverride_VramReport(&vTotal, &vFree, &vPack);
                                if (vTotal > 0)
                                    SH_DBG("[PERF]   video memory: %d MB free of %d MB | texture packs hold %d MB (budget %d MB)",
                                           vFree, vTotal, vPack, g_PcConfig.texpackBudgetMb);
                                {
                                    extern int Pc_Vram_Process(int* usedMb, int* budgetMb);
                                    int        used = 0, budget = 0;

                                    if (Pc_Vram_Process(&used, &budget))
                                        SH_DBG("[PERF]   video memory, this game: %d MB of the %d MB Windows allows it%s", used, budget,
                                               used > budget ? " (OVER: Windows is moving its textures to system memory)" : "");
                                }
                            }
                            /* cover above is bounding boxes; this is what the card
                             * shaded. Screens are of the window, so supersampling and
                             * the shadow map's own pass count on top. */
                            {
                                extern double g_PsyX_GpuSamplesSum;
                                extern int    g_PsyX_GpuMsCount, g_windowWidth, g_windowHeight;

                                if (g_PsyX_GpuMsCount > 0 && g_windowWidth > 0 && g_windowHeight > 0)
                                {
                                    double px = g_PsyX_GpuSamplesSum / g_PsyX_GpuMsCount;
                                    SH_DBG("[PERF]   shaded per frame: %.1f million pixels = %.1f screens of %dx%d",
                                           px / 1.0e6, px / ((double)g_windowWidth * g_windowHeight),
                                           g_windowWidth, g_windowHeight);
                                }
                                g_PsyX_GpuSamplesSum = 0.0;
                            }
                            {
                                extern double g_PsyX_GpuBucketMs[4], g_PsyX_GpuBucketPx[4];
                                extern int    g_PsyX_GpuMsCount;

                                if (g_PsyX_GpuMsCount > 0)
                                {
                                    double n = (double)g_PsyX_GpuMsCount;
                                    SH_DBG("[PERF]   gpu by pass, ms / million pixels per frame: shadow map %.1f / %.1f | PSX prims %.1f / %.1f | "
                                           "skinned meshes %.1f / %.1f | rest %.1f / %.1f",
                                           g_PsyX_GpuBucketMs[0] / n, g_PsyX_GpuBucketPx[0] / n / 1.0e6,
                                           g_PsyX_GpuBucketMs[1] / n, g_PsyX_GpuBucketPx[1] / n / 1.0e6,
                                           g_PsyX_GpuBucketMs[2] / n, g_PsyX_GpuBucketPx[2] / n / 1.0e6,
                                           g_PsyX_GpuBucketMs[3] / n, g_PsyX_GpuBucketPx[3] / n / 1.0e6);
                                }
                                memset(g_PsyX_GpuBucketMs, 0, sizeof(g_PsyX_GpuBucketMs));
                                memset(g_PsyX_GpuBucketPx, 0, sizeof(g_PsyX_GpuBucketPx));
                            }
                            {
                                extern double       g_PsyX_CpuParseMs, g_PsyX_CpuDrawMs, g_PsyX_CpuSwapMs, g_PsyX_CpuMeshMs;
                                extern unsigned int g_PsxSplitWhy[7], g_PsxPerfMeshDraws;
                                double              n = (double)s_perfFrames;

                                SH_DBG("[PERF]   cpu per frame: build vertices %.1f ms | submit draws %.1f ms (replacement meshes: %.1f draws, %.2f ms) | "
                                       "swap (gpu + vsync wait) %.1f ms",
                                       g_PsyX_CpuParseMs / n, g_PsyX_CpuDrawMs / n, g_PsxPerfMeshDraws / n, g_PsyX_CpuMeshMs / n,
                                       g_PsyX_CpuSwapMs / n);
                                g_PsyX_CpuMeshMs   = 0.0;
                                g_PsxPerfMeshDraws = 0;
                                SH_DBG("[PERF]   draw calls per frame started by: texture %.0f | blend %.0f | depth mode %.0f | texture offset %.0f | "
                                       "clip %.0f | after a mesh %.0f | other %.0f",
                                       g_PsxSplitWhy[2] / n, g_PsxSplitWhy[1] / n, g_PsxSplitWhy[3] / n, g_PsxSplitWhy[4] / n,
                                       g_PsxSplitWhy[5] / n, g_PsxSplitWhy[0] / n, g_PsxSplitWhy[6] / n);
                                {
                                    extern unsigned int g_PcNightCulled, g_PcNightSeen, g_PcNightBlack, g_PcNightMeshes;
                                    extern int          g_PcNightCull;
                                    extern s32          g_PcNightFarLast, g_PcNightEnv[3];

                                    SH_DBG("[PERF]   night cull %s: %.0f world faces per frame dropped | meshes %.0f, faces tested %.0f, lit black %.0f | "
                                           "fog %d far %d, light mode %d, cull depth %d",
                                           g_PcNightCull ? "on" : "off", g_PcNightCulled / n, g_PcNightMeshes / n, g_PcNightSeen / n,
                                           g_PcNightBlack / n, (int)g_PcNightEnv[0], (int)g_PcNightEnv[1],
                                           (int)g_PcNightEnv[2], (int)g_PcNightFarLast);
                                    g_PcNightCulled = g_PcNightSeen = g_PcNightBlack = g_PcNightMeshes = 0;
                                }
                                g_PsyX_CpuParseMs = g_PsyX_CpuDrawMs = g_PsyX_CpuSwapMs = 0.0;
                                memset(g_PsxSplitWhy, 0, sizeof(g_PsxSplitWhy));
                            }
                            g_PsxPerfSplits = g_PsxPerfBinds = g_PsxPerfFilterSets = g_PsxPerfTris = 0;
                            g_PsxPerfBigTris = g_PsxPerfCharaVerts = g_PsxPerfFrames = 0;
                            g_PsxPerfCover = g_PsxPerfCoverWorst = 0.0;
                        }
                        {
                            extern double g_PsyX_GpuMsSum;
                            extern int    g_PsyX_GpuMsCount;
                            g_PsyX_GpuMsSum = 0.0;
                            g_PsyX_GpuMsCount = 0;
                        }
                        memset(s_perfPhase, 0, sizeof(s_perfPhase));
                        s_perfPhaseFrames = 0;
                        s_perfFrames = 0; s_perfAccumMs = 0; s_perfWorstMs = 0; s_perfVbAccum = 0;
                    }
                }
                s_perfLastMs = perfNowMs;
            }
#endif

            // Update V count.
            vCount     = MIN(GsGetVcount(), H_BLANKS_PER_FRAME_MIN); // NOTE: Will call `GsGetVcount` twice.
            vCountCopy = vCount;

#ifdef SH_PC_PORT
            /* Invisible-wall fix (#42): the original 15fps floor lets a single
             * frame's timestep reach 2x the PSX 30fps step during a streaming
             * hitch (chunk loads while running through open areas). Movement is
             * moveSpeed*g_DeltaTime, and Collision_WallDetect SWEEPS that full
             * per-frame distance against wall segments (it tests the movement
             * line, not the body radius), so an inflated step over-reaches and
             * snags walls the body never touches — Harry bumps invisible walls
             * at full run. Cap the GAMEPLAY step (vCount feeds g_DeltaTime and
             * g_GravitySpeed) at the PSX 30fps move so the worst-case sweep can
             * never exceed what PSX itself swept. Frames faster than 30fps are
             * unaffected; a real hitch just slows time slightly instead of
             * teleporting Harry forward. g_DeltaTimeRaw (vCountCopy) is left raw
             * for the wall-clock accumulators / cutscene timers.
             *
             * NOTE: a previous cutscene-desync fix skipped this cap during
             * cutscenes (so the visual clock tracked the uncapped audio). That
             * left cutscene timing frame-rate dependent — DMS/animation steps
             * advanced on a per-frame dt that could grow to the 15fps floor on
             * heavy scenes, skipping keyframes/steps, so cutscenes only played
             * correctly near a single frame rate (~50fps). Reverted per user
             * request: cap the cutscene step like normal gameplay so cutscenes
             * behave the same across frame rates as they did before. */
            vCount = MIN(vCount, H_BLANKS_PER_SECOND / 30);
#endif
        }

        ML_TRACE("deltaTime");
        // Update delta time.
        g_DeltaTime    = Q12_MULT(vCount, H_BLANKS_Q12_TO_SEC_SCALE);
        g_DeltaTimeRaw = Q12_MULT(vCountCopy, H_BLANKS_Q12_TO_SEC_SCALE);
        g_GravitySpeed = Q12_MULT(vCount, H_BLANKS_GRAVITY_SCALE);
        GsClearVcount();

#ifdef SH_PC_PORT
        /* Lossless game clock + cutscene audio catch-up. The per-frame
         * vCount pipeline above loses real time at THREE truncation sites
         * (GsGetVcount's int cast, GsClearVcount's epoch reset discarding the
         * fraction, Q12_MULT's floor). Each loss is < 1 unit, but it repeats
         * every frame, so the whole game clock runs slow vs wall time in
         * proportion to fps: ~0.4% at 60fps, ~3.3% at 120, ~6.25% at 240,
         * ~27% uncapped — while XA voices play at true wall clock (OpenAL).
         * Over a 3-minute cutscene that is 6-11+ seconds of scene/subtitle
         * lag behind the dialog. Recompute dt from ONE cumulative Q12 clock
         * (fixed epoch, floored only at the read), so the summed dt equals
         * true elapsed time at any fps forever.
         *
         * A prior fix (edfe66887) carried the per-frame remainder and was
         * reverted on a theory the desync was map6_s04-specific; widespread
         * subtitle/scene desync reports at high fps since then match the
         * uncorrected drift exactly. This version differs from the reverted
         * one: single clock source (no double GsGetVcount sample feeding two
         * different values), and the cutscene catch-up below never lets one
         * frame exceed the PSX 30fps step, the regression mode that revert
         * blamed (comment above at the 30fps cap).
         *
         * Cutscene catch-up: the 30fps cap (invisible-wall fix) and 15fps
         * floor discard wall time on every slow frame; during a cutscene the
         * discarded time goes into a debt that later fast frames repay — but
         * each frame's dt stays <= the PSX 30fps step (136), so DMS/anim
         * stepping never sees a larger step than original hardware. After a
         * load hitch the scene briefly runs fast and relocks to the voices
         * instead of staying permanently behind. Debt is bounded, reset
         * outside cutscenes, and not accrued while the console freeze has
         * dt zeroed (frozen time stays lost, matching today's behavior).
         * During cutscenes g_DeltaTimeRaw = g_DeltaTime so subtitles, message
         * timers and event waits share one clock with DMS/anims (on PSX the
         * two were the same variable; the raw/capped split is PC-only and
         * made subtitles advance up to 2x faster than the scene below
         * 30fps). */
        if (!(g_SysWork.sysFlags & SysFlag_DemoActive))
        {
            extern long long GsGetCumulativeQ12(void);
            extern int g_PcConsoleInputActive;
            extern int g_PcQuickOptionsActive;

            #define PC_DT_STEP_30FPS     136 /* (526*1063)>>12: PSX 30fps step in Q12 seconds */
            #define PC_DT_STEP_15FPS     273 /* (1052*1063)>>12: PSX 15fps floor step */
            #define PC_CUTSCENE_DEBT_MAX Q12(2.0f)

            static long long s_prevCumQ12   = -1;
            static s32       s_cutsceneDebt = 0;

            long long cumQ12 = GsGetCumulativeQ12();
            s32       dtTrue;
            s32       dtRaw;
            s32       dtCapped;
            int       pcInCutscene = (g_SysWork.sysFlags & SysFlag_CutsceneActive) ||
                                     g_SysWork.cutsceneBorderState != CutsceneBorderState_None;
            int       pcConsoleFrozen = (g_PcConsoleInputActive || g_PcQuickOptionsActive) &&
                                        !(g_SysWork.bgmStatusFlags & BgmStatusFlag_Pause) &&
                                        !g_SysWork.isMgsStringSet;

            /* Voice audio must freeze with the game clock, or the spoken line
             * runs ahead of the frozen scene/subtitle for the whole console
             * session. */
            XaPlayer_SetPauseHold(pcConsoleFrozen);

            if (s_prevCumQ12 < 0)
            {
                s_prevCumQ12 = cumQ12;
            }
            dtTrue       = (s32)(cumQ12 - s_prevCumQ12);
            s_prevCumQ12 = cumQ12;
            if (dtTrue < 0)
            {
                dtTrue = 0;
            }

            dtRaw    = MIN(dtTrue, PC_DT_STEP_15FPS);
            dtCapped = MIN(dtRaw, PC_DT_STEP_30FPS);

            /* The ~22s escape-run movie in the Good+ ending (ME_03300) otherwise
             * banked the 2s debt maximum and fast-forwarded the scene after it. */
            if (g_PcFmvClockDiscard)
            {
                g_PcFmvClockDiscard = 0;
                s_cutsceneDebt      = 0;
                dtTrue              = dtCapped;
            }

            if (pcInCutscene && !pcConsoleFrozen)
            {
                s_cutsceneDebt += dtTrue - dtCapped;
                s_cutsceneDebt  = MIN(s_cutsceneDebt, PC_CUTSCENE_DEBT_MAX);
                if (s_cutsceneDebt > 0 && dtCapped < PC_DT_STEP_30FPS)
                {
                    s32 pay = MIN(s_cutsceneDebt, PC_DT_STEP_30FPS - dtCapped);

                    dtCapped       += pay;
                    s_cutsceneDebt -= pay;
                }
                dtRaw = dtCapped;
            }
            else if (!pcInCutscene)
            {
                s_cutsceneDebt = 0;
            }

            g_DeltaTime    = dtCapped;
            g_DeltaTimeRaw = dtRaw;
            g_GravitySpeed = Q12_MULT(dtCapped, Q12(9.8f));

            #undef PC_DT_STEP_30FPS
            #undef PC_DT_STEP_15FPS
            #undef PC_CUTSCENE_DEBT_MAX
        }
#endif

#ifdef SH_PC_PORT
        /* Interactive console input mode (hold `~`): freeze the game like the
         * pause screen — zero game time so the world stops simulating. Must
         * happen here, after the dt recompute above, so next frame's game
         * update sees 0. Controller suppression lives next to the pad parse
         * at the top of the loop.
         *
         * BUT only when the game isn't ALREADY paused. The pause screen /
         * inventory / status / map / any state that sets BgmStatusFlag_Pause
         * already froze the world its own way; zeroing dt on top makes the two
         * pauses fight — the menu's own blink/animation freezes, and the world
         * stays stuck after you unpause until the console is closed. When
         * already paused, leave dt alone and let that pause own the freeze.
         *
         * Same applies while a map-message is on screen (e.g. "I don't have a
         * map"): it runs on the live mapMsgTimer (-= g_DeltaTimeRaw), so zeroing
         * dt freezes the message's own timing and the console fights it. isMgsStringSet
         * is true while a map-message is being displayed — leave dt alone then too. */
        {
            extern int g_PcConsoleInputActive;
            extern int g_PcQuickOptionsActive;
            if ((g_PcConsoleInputActive || g_PcQuickOptionsActive) &&
                !(g_SysWork.bgmStatusFlags & BgmStatusFlag_Pause) &&
                !g_SysWork.isMgsStringSet) {
                g_DeltaTime    = 0;
                g_DeltaTimeRaw = 0;
                g_GravitySpeed = 0;
            }
        }
#endif

        ML_TRACE("GsSwapDispBuff");
        // Draw objects?
        GsSwapDispBuff();
#ifdef SH_PC_PORT
        s_sfSwapEnd = (unsigned int)SDL_GetTicks();
#endif
        ML_TRACE("post-GsSwapDispBuff");
#ifdef SH_PC_PORT
        /* Numpad .: (1) always logs Harry's detailed position with a unique
         * searchable "HARRY POSITION LOGGED" tag — used to mark spots where
         * Harry falls through the floor. Pair with Numpad 3's HARRY FALL
         * POSITION which records where he LANDS. (2) During debug camera
         * mode, also toggles fog on/off. */
        if (g_PcAllowDebugControls && g_sdlKeyboardState && g_GameWork.gameState == 11) {
            int cur = g_sdlKeyboardState[SDL_SCANCODE_KP_PERIOD];
            if (cur && !g_DebugFogTogglePrev) {
                VECTOR3 camPos;
                s_CollisionSurface _hereColl;
                if (g_DebugCamEnabled)              camPos = g_DebugCamPos;
                else if (g_DebugThirdPersonCam)     vcGetNowCamPos(&camPos);
                else                                camPos = vcWork.cam_pos;
                Collision_SurfaceGet(&_hereColl,
                    g_SysWork.playerWork.player.position.vx,
                    g_SysWork.playerWork.player.position.vz);
                SH_DBG("HARRY POSITION LOGGED mapId=%d roomIdx=%d pos=(%ld,%ld,%ld) yaw=%d pitch=%d moveSpeed=%ld camPos=(%ld,%ld,%ld) camYaw=%d camPitch=%d groundH=%ld slopeX=%d slopeZ=%d validPts=%d voidCell=%d",
                    (int)g_SavegamePtr->mapIdx,
                    (int)g_SavegamePtr->mapRoomIdx,
                    (long)g_SysWork.playerWork.player.position.vx,
                    (long)g_SysWork.playerWork.player.position.vy,
                    (long)g_SysWork.playerWork.player.position.vz,
                    (int)g_SysWork.playerWork.player.rotation.vy,
                    (int)g_SysWork.playerWork.player.rotation.vx,
                    (long)g_SysWork.playerWork.player.moveSpeed,
                    (long)camPos.vx, (long)camPos.vy, (long)camPos.vz,
                    (int)vcWork.cam_mat_ang.vy,
                    (int)vcWork.cam_mat_ang.vx,
                    (long)_hereColl.groundHeight,
                    (int)_hereColl.tiltAngleX, (int)_hereColl.tiltAngleZ,
                    (int)_hereColl.groundType,
                    (int)(_hereColl.groundHeight == Q12(8.0f)));
                if (g_DebugCamEnabled) {
                    g_DebugFogDisabled = !g_DebugFogDisabled;
                    SH_DBG_ECHO("[DEBUG] Numpad . (debug cam) Fog: %s", g_DebugFogDisabled ? "OFF" : "ON");
                }
            }
            g_DebugFogTogglePrev = cur;

            /* When debug camera is off, fog is always normal */
            if (!g_DebugCamEnabled) {
                g_DebugFogDisabled = 0;
            }

            if (g_DebugFogDisabled) {
                PC_WorldEnvWork.isFogEnabled = 0;
            }
        }

        /* Enable hor+ widescreen only during 3D world states; 2D UI screens
         * (menus, loading screen, memory card warning, etc.) use 4:3 ortho.
         *
         * Map pickup specifically: the paper-map pickup screen renders 2D
         * full-screen SPRTs that need 4:3 ortho. Item-pickup dialogs
         * (`do you want to pick up X?`) DO NOT need this — they want 16:9
         * to match the surrounding gameplay aspect.
         *
         * Detection: PaperMap_ReuploadTimToVram_PC is the only place that
         * sets g_PsxSkipFramebufferStore, and it runs every tick during
         * the map pickup screen. Use that flag as the "this is a map
         * pickup tick" signal — it's already set by game logic before
         * we get here in MainLoop. (auto-clears in PsyX_EndScene.)
         *
         * Result: item pickups stay 16:9, map pickup goes to 4:3. */
        /* Hysteresis on the wide->narrow edge: state transitions (white
         * fades, menu opens) pass through non-InGame for a frame or two,
         * which flashed the 4:3 pillarbox mid-fade ("4:3 swap" reports).
         * Only drop to 4:3 after the narrow condition holds for several
         * consecutive frames; returning to Hor+ stays instant. */
        /* "Fullscreen 2D background screen drawn within the last 300ms" signal,
         * maintained UNCONDITIONALLY every frame so it always decays. The
         * per-frame decrement must NOT live behind the fog/menu branches below:
         * in non-foggy rooms that branch never ran, so g_Pc2dBackgroundActive
         * stuck >0 and Hor+ stayed permanently pillarboxed after examining an
         * object. Screen_BackgroundImgDraw* re-sets the counter to 2 each frame
         * it draws; the 300ms hold bridges the few-frame TIM-swap gaps during
         * puzzle interactions (and avoids a stretched-frame flash on return). */
        int bg2dHeld;
        {
            extern s32 g_Pc2dBackgroundActive;
            static Uint32 s_bg2dHoldUntilMs;
            if (g_Pc2dBackgroundActive > 0) {
                g_Pc2dBackgroundActive--;
                s_bg2dHoldUntilMs = SDL_GetTicks() + 300;
            }
            bg2dHeld = (SDL_GetTicks() < s_bg2dHoldUntilMs) ? 1 : 0;
            /* ...but the hold exists to bridge the TIM-swap gaps WHILE a 2D
             * screen is up. On the way out it kept forcing 4:3 for the rest
             * of the 300ms with the world already back on screen, which
             * stretched the picture for several frames after examining an
             * object. Two consecutive world frames means the 2D screen is
             * genuinely finished. This gate runs AFTER the state dispatch, so
             * g_PcWorldDrawnThisFrame already reflects THIS frame -- the hold
             * ends on the very first world frame and nothing is stretched at
             * all. Waiting for a second frame left two stretched ones. */
            /* A presented freeze-frame is the world too: the captured frame is
             * blitted over the whole window, so holding 4:3 here only framed
             * the fade drawn over it. Coming back from the Save/Load/Option
             * screens to the pause menu, the fade-in darkened the 4:3 middle
             * while the frozen world sat at full brightness in the side bars
             * for the 300ms the hold outlived the screen. */
            extern int g_PsxPresentLastFrame;
            if (bg2dHeld && g_Pc2dBackgroundActive <= 0 &&
                (g_PcWorldDrawnThisFrame || g_PsxPresentLastFrame))
            {
                s_bg2dHoldUntilMs = 0;
                bg2dHeld          = 0;
            }
        }
        {
            static Uint32 s_narrowOffAtMs = 0;
            /* Fullscreen 2D background screens that run inside GameState_InGame
             * (keypad/dial/plate puzzles, the eclipse door, item-inspection and
             * death-tip images) draw via Screen_BackgroundImgDraw* and must use
             * 4:3 ortho like the menus — Hor+ widening stretches them off-screen.
             * Honour bg2dHeld immediately (these are stable screens, not a fade
             * transient to ride out — the countdown would flash a stretched
             * frame before snapping). */
            /* The store-protect flag doubles as the paper-map "2D screen up"
             * signal, but the map7_s03 ending raises it too, for its palettes,
             * while drawing a full 3D scene under letterbox bars. A cutscene is
             * never a 2D screen, so the flag must not narrow one. (Only reaches
             * here since the map DLLs stopped carrying a private copy of the
             * flag; before that the ending's write never left the DLL.) */
            const int cutsceneLive = ((g_SysWork.sysFlags & SysFlag_CutsceneActive) ||
                                      g_SysWork.cutsceneBorderState != CutsceneBorderState_None) ? 1 : 0;
            int wantHorPlus = (g_GameWork.gameState == GameState_InGame &&
                               !(g_PsxSkipFramebufferStore && !cutsceneLive) &&
                               !g_PcMapScreenActive &&
                               !bg2dHeld) ? 1 : 0;

            /* The same question the renderer needs answered for texture
             * filtering: is this frame the 3D world, or one of the flat screens
             * that runs inside the in-game state? A POLY primitive on a world
             * frame is world geometry, and marking it so is what stops walls
             * and tree quads rendering point-sampled because their vertices
             * missed the view-space shadow. Deliberately the same expression
             * rather than a second opinion -- the two must not disagree about
             * what a world frame is. */
            { extern int g_PsxFrame3dClass; g_PsxFrame3dClass = wantHorPlus; }
            /* The grace period below used to be a FRAME count (6), i.e. 200ms at
             * 30fps but only 100ms at 60 and 42ms at 144 -- while the fade it
             * exists to ride out takes a fixed wall-clock time. At high
             * framerates the switch to 4:3 therefore landed DURING the fade with
             * the world still on screen: the minimap snapped to its 4:3 corner
             * and, on longer fades, the whole picture squished for a frame or
             * two. Hold in wall-clock time so every framerate behaves like the
             * original 6 frames at 30fps. */
            #define PC_HORPLUS_HOLD_MS 200
            if (wantHorPlus)
            {
                s_narrowOffAtMs    = 0;
                g_PcHorPlusEnabled = 1;
            }
            else if (bg2dHeld)
            {
                /* Stable 2D screens, not a transient: drop immediately, and keep
                 * the deadline elapsed so a following non-bg2d frame stays 4:3. */
                s_narrowOffAtMs    = 1;
                g_PcHorPlusEnabled = 0;
            }
            else if ((g_Screen_FadeStatus & 0x7) >= ScreenFadeState_ResetTimestep &&
                     (g_Screen_FadeStatus & 0x7) <= ScreenFadeState_FadeInStart)
            {
                /* The fade tile is fully opaque, so it IS the image: nothing
                 * behind it can be squished, but narrowing clips the tile to the
                 * 4:3 viewport. Black-on-black hides that; the white fade into
                 * the post-Floatstinger map load showed as a pillarboxed white
                 * frame. Keep whatever framing the fade started under. */
            }
            else if (!g_PcWorldDrawnThisFrame)
            {
                /* The hold exists to ride out a fade WITH THE WORLD STILL ON
                 * SCREEN, so it must end the moment the world stops being
                 * drawn -- otherwise it outlives its purpose. Once the
                 * inventory reaches its own gameState, OT0 holds only the item
                 * model and OT2 the portrait and text, and the leftover hold
                 * kept BOTH passes wide for the rest of the 200ms: the item and
                 * portrait drew squished toward the centre for ~16 frames while
                 * the menu faded in. Nothing of the world is left to keep wide,
                 * so drop immediately and keep the deadline elapsed. */
                s_narrowOffAtMs    = 1;
                g_PcHorPlusEnabled = 0;
            }
            else
            {
                const Uint32 nowMs = SDL_GetTicks();
                if (s_narrowOffAtMs == 0)
                {
                    s_narrowOffAtMs = nowMs + PC_HORPLUS_HOLD_MS;
                }
                if (nowMs >= s_narrowOffAtMs)
                {
                    g_PcHorPlusEnabled = 0;
                }
            }
            /* The 2D UI pass uses this, not whatever the world asserted later. */
            g_PcHorPlusGate = g_PcHorPlusEnabled;
        }

        /* Cutscenes get their vertical framing from the letterbox bars, so the gameplay
         * vfov crop (g_PsxWorldVScale) must NOT apply during them — it scaled/clipped the
         * bars and subtitles off the bottom. Hand the cutscene state to PsyCross so
         * GR_SetOffscreenState skips the vertical crop while a cutscene is active. */
        {
            extern int g_PsxCutsceneActive;
            g_PsxCutsceneActive = ((g_SysWork.sysFlags & SysFlag_CutsceneActive) ||
                                   g_SysWork.cutsceneBorderState != CutsceneBorderState_None) ? 1 : 0;
        }

        /* Same handover for the item take screen: its item is the only live 3D
         * over a frozen backdrop, staged by its own camera, so PsyCross exempts
         * it from the gameplay vfov crop exactly like a cutscene (it drew ~16
         * PSX units low under Hor+ otherwise). */
        {
            extern int g_PsxItemTakeActive;
            extern int g_PcPickupItemActive;
            /* Only while the world itself is frozen behind the item. On the
             * boundary frame after Yes the flag is still up but the world is
             * drawn live, and the take screen's ortho (no vertical crop, its
             * own PAR) then framed the live world: a one-frame jump of the
             * characters and thin bars at the sides. Same gate as the item
             * pass's GTE offset below. */
            g_PsxItemTakeActive = g_PcPickupItemActive && !g_PcWorldDrawnThisFrame;
        }

        /* Fixed-angle camera shots frame the top of the scene clipped vs PSX (e.g. a
         * medkit off the top of frame). Correct it by shifting the GTE projection
         * center down (world content moves down INSIDE the normal 224-line frame)
         * rather than shifting the PsyCross ortho window up: the ortho shift revealed
         * rows above the frame that screen-space overlay prims (darkness/light quads,
         * authored 0..224) never cover — the "faded letterbox" band at the top that
         * toggled with FIX_ANG camera zones, in every camera style. Screen-space prims
         * don't go through the GTE, so full-frame overlay coverage is preserved; the
         * visible world window is identical to the old ortho shift (same cull margins).
         * Asserted every frame in every state so item screens / menus (GTE consumers
         * outside gameplay) always run at the clean baseline offset (0,0). Gameplay
         * classic camera only: alt cameras (FPS/TPS/OTS) replace the game camera, and
         * cutscenes frame via letterbox bars. g_PsxWorldVShift (PsyCross, console
         * `vshift`) stays the live-tunable amount in PSX units. */
        {
            extern int   g_PsxFixedCamActive;
            extern int   g_PsxCutsceneActive;
            extern float g_PsxWorldVShift;
            extern float g_PsxCutsceneVShift;
            extern int   g_PcPickupItemActive;
            /* Console vertical anchor. The "real GsInit3D centres on the
             * 240-line SCREEN (OFY 120)" this comment used to claim is NOT what
             * retail does -- disassembled 2026-08-29, GsInit3D (0x8009543C)
             * computes POSITION = (HWD0/2, VWD0/2) = (160, 112) from the
             * GsInitGraph args, and GsSetDrawBuffOffset (0x80094CB4) then calls
             * SetGeomOffset(POSITION.x + PSDOFSX[idx], POSITION.y + PSDOFSY[idx]),
             * where PSDOFS is the DRAW BUFFER's VRAM origin. So console's OFY is
             * 112 plus wherever the back buffer sits, and this +8 is a
             * compensation for how PsyCross carries that origin instead, not a
             * console constant.
             *
             * It is left at 8 because that is what was validated on screen, but
             * it was validated while GsIDMATRIX2 still squashed the world to 75%
             * vertically (fixed 2026-08-29), so it is the first thing to re-check
             * against a console capture now that the picture is a third taller.
             * This block runs every frame in every state, so the base lives here
             * (the GsInit3D boot value is stomped by this assert). The knobs
             * (vshift/cutshift) are deltas ON TOP of the anchor. */
            /* The anchor VALUE lives in Pc_WorldAnchorOfy() above MainLoop --
             * one implementation, shared with the world-submission assert in
             * Gfx_InGameDraw. What this end-of-frame assert still owns is the
             * ITEM-PASS EXEMPTION: during a pickup, the value set here is what
             * the item pass projects with on the NEXT frame (the state update
             * runs before this assert, so everything it projects uses the
             * previous frame's value).
             *
             * The pickup/take screen gets the ZERO baseline -- do not
             * re-litigate this (it has flip-flopped twice):
             * 91d76eb07 set it to s_heldWorldOfy "to align with the
             * frozen backdrop", and users reported every fixed-angle
             * room's pickup item ~20 units too low. The +20 vshift is a
             * FIX_ANG WORLD-camera band-aid (f85505514: clipped "by the
             * projection, not the display; other camera modes are
             * unaffected"); the take screen stages its own camera and
             * projection (GsSetProjection(1000)), which never had the
             * quirk -- on PSX both world and item ran at offset 0. The
             * backdrop's +20 world render already reproduces the PSX
             * world image, so item-at-0 reproduces the PSX composite.
             * ANCHOR EXEMPTION (2026-08-25): the take screen keeps
             * literal 0 rather than PC_GTE_BASE_OFY -- its item/backdrop
             * layout was validated repeatedly under this value and the
             * backdrop is a screen-space capture that does not move
             * with the GTE anchor. Do not re-litigate.
             *
             * The exemption is gated on the world NOT being live-drawn: on the
             * boundary frames of a common pickup the world still renders while
             * the flag is up, and a 0 here used to reach the next frame's
             * world projection -- the 8-row upward flick on pickup confirm.
             * The world projection no longer reads this assert at all (it
             * re-asserts its own anchor in Gfx_InGameDraw), so this gate only
             * decides what the item pass inherits. */
            s32 ofy = Pc_WorldAnchorOfy();

            if (g_GameWork.gameState == GameState_InGame &&
                g_PcPickupItemActive &&
                !g_PcWorldDrawnThisFrame &&
                !g_PsxCutsceneActive &&
                g_SysWork.cutsceneBorderState == CutsceneBorderState_None)
            {
                ofy = 0;
            }

            SetGeomOffset(0, ofy);

        }

        /* Suppress dither on 2D-only states (logos, menus, map screen,
         * inventory, options, save/load). Dither makes flat-shaded UI
         * art look chewed-up at high resolution. Keep it for 3D gameplay
         * + cutscenes (InGame state covers both), and for the loading
         * screens (Harry running, the area pictures), which the console
         * dithers like gameplay. Read by PsyCross via
         * extern int g_PsxDitherSuppressed in PsyX_render.cpp. */
        extern int g_PsxDitherSuppressed;
        g_PsxDitherSuppressed = (g_GameWork.gameState == GameState_InGame ||
                                 g_GameWork.gameState == GameState_MainLoadScreen ||
                                 g_GameWork.gameState == GameState_LoadMapScreen) ? 0 : 1;

        /* Set by the game (game_sys_states.c) while a state freezes the world and presents
         * the captured FOGGY gameplay frame behind a message: the literal PAUSED screen
         * and the map-screen messages ("I don't have a map" / "too dark for map"). Those
         * want the foggy frozen scene behind the text, NOT a black 2D-menu clear. */
        extern int g_PsxPresentLastFrame;

        /* Override background color with fog color during InGame.
         * fog params are set by Gfx_FlashlightUpdate from the previous frame's
         * update, so they're valid by frame 2+. Use the normal GsSortClear path
         * which PsyCross handles via activeDrawEnv.isbg in PsyX_BeginScene. */
        if (g_PcMapScreenActive && !g_PsxPresentLastFrame) {
            /* Paper-map / map-pickup screens (Screen_BackgroundImgDraw) run under
             * GameState_MapEvent (12) for the pickup, so the gameState==11 forcing below
             * is skipped and the pillarbox bars kept the stale gameplay fog color (read
             * as garbage/old scenery). Force black so the map sits on black bars like the
             * inventory. (A map-screen MESSAGE state freezes + presents the foggy frame
             * instead — excluded via !g_PsxPresentLastFrame so it keeps the foggy sky.) */
            g_GameWork.background2dColor.r = 0;
            g_GameWork.background2dColor.g = 0;
            g_GameWork.background2dColor.b = 0;
        }
        else if (g_GameWork.gameState == GameState_InventoryScreen) {
            /* One-frame WHITE FLASH on opening the inventory.
             *
             * Every branch here is gated on gameState, and the inventory's is
             * not 11, so on its first frame none of them ran and
             * background2dColor still held the value gameplay left there — the
             * FOG colour. GsSortClear then filled the whole screen with it, and
             * Silent Hill's fog is nearly white, so it read as a white flash
             * until the inventory got far enough to set its own black.
             *
             * Same bug the paper map had ("the pillarbox bars kept the stale
             * gameplay fog color") and the same fix: state the colour rather
             * than inherit it. PSX cleared menus to black. */
            g_GameWork.background2dColor.r = 0;
            g_GameWork.background2dColor.g = 0;
            g_GameWork.background2dColor.b = 0;
        }
        else if (g_GameWork.gameState == 11 &&
                 (g_SysWork.sysFlags & SysFlag_CutsceneActive) &&
                 g_SavegamePtr != NULL && g_SavegamePtr->mapIdx == MapIdx_MAP3_S02) {
            /* map3_s02's Alessa scene, and ONLY it.
             *
             * The clear colour is whatever shows where no geometry is drawn.
             * The fog-coloured clear is a PC addition standing in for a sky,
             * which is right looking outward and wrong looking INTO somewhere:
             * this shot frames the antique shop's open door, and the void
             * behind it came out fog-grey where the hardware puts black.
             *
             * 1ced8ee0c applied that reasoning to every cutscene and had to be
             * reverted — it blacked the SKY in the opening street scene, which
             * is the same "no geometry" case pointing the other way. Nothing at
             * this point in the frame separates a doorway from a sky, so the
             * choice cannot be made by rule; it is made by scene, for the one
             * scene anyone has reported. Any other shot that needs it gets
             * added here deliberately, having been looked at. */
            g_GameWork.background2dColor.r = 0;
            g_GameWork.background2dColor.g = 0;
            g_GameWork.background2dColor.b = 0;
            g_PsyX_FogColor[0] = PC_WorldEnvWork.fog.color.r / 255.0f;
            g_PsyX_FogColor[1] = PC_WorldEnvWork.fog.color.g / 255.0f;
            g_PsyX_FogColor[2] = PC_WorldEnvWork.fog.color.b / 255.0f;
        }
        else if (g_GameWork.gameState == 11 && g_SysWork.sysState == SysState_GameOver &&
                 !g_PcWorldDrawnThisFrame) {
            /* GAME OVER renders its own death scene; the sky is meant to be black there --
             * but only once the world has stopped being drawn.
             *
             * The !g_PcWorldDrawnThisFrame test is the last instance of the black-sky
             * flash described further down, and the reported one: dying snapped the sky BLACK for about a
             * second while the death played out. SysState_GameOver_Update does not set
             * BgmStatusFlag_Pause until its step 2, so steps 0 and 1 -- the setup frame
             * and the half-second fade-out over the body -- still run the gameplay world
             * update and draw (the gate is on the pause flag, not on sysState). Forcing
             * the clear black there painted the uncovered fog/sky region black under a
             * lit world, exactly as MenuActive used to. From step 2 the world is gone,
             * the flag is clear, and this branch blacks the GAME OVER text and death-tip
             * screens as it always did.
             *
             * This branch used to ALSO force black on any gameState==11 frame with
             * SysFlag_MenuActive — that was the one-frame BLACK-SKY FLASH on opening the
             * status menu / map. MenuActive is set on the SAME frame the button is pressed
             * (SysState_Gameplay_Update, sysState set immediately) while gameState is still
             * InGame(11) and Gfx_InGameDraw still renders the full world, so forcing the
             * clear black painted the uncovered fog/sky region black under a lit world for
             * one frame (map: for the whole ScreenFade). The genuine 2D menus re-black
             * background2dColor themselves once they are actually up (inventory/options at
             * their own gameState; paper map via g_PcMapScreenActive above), so the
             * transition frame must keep the FOG clear to match the world still being drawn.
             * Fixes the flash on both status and map WITHOUT re-arming g_PsxPresentLastFrame
             * (the reverted hold, c2751cf15/2a2260a57, which poisoned the VRAM framebuffer
             * feedback -> post-close sky/pillarbox ghost). */
            g_GameWork.background2dColor.r = 0;
            g_GameWork.background2dColor.g = 0;
            g_GameWork.background2dColor.b = 0;
        }
        else if (g_GameWork.gameState == 11 && PC_WorldEnvWork.isFogEnabled) {
            /* Fullscreen 2D background screens (eclipse/plates doors, item
             * inspection) must clear to the game's own color (black) — on PSX
             * the fog void isn't the clear color, so these screens were never
             * fog-tinted. bg2dHeld (maintained unconditionally above) is the
             * time-based "2D background drawn within the last 300ms" signal that
             * bridges the few-frame TIM-swap gaps during puzzle interactions. */
            /* The fog clear only makes sense as the sky BEHIND a drawn world; on a
             * world-less frame it IS the whole image (the grey flash 4b3213962
             * fixed). That test has to gate the fog assignment, NOT this whole
             * branch -- the eclipse/plates door screens draw a 2D background and
             * no world, so gating the branch skipped the bg2dHeld black below and
             * left them on the stale fog grey. */
            if (!bg2dHeld && (g_PcWorldDrawnThisFrame || g_PsxPresentLastFrame)) {
                g_GameWork.background2dColor.r = PC_WorldEnvWork.fog.color.r;
                g_GameWork.background2dColor.g = PC_WorldEnvWork.fog.color.g;
                g_GameWork.background2dColor.b = PC_WorldEnvWork.fog.color.b;
            } else {
                g_GameWork.background2dColor.r = 0;
                g_GameWork.background2dColor.g = 0;
                g_GameWork.background2dColor.b = 0;
            }
            g_PsyX_FogColor[0] = PC_WorldEnvWork.fog.color.r / 255.0f;
            g_PsyX_FogColor[1] = PC_WorldEnvWork.fog.color.g / 255.0f;
            g_PsyX_FogColor[2] = PC_WorldEnvWork.fog.color.b / 255.0f;
        }
#endif
        ML_TRACE("GsSortClear");
#ifdef SH_PC_PORT
        /* Stack canary — detect if anything corrupted our stack frame */
        {
            volatile u32 _stackCanary = 0xDEADBEEF;
#endif
        GsSortClear(g_GameWork.background2dColor.r, g_GameWork.background2dColor.g, g_GameWork.background2dColor.b, &g_OrderingTable0[g_ActiveBufferIdx]);
        ML_TRACE("post-GsSortClear");
#ifdef SH_PC_PORT
        if (g_GameWork.gameState == 11) {
            /* Sanitize InGame OT0 — only allow known-safe rendering primitives.
             * Strip DR_MODE (0xE0) which crashes PsyCross ProcessDrawEnv,
             * lines (0x40/0x50), and any unknown types. Texture page info is
             * embedded in POLY_FT/GT prims so DR_MODE isn't needed for textures.
             *
             * Defensive: validate cur pointer BEFORE dereferencing on each
             * iteration. Particle spawning (handgun muzzle flash, same class
             * as the knife OT corruption family) can write garbage nextPtrs
             * into OT entries, and the post-GsSortClear walker hits one,
             * dereferences cur->code or cur->tag, INVALID_POINTER_READ in
             * MainLoop directly. The earlier next-pointer bounds check
             * caught some cases but not e.g. addresses that are in valid
             * user-space range but not actually prim memory. Validate cur
             * is in our packet buffer OR the OT array before reading it. */
            GsOT* ot0 = &g_OrderingTable0[g_ActiveBufferIdx];
            {
                OT_TAG* cur = (OT_TAG*)ot0->tag;
                int w2 = 0;
                /* Compute valid pointer ranges once outside the loop.
                 * GsOT.length is LOG2 of the entry count (PsyCross
                 * GsClearOt does `n = 1 << ot->length`), so for the
                 * 2048-entry OT, length == 11 and the array spans
                 * 2048 * sizeof(GsOT_TAG) = 24 KB. Earlier I computed
                 * length * sizeof which gave only 132 bytes and made
                 * the sanitizer reject every legitimate entry past the
                 * first few — manifesting as constant [OT-SANIT] spam
                 * during pistol fire (5000+ aborts in a single test
                 * session) without actually catching the corruption. */
                uintptr_t pktLo  = (uintptr_t)s_PcPacketBufs[g_ActiveBufferIdx];
                uintptr_t pktHi  = (uintptr_t)s_PcPacketBufEnds[g_ActiveBufferIdx];
                uintptr_t otLo   = (uintptr_t)ot0->org;
                /* Clamp length to a sane range. Real OT length is 11
                 * (2048 entries); accept up to 16 (65536 entries). If
                 * GsOT itself was clobbered to a huge length the shift
                 * would overflow size_t and the bounds window becomes
                 * "anything", letting wild pointers slip through. */
                int       otLen  = (ot0->length > 0 && ot0->length <= 16) ? (int)ot0->length : 0;
                size_t    otCnt  = (size_t)1 << otLen;
                uintptr_t otHi   = (otLo && otLen) ? (otLo + otCnt * sizeof(GsOT_TAG)) : otLo;
                /* Subroot OT bounds (set by GsSortOt in libgs_stub.c).
                 * Pickup screen registers g_OrderingTable1 as a subroot
                 * of OT0; OT1's bucket nodes need to be accepted as
                 * valid chain pointers, otherwise the truncate-on-bad-
                 * cur path here erases the picked-up item. */
                uintptr_t subLo = 0, subHi = 0;
                uintptr_t farLo = 0, farHi = 0;
                extern void Pc_FarOt_GetBounds(uintptr_t* lo, uintptr_t* hi);
                GsSortOt_GetSubrootBounds(&subLo, &subHi);
                /* Whole-map far list nodes, spliced into the last bucket. */
                Pc_FarOt_GetBounds(&farLo, &farHi);
                /* CRITICAL: validate `cur` BEFORE any field access — including
                 * the loop condition's isendprim(cur), which reads cur->addr
                 * (a 64-bit pointer load). If ot0->tag itself was corrupted
                 * to a wild-but-non-NULL pointer, the very first
                 * `!isendprim(cur)` faults with INVALID_POINTER_READ
                 * (`mov rdx,[rax]`) before our in-loop curOk check ever
                 * runs. Pre-validate, and re-check at top of every
                 * iteration. */
                /* Track prev so we can TRUNCATE the chain when corruption is
                 * found. Detection alone isn't enough — DrawOTag walks the
                 * same chain after the sanitizer returns and faults on the
                 * same wild pointer. We need to splice the chain to end at
                 * the last known-good entry. */
                OT_TAG* prev = NULL;
                /* Item-pickup TMD diagnostic: when a pickup is in flight
                 * (g_PsxSkipFramebufferStore is set during pickup states),
                 * dump every prim the OT0 walker visits with code/len/bucket.
                 * Pair with [TMDPRIM] logs in libgs_stub.c — if a TMD prim is
                 * emitted into a bucket but the walker never visits it, we
                 * know GsSortOt isn't anchoring the OT1 subroot back into
                 * the OT0 chain. Capped to a single pickup-pass to keep log
                 * readable. */
                int pmapTrace = 0;
                static int s_pmapTraceUsed = 0;
                extern int g_PsxSkipFramebufferStore;
                if (g_PsxSkipFramebufferStore && !s_pmapTraceUsed) {
                    pmapTrace = 1;
                    s_pmapTraceUsed = 1;
                }
                /* Scene scratch-redirect tracking for this walk; see the DR_AREA
                 * handling below. */
                extern void GR_SetSceneFbRedirect(int x, int y, int w, int h);
                s32 scratchX = 0, scratchY = 0, scratchW = 0, scratchH = 0;
                while (cur && w2 < 8192) {
                    uintptr_t curAddr = (uintptr_t)cur;
                    int curOk = ((curAddr >= pktLo && curAddr < pktHi) ||
                                 (curAddr >= otLo  && curAddr < otHi)  ||
                                 (subLo && curAddr >= subLo && curAddr < subHi) ||
                                 (curAddr >= farLo && curAddr < farHi));
                    if (pmapTrace && w2 < 200) {
                        u8 dbgCode = curOk ? ((P_TAG*)cur)->code : 0xFF;
                        int dbgLen = curOk ? getlen(cur) : -1;
                    }
                    if (!curOk) {
                        static int s_dumpedOnce = 0;
                        if (!s_dumpedOnce) {
                            s_dumpedOnce = 1;
                        }
                        /* Skip past the corrupt prim by re-linking prev to
                         * ot0->org[0] — the closest-to-camera bucket, last in
                         * draw order. The OT chain walks from far→near
                         * (org[N-1] → ... → org[0] → terminator). When we
                         * detect corruption mid-chain, jumping to org[0]
                         * preserves the nearest-camera geometry (which is
                         * what the user notices missing — items near Harry
                         * during muzzle flash). The middle buckets are still
                         * lost, but a small fraction vs. truncating-at-prev. */
                        if (prev != NULL) {
                            setaddr(prev, &ot0->org[0]);
                        } else {
                            ot0->tag = (u_long*)&ot0->org[0];
                        }
                        break;
                    }
                    if (isendprim(cur)) break;
                    int len = getlen(cur);
                    if (len > 0) {
                        u8 hi = ((P_TAG*)cur)->code & 0xF0;
                        u8 codeFull = ((P_TAG*)cur)->code;
                        /* DR_TPAGE (0xE1) is needed in OT0 for the paper-map
                         * pickup screen and similar background-image draws —
                         * Screen_BackgroundImgDraw aliases the OT0 far bucket
                         * and prepends SPRT + DR_TPAGE pairs. Without DR_TPAGE
                         * passing through, the SPRTs sample whatever tpage was
                         * last set (typically the gameplay framebuffer region)
                         * and the pickup screen renders as tiled gameplay-scene
                         * garbage. Other 0xE_ codes (DR_MODE multi-byte family)
                         * remain stripped. */
                        /* DR_AREA (0xE3/0xE4 pair). Absolute VRAM areas cannot pass
                         * through in general: the PC display buffers are collapsed
                         * to (0,0), so an area at the real buffer origin (0,32) /
                         * (0,256) would shift the picture. But a scene that points
                         * the area at OFFSCREEN VRAM (x >= 320: map4_s04's Lisa
                         * scene, map3_s02, map7_s02) is drawing the frame there to
                         * composite it back through SPRTs, and PsyCross needs two
                         * things from that: the rect (so it is refreshed, never
                         * left holding whatever texture the map loaded there) and
                         * WHERE in draw order the scene switches back, because that
                         * is the moment the frame drawn so far must be captured
                         * into the rect for the strips that follow. The outgoing
                         * area is reported and dropped; the incoming one is
                         * rewritten in place into DR_PSYX_FBCAPTURE (0xB4, same
                         * two-long size). Stripping both, as before, left the rect
                         * holding a 64x256 map texture at (320,256) in the hospital,
                         * and the strips composited THAT: the rainbow band on the
                         * left of the "Where am I?" cutscene. */
                        if (codeFull == 0xE3 && len == 2) {
                            /* Through the struct, never by word index: the PC tag
                             * is P_LEN longs (a 64-bit link plus the PGXP word). */
                            DR_AREA* da  = (DR_AREA*)cur;
                            s32      ax0 = (s32)(da->code[0] & 1023), ay0 = (s32)((da->code[0] >> 10) & 1023);
                            s32      ax1 = (s32)(da->code[1] & 1023), ay1 = (s32)((da->code[1] >> 10) & 1023);
                            if (ax0 >= 320 && ax1 > ax0 && ay1 > ay0) {
                                scratchX = ax0;
                                scratchY = ay0;
                                /* PsyCross's SetDrawArea encodes x+w / y+h (not the
                                 * PSX x+w-1), so the extent is the plain difference. */
                                scratchW = ax1 - ax0;
                                scratchH = ay1 - ay0;
                                GR_SetSceneFbRedirect(scratchX, scratchY, scratchW, scratchH);
                            } else if (scratchW > 0) {
                                da->code[0] = 0xB4000000u | ((u32)scratchX & 0x3FFu) | (((u32)scratchY & 0x1FFu) << 10);
                                da->code[1] = ((u32)scratchW & 0xFFFFu) | (((u32)scratchH & 0xFFFFu) << 16);
                                hi       = 0xB0;
                                codeFull = 0xB4;
                                scratchW = 0;
                            }
                        }
                        if (len > 32 || (hi != 0x00 && hi != 0x20 && hi != 0x30 &&
                            /* LINE_F2 (0x42) and LINE_G2 (0x52) used by inventory
                             * selection-box borders in item_screens_3.c */
                            hi != 0x40 && hi != 0x50 &&
                            hi != 0x60 && hi != 0x70 && hi != 0xA0 &&
                            /* 0xB_ is PsyCross's custom-packet family, not a PSX GPU
                             * opcode: 0xB3 is DR_PSYX_MODERN_MESH, which carries a
                             * replacement glTF item mesh. Stripping it made the take
                             * screen — the ONE surface that emits through OT1 and gets
                             * spliced into OT0 by GsSortOt, so the ONE that reaches this
                             * walk — draw nothing, while the inventory carousel (OT0
                             * direct, no sanitize pass) rendered the same mesh fine. */
                            hi != 0xB0 &&
                            codeFull != 0xE1 &&
                            /* textured/quad poly types emitted by NTG3/NTG4/TG3/TG4 */
                            hi != 0x24 && hi != 0x28 && hi != 0x2C &&
                            hi != 0x34 && hi != 0x38 && hi != 0x3C)) {
                            setlen(cur, 0);
                        }
                    }
                    OT_TAG* next = (OT_TAG*)nextPrim(cur);
                    /* Guard against wild next pointers. Truncate at cur — make
                     * it the new chain terminator instead of just zeroing its
                     * length (the old behaviour left cur->addr pointing at the
                     * wild target, so DrawOTag would still chase it). */
                    g_ShOtWalk++;
                    if (next && ((uintptr_t)next < 0x1000 || (uintptr_t)next > SH_OT_PTR_CEILING)) {
                        static int s_badNextDumped = 0;
                        if (!s_badNextDumped) {
                            s_badNextDumped = 1;
                        }
                        /* Re-link cur past the corrupt next to ot0->org[0]
                         * (closest-camera bucket) so DrawOTag walks through
                         * the nearest geometry instead of the wild pointer. */
                        setaddr(cur, &ot0->org[0]);
                        break;
                    }
                    prev = cur;
                    cur  = next;
                    w2++;
                }
            }
        }

#endif
        ML_TRACE("OT0-draw");
#ifdef SH_PC_PORT
        /* Pre-draw canary check: detect if corruption happened during OT build */
        if (g_GameWork.gameState == GameState_InGame) {
            int _ci; int _canaryOk = 1;
            for (_ci = 0; _ci < PC_CANARY_SIZE; _ci++) {
                if (s_PcPacketBufEnds[g_ActiveBufferIdx][_ci] != PC_CANARY_VAL) { _canaryOk = 0; break; }
            }
            if (!_canaryOk) {
            }
        }
#endif
#ifdef SH_PC_PORT
        /* Inventory item see-through fix: force real per-pixel depth (test+write,
         * with a fresh depth clear) around the item OT0 draw. Scoped to
         * GameState_InventoryScreen only, where OT0 holds the rotating item ALONE
         * (the world is not sorted), so the model's own front faces occlude its
         * back faces (radio antenna through the body) without touching gameplay or
         * in-world pickups. Pairs with g_PcItemPreciseDepth feeding true per-prim
         * SZ during the sort (item_screens_cam.c). */
        /* Also the world item-pickup: Gfx_PickupItemAnimate pauses the world so
         * OT0 again holds only the item model (g_PcPickupItemActive), so the same
         * per-pixel depth pass fixes its see-through without touching the world. */
        {
            extern int g_PcPickupItemActive;
            extern int g_PcPuzzleItemDepth;
            if (g_GameWork.gameState == GameState_InventoryScreen || g_PcPickupItemActive ||
                g_PcPuzzleItemDepth) {
                extern void PsyX_ForceItemDepthBegin(void);
                PsyX_ForceItemDepthBegin();
            }
        }
#endif
#ifdef SH_PC_PORT
        {
            /* Hospital kitchens, director's office furniture, the Otherworld
             * plate door and bloodsucker room window may overlap in the PSX
             * ordering table. Test opaque world depth only in these rooms;
             * restore the diagnostic setting before any other OT draw. */
            extern int g_PsxWorldDepthAlways;
            int prevWorldDepthAlways = g_PsxWorldDepthAlways;
            if (g_GameWork.gameState == GameState_InGame && g_SavegamePtr != NULL &&
                ((g_SavegamePtr->mapIdx == MapIdx_MAP3_S01 &&
                  (g_SavegamePtr->mapRoomIdx == 10 || g_SavegamePtr->mapRoomIdx == 11)) ||
                 (g_SavegamePtr->mapIdx == MapIdx_MAP3_S04 && g_SavegamePtr->mapRoomIdx == 10) ||
                 (g_SavegamePtr->mapIdx == MapIdx_MAP3_S03 &&
                  (g_SavegamePtr->mapRoomIdx == 29 || g_SavegamePtr->mapRoomIdx == 35))))
                g_PsxWorldDepthAlways = 0;
            GsDrawOt(&g_OrderingTable0[g_ActiveBufferIdx]);
            g_PsxWorldDepthAlways = prevWorldDepthAlways;

            /* The target holds the 3D world alone at this point. The item
             * and map screens run their own camera through the same
             * globals, so GsWSMATRIX does not describe those frames. */
            if (g_PsyX_FrameInterp)
            {
                extern int g_PcPickupItemActive;
                extern int g_PsxPresentLastFrame;
                short      rot[9];
                int        trans[3];
                int        i;

                for (i = 0; i < 9; i++)
                    rot[i] = GsWSMATRIX.m[i / 3][i % 3];
                for (i = 0; i < 3; i++)
                    trans[i] = (int)GsWSMATRIX.t[i];

                /* Characters carry their own motion; positions are Q12
                 * metres, the view matrix works in Q8. */
                {
                    int actXyz[8 * 3];
                    int actIds[8];
                    int n = 0;

                    actIds[n]         = 1;
                    actXyz[n * 3 + 0] = Q12_TO_Q8(g_SysWork.playerWork.player.position.vx);
                    actXyz[n * 3 + 1] = Q12_TO_Q8(g_SysWork.playerWork.player.position.vy);
                    actXyz[n * 3 + 2] = Q12_TO_Q8(g_SysWork.playerWork.player.position.vz);
                    n++;
                    for (i = 0; i < NPC_COUNT_MAX && n < 8; i++)
                    {
                        if (g_SysWork.npcs[i].model.charaId == Chara_None)
                            continue;
                        actIds[n]         = 2 + i;
                        actXyz[n * 3 + 0] = Q12_TO_Q8(g_SysWork.npcs[i].position.vx);
                        actXyz[n * 3 + 1] = Q12_TO_Q8(g_SysWork.npcs[i].position.vy);
                        actXyz[n * 3 + 2] = Q12_TO_Q8(g_SysWork.npcs[i].position.vz);
                        n++;
                    }
                    PsyX_FrameInterp_SetActors(actXyz, actIds, n);
                }

                PsyX_FrameInterp_CaptureWorld(rot, trans,
                    g_GameWork.gameState == GameState_InGame && g_PcWorldDrawnThisFrame &&
                    !g_PcPickupItemActive && !g_PcMapScreenActive && !g_PsxPresentLastFrame,
                    s_PcFrameTickHz);
            }
        }
#else
        GsDrawOt(&g_OrderingTable0[g_ActiveBufferIdx]);
#endif
#ifdef SH_PC_PORT
        {
            extern int g_PcPickupItemActive;
            extern int g_PcPuzzleItemDepth;
            if (g_GameWork.gameState == GameState_InventoryScreen || g_PcPickupItemActive ||
                g_PcPuzzleItemDepth) {
                extern void PsyX_ForceItemDepthEnd(void);
                PsyX_ForceItemDepthEnd();
            }
        }
        /* [ITEMDEPTH] diagnostic: flush an armed one-shot item-depth capture now
         * that the item's OT0 draw is complete (and before the OT2 GsDrawOt swaps
         * the SZ-max reference). Unconditional — it is also the "screen was left"
         * edge that re-arms the probe for the next entry. No-op unless the
         * item_depth_probe config flag is set. */
        {
            extern void PsyX_ItemProbeEndFrame(void);
            PsyX_ItemProbeEndFrame();
        }
#endif
        ML_TRACE("OT0-done");
#ifdef SH_PC_PORT
        /* Sanitize InGame OT2 — extended whitelist for 2D overlays.
         * OT2 holds text, screen fade, cutscene borders via g_OtTags0 layers.
         * Text uses SPRT (0x64) + DR_TPAGE (0xE1) per glyph, so allow 0xE0
         * range here (DR_TPAGE is safe; the DR_MODE crashes are in OT0).
         *
         * Defense in depth: same `cur` bounds-validation as the OT0
         * sanitizer above. The OT2 walk uses the SAME isendprim/nextPrim
         * dereference pattern, so a wild pointer in ot2->tag or chained
         * via nextPrim faults identically (`mov rdx,[rax]`) on the
         * loop-condition read. Pre-check before any field access, and
         * re-check after each nextPrim hop. */
        if (g_GameWork.gameState == 11) {
            GsOT* ot2 = &g_OrderingTable2[g_ActiveBufferIdx];
            OT_TAG* cur2 = (OT_TAG*)ot2->tag;
            int w3 = 0;
            uintptr_t pktLo2 = (uintptr_t)s_PcPacketBufs[g_ActiveBufferIdx];
            uintptr_t pktHi2 = (uintptr_t)s_PcPacketBufEnds[g_ActiveBufferIdx];
            uintptr_t otLo2  = (uintptr_t)ot2->org;
            int       otLen2 = (ot2->length > 0 && ot2->length <= 16) ? (int)ot2->length : 0;
            size_t    otCnt2 = (size_t)1 << otLen2;
            uintptr_t otHi2  = (otLo2 && otLen2) ? (otLo2 + otCnt2 * sizeof(GsOT_TAG)) : otLo2;
            OT_TAG* prev2 = NULL;
            while (cur2 && w3 < 4096) {
                uintptr_t curAddr2 = (uintptr_t)cur2;
                /* Accept heap packet buffer, OT array, OR any static/BSS primitive
                 * (e.g. screen fade DR_MODE/TILE in D_800A8E5C/D_800A8E74).
                 * Only reject null, very-low, or kernel-space addresses. */
                g_ShOtWalk++;
                int curOk2 = (curAddr2 >= 0x1000 && curAddr2 <= SH_OT_PTR_CEILING);
                if (!curOk2) {
                    static int s_ot2DumpedOnce = 0;
                    if (!s_ot2DumpedOnce) {
                        s_ot2DumpedOnce = 1;
                    }
                    if (prev2 != NULL) {
                        setaddr(prev2, &ot2->org[0]);
                    } else {
                        ot2->tag = (u_long*)&ot2->org[0];
                    }
                    break;
                }
                if (isendprim(cur2)) break;
                int len2 = getlen(cur2);
                if (len2 > 0) {
                    u8 hi2 = ((P_TAG*)cur2)->code & 0xF0;
                    if (len2 > 32 || (hi2 != 0x00 && hi2 != 0x20 && hi2 != 0x30 &&
                        hi2 != 0x40 && hi2 != 0x50 &&
                        hi2 != 0x60 && hi2 != 0x70 && hi2 != 0xA0 && hi2 != 0xE0)) {
                        setlen(cur2, 0);
                    }
                }
                OT_TAG* next2 = (OT_TAG*)nextPrim(cur2);
                if (next2 && ((uintptr_t)next2 < 0x1000 || (uintptr_t)next2 > SH_OT_PTR_CEILING)) {
                    static int s_ot2BadNextDumped = 0;
                    if (!s_ot2BadNextDumped) {
                        s_ot2BadNextDumped = 1;
                    }
                    setaddr(cur2, &ot2->org[0]);
                    break;
                }
                prev2 = cur2;
                cur2  = next2;
                w3++;
            }
        }
#endif
        ML_TRACE("OT2-draw");
#ifdef SH_PC_PORT
        /* OT2 = 2D UI (text/subtitles, screen fade, cutscene letterbox bars).
         * Flag its splits so the renderer draws them with the full vertical
         * ortho instead of the Hor+ world crop (g_PsxWorldVScale), which would
         * otherwise clip bottom-anchored subtitles and the bottom letterbox
         * bar off-screen. The world (OT0, drawn above) keeps the crop. */
        {
            extern int g_PsxUIOrthoPass;
            extern int g_PcHorPlusGate;
            /* Draw the UI with the framing the GATE chose. The world (OT0,
             * above) asserts Hor+ for itself at submission so it can never be
             * drawn 4:3 mid-transition; without swapping back here that assert
             * also widened the UI ortho, and the inventory -- authored for a
             * 320-wide frame -- rendered squished toward the centre for the
             * frame it opened. Restored afterwards so nothing else sees it. */
            const int savedHorPlus = g_PcHorPlusEnabled;
            /* Full-screen 2D MENUS are authored for the 320-wide frame and must
             * draw 4:3. The gate alone does not know that -- it only watches
             * gameState, the 2D-background ping and the framebuffer-protect
             * flag, so while the inventory opens it still says Hor+ and the menu
             * rendered squished toward the centre for the whole transition
             * (~15 frames), not just a frame. Name the menu states explicitly
             * rather than testing "not gameplay": cutscenes are not Gameplay
             * either, and their letterbox bars DO need the widened ortho to
             * reach the screen edges. */
            /* sysState alone was not enough: the inventory is a GAME state
             * (InventoryScreen/LoadStatusScreen), and for the whole opening
             * transition gameState is STILL InGame while the menu draws over
             * the world -- so the Hor+ gate said "widen" and the menu rendered
             * squished for ~12 frames. SysFlag_MenuActive is the one signal
             * that is true from the very first frame (set the same frame the
             * button is pressed) and stays set across the handoff, so it is
             * what decides here.
             *
             * This only picks the UI pass's ortho aspect. Forcing the CLEAR
             * COLOUR on MenuActive is a different thing entirely and is what
             * caused the one-frame black-sky flash documented in the clear
             * colour block below -- not re-armed here. */
            /* ...but ONLY once the world has stopped being drawn.
             *
             * The screen fade is a full-frame prim in this same OT, so it is
             * framed by whatever aspect this pass uses. While the world is
             * still on screen the world is WIDE, so a 4:3 fade darkens only the
             * middle and leaves full-brightness gameplay in the side bars --
             * visible on the way in, and on the way out as the bars "suddenly
             * disappear" while gameplay returns in a 4:3 window. Staying wide
             * for those frames makes the fade cover the whole window at any
             * aspect, 16:9 or wider.
             *
             * Once the world is gone the menu owns the screen and 4:3 is right,
             * which is also what stops the items and the portrait from being
             * drawn squished toward the centre over the black. */
            const int uiWorldOnScreen = g_PcWorldDrawnThisFrame || g_PsxPresentLastFrame;
            const int uiMenuState = (g_SysWork.sysFlags & SysFlag_MenuActive)     ||
                                  g_GameWork.gameState == GameState_InventoryScreen  ||
                                  g_GameWork.gameState == GameState_LoadStatusScreen  ||
                                  g_GameWork.gameState == GameState_PaperMapScreen    ||
                                  g_GameWork.gameState == GameState_SaveScreen        ||
                                  g_GameWork.gameState == GameState_OptionScreen      ||
                                  g_GameWork.gameState == GameState_LoadMapScreen     ||
                                  g_SysWork.sysState == SysState_StatusMenu  ||
                                  g_SysWork.sysState == SysState_OptionsMenu ||
                                  g_SysWork.sysState == SysState_MapScreen   ||
                                  g_SysWork.sysState == SysState_SaveMenu0   ||
                                  g_SysWork.sysState == SysState_SaveMenu1;
            /* While the fade is opaque it IS the image and the gate holds the
             * framing the fade started under (see its fade branch); the frame
             * was cleared with that framing too. Narrowing here anyway on the
             * tick a menu screen took over left the opaque fade in the 4:3
             * middle and the bars showing that clear, the stale fog colour, for
             * a frame (entering OPTION from pause or from gameplay). */
            const int uiFadeOpaque = (g_Screen_FadeStatus & 0x7) >= ScreenFadeState_ResetTimestep &&
                                     (g_Screen_FadeStatus & 0x7) <= ScreenFadeState_FadeInStart;
            const int uiIsMenu = uiMenuState && !uiWorldOnScreen && !uiFadeOpaque;

            /* Character Select over gameplay lays out like it does on the
             * title screen (widened native menu, g_PsxWideMenu), but the world
             * behind it keeps the gameplay gate on, and this pass then framed
             * the menu as gameplay: zoomed in at 16:9. */
            extern int Pc_CharaSelect_IsOpen(void);
            const int uiCharaSelect = Pc_CharaSelect_IsOpen();

            g_PcHorPlusEnabled = (uiIsMenu || uiCharaSelect) ? 0 : g_PcHorPlusGate;
            g_PsxUIOrthoPass   = 1;
            GsDrawOt(&g_OrderingTable2[g_ActiveBufferIdx]);
            g_PsxUIOrthoPass   = 0;
            g_PcHorPlusEnabled = savedHorPlus;
        }
#else
        GsDrawOt(&g_OrderingTable2[g_ActiveBufferIdx]);
#endif
        ML_TRACE("OT2-done");
#ifdef SH_PC_PORT
        /* The dev console is now drawn via g_PsyX_PostCaptureHook (registered in main_pc.c)
         * INSIDE PsyX_EndScene, AFTER the freeze-frame capture — so it's never baked into a
         * frozen pause / "no map" image (which used to ghost the live console against the
         * frozen copy when the console was already open before pausing). Not drawn here. */
        ML_TRACE("PsyX_EndScene");
        PsyX_EndScene();
        /* Demand-driven texture-pack composes (pc_port/src/texpack_lazy.c). Runs
         * HERE, after the OT submit and after the swap inside PsyX_EndScene,
         * because it creates and REPLACES GL texture objects: ApplyHiresOverride
         * has already baked GL names into this frame's prims, so the same work
         * inside the mid-frame FS-queue drain in Gfx_InGameDraw would delete a
         * name a submitted prim still points at. Post-swap also puts the cost in
         * the window the CPU would otherwise spend blocked on the NEXT frame's
         * swap, and leaves the renderer's bound-texture cache honest for free:
         * both uploaders end on glBindTexture(0) and GR_BeginScene zeroes the
         * cache at the top of the next frame. */
        TexPackLazy_Pump();
        ML_TRACE("frame-done");
        if (g_SH_PostFireTrace > 0) {
            g_SH_PostFireTrace--;
        }
        /* End stack canary check */
        if (_stackCanary != 0xDEADBEEF) {
        }
        } /* close _stackCanary scope */
#endif
    }

    #undef TICKS_PER_SECOND_MIN
    #undef H_BLANKS_PER_SECOND
    #undef H_BLANKS_PER_TICK
    #undef H_BLANKS_TO_SEC_CONVERSION_FACTOR
    #undef H_BLANKS_PER_FRAME_MIN
    #undef H_BLANKS_Q12_TO_SEC_SCALE
    #undef H_BLANKS_GRAVITY_SCALE
    #undef V_BLANKS_MAX
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc_config.h"
#include "lang_pack.h"
#include "pc_title_style.h"
#include "lang_text.h"
#include "pc_binds.h"
#include "pc_game_options.h"
#include "pc_input_glyphs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stddef.h>
#include "xa_player.h"
#include "sh_log.h"
#include <SDL.h>

static float PcCfg_ClampF(float v, float lo, float hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}


s_PcConfig g_PcConfig = {
    .windowWidth    = 640,
    .windowHeight   = 480,
    .fullscreen     = 0,
    .confineCursor  = 1, /* borderless/fullscreen pointer trap; alt-tab still releases it */
    .disableCulling = 0,
    .drawDistancePct = 100, /* 100 = vanilla ~61u; 200 doubles it (worth it with fog turned down) */
    .preloadChunks  = 1,
    .vsync          = 0,
    .refreshRate    = 0,
#if defined(SH_IOS) || defined(__ANDROID__)
    /* 60 on a phone. 30 is the PSX-accurate gameplay rate and stays the desktop
     * default, but a phone panel runs at 60 or better and the port paces
     * everything off g_DeltaTime, so 30 only halves the motion for nothing. */
    .fpsCap         = 60,
#else
    .fpsCap         = 30,
#endif
    .weatherSimHz      = 60,   /* per-frame weather sim; 30 = the console's cadence */
    .cutsceneLineGapMs = 300,
    .darkHarry         = 0,
    .darkHarryAfkSec   = 300, /* five minutes */
    .darkHarryDistance = 14,
    .darkHarryX        = 0,   /* unset: see dark_harry_x */
    .darkHarryZ        = 0,
    .msgVoiceTailMs    = 1000, /* added text-box voices hold 1s past the clip */
    .skipIntros     = 0,
    .showConsole    = 0,
    .psxDither      = -1, /* -1 = absent; see the dithering/texture_filter migration */
    .dithering      = 1,  /* PSX ordered dither on, the long-standing default */
    .ditherResolution = 480,
    .textureFilter  = 0,  /* point sampling */
    .scaling        = 2,  /* bilinear: what the present blit always did */
    .imageAdjustScope = 1, /* world frames only; menus and FMVs left alone */
    .widescreenMode  = 1, /* 0=pillarbox, 1=Hor+ (default, no bars + correct proportions), 2=stretch */
    .menuPillarbox   = 1, /* 1=pillarbox 2D screens (black bars), 0=stretch to fill */
#if defined(SH_IOS) || defined(__ANDROID__)
    /* On by default on a phone. Desktop leaves it off because the launcher's mod
     * manager switches it on the moment a load mod is installed; a phone has no
     * launcher, so off meant every manually installed mod silently did nothing
     * until the player found the Load Mods row. */
    .allowLooseFiles = 1, /* 0=disc image only, 1=scan gamedata/load/ first */
#else
    .allowLooseFiles = 0, /* 0=disc image only, 1=scan gamedata/load/ first */
#endif
    .residentTextures = 1, /* 1=expanded chunk-texture pool w/ per-slot GL textures (whole map textured), 0=vanilla 8+2 VRAM pool */
    .texturePacks = 1, /* 1=scan gamedata/texturemods/ for DuckStation texture packs (loose dirs or .zip) */
    .texpackCacheMb = 2048, /* composed-canvas cache RAM cap; kills pack re-compose stutter on chunk churn */
    .texpackBudgetMb = 6144, /* HD pack GL-texture cap; generous for 64-bit/real VRAM + big packs (0 = unlimited) */
    .texpackWorkerThread = 1,
    .texpackLazyMs = 4, /* per-frame wall-clock budget for the on-demand pack composer (pop-in speed vs frame cost) */
    .dumpTextures = 0, /* 1=write every decoded texture upload to gamedata/dump/ as a pack-named PNG (modding aid) */
    .attractDemos = 1,
    .menuFpsUnlock = 0, /* PSX menu cadence: one vblank, 60fps. Opt in to follow fps_cap.
                         * Cursor and repeat speeds on those screens are per-frame, so a
                         * 240Hz menu moved them four times too fast (reported). */
    .lowHealthGlow = 0, /* 1=pulsing red edge glow below 20 hp (SH2 remake style); off by default */
    .bulletDecals = 0, /* 1=bullet-hole decals at player gunshot impacts (gamedata/image/decal.png); off by default */
    .gamepadIcons = GLYPH_SET_AUTO,
    .globalCharaPool = 1, /* 1=all chara assets resident PC-side + chara_global.dll AI backfill (SPAWN anything anywhere) */
    .worldVisibility = 1,
    .wholeMapExteriors = 2, /* auto: whole town drawn while fog_strength < 1.0, the only time it can be seen */
    .usePgxp        = 0, /* 0=affine textures (PSX look), 1=PGXP perspective correct (WIP) */
    .pgxpSnow       = 1,
    .itemDepthProbe = 0, /* 1=one-shot [ITEMDEPTH] depth dump per item-screen entry (diagnostic) */
    .charaPrimProbe = 0, /* 0=off, else e_CharaId to trace: one-shot [CHARAPRIM] per-model submit/reject dump */
    .psxPolySizeCull = 1, /* 1=PSX GPU parity: cull triangles with screen bbox >1023x511 (hardware never drew them) */
    .msaaSamples    = 0, /* 0=off, 2/4/8 = MSAA sample count */
    .renderer       = "gl", /* native OpenGL — the long-tested path */
    .postProcess    = 0, /* 0=off, 1.. = post-process look */
    .tonemap        = 0, /* 0=off, 1=Reinhard, 2=ACES, 3=Filmic */
    .flashlightMode = 0, /* 0=Classic (PSX), 1=Classic+Shadows, 2=Modern, 3=Modern+Shadows */
    .perPixelFlashlight = 0, /* DERIVED from flashlightMode */
    .flashlightShadows  = 1, /* per-pixel flashlight casts real-time shadows (on by default; only visible when perPixelFlashlight is on) */
    .fogStrength          = 1.10f, /* PSX-matched density; lower reveals more of the widened draw distance */
    .flashlightIntensity  = 1.20f, /* per-pixel flashlight cone brightness scale, 0..6 */
    .flashlightSize       = 3.00f, /* per-pixel flashlight cone coverage multiplier */
    .flashlightIntensityFps = 2.10f, /* FPS-mode brightness (head-mounted) */
    .flashlightSizeFps      = 1.30f, /* FPS-mode coverage (tighter than third-person) */
    .flashlightFollowAim    = 0,
    .flashlightFollowAimFps = 1,
    .postProcessIntensity = 1.0f, /* post-process effect mix, 0..1 */
    .postProcessScale     = 1.0f,
    .tonemapIntensity     = 1.0f, /* tone-map mix, 0..1 */
    .brightness           = 1.0f, /* output image brightness; 1.0 = neutral */
    .contrast             = 1.0f, /* output image contrast;   1.0 = neutral */
    .saturation           = 1.0f, /* output image saturation; 1.0 = neutral */
    .xaVolume             = 1.0f, /* XA cutscene-voice volume, 0..1; 1.0 = unchanged */
    .fmvVolume            = 1.0f, /* FMV movie (SDL PCM) volume, 0..1; 1.0 = unchanged */
    .fmvPsxVolume         = 1,    /* PSX-faithful 80/128 movie-audio attenuation (SsSetSerialVol) */
    /* ON during the alpha. Off by default meant a device with no config file
     * never produced a log at all -- which is exactly when one is needed, since
     * a fresh install on unfamiliar hardware is the case you cannot debug from
     * here. Worth revisiting before a wider release. */
    /* Off by default: a log is a diagnostic, and every player was writing one
     * (and on Android, into the folder their file manager opens) without ever
     * asking for it. Set enable_debug_log=1 in config.cfg to get it back; the
     * gate and the post-config open in main_pc.c were already built for this. */
    .enableDebugLog = 0, /* 0=no SilentHill.log, 1=write SilentHill.log */
    .glVerbose      = 0, /* 1 = log GL/GLSL details + shader info logs on success; failures always log */
    .allowDebugControls = 0, /* 0=off (default), 1=enable dev/cheat keys */
    .controllerMovement = 2, /* 0=analog, 1=dpad, 2=both */
    .movementOriginal = 1,   /* 1 = PSX lower-body movement machine (default); 0 = legacy PC shim */

    .controlStyle        = 0, /* 0 = Classic (default), 1 = TPS */
    .allowMouseSecondary = 1, /* deprecated: mouse + alternate binds always active */
    .invertMouseY        = 0,
    .invertControllerY   = 0,
    .tpsCameraCollision  = 1, /* pull the TPS/OTS eye in off walls (off = eye may pass through geometry) */
    .tpsOtsAim           = 1, /* raising the gun in TPS eases the camera into the OTS shoulder framing */
    .crosshair           = 0, /* draw a center crosshair while aiming in TPS/OTS */
    .crosshairStyle      = 0, /* 0 = cross (+), 1 = dot, 2 = circle, 3 = dashes/gap */
    .crosshairSize       = 100.0f,
    .crosshairFpsAimOnly = 0, /* FPS crosshair: 0 = always shown, 1 = only while aiming */
    .crosshairHideMelee  = 0, /* 1 = no crosshair unless a gun is equipped */
    .autoReload          = 2, /* 0 = reload button only, 1 = after a dry fire, 2 = original (also on aim) */
    .ragdoll             = 0,
    .textSize            = 100.0f,
    .aimAssist           = 1, /* OTS/TPS free-aim aim assist (mouse body-coverage + controller auto-aim) */
    .mouseCursor         = 1, /* mouse controls cursor puzzles + clickable main menu */
#if defined(__ANDROID__) || defined(SH_IOS)
    /* Automatic by default only where the touchscreen IS the controller. A
     * desktop with a touch-capable monitor still has a mouse and a pad, and
     * drawing thumb controls over its picture uninvited would be wrong. */
    .touchControls       = TouchControls_Auto,
#else
    .touchControls       = TouchControls_Off,
#endif
    .touchStyle          = TouchStyle_Context,
    .touchQuickSaveLoad  = 0,
    .checkUpdates        = 1,
    .touchLookSensitivity = 1.0f,
    .gyroAim             = 0,
    .gyroSensitivity     = 1.0f,
    .gyroMove            = 0,
    .renderScale         = 1.0f,
    .lowEndMode          = 0,
    .oneButtonCombat      = 0, /* off: Aim holds, a separate Fire button shoots */
    .altButtonSprint     = 0, /* alt cams sprint from the run control only (off = full stick push also sprints) */
    .immersiveFpsHeadTracking = 0, /* FPS view follows head-bone rotation (experiment, off by default) */
    .control2d               = 0, /* 2D screen-relative movement (experiment, off by default) */
    .control2dSnap           = 0, /* 2D control turns into the direction (0), doesn't snap */
    .control2dHold           = 1, /* fixed cameras: a held direction is a straight world line */
    .minimap                 = 0, /* minimap overlay off by default */
    .anisoLevel              = 8,
    .shadowMapSize           = 1024,
    .rtShadows               = 0,
    .rtReflections           = 0,
    .rtAo                    = 0,
    .rtAoSamples             = 4,
    .rtDenoise               = 1,
    .rtGi                    = 0,
    .rtGiSamples             = 2,
    .rtGiStrength            = 5.0f,
    .rtAoStrength            = 0.8f,
    .rtAoRadius              = 256.0f,
    .rtHalfRes               = 0,
    .rtShadowSamples         = 4,
    .rtShadowSoftness        = 10.0f,
    .minimapCorner           = 0, /* top-left */
    .minimapShape            = 1, /* deprecated; only feeds the old-config migration */
    .configVersion           = 0, /* absent key = pre-versioning; migration runs, then it is stamped */
    .minimapScale            = 100.0f,
    .minimapRequireMap       = 1, /* the map only appears once Harry has found it */
    .minimapShowWithoutMap   = 0, /* no map found: no minimap (1 = empty panel + arrow) */
    .dreamBlur               = 1, /* dream/ghosting screen blur (0 = loading trail only) */
    .charaPerPixelLight      = 1,
    .charaFaceAnim           = 0,
    .perPixelLighting        = 0,
    .heroLight               = 2,
    .dreamBlurStrength       = 1.0f, /* feedback gain of that blur; 1.0 = hardware */
    .loadScreenMin           = 3.0f, /* seconds the Harry loading screen stays up at least */
    .minimapOpacity          = 100.0f,
    .disableDpadMovement     = 0, /* D-pad still drives movement (off = byte-identical) */
    .menuFilter              = 0, /* menus unfiltered (off = byte-identical) */
    .adsr                = 1,    /* SPU ADSR envelopes on (BGM instrument fades) */
    .audioOutput         = 0,    /* auto: OpenAL detects the system speaker layout */
    .fpsFov              = 71.1f, /* first-person FOV; 71.1 = the game's own projection (H = gsScreenHeight = 224), so the default changes nothing */
    .tpsFov              = 71.1f, /* thirdperson FOV; 71.1 = the game's own projection, no-op */
    .tpsAimZoom          = 100.0f, /* aim dolly = the original zoom; 200 = closest, 0 = none, <0 = pull back */
    .otsFov              = 71.1f, /* OTS FOV (separate from tpsFov); no-op default */
    .otsAimZoom          = 100.0f, /* OTS aim dolly */
    .tpsRestX            = 0,     /* TPS rest offset: centred */
    .tpsRestY            = 0,
    .tpsAimX             = 3686,  /* TPS aim offset X = Q12(0.9) (matches old OTS_OFFSET_AIM when tps_ots_aim on) */
    .tpsAimY             = 0,
    .otsRestX            = 2252,  /* OTS rest offset X = Q12(0.55) (old OTS_OFFSET) */
    .otsRestY            = 0,
    .otsAimX             = 3686,  /* OTS aim offset X = Q12(0.9) (old OTS_OFFSET_AIM) */
    .otsAimY             = 0,
    .fpsHeadX            = -29,   /* FPS eye baseline, Harry body frame (Q12): right(+) */
    .fpsHeadY            = -6836, /* up (PSX +Y is down, so negative = up) */
    .fpsHeadZ            = 919,   /* forward(+) */
    .fpsMeleeSwing       = 0.5f,  /* melee-swing camera pullback cap (world units); 0 = off */
    .reverbScale         = 0.0f, /* 0 = PsyCross default depth->wet scale */
    /* View & aspect. The two Control Types must produce the SAME picture out of
     * the box, and the reference is the maintainer's side-by-side against
     * DuckStation: Advanced at hfov 1.00 / vfov 1.08. Advanced's on-screen shape
     * is hfov x vfov / par = 1.00 x 1.08 / (35/32) = 0.9874; Simple's is
     * (4:3)/(320/224) x trim = 0.93333 x trim, so trim = 0.9874 / 0.93333 =
     * 1.058 -> 1.06. The old 0.98 was this same solve at vfov 1.0 (0.9143 /
     * 0.93333); vfov is a uniform zoom in Simple but a shape change in Advanced,
     * so the trim that keeps the modes agreeing has to move with the vfov
     * default -- at 1.08 a 0.98 trim left Simple ~7% narrower than Advanced and
     * "Reset View Settings" (which lands in Simple) no longer restored the
     * matched picture. Round-trips: the Control Type toggle maps 1.06 <-> 1.00. */
    .aspectRaw           = 0,          /* crt: the framebuffer scanned out to 4:3 */
    .crtAspectTrim       = 1.06f,
    /* 1.0 = the console picture, and now derivable rather than eyeballed.
     * DuckStation's game area measures 465x357 for the 320x224 frame
     * (exactsize.png), i.e. an on-screen pixel aspect of 0.9118, and
     * shape = hfov x vfov / par, so hfov x vfov = 0.9118 x 1.09375 = 0.997.
     * Every value below 1.0 this ever had (0.872, then 0.76 = 0.872^2, then
     * 0.92) was cancelling the fabricated 3/4 world-Y squash in GsIDMATRIX2,
     * not correcting a real aspect error. That squash is gone, so these are
     * the honest numbers. */
    /* 1.0 = the console picture, and derivable rather than eyeballed.
     * DuckStation renders the 320x224 frame at 465x357 (exactsize.png), an
     * on-screen pixel aspect of 0.9118, and shape = hfov x vfov / par, so
     * hfov x vfov = 0.9118 x 1.09375 = 0.997. With vfov back at 1.0 this is
     * 1.0, which also puts Advanced on Simple's 0.93333 x 0.98 = 0.9147.
     *
     * Every sub-1.0 value this ever held (0.872, 0.76 = 0.872^2, 0.92) was
     * cancelling the fabricated 3/4 world-Y squash in GsIDMATRIX2, not
     * correcting a real aspect error; 0.944 was the arithmetic of pairing it
     * with vfov 1.06. Both reasons are gone. */
    .worldHScale         = 1.0f,
    /* Vertical FOV as a fraction of the console's 224-row frame. 1.08 matches
     * DuckStation's picture -- the port's visual reference throughout -- which
     * shows slightly more vertical world than a console's exact 224 rows. 1.0 is
     * console-exact but reads a touch tighter than DuckStation. FOV is a near-
     * uniform vertical zoom in Simple (the shape is held by the trim), so above
     * 1.0 reveals a little more geometry top and bottom.
     *
     * Non-1.0 does NOT distort held pickups: the item-take screen and the 2D UI
     * pass pin their ortho to vscale 1 AND the PAR solve (PsxDisplayPixelAspect)
     * matches that, so aspect stays consistent. The inventory renders with Hor+
     * off (g_PcHorPlusEnabled = 0), so the vfov crop never reaches it either. */
    .worldVScale         = 1.08f,
    .pixelAspect         = 35.0f / 32.0f, /* raw mode only: the 350x240 NTSC dot */
    .worldVShift         = 0.0f,       /* the console anchor needs no correction */
    .cutsceneVShift      = 0.0f,       /* cutscenes frame via letterbox bars; neutral by default */
    .mouseSensitivity        = 1.0f,
    .controllerSensitivity   = 1.0f,

    /* === CLASSIC scheme: tank controls + fixed PSX camera (the default). The
     * keyboard + controller alternates are intentionally unset (== unbound). === */
    .classic = {
        .keyUp = "Up", .keyDown = "Down", .keyLeft = "Left", .keyRight = "Right",
        .keyCross = "C", .keyCircle = "V", .keyTriangle = "Z", .keySquare = "X",
        .keyL1 = "A", .keyR1 = "D", .keyL2 = "Right Shift", .keyR2 = "Left Shift",
        .keyL3 = "NONE", .keyR3 = "NONE", .keyStart = "Return", .keySelect = "Space", .keyStart2 = "Escape",
        .padCross = "a", .padCircle = "b", .padTriangle = "y", .padSquare = "x",
        .padL1 = "leftshoulder", .padR1 = "rightshoulder",
        .padL2 = "lefttrigger", .padR2 = "righttrigger",
        .padL3 = "leftstick", .padR3 = "rightstick",
        .padStart = "start", .padSelect = "back",
        .keyChangeCam = "F9", .padChangeCam = "rightstick",
        .keyReload = "R", .padReload = "rightshoulder",
        .keyCycleWeapons = "NONE", .padCycleWeapons = "NONE",
        .keyQuickHeal = "NONE", .padQuickHeal = "NONE",
        .keyReload2 = "NONE",
        .keyQuickTurn = "NONE", .padQuickTurn = "leftshoulder",
        .keyRearLook = "NONE", .padRearLook = "NONE",
    },
    /* === ALTCAM scheme: any alternate/modern camera (TPS/OTS). WASD move,
     * A/D strafe, mouse aim(RMB)/fire(LMB); controller LT aim / RT fire, A = use.
     * Unbound actions are "NONE" so they don't fall back to a classic default. === */
    .altcam = {
        .keyUp = "W", .keyDown = "S", .keyLeft = "Left", .keyRight = "Right",
        .keyCross = "Mouse1", .keyCircle = "F", .keyTriangle = "Tab", .keySquare = "Left Shift",
        .keyL1 = "A", .keyR1 = "D", .keyL2 = "NONE", .keyR2 = "Mouse2",
        .keyL3 = "NONE", .keyR3 = "NONE", .keyStart = "Return", .keySelect = "Space", .keyStart2 = "Escape",
        .keyCross2 = "E",
        .padCross = "righttrigger", .padCircle = "b", .padTriangle = "y", .padSquare = "leftshoulder",
        .padL1 = "NONE", .padR1 = "NONE",
        .padL2 = "NONE", .padR2 = "lefttrigger",
        .padL3 = "leftstick", .padR3 = "rightstick",
        .padStart = "start", .padSelect = "back",
        .padCross2 = "a",
        /* Action binds default to the same as classic until the player rebinds
         * the altcam scheme (Change Camera stays F9/rightstick, reload keyboard R). */
        .keyChangeCam = "F9", .padChangeCam = "rightstick",
        .keyReload = "R", .padReload = "rightshoulder",
        .keyCycleWeapons = "NONE", .padCycleWeapons = "NONE",
        .keyQuickHeal = "NONE", .padQuickHeal = "NONE",
        .keyReload2 = "NONE",
        .keyQuickTurn = "NONE", .padQuickTurn = "leftshoulder",
        .keyRearLook = "NONE", .padRearLook = "NONE",
    },
    .keyQuickSave = "F6", .keyQuickLoad = "F8",
    .keyQuickOptions = "F10",
    /* L3. A handheld or a pad-on-a-phone has no F10, and the quick panel is
     * the only settings surface reachable without leaving the scene. */
    .padQuickOptions = "leftstick",
    .keySwapShoulder = "Mouse3",
    .keyConsole = "`",
    .keyGfxCycle = "\\",
    .keyGfxPrev  = "[",
    .keyGfxNext  = "]",
    .keyExitGame = "NONE",

    .languageCode   = "auto", /* resolved per disc in Pc_LangInit */
    .language       = 0, /* 0=en 1=de 2=fr 3=es 4=it — PAL-disc text language; USA: menu translations on fan-patched discs */
    .jpLanguage     = 0, /* 0=ja 1=zh 2=en — NTSC-J text language */
    .crossRegionLanguages = 1, /* see pc_config.h */
    .tpsRestZoom    = 0.0f, /* the original resting distance */
    .otsRestZoom    = 0.0f,
    .menuStyle      = TITLE_STYLE_AUTO, /* the disc's own title screen */
    .region         = 0, /* 0=auto (USA wins) 1=usa 2=pal 3=jap — preferred disc when several are present */
    .discImage      = "", /* exact .bin in gamedata/ (launcher Disc dropdown); empty = auto */
    .uncensored     = 0, /* 0=retail Mumblers (default); 1=restore Grey Children on EUR/JPN (matches US) */
    .pcPortCredits  = 1, /* 1=append the PC Port Credits block to the staff roll; 0=vanilla roll */
    .playerCharacter = "harry", /* play as: harry|lisa|cybil|kaufmann|dahlia|... (also - / = in K view) */
    .femaleVoicePitch = 140, /* voiced cries; breath caps at 118 of its own. 0 = off */
    .discordRichPresence = 1,  /* show current area on the player's Discord profile (needs a discord_app_id) */
    .discordAppId        = "", /* project's Discord application id; empty = compiled-in default / off */
    .retroAchievements   = 0,  /* opt-in; needs a launcher sign-in to do anything */
    .raUsername          = "",
    .raToken             = "", /* connect token from the launcher — never the password */
    .raSfx               = "playstation", /* trophy.wav, the cue this port shipped with */
    .defaultFont         = "Tinos-Regular.ttf",
    .hdFont              = 1,
    .builtinHires        = 1,
    .raSpectator         = 0,  /* 1 = evaluate + toast locally but never submit (testing) */
    .mapName        = "map0_s00"
};

/* Blue-blood fix (#41): a per-map buffer overrun writes a stray value into
 * g_GameWork.config.extraBloodColor on some maps (e.g. 2 = green), re-paletting
 * all blood. The only legitimate writers (options menu, save load, settings
 * reset) mirror their value here; Map_EffectTexturesLoad re-applies it every map
 * load, so map corruption can't change the player's blood color. Default 0/red. */
unsigned char g_PcTrustedBloodColor = 0;

/* Per-scheme control-binding config keys -> offset within ControlScheme. The
 * same base key with an "_altcam" suffix targets the altcam scheme; without it,
 * the classic scheme (resolved in the parser below). */
static const struct { const char* key; size_t off; } s_SchemeBinds[] = {
    { "key_up",       offsetof(ControlScheme, keyUp)       },
    { "key_down",     offsetof(ControlScheme, keyDown)     },
    { "key_left",     offsetof(ControlScheme, keyLeft)     },
    { "key_right",    offsetof(ControlScheme, keyRight)    },
    { "key_cross",    offsetof(ControlScheme, keyCross)    },
    { "key_circle",   offsetof(ControlScheme, keyCircle)   },
    { "key_triangle", offsetof(ControlScheme, keyTriangle) },
    { "key_square",   offsetof(ControlScheme, keySquare)   },
    { "key_l1",       offsetof(ControlScheme, keyL1)       },
    { "key_r1",       offsetof(ControlScheme, keyR1)       },
    { "key_l2",       offsetof(ControlScheme, keyL2)       },
    { "key_r2",       offsetof(ControlScheme, keyR2)       },
    { "key_l3",       offsetof(ControlScheme, keyL3)       },
    { "key_r3",       offsetof(ControlScheme, keyR3)       },
    { "key_start",    offsetof(ControlScheme, keyStart)    },
    { "key_select",   offsetof(ControlScheme, keySelect)   },
    { "key_up_2",       offsetof(ControlScheme, keyUp2)       },
    { "key_down_2",     offsetof(ControlScheme, keyDown2)     },
    { "key_left_2",     offsetof(ControlScheme, keyLeft2)     },
    { "key_right_2",    offsetof(ControlScheme, keyRight2)    },
    { "key_cross_2",    offsetof(ControlScheme, keyCross2)    },
    { "key_circle_2",   offsetof(ControlScheme, keyCircle2)   },
    { "key_triangle_2", offsetof(ControlScheme, keyTriangle2) },
    { "key_square_2",   offsetof(ControlScheme, keySquare2)   },
    { "key_l1_2",       offsetof(ControlScheme, keyL12)       },
    { "key_r1_2",       offsetof(ControlScheme, keyR12)       },
    { "key_l2_2",       offsetof(ControlScheme, keyL22)       },
    { "key_r2_2",       offsetof(ControlScheme, keyR22)       },
    { "key_l3_2",       offsetof(ControlScheme, keyL32)       },
    { "key_r3_2",       offsetof(ControlScheme, keyR32)       },
    { "key_start_2",    offsetof(ControlScheme, keyStart2)    },
    { "key_select_2",   offsetof(ControlScheme, keySelect2)   },
    { "pad_cross",    offsetof(ControlScheme, padCross)    },
    { "pad_circle",   offsetof(ControlScheme, padCircle)   },
    { "pad_triangle", offsetof(ControlScheme, padTriangle) },
    { "pad_square",   offsetof(ControlScheme, padSquare)   },
    { "pad_l1",       offsetof(ControlScheme, padL1)       },
    { "pad_r1",       offsetof(ControlScheme, padR1)       },
    { "pad_l2",       offsetof(ControlScheme, padL2)       },
    { "pad_r2",       offsetof(ControlScheme, padR2)       },
    { "pad_l3",       offsetof(ControlScheme, padL3)       },
    { "pad_r3",       offsetof(ControlScheme, padR3)       },
    { "pad_start",    offsetof(ControlScheme, padStart)    },
    { "pad_select",   offsetof(ControlScheme, padSelect)   },
    { "pad_cross_2",    offsetof(ControlScheme, padCross2)    },
    { "pad_circle_2",   offsetof(ControlScheme, padCircle2)   },
    { "pad_triangle_2", offsetof(ControlScheme, padTriangle2) },
    { "pad_square_2",   offsetof(ControlScheme, padSquare2)   },
    { "pad_l1_2",       offsetof(ControlScheme, padL12)       },
    { "pad_r1_2",       offsetof(ControlScheme, padR12)       },
    { "pad_l2_2",       offsetof(ControlScheme, padL22)       },
    { "pad_r2_2",       offsetof(ControlScheme, padR22)       },
    { "pad_l3_2",       offsetof(ControlScheme, padL32)       },
    { "pad_r3_2",       offsetof(ControlScheme, padR32)       },
    { "pad_start_2",    offsetof(ControlScheme, padStart2)    },
    { "pad_select_2",   offsetof(ControlScheme, padSelect2)   },
    /* PC-only actions — per-scheme (base key = classic, "_altcam" = altcam). */
    { "key_change_cam",    offsetof(ControlScheme, keyChangeCam)    },
    { "pad_change_cam",    offsetof(ControlScheme, padChangeCam)    },
    { "key_reload",        offsetof(ControlScheme, keyReload)       },
    { "pad_reload",        offsetof(ControlScheme, padReload)       },
    { "key_cycle_weapons", offsetof(ControlScheme, keyCycleWeapons) },
    { "pad_cycle_weapons", offsetof(ControlScheme, padCycleWeapons) },
    { "key_quick_heal",    offsetof(ControlScheme, keyQuickHeal)    },
    { "pad_quick_heal",    offsetof(ControlScheme, padQuickHeal)    },
    { "key_reload_2",      offsetof(ControlScheme, keyReload2)      },
    { "key_quick_turn",    offsetof(ControlScheme, keyQuickTurn)    },
    { "pad_quick_turn",    offsetof(ControlScheme, padQuickTurn)    },
    { "key_rear_look",     offsetof(ControlScheme, keyRearLook)     },
    { "pad_rear_look",     offsetof(ControlScheme, padRearLook)     },
};

/* Global (scheme-independent) binds -> offset within s_PcConfig. */
static const struct { const char* key; size_t off; } s_GlobalBinds[] = {
    { "key_quicksave",     offsetof(s_PcConfig, keyQuickSave)    },
    { "key_quick_options", offsetof(s_PcConfig, keyQuickOptions) },
    { "pad_quick_options", offsetof(s_PcConfig, padQuickOptions) },
    { "key_quickload",     offsetof(s_PcConfig, keyQuickLoad)    },
    { "key_swap_shoulder", offsetof(s_PcConfig, keySwapShoulder) },
    { "pad_swap_shoulder", offsetof(s_PcConfig, padSwapShoulder) },
    { "key_console",       offsetof(s_PcConfig, keyConsole)      },
    { "key_gfx_cycle",     offsetof(s_PcConfig, keyGfxCycle)     },
    { "key_gfx_prev",      offsetof(s_PcConfig, keyGfxPrev)      },
    { "key_gfx_next",      offsetof(s_PcConfig, keyGfxNext)      },
    { "key_exit_game",     offsetof(s_PcConfig, keyExitGame)     },
};

/* No launcher on these: the game itself starts new players on a preset and
 * tells existing ones the presets exist. */
#if defined(__EMSCRIPTEN__) || defined(__ANDROID__) || defined(SH_IOS)
#define PC_SIMPLE_IN_GAME_ONLY 1
#else
#define PC_SIMPLE_IN_GAME_ONLY 0
#endif
/* The largest flashlight shadow map. A browser or a phone cannot carry the
 * desktop's 8192: in a browser on an RTX 5060 the Ultra preset's 8192 map ran
 * the game at half a frame a second (2026-11-27). */
#if defined(__EMSCRIPTEN__) || defined(__ANDROID__) || defined(SH_IOS)
#define PC_SHADOW_MAP_MAX 2048
#else
#define PC_SHADOW_MAP_MAX 8192
#endif
/* A phone's screen is its resolution: a preset leaves the render size alone. */
#if defined(__ANDROID__) || defined(SH_IOS)
#define PC_SIMPLE_KEEPS_SIZE 1
#else
#define PC_SIMPLE_KEEPS_SIZE 0
#endif

static int s_sawSimpleMode;  /* the config names simple_mode */
static int s_simpleOffered;  /* simple_offered: the presets offer has been shown */
static void PcConfig_SimpleNewPlayer(void);

/* Remembered at load time so PcConfig_SaveMapName writes the same file. */
static char s_configPath[512] = "config.cfg";

static void TrimWhitespace(char* s)
{
    /* trim trailing */
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n'))
    {
        s[--len] = '\0';
    }
    /* trim leading */
    char* start = s;
    while (*start == ' ' || *start == '\t') start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
}

/* Set while parsing when the file carries an explicit flashlight_mode key;
 * without one, mode is derived from the legacy pp/shadows keys after the parse. */
static int s_sawFlashlightMode = 0;
static int s_minimapSeen       = 0;
/* Either independent key present means this config predates nothing and the
 * legacy psx_dither must NOT overwrite it. */
static int s_sawDitherKeys = 0;
static int s_minimapShapeSeen  = 0;

void Pc_FlashlightModeApply(int mode, int persist)
{
    extern int   g_PsyX_UsePerPixelFlashlight;
    extern int   g_PsyX_UseFlashlightShadows;
    extern int   g_PsyX_FlashlightStyle;
    extern float g_PsyX_FlashlightIntensity;
    extern float g_PsyX_FlashlightSize;

    int pp, style, shadows;
    int swapped = 0;

    if (mode < 0 || mode > 3) mode = 0;
    pp      = (mode != 0);
    style   = (mode == 1) ? 1 : 0; /* 1 = classic (PSX-calibrated), 0 = modern */
    shadows = (mode == 1 || mode == 3);

    /* Each per-pixel style has its own calibrated intensity/size defaults
     * (Modern 2.10/2.40, Classic+Shadows 1.20/3.00). Swap only when the
     * current value IS the other style's default — a customized value is a
     * user choice and follows them across styles. */
    if (pp)
    {
        float defInt  = style ? 1.20f : 2.10f, otherInt  = style ? 2.10f : 1.20f;
        float defSize = style ? 3.00f : 2.40f, otherSize = style ? 2.40f : 3.00f;
        if (g_PcConfig.flashlightIntensity > otherInt - 0.005f &&
            g_PcConfig.flashlightIntensity < otherInt + 0.005f)
        {
            g_PcConfig.flashlightIntensity = defInt;
            swapped = 1;
        }
        if (g_PcConfig.flashlightSize > otherSize - 0.005f &&
            g_PcConfig.flashlightSize < otherSize + 0.005f)
        {
            g_PcConfig.flashlightSize = defSize;
            swapped = 1;
        }
        g_PsyX_FlashlightIntensity = g_PcConfig.flashlightIntensity;
        g_PsyX_FlashlightSize      = g_PcConfig.flashlightSize;
    }

    g_PcConfig.flashlightMode     = mode;
    g_PcConfig.perPixelFlashlight = pp;
    g_PcConfig.flashlightShadows  = shadows;

    g_PsyX_UsePerPixelFlashlight = pp;
    g_PsyX_UseFlashlightShadows  = shadows;
    g_PsyX_FlashlightStyle       = style;

    if (persist)
    {
        char b[16];
        snprintf(b, sizeof(b), "%d", mode);
        PcConfig_SaveKeyValue("flashlight_mode", b);
        PcConfig_SaveKeyValue("per_pixel_flashlight", pp ? "1" : "0");
        PcConfig_SaveKeyValue("flashlight_shadows", shadows ? "1" : "0");
        if (swapped)
        {
            snprintf(b, sizeof(b), "%.2f", g_PcConfig.flashlightIntensity);
            PcConfig_SaveKeyValue("flashlight_intensity", b);
            snprintf(b, sizeof(b), "%.2f", g_PcConfig.flashlightSize);
            PcConfig_SaveKeyValue("flashlight_size", b);
        }
    }
}

const char* Pc_FlashlightModeLabel(int mode)
{
    static const char* const s_names[] = { "Classic", "Classic + Shadows", "Modern", "Modern + Shadows" };
    return s_names[(mode >= 0 && mode <= 3) ? mode : 0];
}

/* Snapshot of the compile-time defaults, taken before any config file is
 * parsed, so a runtime "reset to defaults" can restore them. */
static s_PcConfig s_PcConfigDefaults;
static int        s_defaultsCaptured = 0;

const s_PcConfig* PcConfig_Defaults(void)
{
    if (!s_defaultsCaptured) { s_PcConfigDefaults = g_PcConfig; s_defaultsCaptured = 1; }
    return &s_PcConfigDefaults;
}

/* Trees whose build does not generate the template (other build systems) keep
 * the old behaviour: no file, defaults, nothing saved. */
#if defined(__has_include)
#if __has_include("sh_config_default.inc")
static const unsigned char s_PcConfigTemplate[] = {
#include "sh_config_default.inc"
};
#define PC_HAVE_CONFIG_TEMPLATE 1
#endif
#endif

/* Every save edits the existing file line by line, so with no file nothing
 * the player changes in game is kept. The launcher writes this same template
 * when it finds none; a start without the launcher has to do it here. */
static int PcConfig_WriteTemplate(const char* path)
{
#ifdef PC_HAVE_CONFIG_TEMPLATE
    FILE* out = fopen(path, "wb");
    int   ok;

    if (!out)
        return 0;
    ok = fwrite(s_PcConfigTemplate, 1, sizeof(s_PcConfigTemplate), out) == sizeof(s_PcConfigTemplate);
    fclose(out);
    if (!ok)
        remove(path);
    return ok;
#else
    (void)path;
    return 0;
#endif
}

void PcConfig_Load(const char* path)
{
    /* g_PcConfig still holds the static initializer here — capture it. */
    if (!s_defaultsCaptured) { s_PcConfigDefaults = g_PcConfig; s_defaultsCaptured = 1; }

    if (path) {
        strncpy(s_configPath, path, sizeof(s_configPath) - 1);
        s_configPath[sizeof(s_configPath) - 1] = '\0';
    }

    FILE* f = fopen(path, "r");
    if (!f && !PC_SIMPLE_IN_GAME_ONLY && PcConfig_WriteTemplate(path))
        f = fopen(path, "r");
    if (!f)
    {
        /* The very first start: nothing to save into yet (the saves find no
         * file and do nothing), so the next start applies it again for good. */
        if (PC_SIMPLE_IN_GAME_ONLY)
            PcConfig_SimpleNewPlayer();
        fprintf(stderr, "[CONFIG] %s not found, using defaults (%dx%d, fullscreen=%d, map=%s)\n",
                path, g_PcConfig.windowWidth, g_PcConfig.windowHeight,
                g_PcConfig.fullscreen, g_PcConfig.mapName);
        return;
    }

    fprintf(stderr, "[CONFIG] Loading %s\n", path);

    char line[256];
    while (fgets(line, sizeof(line), f))
    {
        /* skip comments and empty lines */
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '\n' || *p == '\r' || *p == '\0')
            continue;

        char key[64] = {0};
        char value[128] = {0};

        /* Custom key binds are stored as the console line that made them,
         * not as key = value, so they are taken before the = test. */
        if (strncmp(p, "bind ", 5) == 0 || strncmp(p, "BIND ", 5) == 0)
        {
            PcBinds_ParseConfigLine(p + 5);
            continue;
        }

        char* eq = strchr(p, '=');
        if (!eq) continue;

        size_t keyLen = (size_t)(eq - p);
        if (keyLen >= sizeof(key)) keyLen = sizeof(key) - 1;
        strncpy(key, p, keyLen);
        key[keyLen] = '\0';
        TrimWhitespace(key);

        strncpy(value, eq + 1, sizeof(value) - 1);
        value[sizeof(value) - 1] = '\0';
        TrimWhitespace(value);

        if (strcmp(key, "width") == 0)
        {
            int v = atoi(value);
            if (v >= 320) g_PcConfig.windowWidth = v;
        }
        else if (strcmp(key, "height") == 0)
        {
            int v = atoi(value);
            if (v >= 240) g_PcConfig.windowHeight = v;
        }
        else if (strcmp(key, "fullscreen") == 0)
        {
            /* 0 = windowed, 1 = exclusive fullscreen, 2 = borderless. */
            int v = atoi(value);
            if (v < 0 || v > 2) v = 0;
            g_PcConfig.fullscreen = v;
        }
        else if (strcmp(key, "confine_cursor") == 0)
        {
            g_PcConfig.confineCursor = (atoi(value) != 0);
        }
        else if (strcmp(key, "disable_culling") == 0)
        {
            g_PcConfig.disableCulling = (atoi(value) != 0);
        }
        else if (strcmp(key, "fog_strength") == 0)
        {
            float f = (float)atof(value);
            if (f < 0.0f) f = 0.0f;
            if (f > 2.0f) f = 2.0f;
            g_PcConfig.fogStrength = f;
        }
        else if (strcmp(key, "world_visibility") == 0)
        {
            g_PcConfig.worldVisibility = (atoi(value) != 0);
        }
        else if (strcmp(key, "draw_distance_pct") == 0)
        {
            /* Above ~210 the view-space Z (Q8 in an s16 scratch) wraps past 128u. */
            int pct = atoi(value);
            if (pct < 100) pct = 100;
            if (pct > 200) pct = 200;
            g_PcConfig.drawDistancePct = pct;
        }
        else if (strcmp(key, "preload_chunks") == 0)
        {
            g_PcConfig.preloadChunks = (atoi(value) != 0);
        }
        else if (strcmp(key, "vsync") == 0)
        {
            g_PcConfig.vsync = atoi(value);
        }
        else if (strcmp(key, "refresh_rate") == 0)
        {
            int v = atoi(value);
            if (v >= 0) g_PcConfig.refreshRate = v;
        }
        else if (strcmp(key, "frame_interp") == 0)
        {
            int v = atoi(value);
            g_PcConfig.frameInterp = (v < 0 || v > 2) ? 0 : v;
        }
        else if (strcmp(key, "frame_interp_fps") == 0)
        {
            int v = atoi(value);
            g_PcConfig.frameInterpFps = (v < 0) ? 0 : v;
        }
        else if (strcmp(key, "fps_cap") == 0)
        {
            g_PcConfig.fpsCap = atoi(value);
        }
        else if (strcmp(key, "dark_harry") == 0)
        {
            g_PcConfig.darkHarry = (atoi(value) != 0);
        }
        else if (strcmp(key, "dark_harry_afk_sec") == 0)
        {
            int v = atoi(value);
            if (v < 5)    v = 5;
            if (v > 3600) v = 3600;
            g_PcConfig.darkHarryAfkSec = v;
        }
        else if (strcmp(key, "dark_harry_distance") == 0)
        {
            int v = atoi(value);
            if (v < 2)  v = 2;
            if (v > 60) v = 60;
            g_PcConfig.darkHarryDistance = v;
        }
        else if (strcmp(key, "dark_harry_x") == 0)
        {
            g_PcConfig.darkHarryX = atoi(value);
        }
        else if (strcmp(key, "dark_harry_z") == 0)
        {
            g_PcConfig.darkHarryZ = atoi(value);
        }
        else if (strcmp(key, "msg_voice_tail_ms") == 0)
        {
            int v = atoi(value);
            if (v < 0)     v = 0;
            if (v > 10000) v = 10000;
            g_PcConfig.msgVoiceTailMs = v;
        }
        else if (strcmp(key, "cutscene_line_gap_ms") == 0)
        {
            g_PcConfig.cutsceneLineGapMs = atoi(value);
        }
        else if (strcmp(key, "weather_sim_hz") == 0)
        {
            g_PcConfig.weatherSimHz = (atoi(value) == 30) ? 30 : 60;
        }
        else if (strcmp(key, "skip_intros") == 0)
        {
            int v = atoi(value);
            if (v < 0) v = 0;
            if (v > 2) v = 2;
            g_PcConfig.skipIntros = v;
        }
        else if (strcmp(key, "show_console") == 0)
        {
            int v = atoi(value);
            if (v < 0 || v > 3) v = 0;
            g_PcConfig.showConsole = v;
        }
        else if (strcmp(key, "psx_dither") == 0)
        {
            /* 0..7: off, dither, bilinear, trilinear, aniso 2x/4x/8x/16x. The
             * old 0..2 clamp outlived the filter rework and folded every mode
             * above bilinear back to bilinear on each boot -- the setting saved
             * fine and was destroyed on load. */
            int v = atoi(value);
            if (v < 0) v = 0;
            if (v > 7) v = 7;
            g_PcConfig.psxDither = v;
        }
        else if (strcmp(key, "dithering") == 0)
        {
            g_PcConfig.dithering = (atoi(value) != 0);
            s_sawDitherKeys = 1;
        }
        else if (strcmp(key, "dither_resolution") == 0)
        {
            int v = atoi(value);
            g_PcConfig.ditherResolution = (v < -1) ? -1 : v;
        }
        else if (strcmp(key, "texture_filter") == 0)
        {
            int v = atoi(value);
            if (v < 0) v = 0;
            if (v > 6) v = 6;
            g_PcConfig.textureFilter = v;
            s_sawDitherKeys = 1;
        }
        else if (strcmp(key, "image_adjust_scope") == 0)
        {
            g_PcConfig.imageAdjustScope = (atoi(value) != 0);
        }
        else if (strcmp(key, "native_resolution") == 0)
        {
            g_PcConfig.nativeResolution = (atoi(value) != 0);
        }
        else if (strcmp(key, "scaling") == 0)
        {
            int v = atoi(value);
            if (v < 0 || v > 3) v = 2;
            g_PcConfig.scaling = v;
        }
        else if (strcmp(key, "menu_filter") == 0)
        {
            g_PcConfig.menuFilter = (atoi(value) != 0);
        }
        else if (strcmp(key, "widescreen_mode") == 0)
        {
            int v = atoi(value);
            if (v < 0 || v > 2) v = 0; /* invalid -> default to pillarbox */
            g_PcConfig.widescreenMode = v;
        }
        else if (strcmp(key, "menu_pillarbox") == 0)
        {
            g_PcConfig.menuPillarbox = (atoi(value) != 0);
        }
        else if (strcmp(key, "allow_loose_files") == 0)
        {
            g_PcConfig.allowLooseFiles = (atoi(value) != 0);
        }
        else if (strcmp(key, "global_chara_pool") == 0)
        {
            g_PcConfig.globalCharaPool = (atoi(value) != 0);
        }
        else if (strcmp(key, "resident_textures") == 0)
        {
            g_PcConfig.residentTextures = (atoi(value) != 0);
        }
        else if (strcmp(key, "texture_packs") == 0)
        {
            g_PcConfig.texturePacks = (atoi(value) != 0);
        }
        else if (strcmp(key, "texpack_cache_mb") == 0)
        {
            int mb = atoi(value);
            if (mb < 0) mb = 0;
            if (mb > 32768) mb = 32768;
            g_PcConfig.texpackCacheMb = mb;
        }
        else if (strcmp(key, "texpack_budget_mb") == 0)
        {
            int mb = atoi(value);
            if (mb < 0) mb = 0;
            if (mb > 65536) mb = 65536;
            g_PcConfig.texpackBudgetMb = mb;
            g_PcConfig.texpackBudgetUserSet = 1;
        }
        else if (strcmp(key, "texpack_lazy_ms") == 0)
        {
            int ms = atoi(value);
            if (ms < 1) ms = 1;
            if (ms > 100) ms = 100;
            g_PcConfig.texpackLazyMs = ms;
        }
        else if (strcmp(key, "texpack_worker") == 0)
        {
            g_PcConfig.texpackWorkerThread = (atoi(value) != 0);
        }
        else if (strcmp(key, "dump_textures") == 0)
        {
            g_PcConfig.dumpTextures = (atoi(value) != 0);
        }
        else if (strcmp(key, "attract_demos") == 0)
        {
            g_PcConfig.attractDemos = (atoi(value) != 0);
        }
        else if (strcmp(key, "menu_fps_unlock") == 0)
        {
            g_PcConfig.menuFpsUnlock = (atoi(value) != 0);
        }
        else if (strcmp(key, "low_health_glow") == 0)
        {
            g_PcConfig.lowHealthGlow = (atoi(value) != 0);
        }
        else if (strcmp(key, "daytime_flashlight") == 0)
        {
            g_PcConfig.daytimeFlashlight = (atoi(value) != 0);
        }
        else if (strcmp(key, "bullet_decals") == 0)
        {
            g_PcConfig.bulletDecals = (atoi(value) != 0);
        }
        else if (strcmp(key, "gamepad_icons") == 0)
        {
            g_PcConfig.gamepadIcons = InputGlyphs_ClampSet(atoi(value));
        }
        else if (strcmp(key, "whole_map_exteriors") == 0)
        {
            int v = atoi(value);
            g_PcConfig.wholeMapExteriors = (v < 0) ? 0 : ((v > 2) ? 2 : v);
        }
        else if (strcmp(key, "use_pgxp") == 0)
        {
            g_PcConfig.usePgxp = (atoi(value) != 0);
        }
        else if (strcmp(key, "pgxp_snow") == 0)
        {
            g_PcConfig.pgxpSnow = (atoi(value) != 0);
        }
        else if (strcmp(key, "item_depth_probe") == 0)
        {
            g_PcConfig.itemDepthProbe = (atoi(value) != 0);
        }
        else if (strcmp(key, "chara_prim_probe") == 0)
        {
            /* charaId, not a bool — 0 means off and no chara is id 0 (Chara_None). */
            g_PcConfig.charaPrimProbe = atoi(value);
        }
        else if (strcmp(key, "psx_poly_size_cull") == 0)
        {
            g_PcConfig.psxPolySizeCull = (atoi(value) != 0);
        }
        else if (strcmp(key, "msaa") == 0)
        {
            /* Antialiasing sample count: 0 (off), 2, 4, 8. Anything else snaps
             * to the nearest sane value so a bad config can't wedge the driver. */
            int v = atoi(value);
            if      (v >= 8) v = 8;
            else if (v >= 4) v = 4;
            else if (v >= 2) v = 2;
            else             v = 0;
            g_PcConfig.msaaSamples = v;
        }
        else if (strcmp(key, "renderer") == 0)
        {
            /* Validated in main_pc.c against PsyX_Backend_FromName, which maps
             * anything unrecognised back to "gl" — a typo here must never stop
             * the game booting. */
            strncpy(g_PcConfig.renderer, value, sizeof(g_PcConfig.renderer) - 1);
            g_PcConfig.renderer[sizeof(g_PcConfig.renderer) - 1] = '\0';
        }
        else if (strcmp(key, "post_process") == 0)
        {
            int v = atoi(value);
            if (v < 0) v = 0;
            g_PcConfig.postProcess = v;
        }
        else if (strcmp(key, "tonemap") == 0)
        {
            int v = atoi(value);
            if (v < 0) v = 0;
            if (v > 3) v = 3;
            g_PcConfig.tonemap = v;
        }
        else if (strcmp(key, "flashlight_mode") == 0)
        {
            int v = atoi(value);
            if (v < 0) v = 0;
            if (v > 3) v = 3;
            g_PcConfig.flashlightMode = v;
            s_sawFlashlightMode = 1;
        }
        else if (strcmp(key, "per_pixel_flashlight") == 0)
        {
            g_PcConfig.perPixelFlashlight = (atoi(value) != 0);
        }
        else if (strcmp(key, "flashlight_shadows") == 0)
        {
            g_PcConfig.flashlightShadows = (atoi(value) != 0);
        }
        else if (strcmp(key, "flashlight_intensity") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 6.0f) v = 6.0f;
            g_PcConfig.flashlightIntensity = v;
        }
        else if (strcmp(key, "flashlight_size") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 5.0f) v = 5.0f;
            g_PcConfig.flashlightSize = v;
        }
        else if (strcmp(key, "flashlight_intensity_fps") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 6.0f) v = 6.0f;
            g_PcConfig.flashlightIntensityFps = v;
        }
        else if (strcmp(key, "flashlight_follow_aim") == 0)
        {
            g_PcConfig.flashlightFollowAim = (atoi(value) != 0);
        }
        else if (strcmp(key, "flashlight_follow_aim_fps") == 0)
        {
            g_PcConfig.flashlightFollowAimFps = (atoi(value) != 0);
        }
        else if (strcmp(key, "flashlight_size_fps") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 5.0f) v = 5.0f;
            g_PcConfig.flashlightSizeFps = v;
        }
        else if (strcmp(key, "xa_volume") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            g_PcConfig.xaVolume = v;
        }
        else if (strcmp(key, "fmv_volume") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            g_PcConfig.fmvVolume = v;
        }
        else if (strcmp(key, "fmv_psx_volume") == 0)
        {
            g_PcConfig.fmvPsxVolume = atoi(value) ? 1 : 0;
        }
        else if (strcmp(key, "post_process_intensity") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            g_PcConfig.postProcessIntensity = v;
        }
        else if (strcmp(key, "quicksave_boss") == 0)
        {
            g_PcConfig.quickSaveBoss = (atoi(value) != 0);
        }
        else if (strcmp(key, "post_process_scale") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.1f) v = 0.1f;
            if (v > 1.0f) v = 1.0f;
            g_PcConfig.postProcessScale = v;
        }
        else if (strcmp(key, "tonemap_intensity") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            g_PcConfig.tonemapIntensity = v;
        }
        else if (strcmp(key, "brightness") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.25f) v = 0.25f;
            if (v > 2.0f)  v = 2.0f;
            g_PcConfig.brightness = v;
        }
        else if (strcmp(key, "contrast") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.5f) v = 0.5f;
            if (v > 2.0f) v = 2.0f;
            g_PcConfig.contrast = v;
        }
        else if (strcmp(key, "saturation") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 2.0f) v = 2.0f;
            g_PcConfig.saturation = v;
        }
        else if (strcmp(key, "enable_debug_log") == 0)
        {
            g_PcConfig.enableDebugLog = (atoi(value) != 0);
        }
        else if (strcmp(key, "gl_verbose") == 0)
        {
            g_PcConfig.glVerbose = (atoi(value) != 0);
        }
        else if (strcmp(key, "allow_debug_controls") == 0)
        {
            g_PcConfig.allowDebugControls = (atoi(value) != 0);
        }
        else if (strcmp(key, "controller_movement") == 0)
        {
            if (strcmp(value, "analog") == 0)    g_PcConfig.controllerMovement = 0;
            else if (strcmp(value, "dpad") == 0) g_PcConfig.controllerMovement = 1;
            else                                 g_PcConfig.controllerMovement = 2; /* both */
        }
        else if (strcmp(key, "movement_original") == 0)
        {
            g_PcConfig.movementOriginal = (atoi(value) != 0);
        }
        else if (strcmp(key, "cross_region_languages") == 0)
        {
            g_PcConfig.crossRegionLanguages = (atoi(value) != 0);
        }
        else if (strcmp(key, "language") == 0)
        {
            /* Kept verbatim; Pc_LangInit turns it into an id once the
             * region and the pack registry are both available. */
            snprintf(g_PcConfig.languageCode,
                     sizeof(g_PcConfig.languageCode), "%s", value);
            /* Not resolved here. The id a code means depends on the disc, and
             * the disc is not known yet; a region-blind guess made here used
             * to disagree with the real resolution until Pc_LangInit ran. */
            g_PcConfig.language = 0;
        }
        else if (strcmp(key, "menu_style") == 0)
        {
            /* Which title screen to show. Unknown -> follow the disc. */
            g_PcConfig.menuStyle = (strcmp(value, "us") == 0 ||
                                    strcmp(value, "western") == 0)  ? TITLE_STYLE_US
                                 : (strcmp(value, "pal") == 0)      ? TITLE_STYLE_PAL
                                 : (strcmp(value, "japanese") == 0 ||
                                    strcmp(value, "jp") == 0)       ? TITLE_STYLE_JP
                                                                    : TITLE_STYLE_AUTO;
        }
        else if (strcmp(key, "jp_language") == 0)
        {
            /* NTSC-J text language. Unknown -> Japanese. */
            g_PcConfig.jpLanguage = (strcmp(value, "zh") == 0) ? JP_LANG_CHINESE
                                  : (strcmp(value, "en") == 0) ? JP_LANG_ENGLISH
                                                               : JP_LANG_JAPANESE;
        }
        else if (strcmp(key, "region") == 0)
        {
            /* Preferred disc region (launcher Region dropdown). */
            if (strcmp(value, "usa") == 0)      g_PcConfig.region = 1;
            else if (strcmp(value, "pal") == 0) g_PcConfig.region = 2;
            else if (strcmp(value, "jap") == 0) g_PcConfig.region = 3;
            else                                g_PcConfig.region = 0;
        }
        else if (strcmp(key, "disc_image") == 0)
        {
            if (strlen(value) < sizeof(g_PcConfig.discImage))
            {
                strncpy(g_PcConfig.discImage, value, sizeof(g_PcConfig.discImage) - 1);
                g_PcConfig.discImage[sizeof(g_PcConfig.discImage) - 1] = '\0';
            }
        }
        else if (strcmp(key, "uncensored") == 0)
        {
            g_PcConfig.uncensored = (atoi(value) != 0);
        }
        else if (strcmp(key, "pc_port_credits") == 0)
        {
            g_PcConfig.pcPortCredits = (atoi(value) != 0);
        }
        else if (strcmp(key, "player_character") == 0)
        {
            strncpy(g_PcConfig.playerCharacter, value, sizeof(g_PcConfig.playerCharacter) - 1);
            g_PcConfig.playerCharacter[sizeof(g_PcConfig.playerCharacter) - 1] = '\0';
        }
        else if (strcmp(key, "female_voice_pitch") == 0)
        {
            /* Clamped at parse as well as at use: a typo'd 1180 would overflow
             * the s16 the engine stashes the pitch in and land negative. */
            int v = atoi(value);

            if (v != 0)
            {
                if (v < 100) v = 100;
                if (v > 200) v = 200;
            }
            g_PcConfig.femaleVoicePitch = v;
        }
        else if (strcmp(key, "control_style") == 0)
        {
            /* Style id string (matches the registry in control_style.c). The
             * launcher writes the id; map the known ones to the index. Unknown
             * -> Classic. control_style.c re-validates against its registry. */
            if (strcmp(value, "tps") == 0)      g_PcConfig.controlStyle = 1;
            else if (strcmp(value, "ots") == 0) g_PcConfig.controlStyle = 2;
            else if (strcmp(value, "fps") == 0) g_PcConfig.controlStyle = 3;
            else                                g_PcConfig.controlStyle = 0;
        }
        else if (strcmp(key, "allow_mouse_secondary") == 0)
        {
            g_PcConfig.allowMouseSecondary = (atoi(value) != 0);
        }
        else if (strcmp(key, "invert_mouse_y") == 0)
        {
            g_PcConfig.invertMouseY = (atoi(value) != 0);
        }
        else if (strcmp(key, "invert_controller_y") == 0)
        {
            g_PcConfig.invertControllerY = (atoi(value) != 0);
        }
        else if (strcmp(key, "tps_rest_zoom_amount") == 0 ||
                 strcmp(key, "ots_rest_zoom_amount") == 0)
        {
            float v = (float)atof(value);
            if (v < -200.0f) v = -200.0f;
            if (v >  200.0f) v =  200.0f;
            if (key[0] == 't') g_PcConfig.tpsRestZoom = v;
            else               g_PcConfig.otsRestZoom = v;
        }
        else if (strcmp(key, "tps_aim_zoom_amount") == 0)
        {
            float v = (float)atof(value);
            if (v < -200.0f) v = -200.0f;
            if (v >  200.0f) v =  200.0f;
            g_PcConfig.tpsAimZoom = v;
        }
        else if (strcmp(key, "ots_aim_zoom_amount") == 0)
        {
            float v = (float)atof(value);
            if (v < -200.0f) v = -200.0f;
            if (v >  200.0f) v =  200.0f;
            g_PcConfig.otsAimZoom = v;
        }
        else if (strcmp(key, "ots_fov") == 0)
        {
            float v = (float)atof(value);
            if (v < 40.0f)  v = 40.0f;
            if (v > 140.0f) v = 140.0f;
            g_PcConfig.otsFov = v;
        }
        else if (strcmp(key, "tps_rest_x") == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.tpsRestX = v; }
        else if (strcmp(key, "tps_rest_y") == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.tpsRestY = v; }
        else if (strcmp(key, "tps_aim_x")  == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.tpsAimX  = v; }
        else if (strcmp(key, "tps_aim_y")  == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.tpsAimY  = v; }
        else if (strcmp(key, "ots_rest_x") == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.otsRestX = v; }
        else if (strcmp(key, "ots_rest_y") == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.otsRestY = v; }
        else if (strcmp(key, "ots_aim_x")  == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.otsAimX  = v; }
        else if (strcmp(key, "ots_aim_y")  == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.otsAimY  = v; }
        else if (strcmp(key, "tps_aim_zoom") == 0)
        {
            /* Superseded by the tps_aim_zoom_amount slider. Kept so an existing
             * config that still carries the old on/off key lands on the matching
             * end of the new range instead of silently reverting to the default.
             * The old "on" full zoom is the 100% (default) position; 200% is a
             * new, deeper 2x zoom that the checkbox never reached. */
            g_PcConfig.tpsAimZoom = (atoi(value) != 0) ? 100.0f : 0.0f;
        }
        else if (strcmp(key, "tps_fov") == 0)
        {
            float v = (float)atof(value);
            if (v < 40.0f)  v = 40.0f;
            if (v > 140.0f) v = 140.0f;
            g_PcConfig.tpsFov = v;
        }
        else if (strcmp(key, "fps_head_x") == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.fpsHeadX = v; }
        else if (strcmp(key, "fps_head_y") == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.fpsHeadY = v; }
        else if (strcmp(key, "fps_head_z") == 0) { int v = atoi(value); if (v < -20000) v = -20000; if (v > 20000) v = 20000; g_PcConfig.fpsHeadZ = v; }
        else if (strcmp(key, "fps_melee_swing") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            g_PcConfig.fpsMeleeSwing = v;
        }
        else if (strcmp(key, "tps_ots_aim") == 0)
        {
            g_PcConfig.tpsOtsAim = (atoi(value) != 0);
        }
        else if (strcmp(key, "tps_camera_collision") == 0)
        {
            g_PcConfig.tpsCameraCollision = (atoi(value) != 0);
        }
        else if (strcmp(key, "crosshair") == 0)
        {
            g_PcConfig.crosshair = (atoi(value) != 0);
        }
        else if (strcmp(key, "crosshair_style") == 0)
        {
            int v = atoi(value);
            if (v < 0) v = 0;
            if (v > 3) v = 3;
            g_PcConfig.crosshairStyle = v;
        }
        else if (strcmp(key, "crosshair_size") == 0)
        {
            float v = (float)atof(value);
            if (v < 25.0f) v = 25.0f;
            if (v > 125.0f) v = 125.0f;
            g_PcConfig.crosshairSize = v;
        }
        else if (strcmp(key, "crosshair_fps_aim_only") == 0)
        {
            g_PcConfig.crosshairFpsAimOnly = (atoi(value) != 0);
        }
        else if (strcmp(key, "crosshair_hide_melee") == 0)
        {
            g_PcConfig.crosshairHideMelee = (atoi(value) != 0);
        }
        else if (strcmp(key, "auto_reload") == 0)
        {
            int v = atoi(value);
            if (v < 0) v = 0;
            if (v > 2) v = 2;
            g_PcConfig.autoReload = v;
        }
        else if (strcmp(key, "ragdoll") == 0)
        {
            g_PcConfig.ragdoll = (atoi(value) != 0);
        }
        else if (strcmp(key, "text_size") == 0)
        {
            float v = (float)atof(value);
            if (v < 100.0f) v = 100.0f;
            if (v > 150.0f) v = 150.0f;
            g_PcConfig.textSize = v;
        }
        else if (strcmp(key, "mouse_cursor") == 0)
        {
            g_PcConfig.mouseCursor = (atoi(value) != 0);
        }
        else if (strcmp(key, "low_end") == 0)
        {
            g_PcConfig.lowEndMode = (atoi(value) != 0);
        }
        else if (strcmp(key, "render_scale") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.25f) v = 0.25f;
            if (v > 1.0f)  v = 1.0f;
            g_PcConfig.renderScale = v;
        }
        else if (strcmp(key, "touch_style") == 0)
        {
            int v = atoi(value);

            /* Not a range: Context_Fixed was appended as 2, after Gamepad, and
             * a "Context..Gamepad" bound reset it to Context on every load. */
            if (v != TouchStyle_Context && v != TouchStyle_Gamepad && v != TouchStyle_ContextFixed)
                v = TouchStyle_Context;

            g_PcConfig.touchStyle = v;
        }
        else if (strcmp(key, "check_updates") == 0)
        {
            g_PcConfig.checkUpdates = (atoi(value) != 0);
        }
        else if (strcmp(key, "touch_quicksave_buttons") == 0)
        {
            g_PcConfig.touchQuickSaveLoad = (atoi(value) != 0);
        }
        else if (strcmp(key, "preferred_controller") == 0)
        {
            strncpy(g_PcConfig.preferredController, value, sizeof(g_PcConfig.preferredController) - 1);
            g_PcConfig.preferredController[sizeof(g_PcConfig.preferredController) - 1] = '\0';
        }
        else if (strcmp(key, "touch_controls") == 0)
        {
            int v = atoi(value);

            /* Anything unrecognised lands on Automatic rather than Off. A
             * garbled value must not be able to take the controls away from a
             * device that has no others. */
            if (v < TouchControls_Off || v > TouchControls_On)
                v = TouchControls_Auto;

            g_PcConfig.touchControls = v;
        }
        else if (strcmp(key, "one_button_combat") == 0)
        {
            g_PcConfig.oneButtonCombat = (atoi(value) != 0);
        }
        else if (strcmp(key, "touch_look_sensitivity") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.1f) v = 0.1f;
            if (v > 4.0f) v = 4.0f;
            g_PcConfig.touchLookSensitivity = v;
        }
        else if (strcmp(key, "gyro_aim") == 0)
        {
            int v = atoi(value);
            g_PcConfig.gyroAim = (v < 0 || v > 2) ? 0 : v;
        }
        else if (strcmp(key, "gyro_sensitivity") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.1f) v = 0.1f;
            if (v > 4.0f) v = 4.0f;
            g_PcConfig.gyroSensitivity = v;
        }
        else if (strcmp(key, "gyro_movement") == 0)
        {
            g_PcConfig.gyroMove = (atoi(value) != 0);
        }
        else if (strcmp(key, "quick_weapon_switch") == 0)
        {
            extern int g_PcQuickWeaponsEnabled;
            g_PcQuickWeaponsEnabled = (atoi(value) != 0);
        }
        else if (strcmp(key, "aim_assist") == 0)
        {
            g_PcConfig.aimAssist = (atoi(value) != 0);
        }
        else if (strcmp(key, "altcam_button_sprint") == 0)
        {
            g_PcConfig.altButtonSprint = (atoi(value) != 0);
        }
        else if (strcmp(key, "adsr") == 0)
        {
            g_PcConfig.adsr = (atoi(value) != 0);
        }
        else if (strcmp(key, "audio_output") == 0)
        {
            /* Unknown values map to auto so a hand-edited config can't wedge audio. */
            if      (strcmp(value, "stereo") == 0) g_PcConfig.audioOutput = 1;
            else if (strcmp(value, "quad")   == 0) g_PcConfig.audioOutput = 2;
            else if (strcmp(value, "51")     == 0) g_PcConfig.audioOutput = 3;
            else if (strcmp(value, "71")     == 0) g_PcConfig.audioOutput = 4;
            else if (strcmp(value, "hrtf")   == 0) g_PcConfig.audioOutput = 5;
            else                                   g_PcConfig.audioOutput = 0;
        }
        else if (strcmp(key, "fps_fov") == 0)
        {
            float v = (float)atof(value);
            if (v < 40.0f)  v = 40.0f;
            if (v > 140.0f) v = 140.0f;
            g_PcConfig.fpsFov = v;
        }
        else if (strcmp(key, "crt_aspect_trim") == 0)
        {
            float v = (float)atof(value);
            if (v > 0.0f) g_PcConfig.crtAspectTrim = PcCfg_ClampF(v, 0.50f, 1.50f);
        }
        else if (strcmp(key, "world_hscale") == 0)
        {
            float v = (float)atof(value);
            if (v > 0.0f) g_PcConfig.worldHScale = PcCfg_ClampF(v, 0.25f, 2.00f);
        }
        else if (strcmp(key, "world_vscale") == 0)
        {
            float v = (float)atof(value);
            if (v > 0.0f) g_PcConfig.worldVScale = PcCfg_ClampF(v, 0.25f, 2.00f);
        }
        else if (strcmp(key, "pixel_aspect") == 0)
        {
            float v = (float)atof(value);
            if (v > 0.0f) g_PcConfig.pixelAspect = PcCfg_ClampF(v, 0.50f, 2.00f);
        }
        else if (strcmp(key, "world_vshift") == 0)
        {
            g_PcConfig.worldVShift = PcCfg_ClampF((float)atof(value), -60.0f, 60.0f);
        }

        else if (strcmp(key, "cutscene_vshift") == 0)
        {
            g_PcConfig.cutsceneVShift = PcCfg_ClampF((float)atof(value), -60.0f, 60.0f);
        }
        else if (strcmp(key, "display_aspect") == 0)
        {
            g_PcConfig.aspectRaw = (strcmp(value, "raw") == 0 ||
                                    strcmp(value, "accurate") == 0) ? 1 : 0;
        }
        else if (strcmp(key, "reverb_scale") == 0)
        {
            g_PcConfig.reverbScale = (float)atof(value);
        }
        else if (strcmp(key, "immersive_fps_head_tracking") == 0)
        {
            g_PcConfig.immersiveFpsHeadTracking = (atoi(value) != 0);
        }
        else if (strcmp(key, "control_2d") == 0)
        {
            g_PcConfig.control2d = (atoi(value) != 0);
        }
        else if (strcmp(key, "control_2d_snap") == 0)
        {
            g_PcConfig.control2dSnap = (atoi(value) != 0);
        }
        else if (strcmp(key, "control_2d_hold") == 0)
        {
            g_PcConfig.control2dHold = (atoi(value) != 0);
        }
        else if (strcmp(key, "minimap") == 0)
        {
            /* 0 = off, 1 = square, 2 = circle. Older configs only ever wrote
             * 0/1 here and kept the shape in minimap_shape, so a bare 1 is
             * promoted below once both keys have been seen. */
            int v = atoi(value);
            g_PcConfig.minimap = (v < 0) ? 0 : ((v > 2) ? 2 : v);
            s_minimapSeen = 1;
        }
else if (strcmp(key, "enable_plugins") == 0)
        {
            g_PcConfig.enablePlugins = (atoi(value) != 0);
        }
        else if (strcmp(key, "allow_unrecognized_dlls") == 0)
        {
            /* Downgrades ONLY the map-DLL unknown-import verdict to a logged
             * pass (toolchain-drift escape hatch). Flagrant imports and
             * invalid binaries always block. */
            extern int g_DllAllowUnrecognized;
            g_DllAllowUnrecognized = (atoi(value) != 0);
        }
        else if (strcmp(key, "minimap_require_map") == 0)
        {
            g_PcConfig.minimapRequireMap = (atoi(value) != 0);
        }
        else if (strcmp(key, "minimap_show_without_map") == 0)
        {
            g_PcConfig.minimapShowWithoutMap = (atoi(value) != 0);
        }
        else if (strcmp(key, "dream_blur") == 0)
        {
            extern int g_cfg_dreamFeedback;
            g_PcConfig.dreamBlur = (atoi(value) != 0);
            g_cfg_dreamFeedback  = g_PcConfig.dreamBlur;
        }
        else if (strcmp(key, "chara_per_pixel_light") == 0)
        {
            g_PcConfig.charaPerPixelLight = (atoi(value) != 0);
        }
        else if (strcmp(key, "chara_face_anim2") == 0)
        {
            g_PcConfig.charaFaceAnim = (atoi(value) != 0);
        }
        else if (strcmp(key, "per_pixel_lighting") == 0)
        {
            g_PcConfig.perPixelLighting = (atoi(value) != 0);
        }
        else if (strcmp(key, "hero_light_flashlight") == 0)
        {
            g_PcConfig.heroLightWithFlashlight = atoi(value) != 0;
        }
        else if (strcmp(key, "hero_light") == 0)
        {
            g_PcConfig.heroLight = atoi(value);
            if (g_PcConfig.heroLight < 0) g_PcConfig.heroLight = 0;
            if (g_PcConfig.heroLight > 3) g_PcConfig.heroLight = 3;
        }
        else if (strcmp(key, "dream_blur_strength") == 0)
        {
            extern float g_PsxFeedbackDampBlend;
            float v = (float)atof(value);
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            g_PcConfig.dreamBlurStrength = v;
            g_PsxFeedbackDampBlend       = v;
        }
        else if (strcmp(key, "load_screen_min") == 0)
        {
            extern int g_PcLoadScreenMinVblanks;
            float v = (float)atof(value);
            if (v < 0.0f)  v = 0.0f;
            if (v > 10.0f) v = 10.0f;
            g_PcConfig.loadScreenMin = v;
            g_PcLoadScreenMinVblanks = (int)(v * 60.0f + 0.5f);
        }
        else if (strcmp(key, "minimap_scale") == 0)
        {
            float v = (float)atof(value);
            if (v < MINIMAP_SCALE_MIN) v = MINIMAP_SCALE_MIN;
            if (v > MINIMAP_SCALE_MAX) v = MINIMAP_SCALE_MAX;
            g_PcConfig.minimapScale = v;
        }
        else if (strcmp(key, "aniso_level") == 0)
        {
            int v = atoi(value);
            g_PcConfig.anisoLevel = (v < 1) ? 1 : ((v > 16) ? 16 : v);
        }
        else if (strcmp(key, "shadow_resolution") == 0)
        {
            int v = atoi(value);
            g_PcConfig.shadowMapSize = (v < 256) ? 256 : ((v > PC_SHADOW_MAP_MAX) ? PC_SHADOW_MAP_MAX : v);
        }
        else if (strcmp(key, "rt_shadows") == 0)
        {
            g_PcConfig.rtShadows = atoi(value) ? 1 : 0;
        }
        else if (strcmp(key, "rt_reflections") == 0)
        {
            g_PcConfig.rtReflections = atoi(value) ? 1 : 0;
        }
        else if (strcmp(key, "rt_ao") == 0)
        {
            g_PcConfig.rtAo = atoi(value) ? 1 : 0;
        }
        else if (strcmp(key, "rt_denoise") == 0)
        {
            g_PcConfig.rtDenoise = atoi(value) ? 1 : 0;
        }
        else if (strcmp(key, "rt_gi") == 0)
        {
            g_PcConfig.rtGi = atoi(value) ? 1 : 0;
        }
        else if (strcmp(key, "rt_gi_samples") == 0)
        {
            int v = atoi(value);
            g_PcConfig.rtGiSamples = (v < 1) ? 1 : ((v > 8) ? 8 : v);
        }
        else if (strcmp(key, "rt_gi_strength") == 0)
        {
            float v = (float)atof(value);
            g_PcConfig.rtGiStrength = (v < 0.0f) ? 0.0f : ((v > 10.0f) ? 10.0f : v);
        }
        else if (strcmp(key, "rt_ao_samples") == 0)
        {
            int v = atoi(value);
            g_PcConfig.rtAoSamples = (v < 1) ? 1 : ((v > 16) ? 16 : v);
        }
        else if (strcmp(key, "rt_ao_strength") == 0)
        {
            float v = (float)atof(value);
            g_PcConfig.rtAoStrength = (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
        }
        else if (strcmp(key, "rt_ao_radius") == 0)
        {
            float v = (float)atof(value);
            g_PcConfig.rtAoRadius = (v < 8.0f) ? 8.0f : ((v > 2000.0f) ? 2000.0f : v);
        }
        else if (strcmp(key, "pbr_parallax_depth") == 0)
        {
            /* How deep a height map (_h.png) goes, in centimetres; 0 = off.
             * The renderer works in 1/256 m. */
            extern float g_PsyX_ParallaxDepth;
            float        v = (float)atof(value);
            g_PsyX_ParallaxDepth = ((v < 0.0f) ? 0.0f : ((v > 20.0f) ? 20.0f : v)) * 2.56f;
        }
        else if (strcmp(key, "rt_half_resolution") == 0)
        {
            g_PcConfig.rtHalfRes = atoi(value) ? 1 : 0;
        }
        else if (strcmp(key, "rt_shadow_samples") == 0)
        {
            int v = atoi(value);
            g_PcConfig.rtShadowSamples = (v < 1) ? 1 : ((v > 16) ? 16 : v);
        }
        else if (strcmp(key, "rt_shadow_softness") == 0)
        {
            float v = (float)atof(value);
            g_PcConfig.rtShadowSoftness = (v < 0.0f) ? 0.0f : ((v > 200.0f) ? 200.0f : v);
        }
        else if (strcmp(key, "fps_display") == 0)
        {
            int v = atoi(value);
            g_PcConfig.fpsDisplay = (v < 0) ? 0 : ((v > 4) ? 4 : v);
        }
        else if (strcmp(key, "minimap_corner") == 0)
        {
            int v = atoi(value);
            g_PcConfig.minimapCorner = (v < 0) ? 0 : ((v > 3) ? 3 : v);
        }
        else if (strcmp(key, "minimap_shape") == 0)
        {
            /* Deprecated: the shape now lives in `minimap` itself. Still read so
             * an existing config keeps the shape the player had. */
            g_PcConfig.minimapShape = (atoi(value) != 0);
            s_minimapShapeSeen = 1;
        }
        else if (strcmp(key, "config_version") == 0)
        {
            g_PcConfig.configVersion = atoi(value);
        }
        else if (strcmp(key, "minimap_opacity") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.0f)   v = 0.0f;
            if (v > 100.0f) v = 100.0f;
            g_PcConfig.minimapOpacity = v;
        }
        else if (strcmp(key, "disable_dpad_movement") == 0)
        {
            g_PcConfig.disableDpadMovement = (atoi(value) != 0);
        }
        else if (strcmp(key, "mouse_sensitivity") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.1f) v = 0.1f;
            if (v > 4.0f) v = 4.0f;
            g_PcConfig.mouseSensitivity = v;
        }
        else if (strcmp(key, "controller_sensitivity") == 0)
        {
            float v = (float)atof(value);
            if (v < 0.1f) v = 0.1f;
            if (v > 4.0f) v = 4.0f;
            g_PcConfig.controllerSensitivity = v;
        }
        else if (strcmp(key, "simple_mode") == 0)
        {
            g_PcConfig.simpleMode = (atoi(value) != 0);
            s_sawSimpleMode       = 1;
        }
        else if (strcmp(key, "simple_offered") == 0)
        {
            s_simpleOffered = (atoi(value) != 0);
        }
        else if (strcmp(key, "unlimited_enemies") == 0)
        {
            g_PcConfig.unlimitedEnemies = (atoi(value) != 0);
        }
        else if (strcmp(key, "randomizer") == 0)
        {
            g_PcConfig.randomizer = (atoi(value) != 0);
        }
        else if (strcmp(key, "discord_rich_presence") == 0)
        {
            g_PcConfig.discordRichPresence = (atoi(value) != 0);
        }
        else if (strcmp(key, "discord_app_id") == 0)
        {
            if (strlen(value) < sizeof(g_PcConfig.discordAppId))
            {
                strncpy(g_PcConfig.discordAppId, value, sizeof(g_PcConfig.discordAppId) - 1);
                g_PcConfig.discordAppId[sizeof(g_PcConfig.discordAppId) - 1] = '\0';
            }
        }
        else if (strcmp(key, "retroachievements") == 0)
        {
            g_PcConfig.retroAchievements = atoi(value) ? 1 : 0;
        }
        else if (strcmp(key, "ra_username") == 0)
        {
            if (strlen(value) < sizeof(g_PcConfig.raUsername))
            {
                strncpy(g_PcConfig.raUsername, value, sizeof(g_PcConfig.raUsername) - 1);
                g_PcConfig.raUsername[sizeof(g_PcConfig.raUsername) - 1] = '\0';
            }
        }
        else if (strcmp(key, "ra_token") == 0)
        {
            if (strlen(value) < sizeof(g_PcConfig.raToken))
            {
                strncpy(g_PcConfig.raToken, value, sizeof(g_PcConfig.raToken) - 1);
                g_PcConfig.raToken[sizeof(g_PcConfig.raToken) - 1] = '\0';
            }
        }
        else if (strcmp(key, "ra_spectator") == 0)
        {
            g_PcConfig.raSpectator = (atoi(value) != 0);
        }
        else if (strcmp(key, "ra_hash_override") == 0)
        {
            if (strlen(value) < sizeof(g_PcConfig.raHashOverride))
            {
                strncpy(g_PcConfig.raHashOverride, value,
                        sizeof(g_PcConfig.raHashOverride) - 1);
                g_PcConfig.raHashOverride[sizeof(g_PcConfig.raHashOverride) - 1] = '\0';
            }
        }
        else if (strcmp(key, "hd_font") == 0)
        {
            g_PcConfig.hdFont = atoi(value) != 0;
        }
        else if (strcmp(key, "builtin_hires") == 0)
        {
            g_PcConfig.builtinHires = atoi(value);
        }
        else if (strcmp(key, "hd_font_mod_asked") == 0)
        {
            g_PcConfig.hdFontModAsked = atoi(value) != 0;
        }
        else if (strcmp(key, "default_font") == 0)
        {
            if (strlen(value) < sizeof(g_PcConfig.defaultFont))
            {
                strncpy(g_PcConfig.defaultFont, value, sizeof(g_PcConfig.defaultFont) - 1);
                g_PcConfig.defaultFont[sizeof(g_PcConfig.defaultFont) - 1] = ' ';
            }
        }
        else if (strcmp(key, "ra_sfx") == 0)
        {
            if (strlen(value) < sizeof(g_PcConfig.raSfx))
            {
                strncpy(g_PcConfig.raSfx, value, sizeof(g_PcConfig.raSfx) - 1);
                g_PcConfig.raSfx[sizeof(g_PcConfig.raSfx) - 1] = '\0';
            }
        }
        else if (strcmp(key, "control_styles") == 0)
        {
            /* Game-owned registry list, published for the launcher's dropdown.
             * The game writes it on boot; it reads nothing back. Ignore. */
        }
        else if (strcmp(key, "map") == 0)
        {
            if (strlen(value) > 0 && strlen(value) < sizeof(g_PcConfig.mapName))
            {
                strncpy(g_PcConfig.mapName, value, sizeof(g_PcConfig.mapName) - 1);
                g_PcConfig.mapName[sizeof(g_PcConfig.mapName) - 1] = '\0';
            }
        }
        else if (strncmp(key, "chara_model_", 12) == 0)
        {
            extern void Pc_CharaSelect_ConfigKey(const char* name, const char* value);
            Pc_CharaSelect_ConfigKey(key + 12, value);
        }
        else if (Pc_GameOptions_ConfigKey(key, value))
        {
        }
        else if (strncmp(key, "launcher_", 9) == 0)
        {
            /* Launcher-managed keys (launcher_repo_url / _branch / _build) live in
             * this same config.cfg under the "## Launcher" section. The game owns
             * none of them — ignore silently so they don't hit the unknown-key
             * warning below. */
        }
        else
        {
            /* Control bindings. Per-scheme keys (key_*, pad_*, +_2) optionally
             * carry an "_altcam" suffix selecting the alternate-camera scheme;
             * without it they target classic. Global meta-binds (quicksave /
             * change_cam / swap_shoulder) have no scheme. Table-driven copy. */
            char base[64];
            ControlScheme* scheme = &g_PcConfig.classic;
            size_t klen = strlen(key);
            size_t bi;
            int matched = 0;
            const size_t suflen = 7; /* strlen("_altcam") */

            strncpy(base, key, sizeof(base) - 1);
            base[sizeof(base) - 1] = '\0';
            if (klen > suflen && strcmp(key + klen - suflen, "_altcam") == 0)
            {
                scheme = &g_PcConfig.altcam;
                base[klen - suflen] = '\0';
            }

            for (bi = 0; bi < sizeof(s_SchemeBinds) / sizeof(s_SchemeBinds[0]); bi++)
            {
                if (strcmp(base, s_SchemeBinds[bi].key) == 0)
                {
                    char* field = (char*)scheme + s_SchemeBinds[bi].off;
                    strncpy(field, value, 23);
                    field[23] = '\0';
                    matched = 1;
                    break;
                }
            }
            for (bi = 0; !matched && bi < sizeof(s_GlobalBinds) / sizeof(s_GlobalBinds[0]); bi++)
            {
                if (strcmp(key, s_GlobalBinds[bi].key) == 0)
                {
                    char* field = (char*)&g_PcConfig + s_GlobalBinds[bi].off;
                    strncpy(field, value, 23);
                    field[23] = '\0';
                    matched = 1;
                }
            }
            if (!matched)
                {
                    /* Not a game key and not a keybind: keep it for mods so a map
                     * DLL can read its own settings via Pc_ModConfig_Value. */
                    extern void Pc_ModConfig_Store(const char* k, const char* v);
                    Pc_ModConfig_Store(key, value);
                    fprintf(stderr, "[CONFIG] key '%s' kept for mods\n", key);
                }
        }
    }

    fclose(f);

    /* Configs from before flashlight_mode existed carry only the legacy
     * pp/shadows keys. pp+shadows was the pre-calibration per-pixel look, so
     * it maps to Modern + Shadows — those users keep the flashlight they had. */
    if (!s_sawFlashlightMode && g_PcConfig.perPixelFlashlight)
    {
        g_PcConfig.flashlightMode = g_PcConfig.flashlightShadows ? 3 : 2;
    }

    /* Before the shape folded into `minimap`, "on" was minimap=1 with the shape
     * in its own key. A bare 1 from such a config means "on, with whatever
     * minimap_shape said", so promote it to keep the player's shape. */
    if (s_minimapSeen && s_minimapShapeSeen &&
        g_PcConfig.minimap == 1 && g_PcConfig.minimapShape != 0)
    {
        g_PcConfig.minimap = 2;
    }

    /* psx_dither used to carry the dither flag AND the filtering mode in one
     * value, so the two could not be combined. Translate it into the pair when
     * the config has not been written by a build that knows them, and leave the
     * player's look exactly as it was. */
    if (g_PcConfig.psxDither >= 0 && !s_sawDitherKeys)
    {
        switch (g_PcConfig.psxDither)
        {
            case 1:  g_PcConfig.dithering = 1; g_PcConfig.textureFilter = 0; break;
            case 2:  g_PcConfig.dithering = 0; g_PcConfig.textureFilter = 1; break;
            case 3:  g_PcConfig.dithering = 0; g_PcConfig.textureFilter = 2; break;
            case 4:  g_PcConfig.dithering = 0; g_PcConfig.textureFilter = 3; break;
            case 5:  g_PcConfig.dithering = 0; g_PcConfig.textureFilter = 4; break;
            case 6:  g_PcConfig.dithering = 0; g_PcConfig.textureFilter = 5; break;
            case 7:  g_PcConfig.dithering = 0; g_PcConfig.textureFilter = 6; break;
            default: g_PcConfig.dithering = 0; g_PcConfig.textureFilter = 0; break;
        }
        SH_LOG("[CFG] psx_dither = %d migrated to dithering = %d, texture_filter = %d",
               g_PcConfig.psxDither, g_PcConfig.dithering, g_PcConfig.textureFilter);
    }

    /* Default migration: reapply a changed persisted DEFAULT to users still sitting
     * on the previous default, so an improved default reaches everyone on update
     * while a value the player deliberately set is left alone. Each step only fires
     * when the value still equals the OLD default; version-gated so it runs once,
     * then config_version is stamped forward and saved. Absent keys already loaded
     * as the new default, so only a persisted old value needs rewriting. Add a step
     * and bump PC_CONFIG_VERSION whenever a config-written default changes. */
    if (g_PcConfig.configVersion < PC_CONFIG_VERSION)
    {
        char vbuf[24];

        /* v1: vertical FOV default 1.0 -> 1.08 (DuckStation match). */
        if (g_PcConfig.configVersion < 1 &&
            g_PcConfig.worldVScale > 0.999f && g_PcConfig.worldVScale < 1.001f)
        {
            extern float g_PsxWorldVScale;
            g_PcConfig.worldVScale = 1.08f;
            g_PsxWorldVScale       = 1.08f;
            snprintf(vbuf, sizeof(vbuf), "%.2f", g_PcConfig.worldVScale);
            PcConfig_SaveKeyValue("world_vscale", vbuf);
        }

        /* v2: Simple aspect trim 0.98 -> 1.06, so Simple's default shape equals
         * Advanced's (hfov 1.00, vfov 1.08) again. The two diverged once vfov
         * moved to 1.08: a uniform zoom in Simple, a shape change in Advanced.
         * Inert while display_aspect = raw, but migrating it keeps the Control
         * Type toggle round-tripping 1.06 <-> 1.00 for that user too. */
        if (g_PcConfig.configVersion < 2 &&
            g_PcConfig.crtAspectTrim > 0.979f && g_PcConfig.crtAspectTrim < 0.981f)
        {
            extern float g_PsxCrtAspectTrim;
            g_PcConfig.crtAspectTrim = 1.06f;
            g_PsxCrtAspectTrim       = 1.06f;
            snprintf(vbuf, sizeof(vbuf), "%.2f", g_PcConfig.crtAspectTrim);
            PcConfig_SaveKeyValue("crt_aspect_trim", vbuf);
        }

        /* v3: menu_fps_unlock 1 -> 0. Every screen it covers counts cursor
         * movement and input repeat per FRAME, not per second, so a menu running
         * at the display rate moved them several times too fast (reported). The
         * PSX ran all of them on a single vblank. Anyone who wants the smoother
         * menus back sets the key again. */
        if (g_PcConfig.configVersion < 3 && g_PcConfig.menuFpsUnlock == 1)
        {
            g_PcConfig.menuFpsUnlock = 0;
            PcConfig_SaveKeyValue("menu_fps_unlock", "0");
        }

#if defined(SH_IOS) || defined(__ANDROID__)
        /* v4 (mobile only): allow_loose_files 0 -> 1. Every install before this
         * staged a config.cfg with the desktop value written into it, so the new
         * code default alone would never reach them. Desktop keeps 0 on purpose
         * (see the default above), so the step is compiled out there and a
         * desktop config is only stamped forward. */
        if (g_PcConfig.configVersion < 4 && g_PcConfig.allowLooseFiles == 0)
        {
            g_PcConfig.allowLooseFiles = 1;
            PcConfig_SaveKeyValue("allow_loose_files", "1");
        }

        /* v5 (mobile only): fps_cap 30 -> 60, same reasoning as the default
         * above. Only a config still on 30 moves; 0 (uncapped), 120 and 240 are
         * kept as chosen. */
        if (g_PcConfig.configVersion < 5 && g_PcConfig.fpsCap == 30)
        {
            g_PcConfig.fpsCap = 60;
            PcConfig_SaveKeyValue("fps_cap", "60");
        }
#endif

        /* v6: the controller gets Reload on the right shoulder and Quick Turn on
         * the left by default. Only a slot still unbound is filled, so a pad
         * bind the player chose for either action stays. (v4 and v5 are the
         * mobile branches' steps; a desktop config just stamps past them.) */
        if (g_PcConfig.configVersion < 6)
        {
            static const struct { const char* key; size_t off; const char* value; } pad[2] = {
                { "pad_reload",     offsetof(ControlScheme, padReload),    "rightshoulder" },
                { "pad_quick_turn", offsetof(ControlScheme, padQuickTurn), "leftshoulder"  },
            };
            ControlScheme* schemes[2] = { &g_PcConfig.classic, &g_PcConfig.altcam };
            int i, s;

            for (s = 0; s < 2; s++)
            {
                for (i = 0; i < 2; i++)
                {
                    char* slot = (char*)schemes[s] + pad[i].off;
                    char  fullKey[40];

                    if (slot[0] != '\0' && strcmp(slot, "NONE") != 0)
                        continue;
                    snprintf(slot, 24, "%s", pad[i].value);
                    snprintf(fullKey, sizeof(fullKey), "%s%s", pad[i].key, s ? "_altcam" : "");
                    PcConfig_SaveKeyValue(fullKey, pad[i].value);
                }
            }
        }

        /* v7: Escape leaves Exit Game (a warm reset in play) and becomes the
         * second Pause key; Dark Harry is off unless asked for. A config that
         * moved or unbound Exit Game was set by its player and keeps both its
         * exit bind and its pause keys. */
        if (g_PcConfig.configVersion < 7)
        {
            if (strcmp(g_PcConfig.keyExitGame, "Escape") == 0 || strcmp(g_PcConfig.keyExitGame, "escape") == 0)
            {
                ControlScheme* schemes[2] = { &g_PcConfig.classic, &g_PcConfig.altcam };
                int            s;

                snprintf(g_PcConfig.keyExitGame, sizeof(g_PcConfig.keyExitGame), "NONE");
                PcConfig_SaveKeyValue("key_exit_game", "NONE");
                for (s = 0; s < 2; s++)
                {
                    char* slot = schemes[s]->keyStart2;
                    if (slot[0] != '\0' && strcmp(slot, "NONE") != 0)
                        continue;
                    snprintf(slot, 24, "Escape");
                    PcConfig_SaveKeyValue(s ? "key_start_2_altcam" : "key_start_2", "Escape");
                }
            }
            if (g_PcConfig.darkHarry == 1)
            {
                g_PcConfig.darkHarry = 0;
                PcConfig_SaveKeyValue("dark_harry", "0");
            }
        }

        /* v9: culling on by default (disable_culling 1 -> 0). It only drops what
         * lies outside the picture, and the draw calls it saves are the biggest
         * frame-rate win on an Xbox One, a phone or a weak PC. */
        if (g_PcConfig.configVersion < 9 && g_PcConfig.disableCulling)
        {
            g_PcConfig.disableCulling = 0;
            PcConfig_SaveKeyValue("disable_culling", "0");
        }

        /* v8 (builds with no launcher): a config that has never been through
         * this block is a new player's; they start on a preset. */
        if (PC_SIMPLE_IN_GAME_ONLY && g_PcConfig.configVersion == 0)
            PcConfig_SimpleNewPlayer();

        g_PcConfig.configVersion = PC_CONFIG_VERSION;
        snprintf(vbuf, sizeof(vbuf), "%d", g_PcConfig.configVersion);
        PcConfig_SaveKeyValue("config_version", vbuf);
    }

    /* Asked on every start until it has been shown once, so quitting before
     * reaching the game does not lose it. A config that names the mode has
     * already been set by its player. */
    if (PC_SIMPLE_IN_GAME_ONLY && !s_sawSimpleMode && !s_simpleOffered)
        g_PcSimpleOfferPending = 1;

    fprintf(stderr, "[CONFIG] Resolution: %dx%d, Fullscreen: %d, DisableCulling: %d, Map: %s\n",
            g_PcConfig.windowWidth, g_PcConfig.windowHeight,
            g_PcConfig.fullscreen, g_PcConfig.disableCulling, g_PcConfig.mapName);
}

/* ---- quality presets (simple mode) ----
 * The launcher has the same table (Form1.Simple.cs): keep the two alike. */

int g_PcSimpleOfferPending = 0;

void PcConfig_SimpleOfferShown(void)
{
    g_PcSimpleOfferPending = 0;
    s_simpleOffered        = 1;
    PcConfig_SaveKeyValue("simple_offered", "1");
}

/* 1 on an Xbox console. Its CPU is what limits the frame there: the draw
 * calls a frame submits cost it several times what they cost a desktop. */
static int PcConfig_IsXbox(void)
{
#if defined(SH_UWP)
    extern int Uwp_IsXbox(void);
    return Uwp_IsXbox();
#else
    return 0;
#endif
}

/* A player with no settings of their own yet starts in simple mode on
 * Enhanced: Normal, or on Low Spec on an Xbox. */
static void PcConfig_SimpleNewPlayer(void)
{
    g_PcConfig.simpleMode = 1;
    s_sawSimpleMode       = 1;
    s_simpleOffered       = 1;
    PcConfig_SaveKeyValue("simple_mode", "1");
    PcConfig_SaveKeyValue("simple_offered", "1");
    PcConfig_SimplePresetApply(PcConfig_IsXbox() ? PC_SIMPLE_LOW : PC_SIMPLE_NORMAL);
}

/* hero: -1 = the preset leaves Hero Light alone. */
/* rt: 0 = no ray tracing, else its level, with rtHalf, rtRays (shadow), rtAoRays
 * and rtGi (bounce rays, 0 = no bounce light). */
typedef struct { int native, vsync, fps, filter, msaa, pgxp, flash, shadow, decals, town, preload, pplight, charaPp, hero, rt, rtHalf, rtRays, rtAoRays, rtGi; float fog; } SimplePreset;

static void PcConfig_SimplePresetValues(int p, SimplePreset* v)
{
    const s_PcConfig* d = &s_PcConfigDefaults;
    /* An RT preset is one of the ordinary ones with ray tracing on: half
     * size and few rays on Normal, the full picture above it. */
    const int rt = (p == PC_SIMPLE_RT_NORMAL) ? 1 : ((p == PC_SIMPLE_RT_HIGH) ? 2 : ((p == PC_SIMPLE_RT_ULTRA) ? 3 : 0));
    /* Bounce light from High up: it costs about as much again as the
     * occlusion, and Normal traces at half size to save exactly that. */
    static const struct { int half, rays, aoRays, gi; } rtq[4] = { { 0, 4, 4, 0 }, { 1, 2, 3, 0 }, { 0, 4, 4, 2 }, { 0, 8, 8, 4 } };

    if (rt == 1) p = PC_SIMPLE_NORMAL;
    if (rt == 2) p = PC_SIMPLE_HIGH;
    if (rt == 3) p = PC_SIMPLE_ULTRA;
    v->rt       = rt;
    v->rtHalf   = rtq[rt].half;
    v->rtRays   = rtq[rt].rays;
    v->rtAoRays = rtq[rt].aoRays;
    v->rtGi     = rtq[rt].gi;

    /* Per-pixel lighting from Normal up; add-on characters per vertex below
     * Normal, so they match the stock cast; Hero Light only matters to
     * characters lit per pixel, and is set where the presets say so. */
    v->pplight = (p >= PC_SIMPLE_NORMAL);
    v->charaPp = (p >= PC_SIMPLE_NORMAL);
    v->hero    = (p >= PC_SIMPLE_HIGH) ? 2 : -1;

    /* The whole map loaded up front: every preset where there is the memory
     * for it; on a phone or in a browser only from Normal up. */
    v->preload = PC_SIMPLE_IN_GAME_ONLY ? (p >= PC_SIMPLE_NORMAL) : 1;
    /* Ultra thins the fog and draws the whole town through it. */
    v->town = (p >= PC_SIMPLE_ULTRA);
    v->fog  = v->town ? 0.95f : d->fogStrength;

    if (p == PC_SIMPLE_ORIGINAL)
    {
        v->native = 1;                 v->vsync  = d->vsync;         v->fps    = d->fpsCap;
        v->filter = d->textureFilter;  v->msaa   = 0;                v->pgxp   = d->usePgxp;
        v->flash  = 0;                 v->shadow = d->shadowMapSize; v->decals = d->bulletDecals;
    }
    else
    {
        static const struct { int filter, msaa, flash, shadow; } q[PC_SIMPLE_ULTRA + 1] = {
            { 0, 0, 0, 1024 },
            { 1, 0, 0, 512  },   /* Low Spec: bilinear, classic flashlight */
            { 4, 2, 1, 2048 },   /* Normal: 4x anisotropic, classic + shadows */
            { 5, 4, 3, 4096 },   /* High: 8x anisotropic, modern + shadows */
            { 6, 8, 3, 8192 },   /* Ultra: 16x anisotropic */
        };
        v->native = 0;           v->vsync  = 1;           v->fps    = 0;
        v->filter = q[p].filter; v->msaa   = q[p].msaa;   v->pgxp   = 1;
        v->flash  = q[p].flash;  v->shadow = q[p].shadow; v->decals = 1;
        if (v->shadow > PC_SHADOW_MAP_MAX)
            v->shadow = PC_SHADOW_MAP_MAX;
        /* PGXP splits the world into about half as many draw calls again,
         * which took an Xbox One from 30 fps to 20: Low Spec goes without. */
        if (p == PC_SIMPLE_LOW)
            v->pgxp = 0;
    }
}

/* What a preset sets the render scale to: Low Spec renders a 1080p display at
 * 0.7, everything else at the full size. -1 = the display is not known yet
 * (video is not up), and the caller leaves the scale for later. */
static float PcConfig_SimplePresetScale(int p)
{
    SDL_DisplayMode dm;

    if (p != PC_SIMPLE_LOW)
        return 1.0f;
    if (!SDL_WasInit(SDL_INIT_VIDEO) || SDL_GetDesktopDisplayMode(0, &dm) != 0 || dm.h <= 0)
        return -1.0f;
    return dm.h == 1080 ? 0.7f : 1.0f;
}

static int s_presetScalePending = -1; /* the preset whose scale waits for the display */

static void PcConfig_SimpleSetScale(float scale)
{
    extern float g_cfg_renderScale;
    char         buf[16];

    g_PcConfig.renderScale = scale;
    g_cfg_renderScale      = scale;
    snprintf(buf, sizeof(buf), "%.2f", scale);
    PcConfig_SaveKeyValue("render_scale", buf);
}

void PcConfig_SimpleAfterVideo(void)
{
    float scale;

    if (s_presetScalePending < 0)
        return;
    scale = PcConfig_SimplePresetScale(s_presetScalePending);
    s_presetScalePending = -1;
    if (scale > 0.0f)
        PcConfig_SimpleSetScale(scale);
}

int PcConfig_SimplePresetDetect(void)
{
    int p;

    /* The post effect, the tone map, the render scale and culling are the
     * player's to set under any preset. */
    for (p = 0; p < PC_SIMPLE_COUNT; p++)
    {
        SimplePreset v;
        PcConfig_SimplePresetValues(p, &v);
        /* The render size is the Resolution row's: a preset sets it when it
         * is picked, and the player may change it without leaving the preset. */
        if (g_PcConfig.vsync != v.vsync ||
            g_PcConfig.fpsCap != v.fps || g_PcConfig.textureFilter != v.filter ||
            g_PcConfig.msaaSamples != v.msaa || g_PcConfig.usePgxp != v.pgxp ||
            g_PcConfig.flashlightMode != v.flash || g_PcConfig.shadowMapSize != v.shadow ||
            g_PcConfig.bulletDecals != v.decals || (g_PcConfig.preloadChunks != 0) != v.preload ||
            g_PcConfig.fogStrength > v.fog + 0.005f || g_PcConfig.fogStrength < v.fog - 0.005f ||
            (v.town && (!g_PcConfig.worldVisibility || !g_PcConfig.wholeMapExteriors)) ||
            (g_PcConfig.perPixelLighting != 0) != v.pplight || (g_PcConfig.charaPerPixelLight != 0) != v.charaPp ||
            (v.hero >= 0 && g_PcConfig.heroLight != v.hero) ||
            (g_PcConfig.rtShadows != 0) != (v.rt != 0) || (g_PcConfig.rtReflections != 0) != (v.rt != 0) ||
            (g_PcConfig.rtAo != 0) != (v.rt != 0) || (g_PcConfig.rtGi != 0) != (v.rtGi != 0))
        {
            continue;
        }
        /* How the tracer works matters only where it is on. */
        if (v.rt != 0 && ((g_PcConfig.rtHalfRes != 0) != v.rtHalf || g_PcConfig.rtShadowSamples != v.rtRays ||
                          g_PcConfig.rtAoSamples != v.rtAoRays))
            continue;
        if (v.rtGi != 0 && g_PcConfig.rtGiSamples != v.rtGi)
            continue;
        /* Menus Only pillarboxing is part of the enhanced presets alone. */
        /* On a phone the picture's shape is the Aspect Ratio row's, under any
         * preset. */
        if (p != PC_SIMPLE_ORIGINAL &&
            ((!PC_SIMPLE_KEEPS_SIZE && g_PcConfig.widescreenMode != 1) || g_PcConfig.menuPillarbox != 1))
            continue;
        return p;
    }
    return PC_SIMPLE_CUSTOM;
}

void PcConfig_SimplePresetApply(int p)
{
    const s_PcConfig* d = &s_PcConfigDefaults;
    SimplePreset      v;
    const char*       keys[36];
    const char*       vals[36];
    char              buf[36][16];
    int               n = 0;
    float             scale;

    if (p < 0 || p >= PC_SIMPLE_COUNT)
        return;
    PcConfig_SimplePresetValues(p, &v);
    const int wasOriginal = (PcConfig_SimplePresetDetect() == PC_SIMPLE_ORIGINAL);

    g_PcConfig.perPixelLighting   = v.pplight;
    g_PcConfig.charaPerPixelLight = v.charaPp;
    if (v.hero >= 0)
        g_PcConfig.heroLight = v.hero;

    /* The render scale stays the player's to change after; picking a preset
     * sets it, as picking one sets the resolution. */
    scale = PC_SIMPLE_KEEPS_SIZE ? 0.0f : PcConfig_SimplePresetScale(p);
    s_presetScalePending = -1;
    if (scale > 0.0f)
        PcConfig_SimpleSetScale(scale);
    else if (scale < 0.0f)
        s_presetScalePending = p;

    if (!PC_SIMPLE_KEEPS_SIZE)
        g_PcConfig.nativeResolution = v.native;
    g_PcConfig.vsync              = v.vsync;
    g_PcConfig.fpsCap             = v.fps;
    g_PcConfig.textureFilter      = v.filter;
    g_PcConfig.msaaSamples        = v.msaa;
    g_PcConfig.usePgxp            = v.pgxp;
    g_PcConfig.flashlightMode     = v.flash;
    g_PcConfig.perPixelFlashlight = (v.flash != 0);
    g_PcConfig.flashlightShadows  = (v.flash == 1 || v.flash == 3);
    g_PcConfig.shadowMapSize      = v.shadow;
    g_PcConfig.bulletDecals       = v.decals;
    g_PcConfig.rtShadows          = (v.rt != 0);
    g_PcConfig.rtReflections      = (v.rt != 0);
    g_PcConfig.rtAo               = (v.rt != 0);
    /* The bounce's strength is the player's to set; the preset leaves it. */
    g_PcConfig.rtGi               = (v.rtGi != 0);
    if (v.rtGi != 0)
        g_PcConfig.rtGiSamples    = v.rtGi;
    if (v.rt != 0)
    {
        g_PcConfig.rtHalfRes       = v.rtHalf;
        g_PcConfig.rtShadowSamples = v.rtRays;
        g_PcConfig.rtAoSamples     = v.rtAoRays;
    }
    /* Culling on in every preset: what it drops lies outside the picture (its
     * screen-edge bound follows the real aspect ratio, with a margin), and the
     * draw calls it saves are most of a frame on an Xbox One or a phone. */
    g_PcConfig.disableCulling     = 0;
    g_PcConfig.preloadChunks      = v.preload;
    g_PcConfig.fogStrength        = v.fog;
    g_PcConfig.wholeMapExteriors  = v.town ? 1 : d->wholeMapExteriors;
    if (v.town)
        g_PcConfig.worldVisibility = 1;
    if (PC_SIMPLE_KEEPS_SIZE)
    {
        /* A phone has no resolution to give Original, so Original gets the
         * PSX's 4:3 picture instead. Leaving Original gives the screen back;
         * between the other presets the shape stays as the player set it. */
        if (p == PC_SIMPLE_ORIGINAL)
            g_PcConfig.widescreenMode = 0;
        else if (wasOriginal)
            g_PcConfig.widescreenMode = 1;
        if (p != PC_SIMPLE_ORIGINAL)
            g_PcConfig.menuPillarbox = 1;
    }
    else if (p != PC_SIMPLE_ORIGINAL)
    {
        g_PcConfig.widescreenMode = 1;
        g_PcConfig.menuPillarbox  = 1;
    }

#define PRESET_KEY(k, value) \
    do { snprintf(buf[n], sizeof(buf[n]), "%d", (int)(value)); keys[n] = (k); vals[n] = buf[n]; n++; } while (0)
    if (!PC_SIMPLE_KEEPS_SIZE)
        PRESET_KEY("native_resolution", g_PcConfig.nativeResolution);
    PRESET_KEY("vsync",                g_PcConfig.vsync);
    PRESET_KEY("fps_cap",              g_PcConfig.fpsCap);
    PRESET_KEY("texture_filter",       g_PcConfig.textureFilter);
    PRESET_KEY("msaa",                 g_PcConfig.msaaSamples);
    PRESET_KEY("use_pgxp",             g_PcConfig.usePgxp);
    PRESET_KEY("flashlight_mode",      g_PcConfig.flashlightMode);
    PRESET_KEY("per_pixel_flashlight", g_PcConfig.perPixelFlashlight);
    PRESET_KEY("flashlight_shadows",   g_PcConfig.flashlightShadows);
    PRESET_KEY("shadow_resolution",    g_PcConfig.shadowMapSize);
    PRESET_KEY("bullet_decals",        g_PcConfig.bulletDecals);
    PRESET_KEY("rt_shadows",           g_PcConfig.rtShadows);
    PRESET_KEY("rt_reflections",       g_PcConfig.rtReflections);
    PRESET_KEY("rt_ao",                g_PcConfig.rtAo);
    PRESET_KEY("rt_gi",                g_PcConfig.rtGi);
    if (v.rtGi != 0)
        PRESET_KEY("rt_gi_samples",    g_PcConfig.rtGiSamples);
    if (v.rt != 0)
    {
        PRESET_KEY("rt_half_resolution", g_PcConfig.rtHalfRes);
        PRESET_KEY("rt_shadow_samples",  g_PcConfig.rtShadowSamples);
        PRESET_KEY("rt_ao_samples",      g_PcConfig.rtAoSamples);
    }
    PRESET_KEY("disable_culling",      g_PcConfig.disableCulling);
    PRESET_KEY("preload_chunks",       g_PcConfig.preloadChunks);
    PRESET_KEY("whole_map_exteriors",  g_PcConfig.wholeMapExteriors);
    PRESET_KEY("per_pixel_lighting",   g_PcConfig.perPixelLighting);
    PRESET_KEY("chara_per_pixel_light", g_PcConfig.charaPerPixelLight);
    if (v.hero >= 0)
        PRESET_KEY("hero_light",       g_PcConfig.heroLight);
    if (v.town)
        PRESET_KEY("world_visibility", 1);
    if (p != PC_SIMPLE_ORIGINAL || PC_SIMPLE_KEEPS_SIZE)
        PRESET_KEY("widescreen_mode", g_PcConfig.widescreenMode);
    if (p != PC_SIMPLE_ORIGINAL)
        PRESET_KEY("menu_pillarbox",  1);
#undef PRESET_KEY
    snprintf(buf[n], sizeof(buf[n]), "%.2f", g_PcConfig.fogStrength);
    keys[n] = "fog_strength";
    vals[n] = buf[n];
    n++;
    /* Ray tracing runs beside the native OpenGL renderer only; the other
     * backends would leave the preset without the thing it is named for.
     * Takes effect at the next start, as any renderer change does. */
    if (v.rt)
    {
        keys[n] = "renderer";
        vals[n] = "gl";
        n++;
    }
    PcConfig_SaveKeyValues(keys, vals, n);
}

/* Rewrite (or append) a single `key = value` line in the loaded config file,
 * preserving every other line and comment. */
/* Echo the config file as it was actually read, so a user-submitted log says
 * what the run was configured with instead of us guessing. Dumps the raw lines
 * rather than the parsed struct on purpose: it costs nothing to maintain as
 * keys come and go, and it also shows keys we do NOT parse, which is how a
 * typo in someone's config becomes visible instead of silently doing nothing.
 * ra_token is redacted -- logs get posted in public issues. */
void PcConfig_LogEffective(const char* path)
{
    FILE* f = fopen(path, "r");
    char  line[512];
    int   n = 0;

    if (f == NULL)
    {
        SH_DBG("[CFG] %s not found -- every setting is at its compiled-in default", path);
        return;
    }

    SH_DBG("[CFG] ---- %s ----", path);
    while (fgets(line, sizeof(line), f) != NULL)
    {
        char* p = line;
        char* e;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '\r' ||
            *p == '\n' || *p == '\0')
            continue;
        e = p + strlen(p);
        while (e > p && (e[-1] == '\r' || e[-1] == '\n' ||
                         e[-1] == ' ' || e[-1] == '\t'))
            *--e = '\0';
        if (*p == '\0')
            continue;
        if (strncmp(p, "ra_token", 8) == 0)
            SH_DBG("[CFG] ra_token = <redacted>");
        else
            SH_DBG("[CFG] %s", p);
        n++;
    }
    fclose(f);
    SH_DBG("[CFG] ---- %d setting(s) ----", n);
}

/* The whole file, one malloc'd string per line (newline kept). No line cap: a
 * fixed array silently dropped every line past it on each save, and the
 * launcher appends its new keys at the end, so those were the first lost. */
static char** PcConfig_ReadLines(int* outCount)
{
    FILE*  f = fopen(s_configPath, "r");
    char** lines = NULL;
    int    n = 0, cap = 0;
    char   chunk[512];
    char*  cur = NULL;
    size_t curLen = 0;

    *outCount = 0;
    if (!f)
        return NULL;
    while (fgets(chunk, sizeof(chunk), f))
    {
        size_t cl    = strlen(chunk);
        char*  grown = (char*)realloc(cur, curLen + cl + 1);
        if (!grown)
            break;
        cur = grown;
        memcpy(cur + curLen, chunk, cl + 1);
        curLen += cl;
        if (cl > 0 && chunk[cl - 1] != '\n' && !feof(f))
            continue;
        if (n == cap)
        {
            int    ncap = cap ? cap * 2 : 1024;
            char** more = (char**)realloc(lines, sizeof(char*) * (size_t)ncap);
            if (!more)
                break;
            lines = more;
            cap   = ncap;
        }
        lines[n++] = cur;
        cur        = NULL;
        curLen     = 0;
    }
    if (cur && n < cap)
        lines[n++] = cur;
    else
        free(cur);
    fclose(f);
    if (lines == NULL)
        lines = (char**)malloc(sizeof(char*));
    *outCount = n;
    return lines;
}

static void PcConfig_FreeLines(char** lines, int n)
{
    int i;
    for (i = 0; i < n; i++)
        free(lines[i]);
    free(lines);
}

void PcConfig_SaveKeyValues(const char* const* keys, const char* const* values, int count)
{
    static char found[256];
    char**      lines;
    int         n = 0;
    int         i, k;
    FILE*       f;

    if (keys == NULL || values == NULL || count <= 0)
        return;
    if (count > (int)sizeof(found))
        count = (int)sizeof(found);
    memset(found, 0, (size_t)count);

    lines = PcConfig_ReadLines(&n);
    if (!lines)
        return;

    for (i = 0; i < n; i++)
    {
        char*  p = lines[i];
        char   key[64] = {0};
        char*  eq;
        size_t kl;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';') continue;
        eq = strchr(p, '=');
        if (!eq) continue;
        kl = (size_t)(eq - p);
        if (kl >= sizeof(key)) kl = sizeof(key) - 1;
        strncpy(key, p, kl);
        key[kl] = '\0';
        TrimWhitespace(key);
        /* Every copy of a duplicated key is rewritten: the loader keeps the
         * LAST one, so updating only the first lost the edit. */
        for (k = 0; k < count; k++)
        {
            if (keys[k] != NULL && values[k] != NULL && strcmp(key, keys[k]) == 0)
            {
                size_t need = strlen(keys[k]) + strlen(values[k]) + 5;
                char*  line = (char*)malloc(need);
                if (line)
                {
                    snprintf(line, need, "%s = %s\n", keys[k], values[k]);
                    free(lines[i]);
                    lines[i] = line;
                }
                found[k] = 1;
                break;
            }
        }
    }

    f = fopen(s_configPath, "w");
    if (f)
    {
        for (i = 0; i < n; i++)
            fputs(lines[i], f);
        for (k = 0; k < count; k++)
        {
            if (!found[k] && keys[k] != NULL && keys[k][0] != '\0' && values[k] != NULL)
                fprintf(f, "%s = %s\n", keys[k], values[k]);
        }
        fclose(f);
    }
    PcConfig_FreeLines(lines, n);
}

/* Custom key binds are not key = value lines, so they get their own writer:
 * drop every existing bind line and its header, then re-append the section.
 * They are written exactly as typed so a bind set can be copied out of the
 * file, pasted into a message, and pasted back. */
void PcConfig_SaveBindLines(const char* const* lines, int count)
{
    char** buf;
    int    total = 0;
    int    n = 0;
    int    i;
    FILE*  f;

    buf = PcConfig_ReadLines(&total);
    if (!buf)
        return;
    for (i = 0; i < total; i++)
    {
        char* p = buf[i];
        while (*p == 0x20 || *p == 0x09) p++;
        if (strncmp(p, "bind ", 5) == 0 || strncmp(p, "BIND ", 5) == 0 ||
            strncmp(p, "# --- Custom key binds", 22) == 0)
        {
            free(buf[i]);
            continue;
        }
        buf[n++] = buf[i];
    }

    /* Trim trailing blank lines so the section does not drift down the file
     * every time it is rewritten. */
    while (n > 0)
    {
        char* p = buf[n - 1];
        while (*p == 0x20 || *p == 0x09 || *p == 0x0D || *p == 0x0A) p++;
        if (*p != 0)
            break;
        free(buf[--n]);
    }

    f = fopen(s_configPath, "w");
    if (!f)
    {
        PcConfig_FreeLines(buf, n);
        return;
    }
    for (i = 0; i < n; i++)
        fputs(buf[i], f);
    if (count > 0)
    {
        fputs("\n# --- Custom key binds (console: bind / unbind / unbindall) ---\n", f);
        for (i = 0; i < count; i++)
        {
            if (lines[i] != NULL && lines[i][0] != 0)
                fprintf(f, "%s\n", lines[i]);
        }
    }
    fclose(f);
    PcConfig_FreeLines(buf, n);
}

void PcConfig_SaveKeyValue(const char* cfgKey, const char* cfgValue)
{
    if (cfgKey == NULL || cfgKey[0] == '\0' || cfgValue == NULL)
        return;
    PcConfig_SaveKeyValues(&cfgKey, &cfgValue, 1);
}

void PcConfig_ApplyXaVolume(float norm)
{
    char buf[16];
    if (norm < 0.0f) norm = 0.0f;
    if (norm > 1.0f) norm = 1.0f;
    g_PcConfig.xaVolume = norm;
    XaPlayer_SetMasterVolume(norm); /* sets g_PcXaVolume + live source gain */
    snprintf(buf, sizeof(buf), "%.3f", norm);
    PcConfig_SaveKeyValue("xa_volume", buf);
}

/* Rewrite the `map = ...` line. Used by the in-game map-cycle debug keys so the
 * choice persists to the next New Game / launch. */
void PcConfig_SaveMapName(const char* mapName)
{
    if (mapName == NULL || mapName[0] == '\0')
        return;
    PcConfig_SaveKeyValue("map", mapName);
}


/* The controller-configuration screen displays these; nothing writes through
 * them. The pad D-pad is movement owned by PsyCross, not a bindable scheme
 * field, so those bits return "". */
const char* PcConfig_BindName(unsigned short btnFlag, int device, int scheme, int slot)
{
    const ControlScheme* s = (scheme != 0) ? &g_PcConfig.altcam : &g_PcConfig.classic;
    const char*          v = NULL;

#define PICK(BTN)                                                                  \
    (device != 0 ? (slot != 0 ? s->pad##BTN##2 : s->pad##BTN)                      \
                 : (slot != 0 ? s->key##BTN##2 : s->key##BTN))

    switch (btnFlag)
    {
        case 1u << 0:  v = PICK(Select);   break;
        case 1u << 1:  v = PICK(L3);       break;
        case 1u << 2:  v = PICK(R3);       break;
        case 1u << 3:  v = PICK(Start);    break;
        case 1u << 8:  v = PICK(L2);       break;
        case 1u << 9:  v = PICK(R2);       break;
        case 1u << 10: v = PICK(L1);       break;
        case 1u << 11: v = PICK(R1);       break;
        case 1u << 12: v = PICK(Triangle); break;
        case 1u << 13: v = PICK(Circle);   break;
        case 1u << 14: v = PICK(Cross);    break;
        case 1u << 15: v = PICK(Square);   break;
        default:       return "";
    }

#undef PICK

    if (v == NULL || v[0] == '\0' || strcmp(v, "NONE") == 0)
        return "";

    return v;
}

int g_PcBindsGen = 0;

static char* PcConfig_BindFieldIn(s_PcConfig* cfg, const char* key, int scheme, int* outPerScheme)
{
    size_t i;

    if (outPerScheme) *outPerScheme = 0;
    if (key == NULL)
        return NULL;
    for (i = 0; i < sizeof(s_SchemeBinds) / sizeof(s_SchemeBinds[0]); i++)
    {
        if (strcmp(key, s_SchemeBinds[i].key) == 0)
        {
            ControlScheme* sc = (scheme != 0) ? &cfg->altcam : &cfg->classic;
            if (outPerScheme) *outPerScheme = 1;
            return (char*)sc + s_SchemeBinds[i].off;
        }
    }
    for (i = 0; i < sizeof(s_GlobalBinds) / sizeof(s_GlobalBinds[0]); i++)
    {
        if (strcmp(key, s_GlobalBinds[i].key) == 0)
            return (char*)cfg + s_GlobalBinds[i].off;
    }
    return NULL;
}

char* PcConfig_BindField(const char* key, int scheme, int* outPerScheme)
{
    return PcConfig_BindFieldIn(&g_PcConfig, key, scheme, outPerScheme);
}

const char* PcConfig_BindDefault(const char* key, int scheme)
{
    const char* v;

    if (!s_defaultsCaptured) { s_PcConfigDefaults = g_PcConfig; s_defaultsCaptured = 1; }
    v = PcConfig_BindFieldIn(&s_PcConfigDefaults, key, scheme, NULL);
    return v ? v : "";
}

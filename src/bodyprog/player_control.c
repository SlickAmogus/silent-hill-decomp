#include "game.h"
#include "inline_no_dmpsx.h"

#include <psyq/libapi.h>
#include <psyq/libgte.h>
#include <psyq/strings.h>

#ifdef SH_PC_PORT
#include <stdio.h>
#include <signal.h>
#include <setjmp.h>
#include <math.h>
#include "sh_log.h"

/* Each of these is called earlier in this file than it is defined. Without a
 * prototype the call creates an implicit `int f()` declaration that then
 * conflicts with the real definition -- GCC tolerates that, Clang (the Android
 * NDK compiler) rejects it. */
void func_8007C0D8(s_SubCharacter* player, s_PlayerExtra* extra, GsCOORDINATE2* coords);

static jmp_buf s_PlayerCrashJmp;
static volatile sig_atomic_t s_PlayerCrashGuardActive = 0;
extern int g_DebugNoWallCollision;
extern int g_DebugNoFloorCollision;
extern int g_DebugThirdPersonCam;
extern int g_DebugAnimKfView;
extern int g_DebugAnimKf;
extern int g_DebugAnimKfMax;
extern int g_DebugAnimPlaying;   /* 1 = loop the selected keyframe range instead of freezing on one frame */
extern int g_DebugAnimKfStart;   /* selected loop range start (absolute keyframe) */
extern int g_DebugAnimKfEnd;     /* selected loop range end (absolute keyframe) */
extern s32 g_DebugAnimRate;      /* loop playback rate (q19_12 keyframes/sec @30fps) */
extern int g_DebugViewNpcSlot;   /* keyframe viewer target: -1 = Harry, else g_SysWork.npcs[] slot */
extern int g_DebugAnimPlayGen;   /* bumped on each play (re)start so the loop cursor re-seeds */
extern s32 g_TpsCamYaw;
extern const unsigned char* g_sdlKeyboardState;
/* Fixed (classic) camera world pose. The 2D screen-relative control path takes
 * "into the screen" from the camera's OWN look yaw (vwGetViewAngle -> worldang.vy);
 * the position is only used to spot a hard cut. */
extern void vwGetViewPosition(VECTOR3* pos);
extern void vwGetViewAngle(SVECTOR* ang);
#include <SDL_scancode.h>
#include <SDL_mouse.h>
#include <SDL_timer.h>

/* Whether a movement control of the alternate cameras is held: Move, Turn or
 * Sidestep as bound, or the left stick. */
int Pc_AltCamMoveInput(void)
{
    const s_ControllerConfig* cfg = &g_GameWorkPtr->config.controllerConfig;

    return (g_Controller0->heldBtnFlags &
            (ControllerFlag_LStickUp   | ControllerFlag_LStickDown  |
             ControllerFlag_LStickLeft | ControllerFlag_LStickRight |
             ControllerFlag_DpadUp     | ControllerFlag_DpadDown    |
             ControllerFlag_DpadLeft   | ControllerFlag_DpadRight   |
             cfg->stepLeft | cfg->stepRight)) != 0;
}

/* OTS/TPS free-aim: the user-verified gun-forward "ready" pose, an absolute
 * keyframe in Harry's shared pool that holds correctly for EVERY ranged weapon.
 * The aim is held here (Unk34 would otherwise play backward and drift to ~580);
 * the shot plays the recoil (Unk30, 594-604 forward) from here. */
#define PC_AIM_HOLD_KF 591

/* OTS/TPS forward + strafe RUN speed target (q19_12 world units/30fps-frame),
 * faster than the classic Q12(3.0). Used for both the forward run (D_800C4550)
 * and the run-strafe so left/right run at the SAME speed as forward. */
#define PC_OTS_RUN_SPEED Q12(4.5f)

/* The authored PSX run speeds, mirrored from GET_MOVE_SPEED in
 * Player_LowerBodyUpdate (function-local there, so the shim cannot reuse it).
 * The shim ran a flat Q12(3.0), which is 25% under the Normal-zone speed and 40%
 * under Fast — invisible while only the debug cam used the shim, but 2D control
 * routes ordinary play through it and the deficit became "Harry runs slower". */
#define PC_SHIM_RUN_SPEED(zoneType)                   \
    (((zoneType) == SpeedZoneType_Fast) ? Q12(5.0f) : \
     ((zoneType) == SpeedZoneType_Slow) ? Q12(3.5f) : Q12(4.0f))

static void Player_CrashHandler(int sig) {
    if (s_PlayerCrashGuardActive) {
        s_PlayerCrashGuardActive = 0;
        signal(SIGSEGV, Player_CrashHandler);
        longjmp(s_PlayerCrashJmp, 1);
    }
}
#endif

#include "bodyprog/bodyprog.h"
#include "bodyprog/events/npc_main.h"
#include "bodyprog/screen/screen_data.h"
#include "bodyprog/screen/screen_draw.h"
#include "bodyprog/math/math.h"
#include "bodyprog/item_screens.h"
#include "bodyprog/player.h"
#include "bodyprog/sound/sound_system.h"
#include "bodyprog/sys/joy.h"
#include "main/rng.h"
#ifdef SH_PC_PORT
#include "pc_combat.h"
#include "pc_timing.h"
#include "pc_config.h"
#include "pc_grab_guard.h"
#include "pc_inventory_guard.h"
#include "main/fileinfo.h" /* g_GameRegion — EUR overlay pointer rebase */

/* Called above their definitions. Without a prototype in scope Clang
 * synthesises `int f()` at the call site and then rejects the real
 * definition as a conflicting type; GCC only warns. */
void func_8007C0D8(s_SubCharacter* player, s_PlayerExtra* extra, GsCOORDINATE2* coords);

extern int g_PcFpsCam;

/* Alt-camera fire button state (SDL mouse/bind), published by the TPS input
 * shim each frame. The multi-tap click queue reads it because those presses
 * never reach the pad's action mask. 0 whenever the classic camera is active. */
int g_PcAltFireHeld = 0;

/* Per-weapon steady gun-forward "ready" keyframe for OTS/TPS free-aim. The
 * rifle reads cleaner a few frames before the shared default; the handgun and
 * shotgun settle one frame earlier (587/588 chosen by eye in-game). Anything
 * else keeps PC_AIM_HOLD_KF. weaponAttack holds the Tap
 * form for an equipped gun (32/33/34), so compare against those directly.
 * First-person needs the arms held higher/further along the swing so the gun
 * frames under the crosshair: 592 for handgun/shotgun, 597 for the rifle. */
static s32 Pc_AimHoldKf(void)
{
    switch (g_SysWork.playerCombat.weaponAttack)
    {
        case WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap):
            return g_PcFpsCam ? 597 : 587;
        case WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap):
        case WEAPON_ATTACK(EquippedWeaponId_Shotgun, AttackInputType_Tap):
            return g_PcFpsCam ? 592 : 588;
        case WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap):
            /* The HyperBlaster's WEP53 anim block only spans kf 568-579
             * (D_80028B94[132..149]); holding the shared 591 kf reads past its
             * loaded keyframe data and collapses the torso bones (invisible
             * upper body). 574 is where its aim anims (statuses 33-35) settle. */
            return 574;
        default:
            return PC_AIM_HOLD_KF;
    }
}

/* Keyframe-viewer loop playback (driven by P in DebugCamera_Update): a private
 * model cursor + a synthetic constant-duration loop info let Anim_PlaybackLoop
 * loop the selected keyframe range with correct interpolation + frame-rate
 * independence, without disturbing Harry's real anim state. */
static s_Model    s_DebugAnimLoopModel;
static s_AnimInfo s_DebugAnimLoopInfo;

/* Shared loop advance for the keyframe viewer: (re)seeds the private cursor to
 * the selected range whenever a new play starts (tracked by g_DebugAnimPlayGen),
 * then advances it with the real loop driver. Used for Harry and viewed NPCs. */
static void Pc_KfLoopAdvance(s_AnmHeader* anmHdr, GsCOORDINATE2* coords)
{
    static int seededGen = -1;
    if (seededGen != g_DebugAnimPlayGen)
    {
        s_DebugAnimLoopInfo.hasVariableDuration = 0;
        s_DebugAnimLoopInfo.duration.constant   = g_DebugAnimRate;
        s_DebugAnimLoopInfo.startKeyframeIdx    = (s16)g_DebugAnimKfStart;
        s_DebugAnimLoopInfo.endKeyframeIdx      = (s16)g_DebugAnimKfEnd;
        s_DebugAnimLoopModel.anim.flags         = AnimFlag_Unlocked | AnimFlag_Visible;
        s_DebugAnimLoopModel.anim.time          = Q12(g_DebugAnimKfStart);
        s_DebugAnimLoopModel.anim.keyframeIdx   = (s16)g_DebugAnimKfStart;
        s_DebugAnimLoopModel.anim.alpha         = 0;
        seededGen = g_DebugAnimPlayGen;
    }
    Anim_PlaybackLoop(&s_DebugAnimLoopModel, anmHdr, coords, &s_DebugAnimLoopInfo);
    g_DebugAnimKf = s_DebugAnimLoopModel.anim.keyframeIdx;
}

/* Keyframe viewer: pose a viewed NPC (freeze on g_DebugAnimKf, or loop the
 * selected range) instead of running its AI. Called from Game_NpcUpdate. */
void Pc_KeyframeViewerPoseNpc(s_AnmHeader* anmHdr, GsCOORDINATE2* boneCoords)
{
    if (anmHdr == NULL) { return; }

    if (g_DebugAnimPlaying)
    {
        Pc_KfLoopAdvance(anmHdr, boneCoords);
    }
    else
    {
        s32 kf    = g_DebugAnimKf;
        s32 maxKf = (anmHdr->keyframeCount > 0) ? (s32)anmHdr->keyframeCount - 1 : 0;
        if (kf > maxKf) { kf = maxKf; }
        if (kf < 0)     { kf = 0; }
        g_DebugAnimKf = kf;
        Anim_BoneUpdate(anmHdr, boneCoords, kf, kf, Q12(0.0f));
    }
}
#endif

s_800C44F0 D_800C44F0[10];
VECTOR3    g_TargetEnemyPosition;
q19_12     D_800C454C;
q19_12     D_800C4550;
s16        D_800C4554;
s16        D_800C4556;
s32        g_Player_HasMoveInput;
s32        g_Player_HasActionInput;
s8         D_800C4560;
u8         g_Player_IsDead;
u8         g_Player_DisableDamage;
u8         __pad_bss_800C4563[13];
s_800AFBF4 g_Player_EquippedWeaponInfo;
u8         D_800C457C;
u8         __pad_bss_800C457D;
u16        g_Player_IsAiming;
u16        g_Player_IsSteppingLeftTap;
u16        g_Player_IsSteppingRightTap;
u16        g_Player_IsTurningLeft;
u16        g_Player_IsTurningRight;
u8         D_800C4588;
s8         __pad_bss_800C4589[7];
s_CollisionResult D_800C4590;
u16        g_Player_IsSteppingLeftHold;
u16        g_Player_IsSteppingRightHold;
VECTOR3    D_800C45B0;
u16        g_Player_IsHoldAttack;
u16        g_Player_IsAttacking;
u16        g_Player_IsShooting;
s8         __pad_bss_800C45C2[6];
s_800C45C8 D_800C45C8;
s8         __pad_bss_800C45E0[8];
u16        g_Player_IsMovingForward;
s8         __pad_bss_800C45EA[2];
s32        D_800C45EC;
u16        g_Player_IsMovingBackward;
s8         __pad_bss_800C45F2[6];
VECTOR3    g_Player_PrevPosition;
#ifdef SH_PC_PORT
/* Set by Player_LowerBodyUpdate, consumed + cleared by func_8007C0D8. The PC
 * movement shim REPLACES Player_LowerBodyUpdate, so under the alternate cameras
 * and 2D control the results-screen walk/run totals never accrued. */
int        g_PcNativeDistAccrued;

/* The shim's strafe and jump-back write Harry's position directly rather than
 * through D_800C4590.offset, so the func_8007C0D8 fallback never sees them.
 * Walk vs run follows the native classification: sidesteps are walking, and
 * run-strafe and the jump back land in its default (running) branch. */
static void Pc_ShimDistCredit(s32 dx, s32 dz, int running)
{
    s32 step = SquareRoot0(SQUARE(dx) + SQUARE(dz));

    if (running)
    {
        g_SavegamePtr->runDistance += step;
        g_SavegamePtr->runDistance  = CLAMP(g_SavegamePtr->runDistance, 1, Q12(1000000.0f));
    }
    else
    {
        g_SavegamePtr->walkDistance += step;
        g_SavegamePtr->walkDistance  = CLAMP(g_SavegamePtr->walkDistance, 1, Q12(1000000.0f));
    }
}
#endif
u16        g_Player_IsRunning;
s16        __pad_bss_800C4606;
q19_12     g_Player_HeadingAngle;
s32        __pad_bss_800C460C;
VECTOR3    D_800C4610;

#ifdef SH_PC_PORT
/* Invisible-wall gate (#42): intended horizontal step magnitude of the LAST
 * func_8007C0D8 integration (Q12). travelDistStep measures the ACTUAL displacement
 * of that SAME integration, so `actual < intended/2` is a dt/speed/tilt-consistent
 * "was I really blocked this frame" test. The previous gate recomputed the threshold
 * from playerProps.moveSpeed (properties.player) * g_DeltaTime, but Harry is actually
 * moved by player->moveSpeed (a different field, tilt-adjusted in func_8007C0D8); when
 * the intended field exceeds the one that moved him the threshold inflates and the
 * smack fires on open ground. */
s32 g_Player_LastMoveStep;
/* func_8007D6F0 forward-anticipation raycast result, stashed for the [WALLANIM]
 * trigger log so a user capture shows what the ray hit when the smack fired. */
s32 g_Player_WallRayHitDist, g_Player_WallRayAngleDelta, g_Player_WallRayGroundHeight;
#endif

#ifdef SH_PC_PORT
/* Radial deflection of the movement stick, capped to the PSX 0..127 range.
 *
 * Every analog speed and animation-rate formula below keys on |leftY| alone,
 * which was correct on PSX: DualShock gates are square-ish, so Y holds ~127
 * while X steers. Modern pads have CIRCULAR gates -- at a 45-degree steer each
 * axis reads ~90 of 127, so |leftY| sheds ~40% of the speed range the moment
 * the player steers, and past ~60 degrees drops under the formulas' 64 floor:
 * "turning almost halts the run" (user report). The radial magnitude is what
 * the player's thumb is actually expressing, and it degrades to exactly
 * |leftY| for a straight push, so keyboard/d-pad synthesis (full-scale axes)
 * is untouched. Direction thresholds stay on the raw axes -- only magnitudes
 * are substituted. */
/* 1 while the PC movement shim (2D control, TPS/OTS/FPS) drives Harry. Its
 * stick zones differ from the PSX machine's: the PSX walks from half tilt and
 * runs only on the button, but the shim also sprints from the stick, so its
 * slow-to-normal walk ramp has to finish well before the sprint radius or a
 * normal walk is unreachable (light push = slow walk, more = sprint). */
static int s_pcShimMoving;

#define PC_STICK_SHIM_DEADZONE 24
/* Many pads stop short of the rim (worn Xbox sticks read ~85% straight
 * ahead), so a sprint radius near 127 left a full push walking. */
#define PC_STICK_WALK_RADIUS   72
#define PC_STICK_SPRINT_RADIUS 96

static s32 Pc_StickMoveDeflection(void)
{
    s32 sx  = g_Controller0->sticks_20.sticks_0.leftX;
    s32 sy  = g_Controller0->sticks_20.sticks_0.leftY;
    s32 mag = SquareRoot0((sx * sx) + (sy * sy));

    if (s_pcShimMoving)
    {
        /* Below the deadzone the move came from keys or the d-pad. */
        if (mag < PC_STICK_SHIM_DEADZONE || mag >= PC_STICK_WALK_RADIUS)
            return 127;
        return 64 + ((mag - PC_STICK_SHIM_DEADZONE) * 63) / (PC_STICK_WALK_RADIUS - PC_STICK_SHIM_DEADZONE);
    }
    return (mag > 127) ? 127 : mag;
}

/* Same slow-walk floor as the PSX walk (func_80070B84: about half speed at
 * the lightest walking push). */
static q19_12 Pc_ShimWalkSpeed(q19_12 fullSpeed)
{
    return (fullSpeed / 2) + ((fullSpeed / 2) * (Pc_StickMoveDeflection() - 64)) / 63;
}
#endif

#define playerProps g_SysWork.playerWork.player.properties.player

q19_12 Player_VariableAnimDurationGet(s_Model* model) // 0x800706E4
{
    q19_12 duration;

    #define playerChara g_SysWork.playerWork.player
    #define playerExtra g_SysWork.playerWork.extra.state

    duration = Q12(0.0f);

    switch (playerExtra)
    {
        case PlayerState_EnemyGrabPinnedFront:
        case PlayerState_EnemyGrabPinnedBack:
            switch (g_SavegamePtr->mapIdx)
            {
                case MapIdx_MAP2_S00:
                case MapIdx_MAP2_S02:
                case MapIdx_MAP4_S02:
                case MapIdx_MAP5_S01:
                case MapIdx_MAP6_S00:
                case MapIdx_MAP6_S02:
                    if (g_MapOverlayHdr.field_38[D_800AF220].status_2 == ANIM_STATUS(128, false) ||
                        g_MapOverlayHdr.field_38[D_800AF220].status_2 == ANIM_STATUS(129, false))
                    {
                        if (playerChara.health <= Q12(0.0f))
                        {
                            playerProps.afkTimer -= g_DeltaTime;
                            if (playerProps.afkTimer >= Q12(0.0f))
                            {
                                playerProps.afkTimer -= g_DeltaTime;
                                duration = playerProps.afkTimer;
                            }
                            else
                            {
                                duration = Q12(0.0f);
                            }
                            break;
                        }
                    }

                    duration = Q12(15.0f);
            }
            break;

        case PlayerState_OnFloorFront:
        case PlayerState_OnFloorBehind:
            if (g_SavegamePtr->mapIdx == MapIdx_MAP6_S04)
            {
                if (g_MapOverlayHdr.field_38[D_800AF220].status_2 == ANIM_STATUS(132, true) ||
                    g_MapOverlayHdr.field_38[D_800AF220].status_2 == ANIM_STATUS(133, false))
                {
                    if (playerChara.health <= Q12(0.0f))
                    {
                        playerProps.afkTimer -= g_DeltaTime * 2;
                        if (playerProps.afkTimer >= Q12(0.0f))
                        {
                            playerProps.afkTimer -= g_DeltaTime * 2;

                            duration = playerProps.afkTimer;
                        }
                        else
                        {
                            duration = Q12(0.0f);
                        }
                        break;
                    }
                }

                duration = Q12(10.0f);
            }
            break;

        default:
            switch (model->anim.status)
            {
                case ANIM_STATUS(HarryAnim_WalkForward, true):
#ifdef SH_PC_PORT
                    /* The shim walks forward for a push in any direction. */
                    if (s_pcShimMoving || g_Controller0->sticks_20.sticks_0.leftY < -63)
#else
                    if (g_Controller0->sticks_20.sticks_0.leftY < -63)
#endif
                    {
#ifdef SH_PC_PORT
                        duration = (ABS(64 - Pc_StickMoveDeflection()) * Q12(0.65f) / 64) * 16 + Q12(12.0f);
#else
                        duration = (ABS(g_Controller0->sticks_20.sticks_0.leftY + 64) * Q12(0.65f) / 64) * 16 + Q12(12.0f);
#endif
                    }
                    else if (D_800AF216 != 0)
                    {
                        duration = ((ABS(D_800AF216 - 64) * Q12(0.65f) / 64) * 16) + Q12(12.0f);
                    }
                    else
                    {
                        duration = Q12(22.0f);
                    }
                    break;

                case ANIM_STATUS(HarryAnim_RunForward, true):
                    if (g_Controller0->sticks_20.sticks_0.leftY < -63)
                    {
                        if ((model->anim.keyframeIdx >= 40 && model->anim.keyframeIdx < 46) ||
                            (model->anim.keyframeIdx >= 30 && model->anim.keyframeIdx < 36))
                        {
#ifdef SH_PC_PORT
                            duration = ABS(64 - Pc_StickMoveDeflection()) * Q12(0.25f) + Q12(16.0f);
#else
                            duration = ABS(g_Controller0->sticks_20.sticks_0.leftY + 64) * Q12(0.25f) + Q12(16.0f);
#endif
                        }
                        else
                        {
                            duration = Q12(32.0f);
                        }
                    }
                    else if (D_800AF216 != 0)
                    {
                        duration = ABS(D_800AF216 - 64) * Q12(0.25f) + Q12(16.0f);
                    }
                    else
                    {
                        duration = Q12(30.0f);
                    }
                    break;

                case ANIM_STATUS(HarryAnim_WalkBackward, true):
#ifdef SH_PC_PORT
                    if (s_pcShimMoving || g_Controller0->sticks_20.sticks_0.leftY >= 64)
#else
                    if (g_Controller0->sticks_20.sticks_0.leftY >= 64)
#endif
                    {
#ifdef SH_PC_PORT
                        duration = ((ABS(Pc_StickMoveDeflection() - 64) * Q12(0.4f) / 64) * Q12(1.0f) / 200) + Q12(15.36f);
#else
                        duration = ((ABS(g_Controller0->sticks_20.sticks_0.leftY - 64) * Q12(0.4f) / 64) * Q12(1.0f) / 200) + Q12(15.36f);
#endif
                    }
                    else if (D_800AF216 != 0)
                    {
                        duration = ((ABS(D_800AF216 - 64) * Q12(0.4f) / 64) * Q12(1.0f) / 200) + Q12(15.36f);
                    }
                    else
                    {
                        duration = Q12(23.0f);
                    }
                    break;

                case ANIM_STATUS(HarryAnim_IdleExhausted, true):
                    if (playerChara.health < Q12(30.0f))
                    {
                        duration = Q12(40.0f) - playerChara.health;
                    }
                    else
                    {
                        duration = Q12(FP_FROM(playerProps.exhaustionTimer, Q12_SHIFT));
                    }
                    break;
            }
    }

    return duration;

    #undef playerChara
    #undef playerExtra
}

const s_AnimInfo* const D_800297B8 = HARRY_BASE_ANIM_INFOS;

void func_80070B84(s_SubCharacter* player, q19_12 moveDistMax, q19_12 arg2, s32 keyframeIdx) // 0x80070B84
{
    q3_12  unkMoveDist;
    s32    stickY;
    q3_12* moveDist;

    if (!D_800AF216)
    {
#ifdef SH_PC_PORT
        stickY = Pc_StickMoveDeflection();
#else
        stickY = ABS(g_Controller0->sticks_20.sticks_0.leftY);
#endif
    }
    else
    {
        stickY = D_800AF216;
    }

    moveDistMax = moveDistMax + ((arg2 - moveDistMax) * (stickY - 64) / 64);

    // @hack Wrapping in loop required for match.
    do
    {
        if (moveDistMax < playerProps.moveSpeed)
        {
            unkMoveDist                  = playerProps.moveSpeed - ((TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) * 2);
            playerProps.moveSpeed = unkMoveDist;
            if (unkMoveDist < moveDistMax)
            {
                playerProps.moveSpeed = moveDistMax;
            }
        }
        else if (playerProps.moveSpeed < moveDistMax)
        {
            moveDist = &playerProps.moveSpeed;
            if (player->model.anim.keyframeIdx >= keyframeIdx)
            {
                playerProps.moveSpeed = *moveDist + TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
            }

            playerProps.moveSpeed = CLAMP(*moveDist, Q12(0.0f), moveDistMax);
        }
    }
    while (false); // @hack Required for match.
}

void func_80070CF0(s_SubCharacter* player, q19_12 arg1, q19_12 moveDistMax, q19_12 moveDistForward, q19_12 modeDistBack) // 0x80070CF0
{
    s32    stickY;
    q3_12* moveDist;

    do
    {
        if ((player->model.anim.keyframeIdx >= 40 && player->model.anim.keyframeIdx < 46) ||
            (player->model.anim.keyframeIdx >= 30 && player->model.anim.keyframeIdx < 36))
        {
#ifdef SH_PC_PORT
            stickY      = D_800AF216 ? D_800AF216 : Pc_StickMoveDeflection();
#else
            stickY      = D_800AF216 ? D_800AF216 : ABS(g_Controller0->sticks_20.sticks_0.leftY);
#endif
            moveDistMax = arg1 + ((moveDistMax - arg1) * (stickY - 64) / 64);
        }
    }
    while (false); // @hack Required for match.

    if (moveDistMax < playerProps.moveSpeed)
    {
        playerProps.moveSpeed -= modeDistBack;
        if (playerProps.moveSpeed < moveDistMax)
        {
            playerProps.moveSpeed = moveDistMax;
        }
    }
    else
    {
        moveDist = &playerProps.moveSpeed;
        if (playerProps.moveSpeed < moveDistMax)
        {
            playerProps.moveSpeed += moveDistForward;
            playerProps.moveSpeed  = CLAMP(*moveDist, Q12(0.0f), moveDistMax);
        }
    }
}

void func_80070DF0(s_PlayerExtra* extra, s_SubCharacter* player, s32 weaponAttack, s32 animStatus)  // 0x80070DF0
{
    q3_12 shortestAngle;
    q3_12 angleTo;

    if (extra->model.stateStep == 0)
    {
        extra->model.anim.status = animStatus - 1;
        extra->model.stateStep++;
    }

    if (player->model.stateStep == 0)
    {
        player->model.anim.status = animStatus - 1;
        player->model.stateStep++;
    }

    angleTo = Q12_FRACT(ratan2((g_SysWork.npcs[g_SysWork.targetNpcIdx].position.vx + g_SysWork.npcs[g_SysWork.targetNpcIdx].collision.shapeOffsets.box.vx) - g_SysWork.playerCombat.attackPosition.vx,
                               (g_SysWork.npcs[g_SysWork.targetNpcIdx].position.vz + g_SysWork.npcs[g_SysWork.targetNpcIdx].collision.shapeOffsets.box.vz) - g_SysWork.playerCombat.attackPosition.vz) +
                          Q12_ANGLE(360.0f));
    player->angleToTarget = angleTo;
    Math_ShortestAngleGet(player->rotation.vy, angleTo, &shortestAngle);

    if (ABS(shortestAngle) >= Q12_ANGLE(8.5f))
    {
        if (shortestAngle < 0)
        {
            player->rotation.vy -= Q12_ANGLE(8.5f);
        }
        else
        {
            player->rotation.vy += Q12_ANGLE(8.5f);
        }
    }

    if (extra->model.anim.keyframeIdx >= (HARRY_BASE_ANIM_INFOS[animStatus].startKeyframeIdx + D_800AD4C8[weaponAttack].field_E) &&
        ((HARRY_BASE_ANIM_INFOS[animStatus].startKeyframeIdx + D_800AD4C8[weaponAttack].field_E) + D_800AD4C8[weaponAttack].field_F) >= extra->model.anim.keyframeIdx)
    {
        g_SysWork.playerCombat.weaponAttack = weaponAttack;

        if (!(playerProps.flags & PlayerFlag_Unk2))
        {
            player->field_44.field_0                                     = 1;
            playerProps.flags |= PlayerFlag_Unk2;
        }
    }

    if (animStatus == ANIM_STATUS(HarryAnim_Kick, true) && ANIM_STATUS_IS_ACTIVE(player->model.anim.status))
    {
        g_SysWork.playerWork.player.collision.shapeOffsets.box.vx =  Q12_MULT(D_800AF014[player->model.anim.keyframeIdx - 457], Math_Cos(player->rotation.vy));
        g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = -Q12_MULT(D_800AF014[player->model.anim.keyframeIdx - 457], Math_Sin(player->rotation.vy));
        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
    }

    if (animStatus == ANIM_STATUS(HarryAnim_Stomp, true) && ANIM_STATUS_IS_ACTIVE(player->model.anim.status))
    {
        g_SysWork.playerWork.player.collision.shapeOffsets.box.vx =  Q12_MULT(D_800AF04C[player->model.anim.keyframeIdx - 485], Math_Cos(player->rotation.vy));
        g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = -Q12_MULT(D_800AF04C[player->model.anim.keyframeIdx - 485], Math_Sin(player->rotation.vy));
        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
    }

    if (player->model.anim.status == animStatus &&
        player->model.anim.keyframeIdx == HARRY_BASE_ANIM_INFOS[animStatus].endKeyframeIdx)
    {
        playerProps.flags &= ~PlayerFlag_Unk2;

        Player_ExtraStateSet(player, extra, PlayerState_None);

        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
        g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
        g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);
        g_SysWork.playerCombat.weaponAttack            = (g_SavegamePtr->equippedWeapon == InvItemId_Unequipped) ? NO_VALUE : (g_SavegamePtr->equippedWeapon + InvItemId_KitchenKnife);
        g_SysWork.targetNpcIdx                         = NO_VALUE;
        g_SysWork.playerCombat.isAiming               = false;
    }
}

void Player_CharaTurn_0(s_SubCharacter* player, e_PlayerLowerBodyState curState) // 0x800711C4
{
    if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_Attack ||
        !g_Player_IsSteppingLeftTap || !g_Player_IsSteppingRightTap)
    {
        return;
    }

    if (g_Player_IsTurningLeft)
    {
        g_SysWork.playerWork.extra.lowerBodyState = curState + PlayerLowerBodyState_QuickTurnLeft;
    }
    else
    {
        g_SysWork.playerWork.extra.lowerBodyState = curState + PlayerLowerBodyState_QuickTurnRight;
    }
}

void Player_CharaTurn_1(s_SubCharacter* player, e_PlayerLowerBodyState curState) // 0x80071224
{
    if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_Attack ||
        !g_Player_IsSteppingLeftTap || !g_Player_IsSteppingRightTap)
    {
        return;
    }

    if (g_Player_IsTurningRight)
    {
        g_SysWork.playerWork.extra.lowerBodyState = curState + PlayerLowerBodyState_QuickTurnRight;
    }
    else
    {
        g_SysWork.playerWork.extra.lowerBodyState = curState + PlayerLowerBodyState_QuickTurnLeft;
    }
}

void Player_CharaRotate(s32 speed) // 0x80071284
{
    if (g_GameWork.config.extraRetreatTurn)
    {
        if (g_Player_IsTurningRight)
        {
            D_800C454C = ((speed * g_DeltaTime) * g_Player_IsTurningRight) >> 6; // Divide by `0x40 / 64`?
        }
        else if (g_Player_IsTurningLeft)
        {
            D_800C454C = ((-speed * g_DeltaTime) * g_Player_IsTurningLeft) >> 6;
        }
    }
    else if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_WalkBackward ||
             g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_AimWalkBackward)
    {
        if (g_Player_IsTurningRight)
        {
            D_800C454C = ((-speed * g_DeltaTime) * g_Player_IsTurningRight) >> 6;
        }
        else if (g_Player_IsTurningLeft)
        {
            D_800C454C = ((speed * g_DeltaTime) * g_Player_IsTurningLeft) >> 6;
        }
    }
    else
    {
        if (g_Player_IsTurningRight)
        {
            D_800C454C = ((speed * g_DeltaTime) * g_Player_IsTurningRight) >> 6;
        }
        else if (g_Player_IsTurningLeft)
        {
            D_800C454C = ((-speed * g_DeltaTime) * g_Player_IsTurningLeft) >> 6;
        }
    }
}

void Player_MovementStateReset(s_SubCharacter* player, e_PlayerLowerBodyState lowerBodyState) // 0x800713B4
{
    if (g_SysWork.playerWork.extra.lowerBodyState != lowerBodyState)
    {
        player->model.stateStep              = 0;
        player->model.controlState           = 0;
        player->properties.player.runStepSfxCount = Q12(0.0f);
        player->properties.player.afkTimer = Q12(0.0f);
        g_SysWork.playerStopFlags          = PlayerStopFlag_None;
    }
}

bool Player_FootstepSfxPlay(s32 animStatus, s_SubCharacter* player, s32 keyframe0, s32 keyframe1, s32 sfx, s8 pitch)
{
    if (player->model.anim.status != animStatus)
    {
        return false;
    }

    if (player->model.anim.keyframeIdx >= keyframe1)
    {
        if (!(playerProps.flags & PlayerFlag_Unk4))
        {
            if (pitch < 0x20)
            {
                switch (animStatus)
                {
                    case ANIM_STATUS(HarryAnim_SidestepRight, true):
                    case ANIM_STATUS(HarryAnim_SidestepLeft, true):
                    case ANIM_STATUS(HarryAnim_TurnLeft, true):
                    case ANIM_STATUS(HarryAnim_TurnRight, true):
                        func_8005DD44(sfx, &player->position, Q8_CLAMPED(0.095f), pitch);
                        player->properties.player.field_10C = pitch;
                        break;

                    default:
                        func_8005DD44(sfx, &player->position, Q8(0.25f), pitch);
                        player->properties.player.field_10C = pitch + 0x10;
                        break;
                }
            }
            else
            {
                func_8005DD44(sfx, &player->position, Q8(0.5f), pitch);
                player->properties.player.field_10C = pitch + 0x40;
            }

            playerProps.flags |= PlayerFlag_Unk4;
            return true;
        }
    }
    else
    {
        playerProps.flags &= ~PlayerFlag_Unk4;
    }

    if (player->model.anim.keyframeIdx >= keyframe0)
    {
        if (!(playerProps.flags & PlayerFlag_Unk5))
        {
            if (pitch < 32)
            {
                switch (animStatus)
                {
                    case ANIM_STATUS(HarryAnim_SidestepRight, true):
                    case ANIM_STATUS(HarryAnim_SidestepLeft, true):
                    case ANIM_STATUS(HarryAnim_TurnLeft, true):
                    case ANIM_STATUS(HarryAnim_TurnRight, true):
                        func_8005DD44(sfx, &player->position, Q8_CLAMPED(0.095f), pitch);
                        player->properties.player.field_10C = pitch;
                        break;

                    default:
                        func_8005DD44(sfx, &player->position, Q8(0.25f), pitch);
                        player->properties.player.field_10C = pitch + 16;
                        break;
                }
            }
            else
            {
                func_8005DD44(sfx, &player->position, Q8(0.5f), pitch);
                player->properties.player.field_10C = pitch + 64;
            }

            playerProps.flags |= PlayerFlag_Unk5;
            return true;
        }
    }
    else
    {
        playerProps.flags &= ~PlayerFlag_Unk5;
    }

    return false;
}

bool func_80071620(u32 animStatus, s_SubCharacter* player, s32 keyframeIdx, e_SfxId sfxId) // 0x80071620
{
    if (player->model.anim.status != animStatus)
    {
        return false;
    }

    if (player->model.anim.keyframeIdx >= keyframeIdx)
    {
        if (playerProps.flags & PlayerFlag_SfxActive)
        {
            return false;
        }

        switch (sfxId)
        {
            case Sfx_Stumble0:
            case Sfx_Unk1316:
            case Sfx_Unk1318:
            case Sfx_Unk1319:
            case Sfx_Stumble1:
                func_8005DC1C(sfxId, &player->position, 0x80, 0);
                player->properties.player.field_10C = 0x40;
                break;

            case Sfx_Unk1283:
                func_8005DC1C(sfxId, &player->position, 0xC8, 2);
                player->properties.player.field_10C = 0;
                break;

            case Sfx_Unk1628:
                func_8005DC1C(sfxId, &player->position, 0x40, 1);
                break;

            case Sfx_Unk1626:
                func_8005DC1C(sfxId, &player->position, 0xFF, 1);
                break;

            case Sfx_Unk1638:
                func_8005DC1C(sfxId, &player->position, 0xFF, 2);
                break;

            default:
            case Sfx_HarryHeavyBreath:
            case Sfx_DoorJammed:
                func_8005DC1C(sfxId, &player->position, 0x40, 2);
                player->properties.player.field_10C = 0;
                break;
        }

        playerProps.flags |= PlayerFlag_SfxActive;
        return true;
    }
    else
    {
        playerProps.flags &= ~PlayerFlag_SfxActive;

        do {} while (false); // @hack Required for match.

        return false;
    }
}

#ifdef SH_PC_PORT
/* The held-light arm pose (lighter, match), applied with the weight the match
 * eases it in and out with. Each turn is relative to the animated arm, so a
 * part of it is that much of the way to the held pose. */
extern s32 Pc_Match_ArmWeight(void);

static s32 Pc_MatchArmWeight(void)
{
    return Pc_Match_ArmWeight();
}

static void Pc_MatchArmPose(void)
{
    const s32 w = Pc_Match_ArmWeight();

#define PC_ARM(a) ((q3_12)(((s32)(a) * w) >> 12))
    func_80044F14(&g_SysWork.playerBoneCoords[HarryBone_RightUpperArm], PC_ARM(Q12_ANGLE(0.0f)),   PC_ARM(Q12_ANGLE(63.3f)), PC_ARM(Q12_ANGLE(-8.8f)));
    func_80044F14(&g_SysWork.playerBoneCoords[HarryBone_RightForearm],  PC_ARM(Q12_ANGLE(-14.1f)), PC_ARM(Q12_ANGLE(22.5f)), PC_ARM(Q12_ANGLE(-30.8f)));
    func_80044F14(&g_SysWork.playerBoneCoords[HarryBone_RightHand],     PC_ARM(Q12_ANGLE(13.2f)),  PC_ARM(Q12_ANGLE(0.0f)),  PC_ARM(Q12_ANGLE(0.0f)));
#undef PC_ARM
}
#endif

#ifdef SH_PC_PORT
/* Free-aim camera-ray pitch (90 = level), written by Player_CombatUpdate. */
static q3_12 g_PcFreeAimPitch = Q12_ANGLE(90.0f);
#endif

void Player_Update(s_SubCharacter* player, s_AnmHeader* anmHdr, GsCOORDINATE2* coords) // 0x800717D0
{
    s_PlayerExtra* extra;

    extra = &g_SysWork.playerWork.extra;

    if (g_DeltaTime != Q12(0.0f))
    {
        Player_ReceiveDamage(player, extra);

        if (g_Player_IsInWalkToRunTransition)
        {
            g_Player_HasActionInput      = false;
            g_Player_HasMoveInput        = false;
            g_Player_IsShooting          = false;
            g_Player_IsAttacking         = false;
            g_Player_IsHoldAttack        = false;
            g_Player_IsAiming            = false;
            g_Player_IsRunning           = false;
            g_Player_IsMovingBackward    = false;
            g_Player_IsMovingForward     = false;
            g_Player_IsSteppingRightTap  = false;
            g_Player_IsSteppingRightHold = false;
            g_Player_IsTurningRight      = false;
            g_Player_IsSteppingLeftTap   = false;
            g_Player_IsSteppingLeftHold  = false;
            g_Player_IsTurningLeft       = false;
        }

        if (!g_Player_DisableControl)
        {
            Player_LogicUpdate(player, extra, coords);
        }
        else
        {
            g_MapOverlayHdr.func_B8(player, extra, coords);
        }

        if (!g_Player_DisableControl)
        {
            func_8007C0D8(player, extra, coords);
        }
        else
        {
            g_MapOverlayHdr.func_BC(player, extra, coords);
        }

#ifdef SH_PC_PORT
        /* OTS/TPS full-body movement: Player_AnimUpdate poses the lower body from
         * player->model.anim and the upper body from extra->model.anim separately.
         * The upper-body state machine (Player_UpperBodyUpdate, run just above in
         * Player_LogicUpdate) leaves the upper body in a stale sidestep/idle pose,
         * so strafing and turn-running only moved Harry's legs. When the lower body
         * is in a movement anim and the upper body isn't doing something
         * independent (actively AIMING, or mid gun-shot / reload), mirror the
         * lower-body anim onto the upper body so the whole body plays the
         * directional run/walk. Gating on isAiming (not "gun equipped") so it
         * works while a gun is holstered/lowered — the previous gun-equipped gate
         * skipped the sync whenever a weapon was out, leaving armed strafe
         * legs-only. SFX (heavy-breath etc.) already fired in
         * Player_UpperBodyUpdate, so only the pose is overridden. */
        if (g_DebugThirdPersonCam)
        {
            s32  _lowIdx = ANIM_STATUS_IDX_GET(player->model.anim.status);
            bool _moveAnim =
                _lowIdx == HarryAnim_RunForward   || _lowIdx == HarryAnim_WalkForward  ||
                _lowIdx == HarryAnim_WalkBackward || _lowIdx == HarryAnim_RunLeft       ||
                _lowIdx == HarryAnim_RunRight     || _lowIdx == HarryAnim_SidestepLeft  ||
                _lowIdx == HarryAnim_SidestepRight;
            bool _upperBusy =
                g_SysWork.playerCombat.isAiming ||
                extra->upperBodyState == PlayerUpperBodyState_Attack ||
                extra->upperBodyState == PlayerUpperBodyState_Reload;
            if (_moveAnim && !_upperBusy)
            {
                extra->model.anim.status      = player->model.anim.status;
                extra->model.anim.keyframeIdx = player->model.anim.keyframeIdx;
                extra->model.anim.time        = player->model.anim.time;
            }
        }
#endif

        Player_AnimUpdate(player, extra, anmHdr, coords);
#ifndef SH_PC_PORT
        func_8007D090(player, extra, coords);
#else
        /* Classic/default camera runs the ORIGINAL head/aim flex (func_8007D090):
         * head look-around at nearby objects (states Unk52-59 / Unk180), the aim-
         * pitch lean toward the locked target — including UP at aerial enemies like
         * the Air Screamer — and the match-anim held-arm pose. On PC func_8007D090
         * COMPOSES the upper-arm elevation instead of overwriting it (see the fix in
         * its body) so the arms keep their gun-forward pose instead of T-posing.
         * Called ONLY in classic; the free-aim (OTS/TPS/FPS) shim owns the aim pose
         * and re-implements the pieces it needs below, keeping the two camera
         * families fully isolated. */
        if (!g_DebugThirdPersonCam)
        {
            func_8007D090(player, extra, coords);
        }

        /* Free-aim (OTS/TPS/FPS) skips func_8007D090 (classic runs it above), so
         * re-apply its lighter/flashlight HELD-ARM pose here when enablePlayerMatchAnim
         * is set (the alley3 "lighting a match" hold), overriding the base anim's
         * right arm so Harry holds the light up across idle/walk/look-around. Without
         * it the arm follows the base anim and the lighter detaches. Gate matches the
         * original (state < Unk58 so it runs during gameplay but not the lighting
         * cutscene at state 84). */
        if (g_DebugThirdPersonCam && Pc_MatchArmWeight() > 0 && g_SysWork.playerWork.extra.state < PlayerState_Unk58)
        {
            Pc_MatchArmPose();

            /* func_80044F14 only updates the LOCAL coord; the world matrix
             * (workm) the match-flame reads (Vw_CoordHierarchyMatrixCompute,
             * map_effects.c) is still the cached pre-override "arm down" pose
             * because flg is set from this frame's Player_AnimUpdate. Clear
             * flg on the overridden arm chain so the flame recomputes the hand
             * world position from the raised pose this frame — otherwise the
             * flame anchors to the un-raised hand and floats below it. (Render
             * gets this for free via the later all-bones flg reset.) */
            g_SysWork.playerBoneCoords[HarryBone_RightUpperArm].flg = 0;
            g_SysWork.playerBoneCoords[HarryBone_RightForearm].flg  = 0;
            g_SysWork.playerBoneCoords[HarryBone_RightHand].flg     = 0;
        }

        /* Free-aim (OTS/TPS/FPS) aim-pitch body tilt: the shim pins a custom gun
         * hold pose, so re-apply the torso lean toward the aim pitch from field_122
         * (the camera-ray pitch). Classic uses func_8007D090 above instead. Only the
         * TORSO leans here (its arms follow as hierarchy children, keeping the hold
         * pose the shim supplies). Ranged + aiming only. */
        if (g_DebugThirdPersonCam &&
            g_SysWork.playerCombat.isAiming &&
            g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
            g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_Reload)
        {
            /* Steady-aim HOLD: re-pose the upper body at the verified gun-forward
             * keyframe (Pc_AimHoldKf, per weapon) so it doesn't drift (Unk34 plays
             * backward toward ~580). Skip ONLY during the actual shot (recoil anims)
             * so the forward shooting animation plays. Lower body keeps its movement
             * anim (LOWER mask disabled = upper bones only). */
            s32 _upIdx = ANIM_STATUS_IDX_GET(extra->model.anim.status);
            if (_upIdx != HarryAnim_Unk29 && _upIdx != HarryAnim_Unk30 &&
                _upIdx != HarryAnim_HandgunRecoil)
            {
                s32 _holdKf = Pc_AimHoldKf();
                g_SysWork.playerWork.extra.disabledAnimBones = HARRY_LOWER_BODY_BONE_MASK;
                Anim_BoneUpdate(anmHdr, coords, _holdKf, _holdKf, Q12(0.0f));
            }

            /* g_PcFreeAimPitch, not field_122: with nothing locked on, the aim
             * states reset field_122 to level every frame before this runs, and
             * the camera-ray pitch only lands in it later in the frame, so the
             * lean read level and Harry never tilted. */
            s32 _aimPitch = g_PcFreeAimPitch - Q12_ANGLE(90.0f);
            _aimPitch = CLAMP(_aimPitch, -Q12_ANGLE(56.25f), Q12_ANGLE(56.25f)); /* = FLEX_ROT_X_RANGE */
            /* Three quarters of the aim pitch: half read as Harry barely moving
             * while the camera looked well up or down. */
            func_80044F14(&coords[HarryBone_Torso], Q12_ANGLE(0.0f), (_aimPitch * 3) >> 2, Q12_ANGLE(0.0f));
            coords[HarryBone_Torso].flg = 0;
        }

        /* Rear Look head turn (bonus): while the Rear Look bind is held (TPS/OTS
         * only), ease Harry's head yaw toward an over-the-shoulder cap so he looks
         * back at the camera; released -> eases back. Head-only, capped below a full
         * turn so the neck doesn't clip. Byte-identical when Rear Look is never used. */
        {
            extern int g_PcRearLookActive;
            extern int g_PcFpsCam;
            static q3_12 s_rearHeadYaw = 0;
            q3_12 target = (g_DebugThirdPersonCam && !g_PcFpsCam && g_PcRearLookActive) ? Q12_ANGLE(85.0f) : 0;
            q3_12 step   = TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12_ANGLE(14.0f));
            q3_12 diff   = target - s_rearHeadYaw;
            if (diff >  step) diff =  step;
            if (diff < -step) diff = -step;
            s_rearHeadYaw += diff;
            if (s_rearHeadYaw != 0)
            {
                func_80044F14(&coords[HarryBone_Head], Q12_ANGLE(0.0f), Q12_ANGLE(0.0f), s_rearHeadYaw);
                coords[HarryBone_Head].flg = 0;
            }
        }

        /* Keyframe inspector (debug): when on, override the sampled pose with a
         * single absolute keyframe across Harry's whole skeleton so the exact
         * authored frame index for a pose can be found (drive K / , / . in
         * DebugCamera_Update). Clear the upper/lower split mask so the FULL body
         * poses. Write the clamped value back so the readout shows the real max.
         *
         * anmHdr->keyframeCount (~568) only counts Harry's BASE anims; the
         * equipped weapon's anims (aim/fire/recoil) live at HIGHER keyframes
         * (handgun ~568-658) loaded into the same buffer, which Anim_BoneUpdate
         * still samples (it skips its clamp for Harry's 18-bone table). Clamping
         * to keyframeCount made those weapon/aim frames unreachable (stuck at 567).
         * Extend the max to the highest endKeyframeIdx in the loaded anim-info
         * table (HARRY_BASE_ANIM_INFOS[0..75] = base + the equipped weapon's
         * entries 56..75) so the gun/aim anims can be scrubbed/cycled to. */
        {
            s32 _maxKf = (anmHdr->keyframeCount > 0) ? (s32)anmHdr->keyframeCount - 1 : 0;
            s32 _i;
            for (_i = 0; _i < 76; _i++)
            {
                s32 _e = HARRY_BASE_ANIM_INFOS[_i].endKeyframeIdx;
                if (_e > _maxKf && _e < 1024) /* 1024 sanity-bounds any stale entry */
                    _maxKf = _e;
            }
            g_DebugAnimKfMax = _maxKf + 1; /* publish as a count for the panel readout */

            if (g_DebugAnimKfView && g_DebugViewNpcSlot < 0)
            {
                g_SysWork.playerWork.extra.disabledAnimBones = 0;
                if (g_DebugAnimPlaying)
                {
                    Pc_KfLoopAdvance(anmHdr, coords);
                }
                else
                {
                    s32 _kf = g_DebugAnimKf;
                    if (_kf > _maxKf) _kf = _maxKf;
                    if (_kf < 0)      _kf = 0;
                    g_DebugAnimKf = _kf;
                    Anim_BoneUpdate(anmHdr, coords, _kf, _kf, Q12(0.0f));
                }
            }
        }

#endif
    }

#ifdef SH_PC_PORT
    /* Play-as: re-assert the swapped character's own bone offsets and keep
     * Lisa's rigid hair coords composed against the freshly-animated head.
     * OUTSIDE the delta-time gate above: a frame that advances no time still
     * draws, and an Anim_BoneInit (New Game / Continue / save load) landing on
     * such a frame would otherwise show Harry's proportions until time moves
     * again. After every Anim_BoneUpdate in this function, before the caller's
     * all-bones flg reset, so the world matrices recompose from these values. */
    {
        extern void Pc_PlayAs_PlayerAnimTick(void);
        Pc_PlayAs_PlayerAnimTick();
    }
#endif

    D_800C45B0.vx = 0;
    D_800C45B0.vz = 0;
}

static inline void func_80071968_Switch0(void)
{
    if (g_SysWork.playerCombat.weaponAttack != NO_VALUE)
    {
        switch (g_SysWork.playerCombat.weaponAttack)
        {
            case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_SteelPipe,    AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_RockDrill,    AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Hammer,       AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Chainsaw,     AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Katana,       AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Axe,          AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_SteelPipe,    AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_RockDrill,    AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Hammer,       AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Chainsaw,     AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Katana,       AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Axe,          AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_SteelPipe,    AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_RockDrill,    AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Hammer,       AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Chainsaw,     AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Katana,       AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Axe,          AttackInputType_Multitap):
                WorldGfx_HeldItemAttach(Chara_Harry, MODEL_BONE(2, 2));
                break;

            case WEAPON_ATTACK(EquippedWeaponId_Handgun,      AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Shotgun,      AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap):
                WorldGfx_HeldItemAttach(Chara_Harry, MODEL_BONE(3, 2));
                break;

            case WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap):
                WorldGfx_HeldItemAttach(Chara_Harry, MODEL_BONE(4, 2));
                break;

            case WEAPON_ATTACK(EquippedWeaponId_Unk3, AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Kick, AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Stomp, AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Unk3, AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Kick, AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Stomp, AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Unk3, AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Kick, AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Stomp, AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Unk31,AttackInputType_Tap):
                break;
        }
    }
    else
    {
        WorldGfx_HeldItemAttach(Chara_Harry, MODEL_BONE(2, 2));
    }
}

static inline void func_80071968_Switch1(void)
{
    if (g_SysWork.playerCombat.weaponAttack != NO_VALUE)
    {
        switch (g_SysWork.playerCombat.weaponAttack)
        {
            case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_SteelPipe,    AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_RockDrill,    AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Hammer,       AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Chainsaw,     AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Katana,       AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Axe,          AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_SteelPipe,    AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_RockDrill,    AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Hammer,       AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Chainsaw,     AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Katana,       AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Axe,          AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_SteelPipe,    AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_RockDrill,    AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Hammer,       AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Chainsaw,     AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Katana,       AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Axe,          AttackInputType_Multitap):
                WorldGfx_HeldItemAttach(Chara_Harry, MODEL_BONE(2, 1));
                break;

            case WEAPON_ATTACK(EquippedWeaponId_Handgun,      AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Shotgun,      AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap):
                WorldGfx_HeldItemAttach(Chara_Harry, MODEL_BONE(3, 1));
                break;

            case WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap):
                WorldGfx_HeldItemAttach(Chara_Harry, MODEL_BONE(4, 1));
                break;

            case WEAPON_ATTACK(EquippedWeaponId_Unk3,  AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Kick,  AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Stomp,  AttackInputType_Tap):
            case WEAPON_ATTACK(EquippedWeaponId_Unk3,  AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Kick,  AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Stomp,  AttackInputType_Hold):
            case WEAPON_ATTACK(EquippedWeaponId_Unk3,  AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Kick,  AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Stomp,  AttackInputType_Multitap):
            case WEAPON_ATTACK(EquippedWeaponId_Unk31, AttackInputType_Tap):
                break;
        }
    }
    else
    {
        WorldGfx_HeldItemAttach(Chara_Harry, g_SysWork.enablePlayerMatchAnim ? MODEL_BONE(2, 1) : MODEL_BONE(1, 1));
    }
}

#ifdef SH_PC_PORT
/* Time spent in the walk<->run transition blend, for the deadlock bound at the
 * bottom of Player_AnimUpdate. */
static q19_12 s_walkRunBlendTime = 0;

/* Alternate-camera diagonal legs. The TPS shim moves Harry 45 degrees off his
 * facing while the forward or backward clip plays, so his feet stepped straight
 * ahead of the direction he actually travelled. Running overlays the run-strafe
 * clip on the leg bones, phase-locked to the playing cycle; walking turns the
 * legs instead (see turn below). Pose only: position, speed, footsteps and the
 * anim state machine never see it, and it works on the bone coords, so
 * replacement characters inherit it. */
typedef struct
{
    u8  baseStatus;
    u8  leftAnim;
    u8  rightAnim;
    s16 leftPhase;
    s16 rightPhase;
    s16 turn;
} s_PcDiagLegClip;

/* Running: the run-strafes are a forward run with the legs turned, so half of
 * one blended with the forward run turns the stride; the phase offsets (fraction
 * of a cycle, from HB_BASE.ANM foot positions) keep each foot in step.
 *
 * Walking has no turned clip. The sidesteps are a sideways shuffle, so blending
 * them only slid the feet while knees and hips kept facing ahead, which read as
 * no change at all. Walking instead yaws the hips, which carry the whole leg
 * chain but not the torso, by `turn` toward the travel direction (positive =
 * toward Harry's right). Backing up mirrors it: backing to the left points the
 * hips to the right of straight back. */
static const s_PcDiagLegClip PC_DIAG_LEG_CLIPS[] = {
    { ANIM_STATUS(HarryAnim_WalkForward,  true), 0,                 0,                  Q12(0.0f),  Q12(0.0f),   Q12_ANGLE(45.0f) },
    { ANIM_STATUS(HarryAnim_WalkBackward, true), 0,                 0,                  Q12(0.0f),  Q12(0.0f),  -Q12_ANGLE(45.0f) },
    { ANIM_STATUS(HarryAnim_RunForward,   true), HarryAnim_RunLeft, HarryAnim_RunRight, Q12(0.0f), -Q12(0.06f),  Q12_ANGLE(0.0f) },
};

static q19_12        s_DiagLegWeight;
static q19_12        s_DiagLegFade;
static s32           s_DiagLegSide;
static GsCOORDINATE2 s_DiagLegStrafe[HarryBone_Count];
static MATRIX        s_DiagLegLast[HarryBone_Count];

/* Only channels the clip keys are mixed. Bones without keyed translation (thighs,
 * shins, feet) keep the offset Anim_BoneInit wrote once and the anim never
 * rewrites it, so pulling it toward the scratch pose compounded frame over frame
 * and folded the legs into the hips. */
static void Pc_DiagLegMix(MATRIX* dst, const MATRIX* src, q19_12 w, const s_AnmBindPose* bind)
{
    float fw = w / 4096.0f;
    float m[3][3];
    float len[3];
    float d;
    s32   i;
    s32   j;
    s32   k;

    for (i = 0; i < 3; i++)
    {
        float la = 0.0f;
        float lb = 0.0f;

        for (j = 0; j < 3; j++)
        {
            la     += (float)dst->m[i][j] * dst->m[i][j];
            lb     += (float)src->m[i][j] * src->m[i][j];
            m[i][j] = dst->m[i][j] + (src->m[i][j] - dst->m[i][j]) * fw;
        }
        len[i] = sqrtf(la) + (sqrtf(lb) - sqrtf(la)) * fw;
        if (bind->translationDataIdx >= 0)
        {
            dst->t[i] += ((src->t[i] - dst->t[i]) * w) >> Q12_SHIFT;
        }
    }

    if (bind->rotationDataIdx < 0)
    {
        return;
    }

    /* A component lerp between clips whose hips sit up to ~60 degrees apart
     * shrinks the rows toward the chord and visibly thins the legs. Restore an
     * orthogonal basis at the source clips' own row length (retail keyframes
     * top out at 4064, not 4096). */
    for (i = 0; i < 3; i++)
    {
        for (k = 0; k < i; k++)
        {
            d = m[i][0] * m[k][0] + m[i][1] * m[k][1] + m[i][2] * m[k][2];
            for (j = 0; j < 3; j++)
            {
                m[i][j] -= d * m[k][j];
            }
        }
        d = sqrtf(m[i][0] * m[i][0] + m[i][1] * m[i][1] + m[i][2] * m[i][2]);
        if (d < 1e-3f)
        {
            return;
        }
        for (j = 0; j < 3; j++)
        {
            m[i][j] /= d;
        }
    }

    for (i = 0; i < 3; i++)
    {
        for (j = 0; j < 3; j++)
        {
            dst->m[i][j] = (s16)lrintf(m[i][j] * len[i]);
        }
    }
}

static void Pc_DiagonalLegsApply(s_SubCharacter* player, s_AnmHeader* anmHdr, GsCOORDINATE2* coords)
{
    const s_PcDiagLegClip* clip = NULL;
    q19_12                 target;
    q19_12                 step;
    s32                    mZ;
    s32                    mX;
    s32                    i;

    if (coords != g_SysWork.playerBoneCoords || anmHdr == NULL || anmHdr->boneCount != HarryBone_Count ||
        anmHdr->keyframeCount <= HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_RunRight, true)].endKeyframeIdx)
    {
        s_DiagLegWeight = Q12(0.0f);
        s_DiagLegFade   = Q12(0.0f);
        return;
    }

    for (i = 0; i < ARRAY_SIZE(PC_DIAG_LEG_CLIPS); i++)
    {
        if (player->model.anim.status == PC_DIAG_LEG_CLIPS[i].baseStatus)
        {
            clip = &PC_DIAG_LEG_CLIPS[i];
            break;
        }
    }

    step = Q12_MULT(g_DeltaTime, Q12(4.0f));
    if (clip != NULL)
    {
        /* 2D control zeroes the stepping holds, and only the TPS shim's diagonal
         * branch sets a non-zero heading, so this is exactly "moving diagonally
         * under an alternate camera". */
        mZ     = ((g_Player_IsMovingForward & 1) ? 1 : 0) - (g_Player_IsMovingBackward ? 1 : 0);
        mX     = (g_Player_IsSteppingRightHold ? 1 : 0) - (g_Player_IsSteppingLeftHold ? 1 : 0);
        target = (g_DebugThirdPersonCam && mZ != 0 && mX != 0 && g_Player_HeadingAngle != Q12_ANGLE(0.0f))
                     ? (clip->turn != 0 ? Q12(1.0f) : Q12(0.5f))
                     : Q12(0.0f);
        if (clip->turn != 0)
        {
            // Twice the range, same ~0.125s ease.
            step *= 2;
        }

        // Swapping sides drains to the base clip first instead of snapping to the other strafe.
        if (target != Q12(0.0f) && mX != s_DiagLegSide)
        {
            if (s_DiagLegWeight == Q12(0.0f))
            {
                s_DiagLegSide = mX;
            }
            else
            {
                target = Q12(0.0f);
            }
        }

        if (s_DiagLegWeight < target)
        {
            s_DiagLegWeight = MIN(s_DiagLegWeight + step, target);
        }
        else
        {
            s_DiagLegWeight = MAX(s_DiagLegWeight - step, target);
        }
    }
    else if (s_DiagLegWeight > Q12(0.0f))
    {
        /* The next clip's own blend-in starts from the base clip's keyframe, not
         * from the bones, so ease off the last blended pose instead of dropping it. */
        s_DiagLegWeight = Q12(0.0f);
        s_DiagLegFade   = Q12(1.0f);
    }

    if (s_DiagLegWeight > Q12(0.0f) && clip->turn != 0)
    {
        // Yaw in the hips' parent (root) space: rows 0 and 2 rotate about Y.
        MATRIX* m     = &coords[HarryBone_Hips].coord;
        q19_12  angle = Q12_MULT(clip->turn * s_DiagLegSide, s_DiagLegWeight);
        q19_12  c     = Math_Cos(angle);
        q19_12  s     = Math_Sin(angle);
        s32     j;

        for (j = 0; j < 3; j++)
        {
            s32 r0 = m->m[0][j];
            s32 r2 = m->m[2][j];

            m->m[0][j] = (s16)((c * r0 + s * r2) >> Q12_SHIFT);
            m->m[2][j] = (s16)((c * r2 - s * r0) >> Q12_SHIFT);
        }
        coords[HarryBone_Hips].flg = false;
    }
    else if (s_DiagLegWeight > Q12(0.0f))
    {
        s_AnimInfo* base = &HARRY_BASE_ANIM_INFOS[clip->baseStatus];
        s_AnimInfo* side = &HARRY_BASE_ANIM_INFOS[ANIM_STATUS((s_DiagLegSide > 0) ? clip->rightAnim : clip->leftAnim, true)];
        s32         baseLen = base->endKeyframeIdx + 1 - base->startKeyframeIdx;
        s32         sideLen = side->endKeyframeIdx + 1 - side->startKeyframeIdx;
        q19_12      phase;
        s32         kf0;
        s32         kf1;

        phase  = (player->model.anim.time - Q12(base->startKeyframeIdx)) / baseLen;
        phase += (s_DiagLegSide > 0) ? clip->rightPhase : clip->leftPhase;
        phase  = Q12_FRACT(phase) * sideLen;

        kf0 = side->startKeyframeIdx + FP_FROM(phase, Q12_SHIFT);
        kf1 = kf0 + 1;
        if (kf1 > side->endKeyframeIdx)
        {
            kf1 = side->startKeyframeIdx;
        }

        Anim_BoneUpdate(anmHdr, s_DiagLegStrafe, kf0, kf1, Q12_FRACT(phase));
        for (i = HarryBone_Hips; i < HarryBone_Count; i++)
        {
            Pc_DiagLegMix(&coords[i].coord, &s_DiagLegStrafe[i].coord, s_DiagLegWeight, &anmHdr->bindPoses[i]);
        }
    }

    if (s_DiagLegFade > Q12(0.0f))
    {
        for (i = HarryBone_Hips; i < HarryBone_Count; i++)
        {
            Pc_DiagLegMix(&coords[i].coord, &s_DiagLegLast[i], s_DiagLegFade, &anmHdr->bindPoses[i]);
        }
        s_DiagLegFade = MAX(s_DiagLegFade - (step * 2), Q12(0.0f));
    }
    else if (s_DiagLegWeight > Q12(0.0f))
    {
        for (i = HarryBone_Hips; i < HarryBone_Count; i++)
        {
            s_DiagLegLast[i] = coords[i].coord;
        }
    }
}
#endif

void Player_AnimUpdate(s_SubCharacter* player, s_PlayerExtra* extra, s_AnmHeader* anmHdr, GsCOORDINATE2* coords) // 0x80071968
{
    s_AnimInfo* animInfo;

    switch (g_SysWork.playerWork.extra.state)
    {
        case PlayerState_Unk61:
        case PlayerState_Unk62:
        case PlayerState_Unk63:
        case PlayerState_Unk64:
        case PlayerState_Unk65:
        case PlayerState_Unk66:
        case PlayerState_Unk67:
        case PlayerState_Unk68:
        case PlayerState_Unk69:
        case PlayerState_Unk76:
        case PlayerState_Unk77:
        case PlayerState_Unk78:
        case PlayerState_Unk79:
        case PlayerState_Unk80:
        case PlayerState_Unk83:
        case PlayerState_Unk84:
        case PlayerState_Unk85:
        case PlayerState_Unk86:
        case PlayerState_Unk87:
        case PlayerState_Unk88:
        case PlayerState_Unk93:
        case PlayerState_Unk94:
        case PlayerState_Unk95:
        case PlayerState_Unk97:
        case PlayerState_Unk98:
        case PlayerState_Unk99:
        case PlayerState_Unk100:
        case PlayerState_Unk102:
        case PlayerState_Unk103:
        case PlayerState_Unk104:
        case PlayerState_Unk105: // Moving an object. (Hospital Basement Otherworld and Motel)
        case PlayerState_Unk107:
        case PlayerState_Unk108:
        case PlayerState_Unk111:
        case PlayerState_Unk112:
        case PlayerState_Unk118:
        case PlayerState_Unk119:
        case PlayerState_Unk122:
        case PlayerState_Unk134:
        case PlayerState_Unk136:
        case PlayerState_Unk137:
        case PlayerState_Unk138:
        case PlayerState_Unk139:
        case PlayerState_Unk141: // Throwing disinfective alcohol scene. (Hospital Basement Otherworld)
        case PlayerState_Unk142:
        case PlayerState_Unk143:
        case PlayerState_Unk144:
        case PlayerState_Unk145:
        case PlayerState_Unk146:
        case PlayerState_Unk147:
        case PlayerState_Unk148:
        case PlayerState_Unk152:
        case PlayerState_Unk162:
            break;

        case PlayerState_Unk54:
            func_80071968_Switch0();
            break;

        case PlayerState_None:
            switch (g_SysWork.playerWork.extra.upperBodyState)
            {
                case PlayerUpperBodyState_RunForward:
                case PlayerUpperBodyState_RunRight:
                case PlayerUpperBodyState_RunLeft:
                    func_80071968_Switch0();
                    break;

                default:
                    func_80071968_Switch1();
                    break;
            }
            break;

        default:
        case PlayerState_Combat:
        case PlayerState_Idle:
        case PlayerState_FallForward:
        case PlayerState_FallBackward:
        case PlayerState_KickEnemy:
        case PlayerState_StompEnemy:
        case PlayerState_Unk7:
        case PlayerState_Death:
        case PlayerState_InstantDeath:
        case PlayerState_EnemyGrabTorsoFront:
        case PlayerState_Unk11:
        case PlayerState_Unk12:
        case PlayerState_EnemyGrabTorsoBack:
        case PlayerState_EnemyGrabLegsFront:
        case PlayerState_EnemyGrabLegsBack:
        case PlayerState_EnemyReleaseUpperFront:
        case PlayerState_Unk17:
        case PlayerState_Unk18:
        case PlayerState_DamageHead:
        case PlayerState_EnemyReleaseUpperBack:
        case PlayerState_EnemyReleaseLowerFront:
        case PlayerState_EnemyReleaseLowerBack:
        case PlayerState_DamageTorsoBack:
        case PlayerState_DamageTorsoFront:
        case PlayerState_DamageTorsoRight:
        case PlayerState_DamageTorsoLeft:
        case PlayerState_DamageFeetFront:
        case PlayerState_DamageFeetBack:
        case PlayerState_DamagePushBack:
        case PlayerState_DamagePushFront:
        case PlayerState_Unk31:
        case PlayerState_EnemyGrabNeckFront:
        case PlayerState_EnemyGrabNeckBack:
        case PlayerState_Unk34:
        case PlayerState_Unk35:
        case PlayerState_Unk36:
        case PlayerState_EnemyGrabPinnedFrontStart:
        case PlayerState_EnemyGrabPinnedBackStart:
        case PlayerState_EnemyGrabPinnedFront:
        case PlayerState_EnemyGrabPinnedBack:
        case PlayerState_EnemyReleasePinnedFront:
        case PlayerState_EnemyReleasePinnedBack:
        case PlayerState_Unk43:
        case PlayerState_Unk44:
        case PlayerState_DamageThrownFront:
        case PlayerState_DamageThrownBack:
        case PlayerState_OnFloorFront:
        case PlayerState_OnFloorBehind:
        case PlayerState_GetUpFront:
        case PlayerState_GetUpBack:
        case PlayerState_Unk51:
        case PlayerState_Unk52:
        case PlayerState_Unk53:
        case PlayerState_Unk55:
        case PlayerState_Unk156:
        case PlayerState_Unk157:
        case PlayerState_Unk58:
        case PlayerState_Unk59: // Interacting with vines. (Hospital Basement Otherworld)
        case PlayerState_Unk60: // Interacting with vines without disinfective alcohol applied. (Hospital Basement Otherworld)
        case PlayerState_Unk70:
        case PlayerState_Unk71:
        case PlayerState_Unk72:
        case PlayerState_Unk73:
        case PlayerState_Unk74:
        case PlayerState_Unk75:
        case PlayerState_Unk81: // Burning vines scene. (Hospital Basement Otherworld)
        case PlayerState_Unk82:
        case PlayerState_Unk89:
        case PlayerState_Unk90:
        case PlayerState_Unk91:
        case PlayerState_Unk92:
        case PlayerState_Unk96:
        case PlayerState_Unk101:
        case PlayerState_Unk106:
        case PlayerState_Unk109:
        case PlayerState_Unk110:
        case PlayerState_Unk113:
        case PlayerState_Unk114:
        case PlayerState_Unk115:
        case PlayerState_Unk116:
        case PlayerState_Unk117:
        case PlayerState_Unk120:
        case PlayerState_Unk121:
        case PlayerState_Unk123:
        case PlayerState_Unk124:
        case PlayerState_Unk125:
        case PlayerState_Unk126:
        case PlayerState_Unk127:
        case PlayerState_Unk128:
        case PlayerState_Unk129:
        case PlayerState_Unk130:
        case PlayerState_Unk131:
        case PlayerState_Unk132:
        case PlayerState_Unk133:
        case PlayerState_Unk135:
        case PlayerState_Unk140:
        case PlayerState_Unk149:
        case PlayerState_Unk150:
        case PlayerState_Unk151:
        case PlayerState_Unk153:
        case PlayerState_Unk154:
        case PlayerState_Unk155:
        case PlayerState_Unk56:
        case PlayerState_Unk57:
        case PlayerState_Unk158:
        case PlayerState_Unk159:
        case PlayerState_Unk160:
        case PlayerState_Unk161:
            func_80071968_Switch1();
            break;
    }

    if (!g_Player_IsInWalkToRunTransition)
    {
#ifdef SH_PC_PORT
        s_walkRunBlendTime = 0;
#endif
        // Disable upper body bones before playing anim.
        g_SysWork.playerWork.extra.disabledAnimBones = HARRY_UPPER_BODY_BONE_MASK;

        animInfo = &HARRY_BASE_ANIM_INFOS[player->model.anim.status];
        animInfo->playbackFunc(&player->model, anmHdr, coords, animInfo);
#ifdef SH_PC_PORT
        Pc_DiagonalLegsApply(player, anmHdr, coords);
#endif

        // Re-enable upper body bones, disable lower body bones.
        g_SysWork.playerWork.extra.disabledAnimBones = HARRY_LOWER_BODY_BONE_MASK;

        animInfo = &HARRY_BASE_ANIM_INFOS[extra->model.anim.status];
        animInfo->playbackFunc(&extra->model, anmHdr, coords, animInfo);
        return;
    }

    // Disable upper body bones before playing anim.
    g_SysWork.playerWork.extra.disabledAnimBones = HARRY_UPPER_BODY_BONE_MASK;
    player->model.anim.status                     = ANIM_STATUS(HarryAnim_Still, false);

    animInfo = &HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)];
    animInfo->playbackFunc(&player->model, anmHdr, coords, animInfo);
#ifdef SH_PC_PORT
    Pc_DiagonalLegsApply(player, anmHdr, coords);
#endif

    // Re-enable upper body bones, disable lower body bones.
    g_SysWork.playerWork.extra.disabledAnimBones = HARRY_LOWER_BODY_BONE_MASK;

    animInfo = &HARRY_BASE_ANIM_INFOS[extra->model.anim.status];
    animInfo->playbackFunc(&extra->model, anmHdr, coords, animInfo);

    if (player->model.anim.status == HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus)
    {
        g_Player_IsInWalkToRunTransition = false;
    }

#ifdef SH_PC_PORT
    /* The equality above is the flag's ONLY exit, and while the flag is set
     * Player_Update (~:855) zeroes every player input flag each frame. Anything
     * that rewrites player->model.anim.status between frames starves that exit:
     * the branch above force-sets Still and replays it from the top, so the link
     * never arrives. A reaction state does exactly that, and the cycle is
     * self-sustaining -- Player_ReceiveDamage runs the line before the input
     * clear, while the damage path stashes the hit in D_800C4560 and returns
     * (~:10124), so no state change ever breaks it. Several Night Flutters
     * pecking at once reproduced it: Harry stood or ran in place with dead input
     * until an attack happened to land through one of the non-deferred cases.
     *
     * The blend is ~0.1s of cosmetics, so bound it. Q12(0.5f) is a 5x margin
     * here and is NOT the threshold that cut get-ups short (see
     * Pc_ReactionStateStuck): those reaction anims run about two seconds, this
     * is one short link. */
    s_walkRunBlendTime += g_DeltaTime;
    if (g_Player_IsInWalkToRunTransition && s_walkRunBlendTime > Q12(0.5f))
    {
        SH_DBG("[WALKRUN] transition blend never linked (%dms, anim status 0x%X) - force-clearing; input was dead",
               (s_walkRunBlendTime * 1000) >> Q12_SHIFT, player->model.anim.status);
        g_Player_IsInWalkToRunTransition = false;
        s_walkRunBlendTime               = 0;
    }
#endif
}

#ifdef SH_PC_PORT
/* Stuck-state net for the map-table reaction anims (the release, get-up and
 * damage families in Player_LogicUpdate). Those states exit only on
 * keyframeIdx == field_38[D_800AF220].keyframeIdx_6, which a map carrying no
 * row for the anim can never satisfy. A clock since state entry cannot tell
 * "never going to end" from "still playing": at Q12(0.5f) it cut every real
 * get-up and pin release short and snapped Harry upright mid-animation (those
 * anims run around two seconds). The keyframe counter can tell them apart. A
 * playing anim advances it every keyframe period, tens of ms even at the
 * slowest rate in the anim tables, while a finished or dataless one never
 * moves it again. Exit once it has sat still far longer than any keyframe
 * period. The absolute ceiling only covers a row that loops forever; no anim
 * here legitimately runs that long. Both counters are watched because the
 * damage family exits on the upper-body anim and the release family on the
 * body anim. Keyframe-based, so 30 and 240 fps behave identically. */
static bool Pc_ReactionStateStuck(s32 state, s32 bodyKf, s32 upperKf)
{
    static s32    s_prevState   = -1;
    static s32    s_prevBodyKf  = -1;
    static s32    s_prevUpperKf = -1;
    static q19_12 s_stillTime   = 0;
    static q19_12 s_stateTime   = 0;

    if (state != s_prevState)
    {
        s_stateTime = 0;
        s_stillTime = 0;
    }
    else if (bodyKf != s_prevBodyKf || upperKf != s_prevUpperKf)
    {
        s_stillTime = 0;
    }
    else
    {
        s_stillTime += g_DeltaTime;
    }
    s_stateTime += g_DeltaTime;

    s_prevState   = state;
    s_prevBodyKf  = bodyKf;
    s_prevUpperKf = upperKf;

    if (s_stillTime <= Q12(1.0f) && s_stateTime <= Q12(10.0f))
    {
        return false;
    }

    SH_DBG("[GRABGUARD] state %d anim stopped short of its end keyframe (kf %d/%d still %dms, in state %dms) - force-exiting",
           state, bodyKf, upperKf, (s_stillTime * 1000) >> Q12_SHIFT, (s_stateTime * 1000) >> Q12_SHIFT);

    s_prevState = -1;
    s_stillTime = 0;
    s_stateTime = 0;
    return true;
}
#endif


#ifdef SH_PC_PORT
/* World yaw of the ground direction that runs straight UP THE SCREEN where the
 * player stands, from the matrix the frame was drawn with.
 *
 * The camera's own look yaw is that direction only at the middle of the
 * picture. Off centre, and the fixed cameras keep Harry off centre in every
 * tight room, a walk along the look yaw drifts across the screen toward the
 * vanishing point, so "up" on the stick was visibly not up. The bearing from
 * the camera to Harry is right for a level camera and wrong for a steep one.
 * This is the exact answer for both: the ground direction along which his
 * screen X does not change, pointing the way his screen Y falls. */
static int Pc_2dScreenUpYaw(const VECTOR3* pos, q3_12* yawOut)
{
    extern MATRIX GsWSMATRIX;
    const MATRIX* m = &GsWSMATRIX;
    float p[3] = { (float)pos->vx / 16.0f, (float)pos->vy / 16.0f, (float)pos->vz / 16.0f };
    float v[3], a, b, len;
    int   i;

    for (i = 0; i < 3; i++)
        v[i] = ((float)m->m[i][0] * p[0] + (float)m->m[i][1] * p[1] + (float)m->m[i][2] * p[2]) / 4096.0f + (float)m->t[i];
    /* Behind the camera or on top of it: no screen position to speak of. */
    if (v[2] < 64.0f)
        return 0;
    a = -((float)m->m[0][2] * v[2] - v[0] * (float)m->m[2][2]);
    b =   (float)m->m[0][0] * v[2] - v[0] * (float)m->m[2][0];
    if (((float)m->m[1][0] * v[2] - v[1] * (float)m->m[2][0]) * a +
        ((float)m->m[1][2] * v[2] - v[1] * (float)m->m[2][2]) * b > 0.0f)
    {
        a = -a;
        b = -b;
    }
    len = sqrtf(a * a + b * b);
    if (len < 1.0f)
        return 0;
    *yawOut = Q12_ANGLE_NORM_U(ratan2((s32)(a / len * 4096.0f), (s32)(b / len * 4096.0f)) + Q12_ANGLE(360.0f));
    return 1;
}
#endif

void Player_LogicUpdate(s_SubCharacter* player, s_PlayerExtra* extra, GsCOORDINATE2* coords) // 0x80071CE8
{
    SVECTOR       playerAngles;
    q3_12         headingAngle0;
    q3_12         headingAngle1;
    q3_12         angle;
    s16           sp1E;
    s32           temp_a2;
    s32           temp_s0;
    s32           var_v1_5;
    s32           temp_s0_3;
    q19_12        deltaPosX;
    q19_12        deltaPosZ;
    s32           temp_v1_12;
    s32           temp_v1_13;
    e_PlayerState thrownState;
    s32           grabFreeInputCount;
    e_PlayerState romperAttackState;
    e_PlayerState enemyGrabReleaseState;
    q3_12         unkDistThreshold;
    q3_12         npcDist;
    s32           npcIdx;
    s32           animStatus;
    s32           temp;
    s_Model**     models; // Maybe model pointer array?
    s_Model*      model;

    #define playerExtra g_SysWork.playerWork.extra

    animStatus = ANIM_STATUS(HarryAnim_Still, false);

    Game_TimerUpdate();

    D_800C4550                              = 0;
    D_800C454C                              = 0;
    player->properties.player.field_10C >>= 1;

    if (player->flags & CharaFlag_Unk4)
    {
        player->properties.player.timer_110 += g_DeltaTime;
    }

    if (player->properties.player.timer_110 > D_800C45EC)
    {
        player->properties.player.timer_110 = Q12(0.0f);
        player->flags &= ~CharaFlag_Unk4;
    }

    if (playerProps.gasWeaponPowerTimer != Q12(0.0f))
    {
        playerProps.gasWeaponPowerTimer -= g_DeltaTime;
    }

    playerProps.gasWeaponPowerTimer = CLAMP(playerProps.gasWeaponPowerTimer, Q12(0.0f), Q12(60.0f));

    if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) ||
        g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
    {
        func_8004C564(g_SysWork.playerCombat.weaponAttack, (playerProps.gasWeaponPowerTimer != 0) ? 4 : 2);
    }

    g_SavegamePtr->healthSaturation -= g_DeltaTime;
    g_SavegamePtr->healthSaturation = CLAMP(g_SavegamePtr->healthSaturation, Q12(0.0f), Q12(300.0f));

    if (g_SavegamePtr->healthSaturation != Q12(0.0f))
    {
        g_SysWork.playerWork.player.health += g_DeltaTime;
        g_SysWork.playerWork.player.health  = CLAMP(g_SysWork.playerWork.player.health, Q12(0.0f), Q12(100.0f));
    }

    if (g_SavegamePtr->mapIdx == MapIdx_MAP2_S00)
    {
        g_MapOverlayHdr.func_108();
    }

#ifdef SH_PC_PORT
    /* Force hold-to-aim mode BEFORE Player_Controller runs. The original
     * supports both modes (toggle for PSX, hold for "extra weapon
     * control"). PC keyboard play assumes hold semantics, but a savegame
     * load may set this to 0 (toggle), and Player_Controller reads the
     * value live to wire g_Player_IsAiming. If we set it after Player_
     * Controller, the input flag for THIS frame is wrong, and the upper-
     * body state machine bounces aim on/off (Harry stuck in readied
     * pose, can't fire, can't release shift). Pin every frame. */
    g_GameWork.config.extraWeaponCtrl = 1;
#endif

    if (g_DeltaTime != Q12(0.0f))
    {
        Player_Controller();
    }

    switch (playerExtra.state)
    {
        case PlayerState_Idle:
            playerProps.moveSpeed = Q12(0.0f);
            func_8005545C(&playerAngles);
            playerProps.quickTurnHeadingAngle = playerAngles.vy;

            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_LookAround, false);
                extra->model.stateStep++;
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_LookAround, false);
                player->model.stateStep++;
            }

            // If player is not performing a movement.
#ifdef SH_PC_PORT
            /* PC: also fall through to None/Combat if aim is held with a
             * weapon equipped — the aim/fire shim lives in the PC PORT
             * block of the None/Combat case and otherwise never runs while
             * Harry is standing still. Player_Controller doesn't fold R2
             * into HasActionInput (only Cross/run do that on PSX). */
            {
                extern int g_PcRearLookActive;
                u16 aimBtn  = g_GameWorkPtr->config.controllerConfig.aim;
                bool aimHeld   = (g_Controller0->heldBtnFlags & aimBtn) != 0 && !g_PcRearLookActive;
                bool hasWeapon = (g_SysWork.playerCombat.weaponAttack != (s8)NO_VALUE);
                if (!aimHeld || !hasWeapon)
                {
                    if (!(g_Player_HasMoveInput | g_Player_HasActionInput))
                    {
                        break;
                    }
                }
            }
#else
            if (!(g_Player_HasMoveInput | g_Player_HasActionInput))
            {
                break;
            }
#endif

            Player_ExtraStateSet(player, extra, PlayerState_None);

        case PlayerState_None:
        case PlayerState_Combat:
#ifdef SH_PC_PORT
            /* movement_original=1 (default): run the PSX lower-body state machine
             * state machine instead of the PC movement shim below. This is the
             * authored 36-state system — acceleration toward speed-zone maxima,
             * run-into-wall smack (RunForwardWallStop L/R foot variants),
             * stumble, quick-turn, keyframe-bound sidesteps, exhaustion idles,
             * and analog pressure walking. The shim replaced it because the
             * collision calls crashed early in the port; real collision has
             * been enabled for months, so the blocker is believed gone.
             * Runtime-verified 2026-06-10 (walk/run/sidestep/jump-back/wall smack
             * /exhaustion). The TPS debug cam still needs the shim below
             * (it owns input mapping + body yaw). */
            /* An attract demo replays input recorded against the authored PSX
             * machine, so it must run through that machine whatever the player
             * has configured -- the shim's own speeds and input mapping would
             * make the playback drift within seconds. */
            if ((g_SysWork.sysFlags & SysFlag_DemoActive) ||
                (g_PcConfig.movementOriginal && !g_DebugThirdPersonCam &&
                 !(g_PcConfig.control2d && !g_PcFpsCam && !g_SysWork.playerCombat.isAiming)))
            {
                s_pcShimMoving = 0;
                /* 2D screen-relative control (classic camera, not aiming) takes the
                 * shim path below so it can drive Harry from the camera basis. While
                 * aiming, or with 2D off, the native lower-body machine runs (vanilla
                 * tank movement + aim). */
                /* Quick Turn (bound button): enter the native animated 180 state
                 * before the lower-body machine runs. Only from grounded locomotion
                 * / idle / aim-locomotion (never mid quick-turn, jump-back, stumble,
                 * attack or reload). The state machine plays HarryAnim_QuickTurn* and
                 * rotates at the native rate to completion. */
                {
                    extern int g_PcQuickTurnRequest;
                    if (g_PcQuickTurnRequest)
                    {
                        int _lb = g_SysWork.playerWork.extra.lowerBodyState;
                        g_PcQuickTurnRequest = 0;
                        /* Same guard as the native Player_CharaTurn_0 call sites: during a
                         * walk<->run transition Player_AnimUpdate forces the legs onto the
                         * Still blend every frame, which overwrites the QuickTurn anim this
                         * state sets once on stateStep 0. The blend then links to the walk/
                         * run loop and the state waits forever for a QuickTurn keyframe:
                         * legs walking in place, upper body frozen, no input. */
                        if (!g_Player_IsInWalkToRunTransition &&
                            (_lb <= PlayerLowerBodyState_RunLeft ||
                             (_lb >= PlayerLowerBodyState_Aim && _lb <= PlayerLowerBodyState_AimRunLeft)))
                        {
                            int _aim = (_lb < PlayerLowerBodyState_Aim) ? 0 : 20;
                            g_SysWork.playerWork.extra.lowerBodyState =
                                (e_PlayerLowerBodyState)(_aim + PlayerLowerBodyState_QuickTurnRight);
                            player->model.stateStep    = 0;
                            player->model.controlState = 0;
                        }
                    }
                }

                Player_LowerBodyUpdate(player, extra);

                if (playerExtra.state < (u32)PlayerState_Idle)
                {
                    Player_UpperBodyUpdate(player, extra);
                }
                break;
            }

            /* PC movement shim (default path). Replaces Player_LowerBodyUpdate:
             * sets D_800C4550 and rotation from input. The post-switch code at
             * the end of Player_LogicUpdate copies D_800C4550 to moveSpeed,
             * applies gravity, and sets the rotation matrix. Originally added
             * because the lower-body collision calls crashed; kept as default
             * until movement_original is verified. */
            {
                /* Turn speed: 120°/sec target (matches 60fps Q12_ANGLE(2.0f)
                 * per-frame behavior). Scale by deltaTime so 30fps gets ~4°
                 * per frame and 60fps gets ~2°, both equating to ~120°/sec.
                 * Was previously hardcoded Q12_ANGLE(2.0f) which made 30fps
                 * feel half as responsive as 60fps. */
                q3_12 turnSpeed = TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12_ANGLE(4.0f));

                s_pcShimMoving = 1;

                /* 2D screen-relative control: input maps to camera-relative
                 * directions and Harry turns to face the move direction. Active
                 * for any non-FPS camera style when enabled, EXCEPT while aiming
                 * (aiming keeps the classic/TPS behaviour). */
                /* A demo replays recorded input against the authored movement
                 * machine. 2D control retargets that input to the camera basis,
                 * so leaving it on makes the playback drift apart. */
                int pc2dActive = g_PcConfig.control2d && !g_PcFpsCam &&
                                 !g_SysWork.playerCombat.isAiming &&
                                 !(g_SysWork.sysFlags & SysFlag_DemoActive);

                /* TPS mode: Harry's body always tracks the camera yaw, so
                 * WASD is always relative to Harry (== relative to camera).
                 * W = forward, S = back, A/D = strafe in Harry's frame.
                 * Mouse rotates the camera, body follows automatically. */
                if (pc2dActive) {
                    /* === 2D screen-relative movement ===
                     * Map the stick/8-way input into the CAMERA's screen frame, travel
                     * along the resulting world direction immediately, and slew the mesh
                     * to face it. Works under the fixed classic camera (the authentic SH
                     * "2D control type") and under the TPS/OTS orbit camera (twin-stick). */
                    s32  held  = g_Controller0->heldBtnFlags;
                    int  fwd   = (g_sdlKeyboardState[SDL_SCANCODE_W] != 0) || (held & (ControllerFlag_LStickUp    | ControllerFlag_DpadUp));
                    int  back  = (g_sdlKeyboardState[SDL_SCANCODE_S] != 0) || (held & (ControllerFlag_LStickDown  | ControllerFlag_DpadDown));
                    int  left  = (g_sdlKeyboardState[SDL_SCANCODE_A] != 0) || (held & (ControllerFlag_LStickLeft  | ControllerFlag_DpadLeft));
                    int  right = (g_sdlKeyboardState[SDL_SCANCODE_D] != 0) || (held & (ControllerFlag_LStickRight | ControllerFlag_DpadRight));
                    int  inX   = (right ? 1 : 0) - (left ? 1 : 0);
                    int  inZ   = (fwd   ? 1 : 0) - (back ? 1 : 0);
                    int  anyInput = (inX != 0) || (inZ != 0);
                    /* Full-360 analog: past a small deadzone the left stick drives a
                     * continuous direction (keyboard/D-pad stay inherently 8-way,
                     * authentic to the PS2 d-pad).
                     * forward = -leftY, right = +leftX (joy.c ControllerData_AnalogToDigital).
                     * Deadzone radius 24 of the 128-unit stick (~19%): this scheme steers
                     * purely by ABSOLUTE stick angle, so a fat gate (the old 40, ~31%)
                     * eats exactly the fine angle-cutting it depends on. */
                    s32  a2dX   = (s32)g_Controller0->analogController.leftX - 128;
                    s32  a2dY   = (s32)g_Controller0->analogController.leftY - 128;
                    int  a2dUse = (a2dX * a2dX + a2dY * a2dY) >= (24 * 24);
                    s32  inXv   = a2dUse ?  a2dX : inX;
                    s32  inZv   = a2dUse ? -a2dY : inZ;
                    q3_12 move2dYaw   = 0;  /* WORLD heading Harry should TRAVEL along (stick relative to camera) */
                    int   have2dMove  = 0;
                    if (a2dUse) anyInput = 1;

                    /* Camera "into the screen" yaw (world Q12 angle). Orbit cam =
                     * g_TpsCamYaw directly; fixed classic cam = the camera's OWN world
                     * look yaw, vwGetViewAngle() -> worldang.vy.
                     *
                     * NOT the camera->Harry bearing this used to compute. The bearing is
                     * not the screen axis: travelling along a bearing-derived basis makes
                     * Harry's velocity permanently perpendicular to the camera->Harry
                     * radius, so dR/dt is identically 0 and dtheta/dt = v/R — a closed
                     * orbit centred on the camera (~8.4 s per lap at R=4). That, not lag,
                     * was the "runs in circles" report, and it also made shot changes
                     * nearly undetectable, because SH1 changes shots mostly by changing
                     * the look ANGLE with little camera translation.
                     *
                     * worldang.vy is the yaw whose (sin, cos) is the camera FORWARD axis
                     * — same sense as the old bearing, so no 180 offset. Proofs:
                     * Vw_SetLookAtMatrix stores ratan2(target-cam) and vwMatrixToAngleYXZ
                     * reads it back out of column 2; vwAngleToVector builds (sin,cos) and
                     * vcMakeNormalWatchTgtPos places the FIX_ANG watch target at
                     * cam_pos + 0.25*dir(fix_ang_y); the debug fly-cam steps forward along
                     * +(sin,cos) of cam_ang.vy (vc_util.c:336-337).
                     *
                     * For a fixed-angle shot this is a per-shot WORLD CONSTANT straight
                     * out of the road data, independent of Harry — so a held direction is
                     * a straight world line, and a shot change is directly visible as a
                     * discontinuity in this yaw. */
                    static VECTOR3 s_2dPrevCamPos  = { 0, 0, 0 };
                    static q3_12   s_2dPrevCamYaw  = 0;
                    static int     s_2dHavePrevCam = 0;
                    /* Steering-window lock (see the block below). */
                    static int     s_2dLocked      = 0;
                    static q3_12   s_2dLockHeading = 0;
                    static q3_12   s_2dLockStick   = 0;
                    static q3_12   s_2dTravelYaw   = 0; /* world heading he travelled last frame */
                    static int     s_2dHaveTravel  = 0;
                    static Uint32  s_2dLastRunMs   = 0;
                    static s8      s_2dPrevMapIdx  = -1;
                    static s8      s_2dPrevRoomIdx = -1;
                    q3_12 camYaw  = g_TpsCamYaw;
                    q3_12 lookYaw = g_TpsCamYaw;
                    int   camSnap = 0; /* the fixed cam changed SHOT this frame (teleport OR yaw jump) */

                    /* This path stops running while aiming, in scripted scenes
                     * (g_Player_DisableControl skips Player_LogicUpdate) and in menus.
                     * After such a gap all camera history is stale — a lock would steer
                     * by a camera from before the scene. Drop everything and re-sample
                     * live. Same on a room/map change (R10): the new room's basis is
                     * unrelated to the old one. Short gaps (a few frames' hitch) keep
                     * state, so a shot change spanning a brief aim tap still locks. */
                    {
                        Uint32 nowMs   = SDL_GetTicks();
                        s8     mapIdx  = (g_SavegamePtr != NULL) ? g_SavegamePtr->mapIdx     : (s8)-1;
                        s8     roomIdx = (g_SavegamePtr != NULL) ? g_SavegamePtr->mapRoomIdx : (s8)-1;
                        if ((Uint32)(nowMs - s_2dLastRunMs) > 300 ||
                            mapIdx != s_2dPrevMapIdx || roomIdx != s_2dPrevRoomIdx) {
                            s_2dLocked      = 0;
                            s_2dHavePrevCam = 0;
                            s_2dHaveTravel  = 0;
                        }
                        s_2dLastRunMs   = nowMs;
                        s_2dPrevMapIdx  = mapIdx;
                        s_2dPrevRoomIdx = roomIdx;
                    }

                    if (!g_DebugThirdPersonCam) {
                        VECTOR3 camPos;
                        SVECTOR camAng; // Q3.12
                        vwGetViewAngle(&camAng);
                        vwGetViewPosition(&camPos);
                        camYaw = Q12_ANGLE_NORM_U(camAng.vy + Q12_ANGLE(360.0f));
                        lookYaw = camYaw;

                        /* Shot change, detected from the CAMERA alone: (a) its position
                         * teleporting — the classic hard cut; (b) its own look yaw jumping
                         * faster than any dolly/pan could swing it. Harry's position is
                         * not an input to either test, so his running cannot false-trip
                         * it (the pre-R0 bearing detector could — see d3bc008d2). A pan,
                         * however fast it eases, stays far under 25 deg per 30fps frame
                         * (= 750 deg/s). */
                        if (s_2dHavePrevCam) {
                            s32   cdx   = camPos.vx - s_2dPrevCamPos.vx;
                            s32   cdz   = camPos.vz - s_2dPrevCamPos.vz;
                            q3_12 swing = Math_AngleNormalizeSigned(lookYaw - s_2dPrevCamYaw);
                            if ((s64)cdx * cdx + (s64)cdz * cdz > (s64)Q12(3.0f) * Q12(3.0f) ||
                                ABS(swing) > TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12_ANGLE(25.0f))) {
                                camSnap = 1;
                            }
                        }
                        s_2dPrevCamPos  = camPos;
                        s_2dPrevCamYaw  = lookYaw;
                        s_2dHavePrevCam = 1;
                        /* The stick maps through where he is on screen; the shot-change
                         * test above stays on the look yaw, which his own running cannot
                         * move. */
                        Pc_2dScreenUpYaw(&player->position, &camYaw);
                    } else {
                        /* Orbit cam: the player drives it, it never changes shot. Drop the
                         * fixed-cam history so toggling back to classic doesn't read the
                         * gap as a snap. */
                        s_2dHavePrevCam = 0;
                        s_2dLocked      = 0;
                    }

                    /* Shot-change handling — the SH2(:EE) 2D-control rule, in two clearly
                     * separate halves. Do NOT collapse them back together:
                     *
                     *  PAN  (the normal case): the basis TRACKS LIVE every frame, so
                     *       "forward" is always the current shot's into-screen. Holding
                     *       left/right under a following/panning camera therefore sweeps
                     *       a broad arc — that is correct SH behaviour and is the thing
                     *       both 0d2ae1514 (basis-lock-while-held) and 1c369c3c0
                     *       (heading-lock-on-input-change) destroyed. Both locked on
                     *       INPUT, which cannot tell a pan from a cut. Neither may come
                     *       back.
                     *
                     *  SNAP (the shot actually changed, camSnap): with a direction held,
                     *       LOCK. Harry keeps the world line he is already on instead of
                     *       being re-mapped into a basis that may point back the way he
                     *       came — re-mapping is what walks the player back into the
                     *       trigger they just left and ping-pongs between two shots.
                     *
                     * WHILE LOCKED the stick still steers, +/-45 deg relative to the
                     * stick angle held at lock time, applied to HARRY's heading — the
                     * camera is free to pan without touching him. Pushing outside that
                     * window is the deliberate escape valve back to live tracking, so the
                     * lock can never trap you (this is the mechanism the port was missing
                     * entirely). Neutral input also releases it; the next press re-samples
                     * the current shot. Orbit cam never snaps, so it always tracks. */
                    if (anyInput) {
                        /* Stick angle in the screen frame (0 = into the screen, + = right).
                         * world dir = basis + stick: identical to the old
                         * inZ*forward + inX*right combination, since
                         * inZ*(sin b, cos b) + inX*(cos b, -sin b) = r*(sin(b+s), cos(b+s))
                         * for s = ratan2(inX, inZ). One ratan2 instead of two. */
                        q3_12 stickYaw = ratan2(inXv, inZv);
                        q3_12 targetYaw;

                        if (camSnap && s_2dHaveTravel && !s_2dLocked) {
                            s_2dLocked      = 1;
                            s_2dLockHeading = s_2dTravelYaw;
                            s_2dLockStick   = stickYaw;
                            SH_DBG("[2DSNAP] locked heading %d (stick %d, live cam %d)",
                                   (int)s_2dLockHeading, (int)stickYaw, (int)camYaw);
                        }
                        /* Fixed cameras: a direction, once pushed, is a line in the WORLD
                         * until the stick is let go or pushed somewhere else. These cameras
                         * turn to follow Harry, so a direction read off the live picture
                         * every frame bends as he moves: he could not walk a straight line,
                         * and holding left or right ran him round the camera. The picture
                         * is consulted when the player gives a direction, not while he
                         * holds one. The orbit cameras are the player's own and stay live. */
                        else if (g_PcConfig.control2dHold && !g_DebugThirdPersonCam && !s_2dLocked) {
                            s_2dLocked      = 1;
                            s_2dLockHeading = Q12_ANGLE_NORM_U(camYaw + stickYaw + Q12_ANGLE(360.0f));
                            s_2dLockStick   = stickYaw;
                        }

                        if (s_2dLocked) {
                            q3_12 delta = Math_AngleNormalizeSigned(stickYaw - s_2dLockStick);
                            /* 30 degrees with a held direction: every step of a D-pad or
                             * keyboard is a new direction and is read off the picture, while
                             * a stick still steers finely along the line it is on. */
                            if (ABS(delta) <= (g_PcConfig.control2dHold ? Q12_ANGLE(30.0f) : Q12_ANGLE(45.0f))) {
                                targetYaw = Q12_ANGLE_NORM_U(s_2dLockHeading + delta + Q12_ANGLE(360.0f));
                            } else {
                                s_2dLocked = 0;
                                targetYaw  = Q12_ANGLE_NORM_U(camYaw + stickYaw + Q12_ANGLE(360.0f));
                                SH_DBG("[2DSNAP] steering window exited (delta %d), tracking live", (int)delta);
                            }
                        } else {
                            targetYaw = Q12_ANGLE_NORM_U(camYaw + stickYaw + Q12_ANGLE(360.0f));
                        }

                        move2dYaw      = targetYaw; /* travel this way regardless of facing */
                        have2dMove     = 1;
                        s_2dTravelYaw  = targetYaw;
                        s_2dHaveTravel = 1;

                        if (g_PcConfig.control2dSnap) {
                            /* snap: face the input direction immediately */
                            player->rotation.vy = Q12_ANGLE_NORM_U(targetYaw + Q12_ANGLE(360.0f));
                        } else {
                            /* COSMETIC ONLY: the mesh slews toward the travel direction at
                             * ~900 deg/s so a reversal reads as a spin rather than a pop.
                             * It must never gate movement — see the g_Player_IsMovingForward
                             * assignment below. */
                            q3_12 diff   = Math_AngleNormalizeSigned(targetYaw - player->rotation.vy);
                            q3_12 turn2d = TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12_ANGLE(30.0f));
                            q3_12 step   = diff;
                            if (step >  turn2d) step =  turn2d;
                            if (step < -turn2d) step = -turn2d;
                            player->rotation.vy = Q12_ANGLE_NORM_U(player->rotation.vy + step + Q12_ANGLE(360.0f));
                        }
                    } else {
                        s_2dLocked     = 0;
                        s_2dHaveTravel = 0;
                    }

                    /* Reuse the shim's forward walk/run anim + speed by flagging a
                     * forward move. Harry TRAVELS along the move vector (set via the
                     * heading offset below), not his turning facing.
                     *
                     * NO alignment gate: 2D Type moves the instant you push, in whatever
                     * direction you push, and the body catches up visually. Withholding
                     * this bit until the mesh had swung within ~45 deg made Harry stop
                     * and pivot before every direction change — the "heavy / fighting
                     * you" feel. The mesh slew above is decoration. */
                    g_Player_IsMovingForward     = (g_Player_IsMovingForward & 0x2) | (anyInput ? 1 : 0);
                    g_Player_IsMovingBackward    = 0;
                    /* The stepping HOLDS are deliberately left alone. Turning and
                     * backward are derived from the stick, so 2D owns them and has
                     * to clear them; sidestep is not -- it comes from the dedicated
                     * stepLeft/stepRight binds (L1/R1) that Player_Controller reads
                     * a few lines earlier, and it is a separate control from the
                     * movement stick under every scheme.
                     *
                     * Zeroing them here meant the anim chain below saw holdL/holdR
                     * as 0 no matter how long the button was held, so the sidestep
                     * arm was reachable only through the TAP shift registers, which
                     * age out after 6 ticks: tapping worked, holding did nothing,
                     * and only with 2D controls on. Sidestep now behaves the same
                     * whether 2D is on or off, which is what it should always have
                     * done. The stick still wins when it is pushed, because the
                     * forward arm is tested before the sidestep arm. */
                    g_Player_IsTurningLeft       = 0;
                    g_Player_IsTurningRight      = 0;
                    g_Player_HasMoveInput        = anyInput;
                    {
                        u16 runBtn = g_GameWorkPtr->config.controllerConfig.run;
                        int cfgRun = g_GameWork.config.extraWalkRunCtrl
                                         ? !(held & runBtn) : (held & runBtn) != 0;
                        s32 lx = (s32)g_Controller0->analogController.leftX - 128;
                        s32 ly = (s32)g_Controller0->analogController.leftY - 128;
                        /* altcam_button_sprint ("Always use button based
                         * sprinting"): only the bound run control sprints; stick
                         * magnitude stops mattering. Applies to 2D control under
                         * ANY camera, classic included. */
                        int stickSprint = !g_PcConfig.altButtonSprint &&
                                          (lx * lx + ly * ly) >= (PC_STICK_SPRINT_RADIUS * PC_STICK_SPRINT_RADIUS);
                        g_Player_IsRunning = cfgRun || stickSprint;
                    }
                    /* Travel along the MOVE vector (stick relative to the camera), NOT
                     * Harry's turning facing: set the heading OFFSET = (move dir − facing)
                     * so he goes exactly where the stick points while the body swings to
                     * catch up. The shim moves at rotation.vy + headingAngle (the same
                     * mechanism as diagonal strafe, and how backward walk rides 180).
                     * With the align gate gone this offset can briefly reach 180 during a
                     * full reversal — ~200ms of visible catch-up spin, which is the
                     * intended 2D Type feel, not a bug. */
                    {
                        q3_12 h2d = have2dMove
                                        ? Math_AngleNormalizeSigned(move2dYaw - player->rotation.vy)
                                        : Q12_ANGLE(0.0f);
                        g_Player_HeadingAngle = h2d;
                        g_SysWork.playerWork.player.properties.player.headingAngle = h2d;
                    }
                } else if (g_DebugThirdPersonCam) {
#ifdef SH_PC_PORT
                    /* FPS look-around: while standing still and not aiming in
                     * first-person, DON'T snap the body to the camera — leave
                     * Harry's body/legs put so you can mouse-look around him. The
                     * camera clamps that look to ±90° of the body yaw (straight
                     * left..straight right), so the body "catches up" the moment
                     * you move (the snap below resumes on any move input or while
                     * aiming). TPS/OTS (non-FPS) always snap. */
                    int fpsIdleLook = 0;
                    if (g_PcFpsCam && !g_SysWork.playerCombat.isAiming)
                    {
                        fpsIdleLook = !Pc_AltCamMoveInput();
                    }
                    /* Turn Left/Right at the classic turn rate. */
                    {
                        const s32 held = g_Controller0->heldBtnFlags;
                        const int turn = ((held & ControllerFlag_DpadRight) ? 1 : 0) - ((held & ControllerFlag_DpadLeft) ? 1 : 0);

                        if (turn != 0)
                        {
                            g_TpsCamYaw = Q12_ANGLE_NORM_U(g_TpsCamYaw + turn * turnSpeed + Q12_ANGLE(360.0f));
                        }
                    }
                    if (fpsIdleLook)
                    {
                        /* Body stays put — the ±90° look clamp lives in the camera
                         * (Pc_TpsCamera_Apply). Nothing to do here. */
                    }
                    else
#endif
                    /* Snap body yaw to camera yaw every frame — no lerp,
                     * camera IS the steering. (Future: rotate head bone
                     * separately so only the head tracks the cam while
                     * the body lags slightly.) */
                    player->rotation.vy = Q12_ANGLE_NORM_U(g_TpsCamYaw + Q12_ANGLE(360.0f));

                    /* Invisible-wall ROOT FIX (#42): preserve the aged bit1 of the forward
                     * shift register instead of clobbering it. A bare `= input` here wipes
                     * the 30 Hz-aged history that Player_Controller maintains, so a single
                     * dropped-input frame (a preload frame hitch) reads as "released" and
                     * fires the skid-stop "ran into a wall" smack while forward is still held.
                     * Keep bit1, OR the current input into bit0 — matches the |= at ~9941. */
                    /* Camera-relative movement, all of it from the binds (it used
                     * to read W, A, S and D outright, and took Turn for a second
                     * pair of strafe keys): Move Up/Down and the left stick walk,
                     * Sidestep and the stick's sideways push strafe, Turn
                     * Left/Right turn the camera above, and Harry with it. Right
                     * stick and mouse own the look (handled in the camera). The
                     * d-pad bits are the Turn binds or a controller's d-pad;
                     * Joy_ControllerDataUpdate copies them into the stick flags,
                     * so a stick flag counts as the stick only without them. */
                    {
                        const s_ControllerConfig* cfg = &g_GameWorkPtr->config.controllerConfig;
                        s32  held  = g_Controller0->heldBtnFlags;
                        int  turnL = (held & ControllerFlag_DpadLeft)  != 0;
                        int  turnR = (held & ControllerFlag_DpadRight) != 0;
                        int  fwd   = (held & (ControllerFlag_LStickUp   | ControllerFlag_DpadUp))   != 0;
                        int  back  = (held & (ControllerFlag_LStickDown | ControllerFlag_DpadDown)) != 0;
                        int  left  = (held & cfg->stepLeft)  || ((held & ControllerFlag_LStickLeft)  && !turnL);
                        int  right = (held & cfg->stepRight) || ((held & ControllerFlag_LStickRight) && !turnR);

                        g_Player_IsMovingForward     = (g_Player_IsMovingForward & 0x2) | (fwd ? 1 : 0);
                        g_Player_IsMovingBackward    = back  ? 1 : 0;
                        g_Player_IsSteppingLeftHold  = left  ? 1 : 0;
                        g_Player_IsSteppingRightHold = right ? 1 : 0;
                        /* Run from the BOUND sprint control (mirrors classic at
                         * ~10009, incl. the extraWalkRunCtrl inversion) plus the
                         * controller left stick sprints. No hardcoded keys — the
                         * keyboard sprint key reaches this through its config ->
                         * heldBtnFlags mapping, same as every other action. */
                        {
                            u16 runBtn   = g_GameWorkPtr->config.controllerConfig.run;
                            int cfgRun   = g_GameWork.config.extraWalkRunCtrl
                                             ? !(held & runBtn) : (held & runBtn) != 0;
#ifdef SH_PC_PORT
                            if (g_DebugThirdPersonCam)
                            {
                                /* TPS/OTS: walk by default; SPRINT (== classic run, 3.0)
                                 * only on the bound run key (keyboard, default Shift) OR a
                                 * near-full left-stick push (controller). Partial stick =
                                 * walk. The old "any left-stick bit = run" heuristic forced
                                 * run whenever moving, which is why TPS "always ran".
                                 * leftX/leftY are u8 centered at 128; 96/128 ~= 75%.
                                 * (Aiming a gun still forces walk at the move-speed site.) */
                                s32 lx = (s32)g_Controller0->analogController.leftX - 128;
                                s32 ly = (s32)g_Controller0->analogController.leftY - 128;
                                /* altcam_button_sprint: only the bound run control
                                 * sprints; a full stick push stays a walk. */
                                int stickSprint = !g_PcConfig.altButtonSprint &&
                                                  (lx * lx + ly * ly) >= (PC_STICK_SPRINT_RADIUS * PC_STICK_SPRINT_RADIUS);
                                g_Player_IsRunning = cfgRun || stickSprint;
                            }
                            else
#endif
                            {
                                int stickRun = (held & (ControllerFlag_LStickUp   | ControllerFlag_LStickDown |
                                                        ControllerFlag_LStickLeft | ControllerFlag_LStickRight)) != 0;
                                g_Player_IsRunning = cfgRun || stickRun;
                            }
                        }
                        g_Player_IsTurningLeft       = 0;
                        g_Player_IsTurningRight      = 0;
                        g_Player_HasMoveInput        = fwd || back || left || right;
                    }
                    /* Diagonal strafe: when moving forward/back AND sidestepping,
                     * angle the movement 45° toward the strafe side via the normal
                     * (collision-checked) heading mechanism, so Harry strafes while
                     * advancing and keeps the walk-forward/backward animation. Pure
                     * sidestep (no fwd/back) still plays the sidestep anim below. */
                    {
                        int   mZ = (g_Player_IsMovingForward    ? 1 : 0) - (g_Player_IsMovingBackward    ? 1 : 0);
                        int   mX = (g_Player_IsSteppingRightHold ? 1 : 0) - (g_Player_IsSteppingLeftHold ? 1 : 0);
                        q3_12 heading = Q12_ANGLE(0.0f);
                        if (mZ != 0 && mX != 0) {
                            heading = (mX > 0) ? Q12_ANGLE(45.0f) : -Q12_ANGLE(45.0f);
                            if (mZ < 0) heading = -heading;   /* backward flips the strafe side (D is negative) */
                        }
                        g_Player_HeadingAngle = heading;
                        g_SysWork.playerWork.player.properties.player.headingAngle = heading;
                    }
#ifdef SH_PC_PORT
                    /* FPS look-around catch-up. The camera clamps the look to
                     * +-90 deg of the body, which on a PC is rarely met because
                     * the player is usually moving -- but a drag-to-look on a
                     * touchscreen runs into it and the view simply stops. Near the
                     * edge the body turns in place to face the camera, playing the
                     * stock turn-in-place step so it reads as Harry turning rather
                     * than spinning under the view, and carries the clamp with it.
                     * Only the animation reads the turn flags on this path; the
                     * native turn delta is zeroed for the alt cameras. */
                    {
                        static int s_fpsCatchUp = 0;

                        if (fpsIdleLook)
                        {
                            q3_12 diff = Math_AngleNormalizeSigned(g_TpsCamYaw - player->rotation.vy);
                            q3_12 rate = TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12_ANGLE(8.0f));
                            q3_12 step = diff;

                            if (ABS(diff) >= Q12_ANGLE(80.0f))
                                s_fpsCatchUp = 1;

                            if (s_fpsCatchUp)
                            {
                                if (step >  rate) step =  rate;
                                if (step < -rate) step = -rate;
                                player->rotation.vy = Q12_ANGLE_NORM_U(player->rotation.vy + step + Q12_ANGLE(360.0f));

                                if (ABS(diff - step) <= Q12_ANGLE(3.0f))
                                    s_fpsCatchUp = 0;
                                else if (step > 0)
                                    g_Player_IsTurningRight = 1;
                                else
                                    g_Player_IsTurningLeft = 1;
                            }
                        }
                        else
                        {
                            s_fpsCatchUp = 0;
                        }
                    }
#endif
                } else {
                    /* Non-TPS: after cutscenes, Player_Controller's `*2 & 0x3` shift
                     * register can leave stale bits in g_Player_IsMovingForward that
                     * appear swapped with backward. Force a clean snapshot from the
                     * PSX pad buttons (which the PC joy bridge maps from arrow keys/
                     * D-pad) so forward/back are deterministic every frame. */
                    /* Preserve aged bit1 (see ROOT FIX #42 in the TPS branch above): a bare
                     * `= input` clobbers the 30 Hz debounce so a 1-frame input dropout fires
                     * the skid-stop invisible-wall smack while forward is held. */
                    g_Player_IsMovingForward  = (g_Player_IsMovingForward & 0x2) | ((g_Controller0->heldBtnFlags & ControllerFlag_LStickUp) ? 1 : 0);
                    g_Player_IsMovingBackward = (g_Controller0->heldBtnFlags & ControllerFlag_LStickDown) ? 1 : 0;
                    /* Reset heading offset. PlayerLowerBodyState_WalkBackward sets
                     * g_Player_HeadingAngle = 180° for the backward-walk case, but
                     * after the AirScreamer window cutscene it can get stuck non-zero,
                     * causing headingAngle = rotation + 180 → movement flipped.
                     * Force 0 so headingAngle follows player rotation directly. */
                    g_Player_HeadingAngle = Q12_ANGLE(0.0f);
                    g_SysWork.playerWork.player.properties.player.headingAngle = Q12_ANGLE(0.0f);
                }

                /* Turn (PSX pad or A/D in non-TPS mode; skipped in TPS mode since mouse handles yaw) */
                if (!g_DebugThirdPersonCam) {
                    if (g_Player_IsTurningLeft) {
                        player->rotation.vy -= turnSpeed;
                    }
                    if (g_Player_IsTurningRight) {
                        player->rotation.vy += turnSpeed;
                    }
                }
                player->rotation.vy = Q12_ANGLE_NORM_U(player->rotation.vy + Q12_ANGLE(360.0f));

                /* Shared flag: set by jump-back block, read by anim-state block
                 * to suppress normal animation overrides during the hop. */
                bool jumpBackActive = false;

                /* Jump back edge detection — only fire on press, not hold.
                 * After jump-back anim finishes, transition to walk-back (if
                 * still held) or idle (if released). Must release+press to
                 * jump again. Movement is keyframe-delta-driven like sidestep:
                 * no movement during the brace/blend phase, position advances
                 * in proportion to keyframe progress during the active hop. */
                {
                    static u16    s_prevBack = 0;
                    static u8     s_jumpBackActive = 0;
                    static q19_12 s_jumpBackElapsed = 0; /* Q12 s of game time, not frames */
                    static q19_12 s_prevJumpBackTime = -1;
                    /* Require pure-backward input to start a jumpback: if
                     * forward is also held, other branches will stomp the
                     * anim and active would stick forever. */
                    bool pureBack = g_Player_IsMovingBackward && !g_Player_IsMovingForward;
                    bool backEdge = pureBack && !s_prevBack;
                    s_prevBack = pureBack;

                    /* The hop used to be blocked outright on TPS/OTS because a
                     * controller's backward stick deflection reads as running, so it
                     * fired on every ordinary back-step. Gate the modern cameras on
                     * the explicit run CONTROL rather than the derived
                     * g_Player_IsRunning: a deliberate sprint+back hops and then
                     * falls through to the normal backward walk, while a plain stick
                     * pull-back never triggers it. Classic keeps its original
                     * behaviour. FPS is excluded — there is no third-person body to
                     * see the hop on, and the camera lurch reads as a glitch. */
                    int hopRunHeld;
                    if (!g_DebugThirdPersonCam)
                    {
                        hopRunHeld = g_Player_IsRunning;
                    }
                    else
                    {
                        u16 hopRunBtn = g_GameWorkPtr->config.controllerConfig.run;
                        hopRunHeld = !g_PcFpsCam &&
                                     (g_GameWork.config.extraWalkRunCtrl
                                          ? !(g_Controller0->heldBtnFlags & hopRunBtn)
                                          : (g_Controller0->heldBtnFlags & hopRunBtn) != 0);
                    }

                    if (backEdge && hopRunHeld && !s_jumpBackActive) {
                        s_jumpBackActive = 1;
                        s_jumpBackElapsed = 0;
                        s_prevJumpBackTime = -1;
                        player->model.anim.status = ANIM_STATUS(HarryAnim_JumpBackward, false);
                        player->model.stateStep = 0;
                        extra->model.anim.status = ANIM_STATUS(HarryAnim_JumpBackward, false);
                        extra->model.stateStep = 0;
                        /* Drive upper-body via upperBodyState so the RunJumpBackward
                         * handler (line ~4023) runs each frame and syncs
                         * extra->model.anim.time = player->model.anim.time. Without
                         * this, arms stay frozen at the start pose while legs hop. */
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_JumpBackward;
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunJumpBackward;
                        extra->model.controlState = 0;
                    }
                    /* End when the active anim finishes (keyframe reaches
                     * endKeyframeIdx) or on a safety timeout. Do NOT cancel
                     * based on player input: once triggered the hop commits
                     * and plays to completion regardless of button release. */
                    if (s_jumpBackActive) {
                        bool animFinished = false;
                        bool timedOut;
                        /* The native hop is a real leap (fallSpeed -2.0 in the
                         * JumpBackward lower-body handler) whose landing runs at
                         * keyframe 246, and the generic ledge check deliberately
                         * ignores the JumpBackward state until then. Ending this
                         * wrapper while Harry was still airborne dropped that
                         * state early, so the ledge check fired FallBackward on
                         * flat ground -- "lands in the air, then falls backwards"
                         * -- every time the 180-FRAME timeout beat the landing at
                         * high frame rates. Time the safety net in game seconds
                         * and hold the state until his feet are on the ground. */
                        s_jumpBackElapsed += g_DeltaTime;
                        timedOut = s_jumpBackElapsed > Q12(3.0f);
                        if (player->model.anim.status == ANIM_STATUS(HarryAnim_JumpBackward, true) &&
                            player->model.anim.status < 76)
                        {
                            const s_AnimInfo* info = &HARRY_BASE_ANIM_INFOS[player->model.anim.status];
                            s16 endKf = info->endKeyframeIdx;
                            if (endKf > 0 && player->model.anim.keyframeIdx >= endKf) {
                                animFinished = true;
                            }
                        }
                        {
                            /* PSX +Y is down: on or below the floor = grounded. */
                            bool grounded = player->position.vy >= player->properties.player.groundHeight;
                            if (animFinished && !grounded && !timedOut) {
                                animFinished = false; /* still coming down: keep the hop alive */
                            } else if ((animFinished || timedOut) && !grounded) {
                                /* Genuinely over a drop at the end of the hop: the
                                 * native landing's own answer. */
                                Player_ExtraStateSet(player, extra, PlayerState_FallBackward);
                            } else if (animFinished || timedOut) {
                                player->fallSpeed = Q12(0.0f);
                            }
                        }
                        if (animFinished || timedOut) {
                            s_jumpBackActive = 0;
                            s_jumpBackElapsed = 0;
                            s_prevJumpBackTime = -1;
                            /* Hop done — drop body states back to None so the
                             * normal walk/idle anim assignments below take over
                             * (otherwise upperBodyState stays at RunJumpBackward
                             * forever). */
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_None;
                            extra->model.stateStep = 0;
                            extra->model.controlState = 0;
                            player->model.stateStep = 0;
                            player->model.controlState = 0;
                        }
                    }

                    if (s_jumpBackActive) {
                        bool inHopPhase = (player->model.anim.status == ANIM_STATUS(HarryAnim_JumpBackward, true));
                        if (inHopPhase) {
                            /* Time-delta movement: use fractional anim.time so
                             * position advances continuously each frame (no 6-frame
                             * stutter from integer keyframeIdx truncation). */
                            q19_12 curTime = player->model.anim.time;
                            q19_12 dTime   = 0;
                            if (s_prevJumpBackTime >= 0) {
                                dTime = curTime - s_prevJumpBackTime;
                                if (dTime < 0) dTime = 0;
                            }
                            s_prevJumpBackTime = curTime;
                            if (dTime > 0) {
                                q19_12 step = Q12_MULT_PRECISE(Q12(0.22f), dTime);
                                s32    jbX  = Q12_MULT(step, Math_Sin(player->rotation.vy));
                                s32    jbZ  = Q12_MULT(step, Math_Cos(player->rotation.vy));
                                player->position.vx -= jbX;
                                player->position.vz -= jbZ;
#ifdef SH_PC_PORT
                                Pc_ShimDistCredit(jbX, jbZ, 1);
#endif
                            }
                        } else {
                            /* Brace/blend phase: no positional advance; reset time tracking. */
                            s_prevJumpBackTime = -1;
                        }
                        D_800C4550 = Q12(0.0f);
                    } else if (g_Player_IsMovingForward) {
#ifdef SH_PC_PORT
                        /* Sprint forward while aiming (alternate cameras). This used to
                         * clamp to walk speed whenever a gun was up, but the leg anim
                         * below still picks RunForward from g_Player_IsRunning alone —
                         * so the run cycle played over 1.5 movement and Harry scrubbed
                         * in place. Strafing while aiming never had the clamp (its
                         * position comes from the anim keyframes), so sideways sprint
                         * already worked; matching forward to it is what the run anim
                         * was asking for anyway. Classic camera is unchanged. */
                        if (g_Player_IsRunning)
                            D_800C4550 = g_DebugThirdPersonCam
                                             ? PC_OTS_RUN_SPEED
                                             : PC_SHIM_RUN_SPEED(Map_SpeedZoneTypeGet(player->position.vx,
                                                                                      player->position.vz));
                        else
                            D_800C4550 = Pc_ShimWalkSpeed(Q12(1.5f));
#else
                        D_800C4550 = g_Player_IsRunning ? Q12(3.0f) : Q12(1.5f);
#endif
                    } else if (g_Player_IsMovingBackward) {
#ifdef SH_PC_PORT
                        D_800C4550 = Pc_ShimWalkSpeed(Q12(-1.5f));
#else
                        D_800C4550 = Q12(-1.5f);
#endif
                    } else {
                        D_800C4550 = Q12(0.0f);
                    }

                    jumpBackActive = (bool)s_jumpBackActive;
                }

                /* Quick Turn (bound button) — shim path (2D / TPS / OTS / classic-
                 * fallback). Overrides the shim's finalized body yaw with a smooth 180
                 * at the native rate; syncs the orbit yaw so the TPS/OTS camera follows.
                 * Runs after every branch yaw writer, so it works in all shim modes
                 * (classic tank uses the native animated quick-turn instead). */
                {
                    extern int g_PcQuickTurnRequest;
                    static u8  s_qtActive = 0;
                    static s32 s_qtStart  = 0;
                    static s32 s_qtAccum  = 0;
                    if (g_PcQuickTurnRequest)
                    {
                        g_PcQuickTurnRequest = 0;
                        if (!s_qtActive && !jumpBackActive)
                        {
                            s_qtActive = 1;
                            s_qtStart  = player->rotation.vy;
                            s_qtAccum  = 0;
                        }
                    }
                    if (s_qtActive)
                    {
                        s32 step = (s32)(g_DeltaTime * 24) >> 4;
                        if (step < 1) step = 1;
                        if (s_qtAccum + step >= Q12_ANGLE(180.0f)) { step = Q12_ANGLE(180.0f) - s_qtAccum; s_qtActive = 0; }
                        s_qtAccum += step;
                        player->rotation.vy = Q12_ANGLE_NORM_U(s_qtStart + s_qtAccum + Q12_ANGLE(360.0f));
                        if (g_DebugThirdPersonCam) g_TpsCamYaw = player->rotation.vy;
                    }
                }

                /* Set walk/run animation on lower body (player) and, when not
                 * aiming, upper body (extra) too.  When Harry is aiming the
                 * upper-body state machine manages extra->model independently
                 * (aim-pose, attack, etc.).  Writing walk/idle into extra->model
                 * while aiming would overwrite the HandgunAim animation, make
                 * Harry look un-readied, and break the attack-gating check that
                 * expects HandgunAim_active at the ready keyframe.
                 * Player_AnimUpdate plays player->model with the lower-body bone
                 * mask and extra->model with the upper-body bone mask.
                 * Backward uses HarryAnim_WalkBackward; no run-backward in original. */
                {
                bool aimingNow = g_Player_IsAiming &&
                                 (g_SysWork.playerCombat.weaponAttack != (s8)NO_VALUE);
                /* Also protect extra->model.anim.status when a gun attack is in
                 * progress even if aim isn't currently held. Without this, walking
                 * backward after a quick-fire sets extra's status to WalkBackward,
                 * blinding pcAttackDone to the fire anim end → weaponAttack never
                 * clears → stuck-in-shooting-pose. Treat any active gun-type attack
                 * like aim for the purpose of extra anim ownership. */
                bool inGunAttack = (g_SysWork.playerCombat.weaponAttack >=
                                    WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap)) ||
                                   (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_Attack);
                /* ... and ANY in-flight attack, melee included: stomping
                 * extra->model mid-pipe-swing restarted the TAP anim on every
                 * forward press (the "endless quick attack loop" report) and
                 * blinded pcAttackDone the same way. Legs still take the walk
                 * anim (PSX knife/axe walk-cancel feel); the swing completes.
                 * Same predicate as Player_Update's _upperBusy. */
                /* While jump-back is active, suppress normal anim-state assignments
                 * so the hop plays to completion even if the player releases the
                 * back button or briefly touches another direction. */
#ifdef SH_PC_PORT
                /* [STEPBRANCH] Which arm of the anim chain wins, on change only.
                 * [STEPANIM] lives INSIDE the sidestep arm, so "it stopped
                 * printing" could mean either the status held steady or the arm
                 * stopped being reached -- this tells the two apart. */
                {
                    static s32 s_branchPrev = -1;
                    s32 br = jumpBackActive                        ? 5
                           : (g_Player_IsMovingForward & 1)        ? 0
                           : g_Player_IsMovingBackward             ? 1
                           : (g_Player_IsSteppingLeftHold  || g_Player_IsSteppingLeftTap ||
                              g_Player_IsSteppingRightHold || g_Player_IsSteppingRightTap) ? 2
                           : g_Player_IsTurningLeft                ? 3
                           : g_Player_IsTurningRight               ? 4 : 6;
                    s32 key = (br << 8) | (s32)(g_Player_IsMovingForward & 3);

                    if (key != s_branchPrev) {
                        s_branchPrev = key;
                        SH_DBG("[STEPBRANCH] br=%d (0=fwd 1=back 2=STEP 3=turnL 4=turnR 5=jump 6=idle) "
                               "fwdreg=%d back=%d holdL=%d holdR=%d",
                               (int)br, (int)(g_Player_IsMovingForward & 3),
                               (int)g_Player_IsMovingBackward,
                               (int)g_Player_IsSteppingLeftHold,
                               (int)g_Player_IsSteppingRightHold);
                    }
                }
#endif
                /* Bit 0 is the CURRENT forward input; bit 1 is the aged copy the
                 * 30 Hz shift register keeps so a one-frame dropout cannot fire
                 * the skid-stop. Selecting the animation off the whole register
                 * let that aged bit win this chain for a tick after forward was
                 * released -- and anything that sets it spuriously (the pad's
                 * stick emits DpadUp, which Joy_ControllerDataUpdate folds into
                 * LStickUp) locks the chain on the forward arm, so the sidestep
                 * arm below is never reached while the button is held. The skid
                 * detector still reads the full register; only the selector is
                 * narrowed to the live bit. */
                if (!jumpBackActive) if (g_Player_IsMovingForward & 1) {
                    /* Movement-direction anim (OTS/TPS, Oblivion-style): forward and
                     * diagonal use RunForward (IsMovingForward wins here); PURE left/
                     * right are handled by the sidestep/strafe branch below (RunLeft/
                     * RunRight). Not tied to camera/look direction. */
                    u8 targetWalk = g_Player_IsRunning ? HarryAnim_RunForward : HarryAnim_WalkForward;
                    if (player->model.anim.status != ANIM_STATUS(targetWalk, true) &&
                        player->model.anim.status != ANIM_STATUS(targetWalk, false)) {
                        player->model.anim.status = ANIM_STATUS(targetWalk, false);
                        player->model.stateStep = 0;
                        if (!aimingNow && !inGunAttack) {
                            extra->model.anim.status = ANIM_STATUS(targetWalk, false);
                            extra->model.stateStep = 0;
                        }
                    }
                } else if (g_Player_IsMovingBackward) {
                    /* Don't override jump-back while it's still playing */
                    if (player->model.anim.status != ANIM_STATUS(HarryAnim_JumpBackward, false)) {
                        if (player->model.anim.status != ANIM_STATUS(HarryAnim_WalkBackward, true) &&
                            player->model.anim.status != ANIM_STATUS(HarryAnim_WalkBackward, false)) {
                            player->model.anim.status = ANIM_STATUS(HarryAnim_WalkBackward, false);
                            player->model.stateStep = 0;
                            if (!aimingNow && !inGunAttack) {
                                extra->model.anim.status = ANIM_STATUS(HarryAnim_WalkBackward, false);
                                extra->model.stateStep = 0;
                            }
                        }
                    }
                } else if (g_Player_IsSteppingLeftHold || g_Player_IsSteppingLeftTap ||
                           g_Player_IsSteppingRightHold || g_Player_IsSteppingRightTap) {
                    /* Sidestep: anim-driven position so Harry only slides
                     * while the step is actually in progress. We advance
                     * position proportional to keyframeIdx delta, not
                     * real-time — mirrors how PSX original ties movement
                     * to anim keyframes. */
                    bool isLeft = (g_Player_IsSteppingLeftHold || g_Player_IsSteppingLeftTap);
#ifdef SH_PC_PORT
                    /* OTS/TPS: holding sprint (PC) or a full stick push (controller)
                     * while strafing plays the dedicated side-RUN cycle
                     * (HarryAnim_RunLeft kf 121-133 / RunRight 136-148) at run speed
                     * instead of the slow sidestep shuffle. Walk strafe and classic
                     * camera keep the sidestep. Hold-only (Tap is a quick step). */
                    bool runStrafe = (g_DebugThirdPersonCam && g_Player_IsRunning &&
                                      (g_Player_IsSteppingLeftHold || g_Player_IsSteppingRightHold));
                    u8 leftStrafeAnim  = runStrafe ? HarryAnim_RunLeft  : HarryAnim_SidestepLeft;
                    u8 rightStrafeAnim = runStrafe ? HarryAnim_RunRight : HarryAnim_SidestepRight;
#else
                    bool runStrafe = false;
                    u8 leftStrafeAnim  = HarryAnim_SidestepLeft;
                    u8 rightStrafeAnim = HarryAnim_SidestepRight;
#endif
                    s32 wantActive = isLeft ? ANIM_STATUS(leftStrafeAnim,  true)
                                            : ANIM_STATUS(rightStrafeAnim, true);
                    s32 wantInactive = isLeft ? ANIM_STATUS(leftStrafeAnim,  false)
                                              : ANIM_STATUS(rightStrafeAnim, false);
                    static q19_12 s_prevSidestepTime = -1;

                    if (player->model.anim.status != wantActive &&
                        player->model.anim.status != wantInactive) {
                        player->model.anim.status = wantInactive;
                        player->model.stateStep = 0;
                        if (!aimingNow && !inGunAttack) {
                            extra->model.anim.status = wantInactive;
                            extra->model.stateStep = 0;
                        }
                        s_prevSidestepTime = -1;
                    }

#ifdef SH_PC_PORT
                    /* [STEPANIM] Edge-triggered: one line per change of the anim
                     * this branch is driving. The input side is already proven
                     * good (holdL stays 1 for the whole press), so what is left
                     * is why the animation stops while it is still being asked
                     * for. Prints the status it wants against the status the
                     * model actually holds, the keyframe, and the state-machine
                     * state -- the branch only runs in None/Combat, so if the
                     * state moves the lines simply stop, which is itself the
                     * answer. Remove with [STEPDIAG]. */
                    {
                        static s32 s_animDiagPrev = -1;
                        const s32  cur = (s32)player->model.anim.status;
                        const s32  key = (cur << 8) | (s32)playerExtra.state;

                        if (key != s_animDiagPrev) {
                            s_animDiagPrev = key;
                            SH_DBG("[STEPANIM] state=%d status=0x%04X want=0x%04X/0x%04X "
                                   "kf=%d time=%d left=%d",
                                   (int)playerExtra.state, (unsigned)cur,
                                   (unsigned)wantInactive, (unsigned)wantActive,
                                   (int)player->model.anim.keyframeIdx,
                                   (int)player->model.anim.time,
                                   isLeft ? 1 : 0);
                        }
                    }
#endif

                    {
                        /* Time-delta movement: fractional anim.time advances
                         * continuously so sidestep is smooth. PlaybackLoop can
                         * wrap time back to 0, so handle negative dTime. */
                        q19_12 curTime = player->model.anim.time;
                        q19_12 dTime   = 0;
                        if (s_prevSidestepTime >= 0) {
                            dTime = curTime - s_prevSidestepTime;
                            if (dTime < 0) dTime += Q12(25);
                            if (dTime < 0 || dTime > Q12(2)) dTime = 0;
                        }
                        s_prevSidestepTime = curTime;

                        /* Run-strafe moves dt-based at the SAME run speed as forward
                         * (PC_OTS_RUN_SPEED * g_DeltaTime, matching func_8007C0D8's
                         * forward integration) so left/right run as fast as forward.
                         * Walk-sidestep keeps the slow anim-driven discrete shuffle. */
                        /* Held is driven by real time, not by the animation's own
                         * time delta.
                         *
                         * The anim-delta path only produces movement on a frame where
                         * anim.time actually advanced INSIDE the 70..94 (or 95..119)
                         * loop, and it is zeroed whenever the delta is negative or
                         * larger than Q12(2) -- which is every loop wrap, every frame
                         * the status is (re)assigned (s_prevSidestepTime resets to -1),
                         * and every hitch. Tapping hides that, because a tap is mostly
                         * the blend-in, which does advance time. Holding does not: the
                         * loop wraps every 24 keyframes and Harry stops travelling
                         * while the shuffle keeps playing -- "moves about a foot, then
                         * the animation cancels and it stops".
                         *
                         * Same average speed as before by construction: the old path
                         * moved Q12(0.024) per keyframe and the loop runs at Q12(30)
                         * keyframes a second, so 0.024 * 30 = Q12(0.72) a second. It is
                         * simply continuous now, and holding travels until released. */
                        bool stepHeld = isLeft ? (bool)g_Player_IsSteppingLeftHold
                                               : (bool)g_Player_IsSteppingRightHold;
                        q19_12 step = 0;
                        if (runStrafe) {
                            step = Q12_MULT_PRECISE(PC_OTS_RUN_SPEED, g_DeltaTime);
                        } else if (stepHeld) {
                            step = Q12_MULT_PRECISE(Q12(0.72f), g_DeltaTime);
                        } else if (dTime > 0) {
                            step = Q12_MULT_PRECISE(Q12(0.024f), dTime);
                        }
                        if (step != 0) {
                            /* Sidestep used to write position DIRECTLY, with no
                             * collision of any kind — Harry walked through walls
                             * whenever he strafed in an alt camera. It only looked
                             * fine at 240fps because the per-frame step is small
                             * enough there that the body still overlaps the wall
                             * afterwards and the normal resolve shoves him back
                             * out; at any lower framerate one step clears the wall
                             * outright, leaving nothing to resolve against, and he
                             * ends up on the far side.
                             *
                             * Route it through the same collision the forward
                             * integration uses (func_8007C0D8: build a desired
                             * offset, resolve it, apply the RESOLVED one).
                             * Collision_WallDetect SWEEPS the movement line rather
                             * than just testing the body radius, so it cannot be
                             * tunnelled at any framerate — no sub-stepping needed.
                             *
                             * Resolves into a LOCAL result: the global D_800C4590
                             * carries the surface/ground state that the ground-height
                             * clamp reads later in the frame, and must not be
                             * clobbered from here. */
                            VECTOR3 strafeWish;

                            strafeWish.vy = 0;
                            if (isLeft) {
                                strafeWish.vx = -Q12_MULT(step, Math_Cos(player->rotation.vy));
                                strafeWish.vz =  Q12_MULT(step, Math_Sin(player->rotation.vy));
                            } else {
                                strafeWish.vx =  Q12_MULT(step, Math_Cos(player->rotation.vy));
                                strafeWish.vz = -Q12_MULT(step, Math_Sin(player->rotation.vy));
                            }

#ifdef SH_PC_PORT
                            if (!g_DebugNoWallCollision) {
                                s_CollisionResult strafeColl;

                                strafeColl.offset.vx    = 0;
                                strafeColl.offset.vy    = 0;
                                strafeColl.offset.vz    = 0;
                                strafeColl.ceilingHeight = 0xFFFF0000;
                                strafeColl.surface.groundHeight = player->position.vy;
                                strafeColl.surface.groundType   = 0;
                                strafeColl.surface.tiltAngleX   = 0;
                                strafeColl.surface.tiltAngleZ   = 0;

                                Collision_WallDetect(&strafeColl, &strafeWish, player);

                                player->position.vx += strafeColl.offset.vx;
                                player->position.vz += strafeColl.offset.vz;
                                Pc_ShimDistCredit(strafeColl.offset.vx, strafeColl.offset.vz, runStrafe);
                            } else
#endif
                            {
                                player->position.vx += strafeWish.vx;
                                player->position.vz += strafeWish.vz;
#ifdef SH_PC_PORT
                                Pc_ShimDistCredit(strafeWish.vx, strafeWish.vz, runStrafe);
#endif
                            }
                        }
                    }
                } else if (g_Player_IsTurningLeft) {
                    if (player->model.anim.status != ANIM_STATUS(HarryAnim_TurnLeft, true) &&
                        player->model.anim.status != ANIM_STATUS(HarryAnim_TurnLeft, false)) {
                        player->model.anim.status = ANIM_STATUS(HarryAnim_TurnLeft, false);
                        player->model.stateStep = 0;
                        if (!aimingNow && !inGunAttack) {
                            extra->model.anim.status = ANIM_STATUS(HarryAnim_TurnLeft, false);
                            extra->model.stateStep = 0;
                        }
                    }
                } else if (g_Player_IsTurningRight) {
                    if (player->model.anim.status != ANIM_STATUS(HarryAnim_TurnRight, true) &&
                        player->model.anim.status != ANIM_STATUS(HarryAnim_TurnRight, false)) {
                        player->model.anim.status = ANIM_STATUS(HarryAnim_TurnRight, false);
                        player->model.stateStep = 0;
                        if (!aimingNow && !inGunAttack) {
                            extra->model.anim.status = ANIM_STATUS(HarryAnim_TurnRight, false);
                            extra->model.stateStep = 0;
                        }
                    }
                } else {
                    /* Same exertion pick as the native idle (7190): the tired
                     * idle is what carries the heavy-breath SFX (its keyframe
                     * 551 fires it via case PlayerUpperBodyState_None), so
                     * forcing plain Idle here stomped the native selection and
                     * Harry never panted after sprinting in the alt cameras.
                     * The exhaustion timer itself already accumulates. */
                    s32 idleAnim = (player->properties.player.exhaustionTimer >= Q12(10.0f) ||
                                    player->health < Q12(30.0f))
                                       ? HarryAnim_IdleExhausted
                                       : HarryAnim_Idle;
                    if (player->model.anim.status != ANIM_STATUS(idleAnim, true) &&
                        player->model.anim.status != ANIM_STATUS(idleAnim, false)) {
                        player->model.anim.status = ANIM_STATUS(idleAnim, false);
                        player->model.stateStep = 0;
                        if (!aimingNow && !inGunAttack) {
                            extra->model.anim.status = ANIM_STATUS(idleAnim, false);
                            extra->model.stateStep = 0;
                        }
                    }
                }
                } /* end aimingNow block */

                /* ── Aim / Fire ──
                 * Read R2 (aim) and Cross (fire) from controller state.
                 * Player_Controller is bypassed by the PC shim, so we
                 * populate g_Player_IsAiming / IsShooting manually. */
                {
                    static u8 s_aimActive = 0;
                    static u8 s_fireFrames = 0;
                    static u8 s_prevAimHeld = 0;
                    static u8 s_prevFireHeld = 0;
                    /* Melee tap/hold timing for the alt-camera attack shim below
                     * (declared here so the aim-release flush can cancel a
                     * pending tap pulse). */
                    static Uint32 s_pcFireDownMs    = 0;
                    static Uint32 s_pcTapPulseUntil = 0;
                    u16 aimBtn  = g_GameWorkPtr->config.controllerConfig.aim;
                    u16 fireBtn = g_GameWorkPtr->config.controllerConfig.action;
                    bool hasWeapon = (g_SysWork.playerCombat.weaponAttack != (s8)NO_VALUE);
                    bool aimHeld;
                    bool fireHeld;

                    /* Aim/fire come straight from the global input word now:
                     * mouse (Mouse1->Action, Mouse2->Aim via the secondary-bind
                     * layer), controller (R2/Cross), and keyboard all arrive in
                     * g_Controller0, so TPS no longer reads SDL mouse state
                     * itself. LSHIFT==R2 overlaps the run key, but the
                     * sprint-cancel below drops aim while running. */
                    aimHeld  = (g_Controller0->heldBtnFlags & aimBtn)  != 0;
                    fireHeld = (g_Controller0->heldBtnFlags & fireBtn) != 0;
                    {
                        /* Rear Look (TPS/OTS, held) and aiming are exclusive:
                         * the camera faces behind Harry, so an aim would point
                         * away from what the player sees. Only aim is refused;
                         * the aim button's other uses read g_Controller0 as is. */
                        extern int g_PcRearLookActive;
                        if (g_PcRearLookActive)
                            aimHeld = false;
                    }

                    /* Free-aim (OTS/TPS): a ranged weapon stays aimed while running
                     * (move+aim+shoot). Walk speed is forced at the move-speed site
                     * above so the Run leg anim is never selected — no sprint-in-place
                     * — which is why the old sprint-cancels-aim latch + AimStop/AimStart
                     * recovery are no longer needed for guns. Melee has no Aim pose, so
                     * still drop its "aim" while running to avoid the arm-swinging-in-
                     * place bug. */
                    /* g_Player_IsRunning means "run MODE is engaged", NOT "Harry is
                     * moving": it is derived from the run control alone. With the
                     * Walk/Run Control option set to Reverse the sense inverts, so
                     * run mode is engaged whenever the run control is NOT held --
                     * including standing perfectly still. Cancelling on that flag
                     * alone therefore killed melee aim PERMANENTLY in the alt
                     * cameras for anyone playing with Reverse, and in Normal it also
                     * blocked aiming while merely holding the run key still. Require
                     * actual movement input, which is what the in-place swing bug
                     * needs anyway. */
                    if (g_DebugThirdPersonCam && g_Player_IsRunning && g_Player_HasMoveInput &&
                        g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap)) {
                        aimHeld = false;
                        g_Player_IsAiming = false;
                    }

                    /* Edge-log key state changes so we can see in the log
                     * whether the shim is reached and whether the buttons
                     * are being read at all. Includes raw heldBtnFlags and
                     * the configured masks so we can verify whether the
                     * R2/Cross bits actually arrive in the controller word
                     * — separates "key not pressed" from "key pressed but
                     * mapped to a different bit than aim_8 expects".
                     *
                     * Also includes raw SDL keyboard state for RCTRL/C —
                     * if SDL says RCTRL=0 while user holds it, the fault
                     * is at the OS/SDL layer (focus / key grabbed / win11
                     * quirk). If SDL says RCTRL=1 but heldBtnFlags lacks the
                     * R2 bit, fault is in PsyCross's keyboard polling. */
                    int sdlRctrl = (g_sdlKeyboardState && g_sdlKeyboardState[SDL_SCANCODE_RCTRL]) ? 1 : 0;
                    int sdlLctrl = (g_sdlKeyboardState && g_sdlKeyboardState[SDL_SCANCODE_LCTRL]) ? 1 : 0;
                    int sdlC     = (g_sdlKeyboardState && g_sdlKeyboardState[SDL_SCANCODE_C])     ? 1 : 0;
                    static int s_prevSdlRctrl = 0;
                    static int s_prevSdlLctrl = 0;
                    if (sdlRctrl != s_prevSdlRctrl) {
                        s_prevSdlRctrl = sdlRctrl;
                    }
                    if (sdlLctrl != s_prevSdlLctrl) {
                        s_prevSdlLctrl = sdlLctrl;
                    }

                    /* TPS mode reads mouse buttons; Player_Controller only
                     * reads PsyCross keyboard mappings. Override the input
                     * flags Player_Controller set if we're in TPS so the
                     * upper-body state machine sees the mouse state. */
                    /* Published for the multi-tap click queue in
                     * Player_UpperBodyMainUpdate: alt cameras read the fire
                     * button straight from SDL, so the pad's action mask never
                     * sees those presses. */
                    g_PcAltFireHeld = (g_DebugThirdPersonCam && fireHeld) ? 1 : 0;

                    if (g_DebugThirdPersonCam) {
                        g_Player_IsAiming = aimHeld && hasWeapon;
                        if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
                            extra->lowerBodyState >= PlayerLowerBodyState_Aim) {
                            g_Player_IsShooting  = fireHeld;
                            g_Player_IsAttacking = fireHeld;
                        } else if (hasWeapon && extra->lowerBodyState >= PlayerLowerBodyState_Aim) {
                            /* Melee in alt cameras: left-mouse = attack, mirroring the
                             * PSX shift-register semantics (Player_Controller ~10884)
                             * with wall-clock timing instead of 30Hz ticks:
                             *   - held >= 130ms (PSX: 4 ticks) -> IsAttacking = the
                             *     wide SWIPE at dispatch;
                             *   - a completed shorter click (PSX: tap pattern with
                             *     current bit clear) -> a ~100ms IsShooting pulse =
                             *     the TAP event, dispatching the stab the multi-tap
                             *     combo chains from (combo window requires
                             *     MeleeAttackType == 0).
                             * The old raw-level IsAttacking made every click a swipe,
                             * so alternate swings could never trigger here. Dispatch
                             * gate is (IsAttacking || IsShooting), so taps dispatch on
                             * release exactly like classic/PSX. */
                            Uint32 pcNowMs = SDL_GetTicks();
                            if (fireHeld && !s_prevFireHeld) {
                                s_pcFireDownMs = pcNowMs;
                            }
                            if (!fireHeld && s_prevFireHeld && (pcNowMs - s_pcFireDownMs) < 130u) {
                                s_pcTapPulseUntil = pcNowMs + 100u;
                            }
                            g_Player_IsHoldAttack = fireHeld ? 0x1F : 0;
                            g_Player_IsAttacking  = (fireHeld && (pcNowMs - s_pcFireDownMs) >= 130u) ? 1 : 0;
                            g_Player_IsShooting   = (pcNowMs < s_pcTapPulseUntil) ? 1 : 0;
                        }
                    }

                    if (g_DebugThirdPersonCam && g_Player_IsAiming && hasWeapon) {
                        /* (Removed the run+aim D_800C4550=0 freeze: aiming a gun now
                         * forces walk speed at the move-speed site, so move+aim+shoot
                         * works without zeroing movement.) */
                        g_SysWork.playerCombat.isAiming = true;
                        /* Don't stomp an active swing's lower-body Attack state:
                         * it carries the swing's root motion (katana forward
                         * lunge) and the swing-synced lower anim. Forcing Aim
                         * every frame here killed the lunge in alt cameras and
                         * let movement fight the swing mid-attack. */
                        if (extra->lowerBodyState != PlayerLowerBodyState_Attack) {
                            extra->lowerBodyState = PlayerLowerBodyState_Aim;
                        }
                    }
                    else if (g_DebugThirdPersonCam &&
                             g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap)) {
                        /* Free-aim gun: aim released (or weapon lost). Clear isAiming
                         * so the custom upper-body FSM (Pc_FreeAimGunUpperBody) exits
                         * and the normal movement path resumes. We bypass
                         * Player_UpperBodyMainUpdate, which is where the PSX path used
                         * to clear this — without it Harry is stuck aiming forever. */
                        g_SysWork.playerCombat.isAiming = false;
                    }

                    /* Flush PSX shift-register attack bits ONCE when weapon-ready
                     * is released (edge: was held → now not held).  Flushing every
                     * frame aimHeld==0 was wrong: sprint (D key) briefly sets
                     * aimHeld=false, which reset IsHoldAttack to 0 mid-hold and
                     * made swipe impossible; and it prevented attacks from working
                     * during the sprint-return frame before aimHeld recovered. */
                    if (g_DebugThirdPersonCam && s_prevAimHeld && !aimHeld) {
                        g_Player_IsHoldAttack = 0;
                        g_Player_IsAttacking  = 0;
                        /* Also kill a pending melee tap pulse — a click released
                         * just before aim dropped must not dispatch a phantom
                         * swing when aim resumes. */
                        g_Player_IsShooting   = 0;
                        s_pcTapPulseUntil     = 0;
                    }
                    s_prevAimHeld  = aimHeld;
                    s_prevFireHeld = fireHeld;
                }

                /* Set lowerBodyState for footstep sound triggers
                 * (aim state already set above if aiming).
                 *
                 * Not during the back-hop: the jump-back block above sets
                 * lowerBodyState to JumpBackward, which is what makes the
                 * dispatcher play the landing double-step (its case keys off the
                 * JumpBackward anim's keyframes 243/245). This shim runs only on
                 * the modern cameras and would overwrite it with WalkBackward --
                 * whose keyframe pattern never matches the hop anim -- so the
                 * landing was silent in TPS/OTS while classic, which does not run
                 * this shim, kept its sound. */
                if (!jumpBackActive) {
                    /* Strafe footsteps (PC): the sidestep / strafe-run anim is driven
                     * by the stepping globals, not IsMovingForward/Backward, so without
                     * these branches every strafe fell through to None and the dispatcher
                     * played no footstep. Mirror the anim selection at 1699-1718 exactly
                     * (Hold + run + TPS = side-RUN cycle, otherwise the sidestep shuffle). */
                    bool stepLeft  = g_Player_IsSteppingLeftHold  || g_Player_IsSteppingLeftTap;
                    bool stepRight = g_Player_IsSteppingRightHold || g_Player_IsSteppingRightTap;
                    bool runStrafe = g_DebugThirdPersonCam && g_Player_IsRunning &&
                                     (g_Player_IsSteppingLeftHold || g_Player_IsSteppingRightHold);
                    s32 moveState;

                    if (g_Player_IsMovingForward && g_Player_IsRunning)
                        moveState = PlayerLowerBodyState_RunForward;
                    else if (g_Player_IsMovingForward)
                        moveState = PlayerLowerBodyState_WalkForward;
                    else if (g_Player_IsMovingBackward)
                        moveState = PlayerLowerBodyState_WalkBackward;
                    else if (stepLeft)
                        moveState = runStrafe ? PlayerLowerBodyState_RunLeft : PlayerLowerBodyState_SidestepLeft;
                    else if (stepRight)
                        moveState = runStrafe ? PlayerLowerBodyState_RunRight : PlayerLowerBodyState_SidestepRight;
                    else
                        moveState = PlayerLowerBodyState_None;

                    if (g_DebugThirdPersonCam && g_Player_IsAiming) {
                        /* Moving while aiming used to leave lowerBodyState pinned at
                         * plain Aim (set above), so the footstep dispatcher matched its
                         * standing-still case and the alternate cameras were silent
                         * while walking, running or strafing with a weapon up. The
                         * game's own encoding for "this movement, but aiming" is the
                         * movement state + PlayerLowerBodyState_Aim (see the += / -=
                         * pairs at 6547 / 6645), and the leg animation is unchanged by
                         * aiming, so the aim variants dispatch the same footsteps.
                         * Not over an active swing: Attack carries the swing's root
                         * motion. */
                        if (extra->lowerBodyState != PlayerLowerBodyState_Attack)
                            extra->lowerBodyState = moveState + PlayerLowerBodyState_Aim;
                    }
                    else if (!g_Player_IsAiming) {
                        extra->lowerBodyState = moveState;
                    }
                    /* Aiming outside the alternate cameras keeps whatever the
                     * original path set — classic is not this shim's business. */
                }

                /* Katana lunge. Retail's Player_LowerBodyUpdate (case Attack)
                 * steps the stab forward through moveSpeed, and the alternate
                 * cameras never run that machine, so the katana stood still in
                 * all of them. Same numbers and triggers: the tap stab on its
                 * first Attack tick (stateStep 0, which nothing else advances
                 * here), the hold thrust once the swing passes its hit
                 * keyframe; 0x444 per tick in Attack, the aim rate after. */
                if (g_DebugThirdPersonCam)
                {
                    static q19_12 s_pcKatanaLunge = Q12(0.0f);
                    int inAttack = (extra->lowerBodyState == PlayerLowerBodyState_Attack);
                    s32 wa       = g_SysWork.playerCombat.weaponAttack;

                    if (inAttack && wa < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
                        WEAPON_ATTACK_ID_GET(wa) == EquippedWeaponId_Katana)
                    {
                        if (wa == WEAPON_ATTACK(EquippedWeaponId_Katana, AttackInputType_Hold))
                        {
                            if (s_pcKatanaLunge == Q12(0.0f) &&
                                extra->model.anim.keyframeIdx >= D_800C44F0[D_800AF220].field_4 + 7)
                            {
                                s_pcKatanaLunge = Q12(5.0f);
                            }
                        }
                        else if (player->model.stateStep == 0 && !g_Player_IsAttacking)
                        {
                            s_pcKatanaLunge = Q12(5.0f);
                        }
                        if (player->model.stateStep == 0)
                        {
                            player->model.stateStep++;
                        }
                    }

                    if (s_pcKatanaLunge != Q12(0.0f))
                    {
                        s_pcKatanaLunge -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, inAttack ? 0x444 : Q12(0.4f));
                        if (s_pcKatanaLunge < Q12(0.0f))
                        {
                            s_pcKatanaLunge = Q12(0.0f);
                        }
                        D_800C4550            = s_pcKatanaLunge;
                        g_Player_HeadingAngle = Q12_ANGLE(0.0f);
                    }
                }

                /* Trigger footstep sounds based on animation keyframes.
                 * Save/restore D_800C4550 because func_8007B924 overwrites it
                 * with moveDistance which isn't set on PC. */
                {
                    q19_12 savedSpeed = D_800C4550;
                    func_8007B924(player, extra);
                    D_800C4550 = savedSpeed;
                }

                /* Run the original upper-body update so aim/fire/reload
                 * animations come from real game logic instead of a hand-
                 * rolled shim. The shim above (TPS, movement, input flag
                 * setting) replaces only Player_LowerBodyUpdate; UpperBody
                 * is the original code path. Gated on the same
                 * playerExtra.state check the original would do.
                 *
                 * Diagnostic: log entry/exit so a crash inside UpperBody
                 * shows up as a "pre" with no matching "post" — narrows
                 * where the next bug lives without symbols. */
                if (playerExtra.state < (u32)PlayerState_Idle)
                {
                    Player_UpperBodyUpdate(player, extra);
                }
            }
#else
            Player_LowerBodyUpdate(player, extra);

            if (playerExtra.state < (u32)PlayerState_Idle)
            {
                Player_UpperBodyUpdate(player, extra);
            }
#endif
            break;

        case PlayerState_Unk7:
            func_8007FB94(player, extra, ANIM_STATUS(100, false));

            if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.5f));

                if (playerProps.moveSpeed < Q12(0.0f))
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            if (!(player->attackReceived >= 68 && player->attackReceived < 70))
            {
                g_Player_HeadingAngle                                                  = ratan2(player->damage.position.vx, player->damage.position.vz) - player->rotation.vy;
                playerProps.moveSpeed = SQUARE(player->damage.position.vx) + SQUARE(player->damage.position.vz) + SQUARE(player->damage.position.vy);
            }

            if (extra->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
            {
                player->attackReceived = NO_VALUE;

                g_SysWork.targetNpcIdx                                      = NO_VALUE;
                playerProps.flags &= ~PlayerFlag_DamageReceived;

                Player_ExtraStateSet(player, extra, PlayerState_None);

                playerProps.moveSpeed = Q12(0.0f);
            }

            D_800C4550               = playerProps.moveSpeed;
            player->flags         |= CharaFlag_Unk4;
            player->attackReceived = NO_VALUE;
            break;

        case PlayerState_DamageThrownFront:
        case PlayerState_DamageThrownBack:
            thrownState = PlayerState_None;

            switch (playerExtra.state)
            {
                case PlayerState_DamageThrownFront:
                    animStatus  = ANIM_STATUS(HarryAnim_Unk131, true);
                    thrownState = PlayerState_OnFloorFront;
                    break;

                case PlayerState_DamageThrownBack:
                    animStatus  = ANIM_STATUS(HarryAnim_Unk132, false);
                    thrownState = PlayerState_OnFloorBehind;
                    break;
            }

            func_8007FB94(player, extra, animStatus);

            if (player->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
            {
                Player_ExtraStateSet(player, extra, thrownState);
                player->properties.player.afkTimer = Q12(10.0f);
            }

            if (playerProps.moveSpeed != 0)
            {
                playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.5f)) >> 3;

                if ((playerProps.moveSpeed) < 0)
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            D_800C4550 = playerProps.moveSpeed;
            break;

        case PlayerState_EnemyGrabPinnedFrontStart:
        case PlayerState_EnemyGrabPinnedBackStart:
            romperAttackState = PlayerState_None;
            npcIdx            = 0;

            switch (playerExtra.state)
            {
                case PlayerState_EnemyGrabPinnedFrontStart:
                    animStatus        = ANIM_STATUS(HarryAnim_Unk127, true);
                    romperAttackState = PlayerState_EnemyGrabPinnedFront;
                    npcIdx            = g_SysWork.npcIdxs[0];
                    Math_ShortestAngleGet(player->rotation.vy, Q12_ANGLE_NORM_U(g_SysWork.npcs[npcIdx].rotation.vy + Q12_ANGLE(180.0f)), &headingAngle0);
                    break;

                case PlayerState_EnemyGrabPinnedBackStart:
                    animStatus        = ANIM_STATUS(HarryAnim_Unk128, true);
                    romperAttackState = PlayerState_EnemyGrabPinnedBack;
                    npcIdx            = g_SysWork.npcIdxs[1];
                    Math_ShortestAngleGet(player->rotation.vy, Q12_ANGLE_NORM_U(g_SysWork.npcs[npcIdx].rotation.vy + Q12_ANGLE(360.0f)), &headingAngle0);
                    break;
            }

            playerProps.moveSpeed = Q12(0.0f);
            func_8007FB94(player, extra, animStatus);
            player->collision.cylinder.radius = Q12(0.25f);
            player->collision.cylinder.field_2 = Q12(0.0f);

            if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status))
            {
                s32 pinFrame = player->model.anim.keyframeIdx - g_MapOverlayHdr.field_38[D_800AF220].time;

#ifdef SH_PC_PORT
                /* D_800AF1FC (item_screens_3.c) holds 8 entries, and pinFrame is
                 * only inside them while the pin's OWN animation is playing.
                 * When the map has no row for it — a spawned Romper, see
                 * pc_grab_guard.c — func_8007FB94 leaves anim.status on whatever
                 * was playing, and this indexes ~1-2 KB BEFORE the array. The
                 * garbage lands in the collision offset, so the cylinder walks
                 * off the player, the floor stops registering under them and
                 * they drop out of the map. Keep the shape on the player. */
                if (pinFrame < 0 || pinFrame >= 8)
                {
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vx      = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vz      = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
                }
                else
#endif
                {
                    temp_s0 = -D_800AF1FC[pinFrame];
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12_MULT(temp_s0, Math_Sin(player->rotation.vy));
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12_MULT(temp_s0, Math_Cos(player->rotation.vy));
                }
            }

            if (ABS(headingAngle0) < Q12_ANGLE(11.25f))
            {
                if (playerExtra.state == PlayerState_EnemyGrabPinnedFrontStart)
                {
                    player->rotation.vy = g_SysWork.npcs[npcIdx].rotation.vy + Q12_ANGLE(180.0f);
                }
                else
                {
                    player->rotation.vy = g_SysWork.npcs[npcIdx].rotation.vy;
                }
            }
            else
            {
                if (headingAngle0 > Q12_ANGLE(0.0f))
                {
                    player->rotation.vy += Q12_ANGLE(11.25f);
                }
                else
                {
                    player->rotation.vy -= Q12_ANGLE(11.25f);
                }
            }

            Math_ShortestAngleGet(player->rotation.vy, Q12_ANGLE_NORM_U(g_SysWork.npcs[npcIdx].rotation.vy + Q12_ANGLE(360.0f)), &headingAngle0);

            model = &g_SysWork.npcs[npcIdx].model;

            do {} while(false); // @hack Required for match.

            g_Player_HeadingAngle =
            temp                  = headingAngle0;

#ifndef SH_PC_PORT
            /* `models` is never assigned — this match hack derefs an
             * uninitialized stack local. PSX reads harmless garbage; on PC it
             * access-violates (Romper pin/grab state crash, Romper.log). The
             * branch body is a no-op, so skipping it changes nothing. */
            if ((*models) != NULL) // @hack Required for match.
            {
                g_Player_HeadingAngle += Q12_ANGLE(0.0f);
            }
#endif

            if (player->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
            {
                Player_ExtraStateSet(player, extra, romperAttackState);
                player->properties.player.afkTimer = Q12(15.0f);
            }

            if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status))
            {
                if (playerExtra.state >= PlayerState_EnemyGrabPinnedFrontStart &&
                    playerExtra.state <  PlayerState_EnemyGrabPinnedFront)
                {
                    temp = Q12(-8.0f);
                    extra->model.anim.time = (Q12(g_MapOverlayHdr.harryMapAnimInfos[player->model.anim.status - 76].startKeyframeIdx) + model->anim.time) + temp;
                    player->model.anim.time = (Q12(g_MapOverlayHdr.harryMapAnimInfos[player->model.anim.status - 76].startKeyframeIdx) + model->anim.time) + temp;
                    player->model.anim.keyframeIdx = FP_FROM(player->model.anim.time, Q12_SHIFT);
                    extra->model.anim.keyframeIdx = FP_FROM(extra->model.anim.time, Q12_SHIFT);
                }
            }

            if (ABS(player->position.vx - D_800C4610.vx) <= Q12(0.05f))
            {
                player->position.vx = D_800C4610.vx;
            }
            else
            {
                if (player->position.vx >= D_800C4610.vx)
                {
                    player->position.vx -= Q12(0.05f) + 1;
                }
                else
                {
                    player->position.vx += Q12(0.05f) + 1;
                }
            }

            if (ABS(player->position.vz - D_800C4610.vz) <= Q12(0.05f))
            {
                player->position.vz = D_800C4610.vz;
            }
            else
            {
                if (player->position.vz < D_800C4610.vz)
                {
                    player->position.vz += Q12(0.05f) + 1;
                }
                else
                {
                    player->position.vz -= Q12(0.05f) + 1;
                }
            }
            break;

        case PlayerState_EnemyGrabTorsoFront:
        case PlayerState_EnemyGrabTorsoBack:
        case PlayerState_EnemyGrabLegsFront:
        case PlayerState_EnemyGrabLegsBack:
        case PlayerState_EnemyGrabNeckFront:
        case PlayerState_EnemyGrabNeckBack:
        case PlayerState_EnemyGrabPinnedFront:
        case PlayerState_EnemyGrabPinnedBack:
        case PlayerState_OnFloorFront:
        case PlayerState_OnFloorBehind:
            grabFreeInputCount                              = 0;
            enemyGrabReleaseState                                          = PlayerState_None;
            unkDistThreshold                                               = Q12(0.0f);
            playerProps.moveSpeed = Q12(0.0f);
            npcDist                                                        = Q12(0.0f);

            // Accommodates player position (for pinned enemy gram and Romper attack) and establishes required input count to get free.
            switch (playerExtra.state)
            {
                case PlayerState_OnFloorFront:
                case PlayerState_OnFloorBehind:
                    if (g_SavegamePtr->gameDifficulty == GameDifficulty_Easy)
                    {
                        grabFreeInputCount = 1600;
                    }
                    else if (g_SavegamePtr->gameDifficulty == GameDifficulty_Hard)
                    {
                        grabFreeInputCount = 4800;
                    }
                    else
                    {
                        grabFreeInputCount = 3200;
                    }

                    switch (playerExtra.state)
                    {
                        case PlayerState_OnFloorFront:
                            animStatus            = ANIM_STATUS(HarryAnim_Unk132, true);
                            enemyGrabReleaseState = PlayerState_GetUpFront;
                            break;

                        case PlayerState_OnFloorBehind:
                            animStatus            = ANIM_STATUS(HarryAnim_Unk133, false);
                            enemyGrabReleaseState = PlayerState_GetUpBack;
                            break;
                    }

                    player->collision.cylinder.field_2 += Q12_MULT_PRECISE(g_DeltaTime, Q12(0.27f));
                    player->collision.box.top += Q12_MULT_PRECISE(g_DeltaTime, Q12(1.2f));
                    player->collision.box.offsetY += Q12_MULT_PRECISE(g_DeltaTime, Q12(0.9f));

                    player->collision.cylinder.field_2 = CLAMP(player->collision.cylinder.field_2, Q12(0.23f), Q12(0.5f));
                    player->collision.box.top = CLAMP(player->collision.box.top, Q12(-1.6f), Q12(-0.4));
                    player->collision.box.offsetY = CLAMP(player->collision.box.offsetY, Q12(-1.1f), Q12(-0.2f));

                    if (player->health <= Q12(0.0f) && player->properties.player.afkTimer <= Q12(0.0f))
                    {
                        g_MapOverlayHdr.playerAnimLock();
                        SysWork_StateSetNext(SysState_GameOver);

                        player->health                                                         = Q12(100.0f);
                        playerProps.gasWeaponPowerTimer = Q12(0.0f);
                        return;
                    }
                    break;

                case PlayerState_EnemyGrabPinnedFront:
                case PlayerState_EnemyGrabPinnedBack:
                    unkDistThreshold = Q12(0.65f);

                    switch (playerExtra.state)
                    {
                        case PlayerState_EnemyGrabPinnedFront:
                            if (g_SavegamePtr->gameDifficulty == GameDifficulty_Easy)
                            {
                                grabFreeInputCount = 800;
                            }
                            else if (g_SavegamePtr->gameDifficulty == GameDifficulty_Hard)
                            {
                                grabFreeInputCount = 2400;
                            }
                            else
                            {
                                grabFreeInputCount = 1600;
                            }

                            animStatus          = ANIM_STATUS(HarryAnim_Unk128, false);
                            enemyGrabReleaseState = PlayerState_EnemyReleasePinnedFront;
                            break;

                        case PlayerState_EnemyGrabPinnedBack:
                            if (g_SavegamePtr->gameDifficulty == GameDifficulty_Easy)
                            {
                                grabFreeInputCount = 1200;
                            }
                            else if (g_SavegamePtr->gameDifficulty == GameDifficulty_Hard)
                            {
                                grabFreeInputCount = 3600;
                            }
                            else
                            {
                                grabFreeInputCount = 2400;
                            }

                            animStatus          = ANIM_STATUS(HarryAnim_Unk129, false);
                            enemyGrabReleaseState = PlayerState_EnemyReleasePinnedBack;
                            break;
                    }

                    player->collision.cylinder.radius                        = 0;
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);

                    if (ABS(player->position.vx - D_800C4610.vx) <= Q12(0.05f))
                    {
                        player->position.vx = D_800C4610.vx;
                    }
                    else
                    {
                        if (player->position.vx >= D_800C4610.vx)
                        {
                            player->position.vx -= (Q12(0.05f) + 1);
                        }
                        else
                        {
                            player->position.vx += (Q12(0.05f) + 1);
                        }
                    }

                    if (ABS(player->position.vz - D_800C4610.vz) <= Q12(0.05f))
                    {
                        player->position.vz = D_800C4610.vz;
                    }
                    else
                    {
                        if (player->position.vz >= D_800C4610.vz)
                        {
                            player->position.vz -= (Q12(0.05f) + 1);
                        }
                        else
                        {
                            player->position.vz += (Q12(0.05f) + 1);
                        }
                    }

                    if (player->health <= Q12(0.0f) && player->properties.player.afkTimer <= Q12(0.0f))
                    {
                        g_MapOverlayHdr.playerAnimLock();

                        SysWork_StateSetNext(SysState_GameOver);

                        player->health                                                         = Q12(100.0f);
                        playerProps.gasWeaponPowerTimer = Q12(0.0f);
                        return;
                    }
                    break;

                case PlayerState_EnemyGrabTorsoFront:
                    unkDistThreshold = Q12(1.0f);

                    if (g_SavegamePtr->gameDifficulty == GameDifficulty_Easy)
                    {
                        grabFreeInputCount = 800;
                    }
                    else if (g_SavegamePtr->gameDifficulty == GameDifficulty_Hard)
                    {
                        grabFreeInputCount = 2400;
                    }
                    else
                    {
                        grabFreeInputCount = 1600;
                    }

                    animStatus            = ANIM_STATUS(HarryAnim_Unk115, false);
                    enemyGrabReleaseState = PlayerState_EnemyReleaseUpperFront;
                    break;

                default:
                    break;

                case PlayerState_EnemyGrabTorsoBack:
                    unkDistThreshold = Q12(1.0f);

                    if (g_SavegamePtr->gameDifficulty == GameDifficulty_Easy)
                    {
                        grabFreeInputCount = 1000;
                    }
                    else if (g_SavegamePtr->gameDifficulty == GameDifficulty_Hard)
                    {
                        grabFreeInputCount = 3000;
                    }
                    else
                    {
                        grabFreeInputCount = 2000;
                    }

                    animStatus            = ANIM_STATUS(HarryAnim_Unk117, false);
                    enemyGrabReleaseState = PlayerState_EnemyReleaseUpperBack;
                    break;

                case PlayerState_EnemyGrabLegsFront:
                    unkDistThreshold = Q12(0.8f);

                    if (g_SavegamePtr->gameDifficulty == GameDifficulty_Easy)
                    {
                        grabFreeInputCount = 700;
                    }
                    else if (g_SavegamePtr->gameDifficulty == GameDifficulty_Hard)
                    {
                        grabFreeInputCount = 2100;
                    }
                    else
                    {
                        grabFreeInputCount = 1400;
                    }

                    animStatus            = ANIM_STATUS(HarryAnim_Unk117, true);
                    enemyGrabReleaseState = PlayerState_EnemyReleaseLowerFront;
                    break;

                case PlayerState_EnemyGrabLegsBack:
                    unkDistThreshold = Q12(0.8f);

                    if (g_SavegamePtr->gameDifficulty == GameDifficulty_Easy)
                    {
                        grabFreeInputCount = 800;
                    }
                    else if (g_SavegamePtr->gameDifficulty == GameDifficulty_Hard)
                    {
                        grabFreeInputCount = 2400;
                    }
                    else
                    {
                        grabFreeInputCount = 1600;
                    }

                    animStatus            = ANIM_STATUS(HarryAnim_Unk118, false);
                    enemyGrabReleaseState = PlayerState_EnemyReleaseLowerBack;
                    break;

                case PlayerState_EnemyGrabNeckFront:
                    unkDistThreshold = Q12(1.5f);

                    if (g_SavegamePtr->gameDifficulty == GameDifficulty_Easy)
                    {
                        grabFreeInputCount = 3600;
                    }
                    else if (g_SavegamePtr->gameDifficulty == GameDifficulty_Hard)
                    {
                        grabFreeInputCount = 10800;
                    }
                    else
                    {
                        grabFreeInputCount = 7200;
                    }

                    animStatus            = ANIM_STATUS(HarryAnim_Unk125, true);
                    enemyGrabReleaseState = PlayerState_EnemyReleaseUpperFront;
                    break;

                case PlayerState_EnemyGrabNeckBack:
                    unkDistThreshold = Q12(1.5f);

                    if (g_SavegamePtr->gameDifficulty == GameDifficulty_Easy)
                    {
                        grabFreeInputCount = 3600;
                    }
                    else if (g_SavegamePtr->gameDifficulty == GameDifficulty_Hard)
                    {
                        grabFreeInputCount = 10800;
                    }
                    else
                    {
                        grabFreeInputCount = 7200;
                    }

                    animStatus            = ANIM_STATUS(HarryAnim_Unk125, true);
                    enemyGrabReleaseState = PlayerState_EnemyReleaseUpperBack;
                    break;
            }

            // Accommodates position of player and enemy?
            switch (playerExtra.state)
            {
                case PlayerState_EnemyGrabTorsoFront:
                case PlayerState_EnemyGrabLegsFront:
                case PlayerState_EnemyGrabNeckFront:
                case PlayerState_EnemyGrabPinnedFront:
                    deltaPosX = player->position.vx - g_SysWork.npcs[g_SysWork.npcIdxs[0]].position.vx;
                    deltaPosZ = player->position.vz - g_SysWork.npcs[g_SysWork.npcIdxs[0]].position.vz;
                    npcDist   = SquareRoot0(SQUARE(deltaPosX) + SQUARE(deltaPosZ));
                    Math_ShortestAngleGet(player->rotation.vy, Q12_ANGLE_NORM_U(g_SysWork.npcs[g_SysWork.npcIdxs[0]].rotation.vy + Q12_ANGLE(180.0f)), &headingAngle1);

                    if (ABS(headingAngle1) < Q12_ANGLE(11.25f))
                    {
                        player->rotation.vy = g_SysWork.npcs[g_SysWork.npcIdxs[0]].rotation.vy + Q12_ANGLE(180.0f);
                    }
                    else
                    {
                        if (headingAngle1 > Q12_ANGLE(0.0f))
                        {
                            player->rotation.vy += Q12_ANGLE(11.25f);
                        }
                        else
                        {
                            player->rotation.vy -= Q12_ANGLE(11.25f);
                        }
                    }
                    break;

                case PlayerState_EnemyGrabTorsoBack:
                case PlayerState_EnemyGrabLegsBack:
                case PlayerState_EnemyGrabNeckBack:
                case PlayerState_EnemyGrabPinnedBack:
                    temp_v1_12 = player->position.vx - g_SysWork.npcs[g_SysWork.npcIdxs[1]].position.vx;
                    temp_v1_13 = player->position.vz - g_SysWork.npcs[g_SysWork.npcIdxs[1]].position.vz;
                    npcDist     = SquareRoot0(SQUARE(temp_v1_12) + SQUARE(temp_v1_13));
                    Math_ShortestAngleGet(player->rotation.vy, Q12_ANGLE_NORM_U(g_SysWork.npcs[g_SysWork.npcIdxs[1]].rotation.vy + Q12_ANGLE(360.0f)), &headingAngle1);

                    if (ABS(headingAngle1) < Q12_ANGLE(11.25f))
                    {
                        player->rotation.vy = g_SysWork.npcs[g_SysWork.npcIdxs[1]].rotation.vy;
                    }
                    else
                    {
                        if (headingAngle1 > Q12_ANGLE(0.0f))
                        {
                            player->rotation.vy += Q12_ANGLE(11.25f);
                        }
                        else
                        {
                            player->rotation.vy -= Q12_ANGLE(11.25f);
                        }
                    }
                    break;
            }

            switch (playerExtra.state)
            {
                case PlayerState_EnemyGrabPinnedFront:
                    Math_ShortestAngleGet(player->rotation.vy, Q12_ANGLE_NORM_U(g_SysWork.npcs[g_SysWork.npcIdxs[0]].rotation.vy + Q12_ANGLE(360.0f)), &headingAngle1);

                case PlayerState_EnemyGrabPinnedBack:
                    Math_ShortestAngleGet(player->rotation.vy, Q12_ANGLE_NORM_U(g_SysWork.npcs[g_SysWork.npcIdxs[1]].rotation.vy + Q12_ANGLE(360.0f)), &headingAngle1);
                    break;
            }

            g_Player_HeadingAngle = headingAngle1;
            func_8007FB94(player, extra, animStatus);

#ifdef SH_PC_PORT
            /* Gyro aim's shake to escape: each left/right reversal of a fast
             * wag of the phone is one mash. 0 unless gyro_aim is on. */
            {
                extern int Pc_Gyro_GrabShakes(void);
                const int  shakes = Pc_Gyro_GrabShakes();

                if (player->health > Q12(0.0f))
                {
                    g_Player_GrabReleaseInputTimer += shakes * TIMESTEP_30_FPS;
                }
            }
#endif
            if (player->health > Q12(0.0f) && (g_Player_HasMoveInput | g_Player_HasActionInput))
            {
#ifdef SH_PC_PORT
                /* HasMoveInput/HasActionInput are edge-triggered (one frame per
                 * button press). PSX added g_DeltaTime per press at its fixed
                 * 30 FPS (~TIMESTEP_30_FPS), so a grab took ~tens of mashes to
                 * escape. At uncapped PC framerate g_DeltaTime is a fraction of
                 * that, so each mash barely advances the meter and the player
                 * dies before breaking free. Add the nominal 30 FPS step so one
                 * mash counts the same regardless of framerate. */
                g_Player_GrabReleaseInputTimer += TIMESTEP_30_FPS;
#else
                g_Player_GrabReleaseInputTimer += g_DeltaTime;
#endif
            }

            // If player isn't thrown to floor (Cybil shoot attack).
            if (!(playerExtra.state >= PlayerState_OnFloorFront &&
                  playerExtra.state <  PlayerState_GetUpFront))
            {
                if (unkDistThreshold < npcDist)
                {
                    g_Player_GrabReleaseInputTimer = grabFreeInputCount;
                    if (playerExtra.state == PlayerState_EnemyGrabPinnedFront)
                    {
                        g_SysWork.npcs[g_SysWork.npcIdxs[0]].moveSpeed = Q12(0.0f);
                    }

                    if (playerExtra.state == PlayerState_EnemyGrabPinnedBack)
                    {
                        g_SysWork.npcs[g_SysWork.npcIdxs[1]].moveSpeed = Q12(0.0f);
                    }
                }
            }

            if (g_Player_GrabReleaseInputTimer >= grabFreeInputCount)
            {
                func_8007FD4C(false);

                Player_ExtraStateSet(player, extra, enemyGrabReleaseState);

                player->flags |= CharaFlag_Unk4;
            }
            break;

        case PlayerState_FallForward:
        case PlayerState_FallBackward:
        case PlayerState_EnemyReleaseUpperFront:
        case PlayerState_Unk17:
        case PlayerState_Unk18:
        case PlayerState_DamageHead:
        case PlayerState_EnemyReleaseUpperBack:
        case PlayerState_EnemyReleaseLowerFront:
        case PlayerState_EnemyReleaseLowerBack:
        case PlayerState_EnemyReleasePinnedFront:
        case PlayerState_EnemyReleasePinnedBack:
        case PlayerState_GetUpFront:
        case PlayerState_GetUpBack:
            if (playerExtra.state != PlayerState_FallBackward)
            {
                if (playerProps.moveSpeed != Q12(0.0f))
                {
                    playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f)) >> 1; // `/ 2`.
                    if ((playerProps.moveSpeed >> 16) & 1)
                    {
                        playerProps.moveSpeed = Q12(0.0f);
                    }
                }
            }
            else if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f)) >> 2; // `/ 4`.

                if ((playerProps.moveSpeed >> 16) & 1)
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            switch (playerExtra.state)
            {
                case PlayerState_GetUpFront:
                    animStatus = ANIM_STATUS(HarryAnim_Unk133, true);
                    break;

                case PlayerState_GetUpBack:
                    animStatus = ANIM_STATUS(HarryAnim_Unk134, false);
                    break;

                case PlayerState_EnemyReleasePinnedFront:
                    animStatus = ANIM_STATUS(HarryAnim_Unk129, true);
                    break;

                case PlayerState_EnemyReleasePinnedBack:
                    animStatus = ANIM_STATUS(HarryAnim_Unk130, false);
                    break;

                case PlayerState_EnemyReleaseUpperFront:
                    animStatus = ANIM_STATUS(HarryAnim_Unk120, false);
                    break;

                case PlayerState_EnemyReleaseUpperBack:
                    animStatus = ANIM_STATUS(HarryAnim_Unk122, false);
                    break;

                case PlayerState_Unk17:
                    animStatus = ANIM_STATUS(HarryAnim_Unk120, true);
                    break;

                case PlayerState_Unk18:
                    animStatus = ANIM_STATUS(HarryAnim_Unk121, true);
                    break;

                case PlayerState_EnemyReleaseLowerFront:
                    animStatus = ANIM_STATUS(HarryAnim_Unk122, true);
                    break;

                case PlayerState_EnemyReleaseLowerBack:
                    animStatus = ANIM_STATUS(HarryAnim_Unk123, false);
                    break;

                case PlayerState_DamageHead:
                    animStatus = ANIM_STATUS(HarryAnim_Unk121, false);
                    break;

                case PlayerState_FallForward:
                    animStatus = ANIM_STATUS(HarryAnim_FallForward, false);
                    break;

                case PlayerState_FallBackward:
                    animStatus = ANIM_STATUS(HarryAnim_FallBackward, false);
                    break;
            }

            if (!(playerExtra.state >= PlayerState_FallForward && playerExtra.state < PlayerState_KickEnemy))
            {
                func_8007FB94(player, extra, animStatus);
            }

            D_800C4550 = playerProps.moveSpeed;
            player->flags |= CharaFlag_Unk4;

            switch (playerExtra.state)
            {
                case PlayerState_GetUpFront:
                case PlayerState_GetUpBack:
                    player->damage.amount                  = Q12(0.0f);
                    player->properties.player.afkTimer = Q12(0.0f);

                    if (player->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
                    {
                        playerProps.flags &= ~PlayerFlag_DamageReceived;

                        Player_ExtraStateSet(player, extra, PlayerState_None);

                        g_SysWork.playerWork.player.collision.cylinder.radius  = Q12(0.3f);
                        g_SysWork.playerWork.player.collision.cylinder.field_2   = Q12(0.23f);
                        g_SysWork.playerWork.player.collision.box.top   = Q12(-1.6f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.box.bottom   = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.box.offsetY   = Q12(-1.1f);
                    }

                    player->attackReceived = NO_VALUE;

                default:
                    break;

                case PlayerState_EnemyReleasePinnedFront:
                case PlayerState_EnemyReleasePinnedBack:
                    player->properties.player.afkTimer        = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);

                    if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status))
                    {
                        player->collision.cylinder.radius = ((player->model.anim.keyframeIdx - g_MapOverlayHdr.field_38[D_800AF220].time) * Q12(0.3f)) / 21;
                    }
                    else
                    {
                        player->collision.cylinder.radius = Q12(0.0f);
                    }

                    if (player->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
                    {
                        playerProps.flags &= ~PlayerFlag_DamageReceived;
                        switch (playerExtra.state)
                        {
                            case PlayerState_EnemyReleasePinnedFront:
                                Player_ExtraStateSet(player, extra, PlayerState_Unk43);
                                break;

                            case PlayerState_EnemyReleasePinnedBack:
                                Player_ExtraStateSet(player, extra, PlayerState_Unk44);
                                break;
                        }

                        g_SysWork.playerWork.player.collision.cylinder.radius  = Q12(0.3f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);

                        player->attackReceived = NO_VALUE;
                    }
                    break;

                case PlayerState_EnemyReleaseUpperFront:
                case PlayerState_Unk17:
                case PlayerState_Unk18:
                case PlayerState_DamageHead:
                case PlayerState_EnemyReleaseUpperBack:
                case PlayerState_EnemyReleaseLowerFront:
                case PlayerState_EnemyReleaseLowerBack:
                    if (player->model.anim.keyframeIdx == (g_MapOverlayHdr.field_38[D_800AF220].time + 4))
                    {
                        player->attackReceived = NO_VALUE;
                    }

                    if (player->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
                    {
                        playerProps.flags &= ~PlayerFlag_DamageReceived;

                        Player_ExtraStateSet(player, extra, PlayerState_None);

                        player->collision.cylinder.radius = Q12(0.3f);

                        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
                        g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);
                    }
                    break;

                case PlayerState_FallForward:
                case PlayerState_FallBackward:
                    if (extra->model.stateStep == 0)
                    {
                        extra->model.anim.status = animStatus;
                        extra->model.stateStep++;
                    }

                    if (player->model.stateStep == 0)
                    {
                        player->model.anim.status = animStatus;
                        player->model.stateStep++;
                    }

                    if (extra->model.controlState == 0 && player->position.vy >= player->properties.player.groundHeight)
                    {
                        extra->model.controlState++;
                        func_8005DC1C(Sfx_Unk1317, &player->position, Q8(1.0f / 8.0f), 0);
                        player->properties.player.field_10C = 128;
                        func_80089470();
                    }

                    if (playerExtra.state == PlayerState_FallForward)
                    {
                        player->properties.player.field_10D = 0;
                        if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status))
                        {
                            g_SysWork.playerWork.player.collision.box.top = D_800AEEDC[player->model.anim.keyframeIdx - 379][0];
                            g_SysWork.playerWork.player.collision.box.offsetY = D_800AEEDC[player->model.anim.keyframeIdx - 379][1];
                        }

                        if (player->model.anim.keyframeIdx == HARRY_BASE_ANIM_INFOS[45].endKeyframeIdx)
                        {
                            if (player->position.vy > Q12(6.5f))
                            {
                                Player_ExtraStateSet(player, extra, PlayerState_Death);
                            }
                            else
                            {
                                Player_ExtraStateSet(player, extra, PlayerState_None);
                            }

                            g_SysWork.playerWork.player.collision.box.top = Q12(-1.6f);
                            g_SysWork.playerWork.player.collision.box.bottom = Q12(0.0f);
                            g_SysWork.playerWork.player.collision.box.offsetY = Q12(-1.1f);

                            player->collision.cylinder.radius = Q12(0.3f);
                        }
                    }
                    else
                    {
                        player->properties.player.field_10D = 1;

                        if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status))
                        {
                            g_SysWork.playerWork.player.collision.box.top = D_800AEF78[player->model.anim.keyframeIdx - 418][0];
                            g_SysWork.playerWork.player.collision.box.offsetY = D_800AEF78[player->model.anim.keyframeIdx - 418][1];
                        }

                        if (player->model.anim.keyframeIdx == HARRY_BASE_ANIM_INFOS[47].endKeyframeIdx)
                        {
                            if (player->position.vy > Q12(6.5f))
                            {
                                Player_ExtraStateSet(player, extra, PlayerState_Death);
                            }
                            else
                            {
                                Player_ExtraStateSet(player, extra, PlayerState_None);
                            }

                            g_SysWork.playerWork.player.collision.box.top = Q12(-1.6f);
                            g_SysWork.playerWork.player.collision.box.bottom = Q12(0.0f);
                            g_SysWork.playerWork.player.collision.box.offsetY = Q12(-1.1f);

                            player->collision.cylinder.radius = Q12(0.3f);
                        }
                    }
                    break;
            }

#ifdef SH_PC_PORT
            /* Stuck net for the release and get-up family, see
             * Pc_ReactionStateStuck. pc_grab_guard.c refuses the grabs that
             * lead here, but it only sees the four grab attacks; this catches
             * every other way in (the Cybil throw's get-up chain, Unk17/Unk18,
             * DamageHead) without having to enumerate them.
             *
             * FallForward/FallBackward are deliberately excluded: they set
             * anim.status directly and exit against HARRY_BASE_ANIM_INFOS rather
             * than the map table, so they are never stuck. */
            if (playerExtra.state != PlayerState_FallForward &&
                playerExtra.state != PlayerState_FallBackward)
            {
                if (Pc_ReactionStateStuck((s32)g_SysWork.playerWork.extra.state,
                                          player->model.anim.keyframeIdx,
                                          extra->model.anim.keyframeIdx))
                {
                    g_SysWork.targetNpcIdx = NO_VALUE;
                    playerProps.flags &= ~PlayerFlag_DamageReceived;
                    Player_ExtraStateSet(player, extra, PlayerState_None);
                    playerProps.moveSpeed = Q12(0.0f);

                    player->collision.cylinder.radius = Q12(0.3f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);
                    g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
                }
            }
#endif

            player->attackReceived = NO_VALUE;
            break;

        case PlayerState_Unk43:
            func_8007FB94(player, extra, ANIM_STATUS(130, true));

            if (player->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
            {
                Player_ExtraStateSet(player, extra, PlayerState_None);

                player->collision.cylinder.field_2 = Q12(0.23f);
            }
            break;

        case PlayerState_Unk44:
            func_8007FB94(player, extra, ANIM_STATUS(131, false));

            if (player->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
            {
                Player_ExtraStateSet(player, extra, PlayerState_None);

                player->collision.cylinder.field_2 = Q12(0.23f);
            }
            break;

        case PlayerState_Unk36:
            player->attackReceived = NO_VALUE;
            func_8007FB94(player, extra, ANIM_STATUS(126, false));

            if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status))
            {
                if ((g_MapOverlayHdr.field_38[D_800AF220].time + 12) >= player->model.anim.keyframeIdx)
                {
                    func_80071620(player->model.anim.status, player, g_MapOverlayHdr.field_38[D_800AF220].time + 12, Sfx_Unk1318);
                }
                else
                {
                    func_80071620(player->model.anim.status, player, g_MapOverlayHdr.field_38[D_800AF220].time + 30, Sfx_Unk1319);
                }
            }

            if (player->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
            {
                g_MapOverlayHdr.playerAnimLock();

                SysWork_StateSetNext(SysState_GameOver);

                func_8007E9C4();

                extra->model.controlState++;
                player->health = Q12(100.0f);
                player->model.controlState++;
                playerProps.gasWeaponPowerTimer = Q12(0.0f);
                return;
            }
            break;

        case PlayerState_Death:
            player->attackReceived = NO_VALUE;
#ifdef SH_PC_PORT
            /* On PC, controlState (ctrl) and stateStep carry over from the
             * previous animation state.  func_8007FB94 returns immediately if
             * ctrl != 0, so the death animation is never initialized.
             * Detect first-entry by stateStep != 2 (2 is set by the kf-reset
             * guard below after the animation is properly initialized), then
             * force-reset ctrl and both stateStep so func_8007FB94 runs. */
            if (player->model.controlState != 0 && player->model.stateStep != 2) {
                player->model.controlState = 0;
                player->model.stateStep    = 0;
                extra->model.controlState = 0;
                extra->model.stateStep    = 0;
            }
#endif
            func_8007FB94(player, extra, ANIM_STATUS(101, false));
#ifdef SH_PC_PORT
            /* func_8007FB94 increments stateStep from 0→1 on first call.
             * Detect that moment to reset keyframeIdx to time (start of
             * death anim), since the stale kf from the previous anim may land
             * near the end of the 35-frame window and skip it entirely.
             * Set both stateStep to 2 so this guard fires only once. */
            if (player->model.stateStep == 1 && extra->model.stateStep == 1) {
                player->model.anim.keyframeIdx = g_MapOverlayHdr.field_38[D_800AF220].time;
                player->model.anim.time = Q12(g_MapOverlayHdr.field_38[D_800AF220].time);
                extra->model.anim.keyframeIdx = g_MapOverlayHdr.field_38[D_800AF220].time;
                extra->model.anim.time = Q12(g_MapOverlayHdr.field_38[D_800AF220].time);
                Player_AnimFlagsSet(AnimFlag_Unlocked | AnimFlag_Visible);
                player->model.stateStep = 2; /* prevent re-reset next frame */
                extra->model.stateStep = 2;
            }
            /* Re-assert Unlocked every frame — something in the anim path clears
             * flags between calls, stalling kf advancement (kf frozen at 688).
             * Also sync player->model kf from extra->model: the renderer ticks
             * extra but not player in this state, so the GameOver check at
             * line 2651 (which reads player->model.anim.keyframeIdx) never fires
             * without this copy. */
            if (player->model.stateStep == 2) {
                Player_AnimFlagsSet(AnimFlag_Unlocked | AnimFlag_Visible);
                if (extra->model.anim.keyframeIdx > player->model.anim.keyframeIdx) {
                    player->model.anim.keyframeIdx = extra->model.anim.keyframeIdx;
                    player->model.anim.time        = extra->model.anim.time;
                }
            }
#endif
            player->collision.cylinder.field_2 = Q12(0.0f);

            if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status))
            {
                if ((g_MapOverlayHdr.field_38[D_800AF220].time + 12) >= player->model.anim.keyframeIdx)
                {
                    func_80071620(player->model.anim.status, player, g_MapOverlayHdr.field_38[D_800AF220].time + 12, Sfx_Unk1318);
                }
                else
                {
                    func_80071620(player->model.anim.status, player, g_MapOverlayHdr.field_38[D_800AF220].time + 32, Sfx_Unk1319);
                }

                temp_a2 = D_800AF070[player->model.anim.keyframeIdx - g_MapOverlayHdr.field_38[D_800AF220].time];

                if (player->model.anim.keyframeIdx != g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
                {
                    var_v1_5 = D_800AF070[(player->model.anim.keyframeIdx + 1) - g_MapOverlayHdr.field_38[D_800AF220].time];
                }
                else
                {
                    var_v1_5 = temp_a2;
                }

                temp_s0_3                                    = temp_a2 + Q12_MULT(var_v1_5 - temp_a2, Q12_FRACT(player->model.anim.time));
                g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);
                g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
                g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12_MULT(temp_s0_3, Math_Sin(player->rotation.vy));
                g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12_MULT(temp_s0_3, Math_Cos(player->rotation.vy));
                player->collision.cylinder.radius                        = Q12(0.3f);
            }

            if (player->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
            {
                if (g_SavegamePtr->mapIdx == MapIdx_MAP0_S00)
                {
                    g_MapOverlayHdr.playerAnimLock();
                    Savegame_EventFlagSet(EventFlag_25);

                    func_8007E9C4();

                    extra->model.controlState++;
                    player->health = Q12(100.0f);
                    player->model.controlState++;
                    playerProps.gasWeaponPowerTimer = Q12(0.0f);
                    return;
                }

                g_MapOverlayHdr.playerAnimLock();

                SysWork_StateSetNext(SysState_GameOver);

                func_8007E9C4();

                extra->model.controlState++;
                player->health = Q12(100.0f);
                player->model.controlState++;
                playerProps.gasWeaponPowerTimer = Q12(0.0f);
                return;
            }
            break;

        case PlayerState_InstantDeath:
            if (extra->model.controlState == 0)
            {
                SD_Call(4731);
            }

            func_8007FB94(player, extra, ANIM_STATUS(101, true));
            player->collision.cylinder.field_2 = Q12(0.0f);

#ifdef SH_PC_PORT
            /* The Split Head eat is the only way this state ends, and it ended on
             * ONE exact keyframe: 25 before the death anim's last. PSX steps the
             * keyframe counter once per tick and lands on it; PC delta-time steps
             * over it at anything above 30fps, so Game Over never fired, Harry sat
             * in the eaten state with the boss chewing and the blood running, and
             * the fight never ended (reported at 240fps). Same class as the gun,
             * melee and tool gates, this one just never got the treatment.
             *
             * Reached-or-passed, bounded to the anim's own range; map-specific
             * Harry anims are numbered after all of his base anims, so a stale
             * base-anim index on the entry tick cannot land in it. One-shot:
             * func_8007FB94 just above takes controlState 0 -> 1 on the first
             * tick, and the block below advances it to 2. (The first version of
             * this required 0, which after that call is never true, so Game Over
             * never came at any frame rate.) */
            if (extra->model.controlState == 1 &&
                player->model.anim.keyframeIdx >= (g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6 - 25) &&
                player->model.anim.keyframeIdx <= g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
#else
            if (player->model.anim.keyframeIdx == (g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6 - 25))
#endif
            {
                g_MapOverlayHdr.playerAnimLock();

                SysWork_StateSetNext(SysState_GameOver);

                func_8007E9C4();

                extra->model.controlState++;
                player->health = Q12(100.0f);
                player->model.controlState++;
                return;
            }
            break;

        case PlayerState_DamageTorsoBack:
        case PlayerState_DamageTorsoFront:
        case PlayerState_DamageTorsoRight:
        case PlayerState_DamageTorsoLeft:
        case PlayerState_DamageFeetFront:
        case PlayerState_DamageFeetBack:
        case PlayerState_DamagePushBack:
        case PlayerState_DamagePushFront:
#ifdef SH_PC_PORT
            {
                static s32 s_prevDmgState = -1;
                s32 curDmgState = (s32)g_SysWork.playerWork.extra.state;
                if (curDmgState != s_prevDmgState) {
                    s_prevDmgState = curDmgState;
                }
            }
#endif
            switch (g_SysWork.playerWork.extra.state)
            {
                case PlayerState_DamageTorsoBack:
                    func_8007FB94(player, extra, ANIM_STATUS(105, true));
                    break;

                case PlayerState_DamageTorsoFront:
                    func_8007FB94(player, extra, ANIM_STATUS(105, false));
                    break;

                case PlayerState_DamageTorsoRight:
                    func_8007FB94(player, extra, ANIM_STATUS(106, false));
                    break;

                case PlayerState_DamageTorsoLeft:
                    func_8007FB94(player, extra, ANIM_STATUS(106, true));
                    break;

                case PlayerState_DamageFeetFront:
                    func_8007FB94(player, extra, ANIM_STATUS(107, true));
                    break;

                case PlayerState_DamageFeetBack:
                    func_8007FB94(player, extra, ANIM_STATUS(107, false));
                    break;

                case PlayerState_DamagePushBack:
                    func_8007FB94(player, extra, ANIM_STATUS(123, true));
                    break;

                case PlayerState_DamagePushFront:
                    func_8007FB94(player, extra, ANIM_STATUS(124, false));
                    break;
            }

            switch (playerExtra.state)
            {
                case PlayerState_DamagePushBack:
                    Math_ShortestAngleGet(player->rotation.vy, playerProps.field_118, &angle);

                    if (ABS(angle) >= Q12_ANGLE(90.0f))
                    {
                        break;
                    }

                    if (ABS(angle) < Q12_ANGLE(5.7f))
                    {
                        player->rotation.vy = playerProps.field_118;
                    }
                    else
                    {
                        player->rotation.vy += (angle / ABS(angle)) << 6;
                    }
                    break;

                case PlayerState_DamagePushFront:
                    Math_ShortestAngleGet(player->rotation.vy, playerProps.field_118, &sp1E);

                    if (ABS(sp1E) < Q12_ANGLE(90.0f))
                    {
                        break;
                    }

                    if (ABS(sp1E) >= Q12_ANGLE(174.4f))
                    {
                        player->rotation.vy = Q12_ANGLE_NORM_U(playerProps.field_118 + Q12_ANGLE(180.0f));
                    }
                    else
                    {
                        player->rotation.vy -= (sp1E / ABS(sp1E)) << 6;
                    }
                    break;
            }

            if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.5f)) >> 2;

                if ((playerProps.moveSpeed >> 16) & 0x1)
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            if (!(player->attackReceived >= 68 && player->attackReceived < 70)) // TODO: Demagic.
            {
                g_Player_HeadingAngle                                                   = ratan2(player->damage.position.vx, player->damage.position.vz) - player->rotation.vy;
                playerProps.moveSpeed = SQUARE(player->damage.position.vx) + SQUARE(player->damage.position.vz) + SQUARE(player->damage.position.vy);
            }

            if (extra->model.anim.keyframeIdx == g_MapOverlayHdr.field_38[D_800AF220].keyframeIdx_6)
            {
                player->attackReceived                                    = NO_VALUE;
                g_SysWork.targetNpcIdx                                   = NO_VALUE;
                playerProps.flags &= ~PlayerFlag_DamageReceived;

                Player_ExtraStateSet(player, extra, PlayerState_None);

                playerProps.moveSpeed = Q12(0.0f);
            }

#ifdef SH_PC_PORT
            /* Stuck net for DamageTorso* / DamageFeet* / DamagePush*, see
             * Pc_ReactionStateStuck. PSX exits when the per-map anim hits its
             * end keyframe via the field_38 lookup above, but on PC the wild
             * AS damage fires on maps whose HARRY_M*_ANIM_INFOS files don't
             * include the damage anim data (e.g. map2_s00). The anim status
             * gets set to 0x5352 etc. but no keyframe data exists, so
             * keyframeIdx never reaches keyframeIdx_6 and Harry would be stuck
             * in DamageTorsoX forever. */
            if (Pc_ReactionStateStuck((s32)g_SysWork.playerWork.extra.state,
                                      player->model.anim.keyframeIdx,
                                      extra->model.anim.keyframeIdx))
            {
                player->attackReceived = NO_VALUE;
                g_SysWork.targetNpcIdx = NO_VALUE;
                playerProps.flags &= ~PlayerFlag_DamageReceived;
                Player_ExtraStateSet(player, extra, PlayerState_None);
                playerProps.moveSpeed = Q12(0.0f);
            }
#endif

            D_800C4550       = playerProps.moveSpeed;
            player->flags |= CharaFlag_Unk4;
            break;

        case PlayerState_KickEnemy:
            func_80070DF0(extra, player, WEAPON_ATTACK(EquippedWeaponId_Kick, AttackInputType_Tap), ANIM_STATUS(24, true));
            break;

        case PlayerState_StompEnemy:
            func_80070DF0(extra, player, WEAPON_ATTACK(EquippedWeaponId_Stomp, AttackInputType_Tap), ANIM_STATUS(25, true));
            break;
    }

#ifdef SH_PC_PORT
    /* Free-aim (OTS/TPS): the body already faces the camera (rotation.vy is set
     * to g_TpsCamYaw by the camera shim). Zero the turn/auto-face delta D_800C454C
     * so it isn't added on top here — the body stays locked to the camera yaw, no
     * auto-face toward an enemy (the aim direction is the camera ray instead). */
    if (g_DebugThirdPersonCam) {
        D_800C454C = 0;
    }
#endif
    player->rotation.vy      = Q12_ANGLE_NORM_U(player->rotation.vy + (D_800C454C >> 4) + Q12_ANGLE(360.0f));
    player->headingAngle     = Q12_ANGLE_NORM_U((player->rotation.vy + g_Player_HeadingAngle) + Q12_ANGLE(360.0f));
    player->moveSpeed        = D_800C4550;
    player->fallSpeed       += g_GravitySpeed;
#ifdef SH_PC_PORT
    /* PC shim sets player->rotation.vy directly (line ~1251/1254 in the
     * switch above) without routing through D_800C454C, so the PSX
     * rotationSpeed = (D_800C454C << 8) / dt formula sees a zero delta
     * and chara_ang_spd_y stays at 0. That makes
     * vcMakeIdealCamPosUseVC_ROAD_DATA's chase-cam orbit always take the
     * snap branch (delta_angle = ±12°) — the camera can never enter the
     * smooth CLAMP path. Symptom: subtle alley swivels become hard
     * +12°/-12° flips ("very high sensitivity, overshoots out of bounds"
     * complaint). Track previous-frame rotation per-player and recompute
     * rotationSpeed.vy from the actual frame-to-frame delta. */
    {
        static s16 s_pcPlayerPrevRotY = 0;
        static int s_pcPlayerPrevValid = 0;
        if (s_pcPlayerPrevValid && g_DeltaTime != 0) {
            s32 dRot = (s32)(s16)(player->rotation.vy - s_pcPlayerPrevRotY);
            player->rotationSpeed.vy = (s16)((dRot << 8) / g_DeltaTime);
        } else {
            player->rotationSpeed.vy = 0;
        }
        s_pcPlayerPrevRotY = player->rotation.vy;
        s_pcPlayerPrevValid = 1;
    }
#else
    player->rotationSpeed.vy = (D_800C454C << 8) / g_DeltaTime;
#endif
    coords->flg             = false;

    Math_RotMatrixZxyNegGte(&player->rotation, &coords->coord);

    #undef playerExtra
}

#ifdef SH_PC_PORT
/* Melee dispatch "needs release" latch.
 *
 * Set in Player_CombatAnimUpdate's melee pcAttackDone branch when a swing
 * completes AND the action button is no longer held — i.e. the user has
 * already released, so the swing's leftover shift-register IsShooting tap-
 * detection bits should not be allowed to dispatch a phantom follow-up.
 *
 * Cleared on every fresh rising edge of the action button, so an
 * intentional new tap re-arms dispatch immediately.
 *
 * NOT set when the user is still holding at swing completion — that path
 * is continuous-hold (refill IsAttacking, keep swinging), which is exactly
 * what we want for hold-to-jab. */
static bool s_pcMeleeNeedsRelease = false;
#endif

void Player_UpperBodyStateUpdate(s_PlayerExtra* extra, e_PlayerUpperBodyState upperState, s32 unused, s32 arg3) // 0x80073FC0
{
    e_PlayerUpperBodyState prevState;
    s_Model*               charaModel;

    prevState  = g_SysWork.playerWork.extra.upperBodyState;
    charaModel = &g_SysWork.playerWork.player.model;

    switch (g_SysWork.playerWork.extra.lowerBodyState)
    {
        case PlayerLowerBodyState_WalkForward:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_WalkForward;

        default:
            break;

        case PlayerLowerBodyState_RunForward:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunForward;
            break;

        case PlayerLowerBodyState_WalkBackward:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_WalkBackward;
            break;

        case PlayerLowerBodyState_SidestepRight:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_SidestepRight;
            break;

        case PlayerLowerBodyState_SidestepLeft:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_SidestepLeft;
            break;

        case PlayerLowerBodyState_RunRight:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunRight;
            break;

        case PlayerLowerBodyState_RunLeft:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunLeft;
            break;

        case PlayerLowerBodyState_QuickTurnRight:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_QuickTurnRight;
            break;

        case PlayerLowerBodyState_QuickTurnLeft:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_QuickTurnLeft;
            break;

        case PlayerLowerBodyState_JumpBackward:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunJumpBackward;
            break;

        case PlayerLowerBodyState_RunForwardWallStop:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunWallStop;
            break;

        case PlayerLowerBodyState_Stumble:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_LowerBodyStumble;
            break;

        case PlayerLowerBodyState_RunLeftWallStop:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunLeftWallStop;
            break;

        case PlayerLowerBodyState_RunRightWallStop:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunRightWallStop;
            break;

        case PlayerLowerBodyState_RunLeftStumble:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunLeftStumble;
            break;

        case PlayerLowerBodyState_RunRightStumble:
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_SidestepRightStumble;
            break;

        case PlayerLowerBodyState_None:
            switch (arg3)
            {
                case 0:
                case 2:
                    g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_None;
                    break;

                case 1:
                    if (!g_Player_IsTurningRight)
                    {
                        if (g_Player_IsTurningLeft)
                        {
                            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_TurnLeft;
                        }
                    }
                    else
                    {
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_TurnRight;
                    }
                    break;

                case 3:
                    if (g_Player_IsTurningLeft)
                    {
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_TurnLeft;
                        break;
                    }

                    if (!g_Player_IsTurningRight)
                    {
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_None;
                    }
                    break;

                case 4:
                    if (g_Player_IsTurningRight)
                    {
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_TurnRight;
                        break;
                    }

                    if (!g_Player_IsTurningLeft)
                    {
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_None;
                    }
                    break;
            }
            break;
    }

    if (g_SysWork.playerWork.extra.upperBodyState != upperState)
    {
        extra->model.stateStep = 0;
        extra->model.controlState     = 0;
    }

    switch (prevState)
    {
        case PlayerUpperBodyState_WalkForward:
            if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_RunForward)
            {
                break;
            }

            extra->model.anim.status      = charaModel->anim.status;
            extra->model.anim.keyframeIdx = charaModel->anim.keyframeIdx;
            extra->model.anim.time         = charaModel->anim.time;
            extra->model.stateStep++;
            break;

        case PlayerUpperBodyState_RunForward:
            if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_WalkForward)
            {
                break;
            }

            extra->model.anim.status      = charaModel->anim.status;
            extra->model.anim.keyframeIdx = charaModel->anim.keyframeIdx;
            extra->model.anim.time         = charaModel->anim.time;
            extra->model.stateStep++;
            break;
    }
}

#ifdef SH_PC_PORT
/* ── Clean PC free-aim (TPS/OTS) gun upper-body FSM ──
 * Replaces the patched PSX gun-combat path (Player_CombatAnimUpdate + its
 * blend / keyframe-reset hacks) which wedged the 2nd shot and looped the
 * shotgun reload at high FPS. Three explicit states drive ONLY the upper body;
 * the lower body keeps its movement anim, and the steady-aim re-pose block
 * (Player_Update) holds the AIM pose. Damage / ammo / SFX reuse the existing
 * (working) dispatch verbatim. Completion is range-based (>=) plus a safety cap
 * so frame pacing can never strand a state. */
typedef enum { PcGun_Aim = 0, PcGun_Fire, PcGun_Reload } e_PcGunState;

/* Frames a new shot is locked out after firing — debounces analog-trigger
 * threshold jitter (a single controller pull crossing the digital threshold
 * 2-3 times read as 2-3 shots). The release-required edge below is the primary
 * guard; this just absorbs noise. Frame-based, kept small so semi-auto mashing
 * is unaffected. */
#define PC_GUN_REFIRE_SEC  Q12(0.2f)   /* min wall-time between shots */
#define PC_GUN_MIN_RELEASE Q12(0.05f)  /* trigger must be released this long to re-arm */

static void Pc_FreeAimGunUpperBody(s_SubCharacter* player, s_PlayerExtra* extra, bool freshAim)
{
    static e_PcGunState s_state        = PcGun_Aim;
    static s32          s_stuckTmr     = 0;
    static bool         s_prevFireHeld = false;
    static q19_12       s_refireT      = 0;          /* wall-time until the next shot may fire */
    static q19_12       s_releasedT    = Q12(1.0f);  /* how long fire has been released */

    u8  recoilSt  = (u8)(g_Player_EquippedWeaponInfo.animAttackHold | 1); /* Unk30 active */
    s16 recoilBeg = HARRY_BASE_ANIM_INFOS[recoilSt].startKeyframeIdx;
    s16 recoilEnd = HARRY_BASE_ANIM_INFOS[recoilSt].endKeyframeIdx;

    bool fireHeld  = g_Player_IsShooting != 0;
    /* Semi-auto: fire only on the trigger's rising edge (must release between
     * shots). Holding the trigger used to auto-refire once per recoil cycle —
     * at high FPS the recoil cycles fast, so a single controller trigger pull
     * (held a touch longer than a keyboard tap) loosed 2-3 rounds.
     * Both anti-double-fire timers are WALL-TIME (g_DeltaTime seconds), not
     * frame counts — the old 4-frame cooldown was ~16ms at 240 fps and stopped
     * nothing. The edge additionally requires the trigger to have been released
     * for a minimum time, absorbing analog chatter and 1-frame IsShooting
     * dropouts. Neither timer resets on freshAim, so a state-gate blip can't
     * re-arm an instant second shot. */
    bool fireEdge;
    bool reloadReq = PC_PlayerManualReloadRequested();
    s32  ammo      = g_SysWork.playerCombat.currentWeaponAmmo;
    extern int g_PcInfiniteAmmo;
    s32  reserve   = g_SysWork.playerCombat.totalWeaponAmmo;
    /* The HyperBlaster is the PSX full-auto exception: it consumes no ammo (the
     * fire block below already skips the decrement) and has no reload, and on
     * PSX holding the trigger kept firing once per recoil cycle. The semi-auto
     * rising-edge rule capped it to one shot per press, and the ammo>0 gate
     * locked it out entirely (its clip count is 0 and never refills). */
    bool isHyperBlaster = g_SysWork.playerCombat.weaponAttack ==
                          WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap);

    if (freshAim)
    {
        /* Re-entering the FSM (aim released/blipped mid-reload) must RESUME an
         * in-flight reload, not stomp back to the aim pose: the stomp cancelled
         * the reload without refilling, replayed the SFX via the PSX case, and
         * forced a second full reload (the "double reload on first reload"
         * report — sibling of the July-06 fire gate blip). */
        s_state = (extra->upperBodyState == PlayerUpperBodyState_Reload ||
                   extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, false) ||
                   extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true))
                      ? PcGun_Reload
                      : PcGun_Aim;
        s_stuckTmr = 0;
        s_prevFireHeld = fireHeld;
        /* Resuming an in-flight reload consumes the request too — otherwise the
         * latch survives the resume and starts a second reload the moment this
         * one finishes. */
        if (s_state == PcGun_Reload) g_PcReloadRequest = 0;
    }
    /* Damage, grabs, death and the inventory all cancel a reload by clearing
     * upperBodyState (Player_ExtraStateSet), but they do it while
     * Player_UpperBodyUpdate is skipped entirely, so this FSM never sees the
     * cancel. s_state then stays PcGun_Reload with a foreign anim playing and
     * case PcGun_Reload re-pins upperBodyState every frame — upper body locked
     * and gun dead until the ~600-frame escape hatch grants a silent free clip.
     * The !freshAim gate is required: the freshAim block above legitimately sets
     * PcGun_Reload before upperBodyState is Reload (the resume path). */
    if (!freshAim && s_state == PcGun_Reload &&
        extra->upperBodyState != PlayerUpperBodyState_Reload)
    {
        s_state    = PcGun_Aim;
        s_stuckTmr = 0;
        playerProps.flags &= ~PlayerFlag_Unk2;
    }
    if (s_refireT > 0) s_refireT -= g_DeltaTime;
    if (!fireHeld) s_releasedT += g_DeltaTime;
    fireEdge = fireHeld && !s_prevFireHeld && s_refireT <= 0 && s_releasedT >= PC_GUN_MIN_RELEASE;
    if (fireHeld) s_releasedT = 0;
    s_prevFireHeld = fireHeld;

    /* Keep Harry in the combat player-state so the free-aim camera-ray bullet
     * override (Player_CombatUpdate) runs every frame. That override is gated on
     * extra->state being None/Combat; the PSX fire path used to set Combat, but
     * we bypass it, so without this the shot falls back to Harry's body facing
     * (player->angleToTarget) and only hits enemies directly ahead. Clearing the
     * auto-target keeps the bullet on the camera ray, not a stale lock. */
    g_SysWork.playerWork.extra.state = PlayerState_Combat;
    g_Player_TargetNpcIdx            = NO_VALUE;

    switch (s_state)
    {
        default:
        case PcGun_Aim:
        {
            /* Hold the ready pose. Pin the hold anim at the per-weapon keyframe
             * (the re-pose block draws it) and keep the status non-recoil so the
             * re-pose applies. */
            s32 holdKf = Pc_AimHoldKf();
            extra->upperBodyState         = PlayerUpperBodyState_Aim;
            extra->model.anim.status      = ANIM_STATUS(HarryAnim_Unk34, true);
            extra->model.anim.keyframeIdx = holdKf;
            extra->model.anim.time        = Q12(holdKf);
            playerProps.flags &= ~PlayerFlag_Shooting;

            /* With infinite ammo an empty clip still fires, so the automatic
             * "fired dry" reload must not run -- that is the one path that would
             * move rounds out of the inventory while the cheat is on. A reload
             * the player asks for by hand still works. */
            if (!isHyperBlaster && reserve > 0 &&
                (reloadReq || (fireEdge && ammo == 0 && !g_PcInfiniteAmmo && Pc_AutoReloadEnabled())))
            {
                /* Begin reload: play the reload anim (blend->active track) from the
                 * proven per-weapon keyframes, firing locked out. */
                g_PcReloadRequest             = 0; /* consumed here, where the reload actually starts */
                extra->upperBodyState         = PlayerUpperBodyState_Reload;
                extra->model.anim.status      = ANIM_STATUS(HarryAnim_HandgunRecoil, false);
                extra->model.anim.keyframeIdx = D_800AF624;
                extra->model.anim.time        = Q12((s32)D_800AF624);
                func_8005DC1C(g_Player_EquippedWeaponInfo.reloadSfx, &player->position, Q8(0.5f), 0);
                /* Mark the reload SFX as fired (same guard the native reload uses,
                 * player_control.c:5945). If the camera is flipped mid-reload the
                 * frame drops into the native case PlayerUpperBodyState_Reload, whose
                 * SFX gate (5939-5940) would otherwise re-play the reload sound. Cleared
                 * at reload done below; the native path also clears it on completion. */
                playerProps.flags |= PlayerFlag_Unk2;
                player->properties.player.field_10C = 0x20;
                s_state    = PcGun_Reload;
                s_stuckTmr = 0;
                break;
            }

            /* HyperBlaster fires full-auto: fire while held, once per recoil
             * cycle (the FSM only re-enters Aim after the recoil ends), with the
             * wall-time refire floor as the rate cap. All other guns stay
             * semi-auto (release-required rising edge) and need ammo. */
            /* The aim requirement matters now that the gate also holds during a
             * recoil: without it, clicking fire again after releasing aim (but
             * before the recoil ends) would loose an un-aimed shot from inside
             * the FSM. Raw input OR'd in so an isAiming blip can't drop a shot. */
            if ((g_SysWork.playerCombat.isAiming || g_Player_IsAiming) &&
                (isHyperBlaster ? (fireHeld && s_refireT <= 0)
                                : (fireEdge && (ammo > 0 || g_PcInfiniteAmmo))))
            {
                /* Fire: the existing (working) damage trigger + ammo + SFX. */
                s_refireT = PC_GUN_REFIRE_SEC;
                player->field_44.field_0 = 1;
                if (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap))
                {
                    if (!g_PcInfiniteAmmo)
                    {
                        g_SysWork.playerCombat.currentWeaponAmmo--;
#ifdef SH_PC_PORT
                        /* Through the cached index this took a round off whatever item
                         * sat in that slot when the index was stale: see
                         * pc_inventory_guard.c. */
                        {
                            s32 pcWeaponSlot = Pc_Inventory_WeaponSlot("fire");

                            if (pcWeaponSlot >= 0)
                            {
                                g_SavegamePtr->items[pcWeaponSlot].count_1--;
                            }
                        }
#else
                        g_SavegamePtr->items[g_SysWork.playerCombat.weaponInventoryIdx].count_1--;
#endif
                    }
                    func_8005DC1C(g_Player_EquippedWeaponInfo.attackSfx, &player->position, Q8(0.5f), 0);
                }
                else
                {
                    func_8005DC1C(g_Player_EquippedWeaponInfo.attackSfx, &player->position, Q8_CLAMPED(0.19f), 0);
                }
                player->properties.player.field_10C = 0xC8;
                playerProps.flags |= PlayerFlag_Shooting;

                extra->upperBodyState = PlayerUpperBodyState_Attack;
                if (recoilBeg > 0)
                {
                    extra->model.anim.status      = recoilSt;
                    extra->model.anim.keyframeIdx = recoilBeg;
                    extra->model.anim.time        = Q12((s32)recoilBeg);
                }
                s_state    = PcGun_Fire;
                s_stuckTmr = 0;
            }
            else if (fireEdge && ammo == 0 && !g_PcInfiniteAmmo)
            {
                /* Dry fire. Reaching here means the reload branch above declined
                 * it — no reserve left, or auto_reload off — so this is the empty click,
                 * and the native path plays it (Player_CombatAnimUpdate, the
                 * else of the same ammo test). This FSM replaces that function
                 * wholesale for the alternate cameras, so without this the gun
                 * was simply silent when empty: fire did nothing at all, which
                 * reads as the input being dropped rather than the gun being
                 * out.
                 *
                 * field_10C is the noise value the native branch sets for the
                 * same event, so enemies react to the click exactly as they do
                 * in classic. No keyframe work: PcGun_Aim re-pins the hold pose
                 * every frame, so a pose set here would be overwritten, and the
                 * repeat is already bounded because fireEdge needs the button
                 * released first. */
                func_8005DC1C(g_Player_EquippedWeaponInfo.outOfAmmoSfx, &player->position, Q8(0.5f), 0);
                player->properties.player.field_10C = 32;
            }
            break;
        }

        case PcGun_Fire:
            /* One recoil per shot; back to ready when it ends (fire again next
             * frame if still held). Done = recoil reached its end keyframe OR the
             * playback linked the status away (direction-agnostic) OR safety cap. */
            extra->upperBodyState = PlayerUpperBodyState_Attack;
            if (recoilEnd <= 0 || extra->model.anim.keyframeIdx >= recoilEnd ||
                extra->model.anim.status != recoilSt || ++s_stuckTmr > 180)
            {
                s_state    = PcGun_Aim;
                s_stuckTmr = 0;
            }
            break;

        case PcGun_Reload:
            extra->upperBodyState = PlayerUpperBodyState_Reload;
            /* Claim the native reload's setup latch (case PlayerUpperBodyState_Reload,
             * ~5914). If the camera is flipped mid-reload the frame drops into that
             * case with stateStep still 0, which re-inits and rewinds keyframeIdx to
             * D_800AF624 — the reload silently restarts and appears to take twice as
             * long. Must be exactly 1: 0 is the sentinel. */
            extra->model.stateStep = 1;
            /* PSX plays the keyframe track continuously through the blend (false)
             * into the active reload (true); advance the status at the blend end. */
            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, false))
            {
                s16 blendEnd = HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_HandgunRecoil, false)].endKeyframeIdx;
                if (blendEnd > 0 && extra->model.anim.keyframeIdx >= blendEnd)
                    extra->model.anim.status = ANIM_STATUS(HarryAnim_HandgunRecoil, true);
            }
            if ((D_800AF626 > 0 && extra->model.anim.keyframeIdx >= D_800AF626) || ++s_stuckTmr > 600)
            {
                if (g_SysWork.playerCombat.totalWeaponAmmo != 0)
                {
                    s32 cur = g_SysWork.playerCombat.currentWeaponAmmo;
                    s32 tot = g_SysWork.playerCombat.totalWeaponAmmo;
                    s32 i;
                    Items_AmmoReloadCalculation(&cur, &tot, g_SysWork.playerCombat.weaponAttack);
                    g_SysWork.playerCombat.currentWeaponAmmo = cur;
                    g_SysWork.playerCombat.totalWeaponAmmo   = tot;
                    for (i = 0; i < INV_ITEM_COUNT_MAX; i++)
                    {
                        if (g_SavegamePtr->items[i].id_0 == (g_SysWork.playerCombat.weaponAttack + InvItemId_KitchenKnife))
                            g_SavegamePtr->items[i].count_1 = g_SysWork.playerCombat.currentWeaponAmmo;
                        if (g_SavegamePtr->items[i].id_0 == (g_SysWork.playerCombat.weaponAttack + InvItemId_Handgun))
                            g_SavegamePtr->items[i].count_1 = g_SysWork.playerCombat.totalWeaponAmmo;
                    }
                }
                playerProps.flags &= ~PlayerFlag_Unk2; /* reload done — release the SFX-fired guard */
                /* Leave the native path in its terminal aim state. Staying in
                 * upperBodyState_Reload with a reload keyframe means a camera flip on
                 * the completion frame re-enters the native case Reload with Unk2
                 * already cleared, replaying the SFX and possibly a whole second
                 * reload animation. */
                extra->upperBodyState    = PlayerUpperBodyState_Aim;
                extra->model.anim.status = ANIM_STATUS(HarryAnim_Unk34, true);
                {
                    s32 holdKf = Pc_AimHoldKf();
                    extra->model.anim.keyframeIdx = holdKf;
                    extra->model.anim.time        = Q12(holdKf);
                }
                g_PcReloadRequest = 0; /* don't let a latched press chain a second reload */
                s_state    = PcGun_Aim;
                s_stuckTmr = 0;
            }
            break;
    }
}
#endif

void Player_UpperBodyUpdate(s_SubCharacter* player, s_PlayerExtra* extra) // 0x80074254
{
    s32 stumbleSfxId;

#ifdef SH_PC_PORT
    /* Free-aim (TPS/OTS) guns run the dedicated clean upper-body FSM instead of
     * the patched PSX gun-combat path. Gate on actively aiming a ranged weapon;
     * melee, holstered, and classic camera keep the original logic. */
    {
        static u8 s_pcGunWasAiming = 0;
        /* Gate on the combat state OR the raw aim input: if isAiming blips false
         * for a frame while the aim button is still held (state-machine churn
         * during rapid fire), falling through to the PSX gun path for that frame
         * fired an ungated extra shot and cleared isAiming (the "kicked out of
         * zoom while mashing fire" report). The input flag keeps the FSM in
         * control across such blips; releasing aim still exits normally. */
        if (g_DebugThirdPersonCam &&
            (g_SysWork.playerCombat.isAiming || g_Player_IsAiming ||
             /* Reloads are uninterruptible on PSX: keep the FSM owning an
              * in-flight reload even if aim drops, so the PSX case Reload
              * never runs a frame of it (double-SFX + anim restart). */
             g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_Reload ||
             /* A recoil in flight must finish under the FSM too. Releasing aim
              * right after a shot handed the mid-recoil Attack state to the PSX
              * path, whose controlState==0 attack entry cleared
              * PlayerFlag_Shooting and (instant-fire block) jumped back to the
              * damage window — a SECOND bullet fired and deducted per shot.
              * With a ranged weapon equipped the Attack state can only be this
              * FSM's own recoil, so melee is unaffected. */
             g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_Attack) &&
            g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
        {
            bool fresh = !s_pcGunWasAiming;
            s_pcGunWasAiming = 1;
            Pc_FreeAimGunUpperBody(player, extra, fresh);
            return;
        }
        s_pcGunWasAiming = 0;
    }
#endif

    if (Player_UpperBodyMainUpdate(player, extra))
    {
        return;
    }

    stumbleSfxId = (D_800C45C8.groundType == 10) ? Sfx_Stumble1 : Sfx_Stumble0;

    switch (g_SysWork.playerWork.extra.upperBodyState)
    {
        case PlayerUpperBodyState_None:
            func_80071620(55, player, 551, Sfx_HarryHeavyBreath);
            break;

        case PlayerUpperBodyState_LowerBodyStumble:
            if (func_80071620(23, player, 173, stumbleSfxId))
            {
                func_8008944C();
            }
            break;

        case PlayerUpperBodyState_RunLeftStumble:
            if (func_80071620(39, player, 340, stumbleSfxId))
            {
                func_8008944C();
            }
            break;

        case PlayerUpperBodyState_SidestepRightStumble:
            if (func_80071620(43, player, 369, stumbleSfxId))
            {
                func_8008944C();
            }
            break;
    }

    Player_CombatStateUpdate(player, extra);
}

#ifdef SH_PC_PORT
/* PSX gated aim/retarget state transitions on the anim hitting an EXACT
 * keyframe (kf == D_800C44F0[..].field_6). These aim anims play forward toward
 * field_6, and at uncapped framerate the anim steps over that single frame, so
 * the transition never fires — Harry gets stuck (notably in AimTargetLockSwitch
 * after an auto-aim target change, unable to fire until an inventory reset).
 * Treat "reached or passed field_6" as the trigger so framerate drops out. */
#define SH_AIM_KF_REACHED(kf) (extra->model.anim.keyframeIdx >= (kf))
#else
#define SH_AIM_KF_REACHED(kf) (extra->model.anim.keyframeIdx == (kf))
#endif

/* Same fix for the idle-aim -> aim-walk transition, which gates on the UPPER
 * body anim (player->) hitting the aim-ready keyframe exactly. At uncapped FPS
 * the anim parks one frame past field_6, so `== field_6` never matched and you
 * could not START walking while aiming from a standstill (walk-then-aim worked
 * because it entered AimWalk from the move state). The "only one facing"
 * symptom was the combat branch having a second keyframe to match. */
#ifdef SH_PC_PORT
#define SH_AIM_KF_REACHED_P(kf) (player->model.anim.keyframeIdx >= (kf))
#else
#define SH_AIM_KF_REACHED_P(kf) (player->model.anim.keyframeIdx == (kf))
#endif

/* Were function-statics of Player_UpperBodyMainUpdate. Player_CombatAnimUpdate
 * (un-nested below) reads and writes them, and it now sits above its former
 * parent, so they move to file scope. Still one instance with the same
 * lifetime; only the visibility changes. */
static s32 D_800C44D0;
static s32 D_800C44D4;
#ifdef SH_PC_PORT
static int s_pcMtClickQueue = 0;
#endif

/* Un-nested from Player_UpperBodyMainUpdate: Clang has no GCC nested-function
 * extension. It captured the parent's two parameters plus enemyAttackedIdx,
 * which it both reads and writes, so that one travels by pointer. */
static bool Player_CombatAnimUpdate(s_SubCharacter* player, s_PlayerExtra* extra, s32* enemyAttackedIdx) // 0x80074350 (un-nested from Player_UpperBodyMainUpdate)
{
    extern int g_PcInfiniteAmmo;
    s16 ssp20;
    s16 temp_a1;
    s32 keyframeIdx0;
    s32 keyframeIdx1;
    u8  weaponAttack;

    weaponAttack = g_SysWork.playerCombat.weaponAttack;

    switch (g_SysWork.playerCombat.weaponAttack)
    {
        case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Tap):
            keyframeIdx0 = 619;
            keyframeIdx1 = 613;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Chainsaw, AttackInputType_Tap):
            keyframeIdx0 = 630;
            keyframeIdx1 = 624;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap):
            keyframeIdx0 = 568;
            keyframeIdx1 = 568;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Axe, AttackInputType_Tap):
            keyframeIdx0 = 625;
            keyframeIdx1 = 618;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_SteelPipe, AttackInputType_Tap):
        case WEAPON_ATTACK(EquippedWeaponId_Hammer,    AttackInputType_Tap):
            keyframeIdx0 = 648;
            keyframeIdx1 = 642;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Katana, AttackInputType_Tap):
            keyframeIdx0 = 619;
            keyframeIdx1 = 612;
            break;

        default:
            keyframeIdx1 = 0;
            keyframeIdx0 = 0;
            break;
    }

    if (g_SysWork.playerWork.extra.state == PlayerState_Combat)
    {
        playerProps.field_104 += g_DeltaTime;

        if (!g_GameWork.config.extraWeaponCtrl)
        {
            g_Player_HasActionInput      = false;
            g_Player_HasMoveInput        = false;
            g_Player_IsShooting          = false;
            g_Player_IsAttacking         = false;
            g_Player_IsHoldAttack        = false;
            g_Player_IsAiming            = false;
            g_Player_IsRunning           = false;
            g_Player_IsMovingBackward    = false;
            g_Player_IsMovingForward     = false;
            g_Player_IsSteppingRightTap  = false;
            g_Player_IsSteppingRightHold = false;
            g_Player_IsTurningRight      = false;
            g_Player_IsSteppingLeftTap   = false;
            g_Player_IsSteppingLeftHold  = false;
            g_Player_IsTurningLeft       = false;
        }
    }

    // Attack type (except melee multitap) and animation.
    if (extra->model.controlState == 0)
    {
        g_Player_MeleeAttackType  = 0;
        g_Player_IsMultiTapAttack = 0;
#ifdef SH_PC_PORT
        /* Slash starting — consume the queued click that triggered it
         * so it doesn't also trigger the multi-tap. */
        if (s_pcMtClickQueue > 0) s_pcMtClickQueue--;
#endif

        playerProps.flags &= ~PlayerFlag_Shooting;
        playerProps.flags &= ~PlayerFlag_Unk6;

        if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
        {
            g_Player_MeleeAttackType    = 0;
            g_Player_AttackAnimIdx = g_Player_EquippedWeaponInfo.animAttackHold;
            D_800AF220                  = g_Player_EquippedWeaponInfo.field_A >> 4;
        }
        else if (g_Player_IsAttacking && g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
        {
            g_Player_MeleeAttackType = 1;
            g_Player_AttackAnimIdx   = g_Player_EquippedWeaponInfo.animAttackHold - 4;
            D_800AF220               = (g_Player_EquippedWeaponInfo.field_A >> 4) - 2;
        }
        else
        {
            g_Player_MeleeAttackType = 0;

            // Handle Rock Drill animation.
            if (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap) ||
                g_Player_RockDrill_DirectionAttack == 0)
            {
                g_Player_AttackAnimIdx = g_Player_EquippedWeaponInfo.animAttackHold;
                D_800AF220             = g_Player_EquippedWeaponInfo.field_A >> 4;
            }
            else if (g_Player_RockDrill_DirectionAttack == NO_VALUE)
            {
                g_Player_AttackAnimIdx = g_Player_EquippedWeaponInfo.animAttackHold + 4;
                D_800AF220                  = (g_Player_EquippedWeaponInfo.field_A >> 4) + 2;
            }
            else
            {
                g_Player_AttackAnimIdx = g_Player_EquippedWeaponInfo.animAttackHold + 2;
                D_800AF220                  = (g_Player_EquippedWeaponInfo.field_A >> 4) + 1;
            }
        }

        extra->model.controlState++;

        if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
        {
            g_SysWork.playerCombat.weaponAttack = WEAPON_ATTACK(WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack), AttackInputType_Tap);
        }

        g_SysWork.playerCombat.weaponAttack += g_Player_MeleeAttackType * 10; // TODO: Macro for this?

        D_800C44D0 = HARRY_BASE_ANIM_INFOS[g_Player_AttackAnimIdx].startKeyframeIdx + D_800AD4C8[g_SysWork.playerCombat.weaponAttack].field_E;
        D_800C44D4 = HARRY_BASE_ANIM_INFOS[g_Player_AttackAnimIdx].startKeyframeIdx + D_800AD4C8[g_SysWork.playerCombat.weaponAttack].field_E +
                     D_800AD4C8[g_SysWork.playerCombat.weaponAttack].field_F;
#ifdef SH_PC_PORT
        /* Instant fire (free-aim): jump the recoil anim straight to the damage
         * window start so the bullet dispatches THIS frame (the keyframe check
         * at ~3752/3790 passes immediately), then the recoil plays out from the
         * shot. This is in the controlState==0 Attack-entry block, so it runs
         * once on the press — NOT every frame (which would stall recoil at the
         * damage frame). Ranged + OTS/TPS only; melee untouched. */
        if (g_DebugThirdPersonCam && D_800C44D0 > 0 &&
            g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
        {
            extra->model.anim.keyframeIdx = D_800C44D0;
            extra->model.anim.time        = Q12((s32)D_800C44D0);
        }
#endif
    }

    // Used for make continuos/hold shooting smoother?
    if (g_SysWork.targetNpcIdx != NO_VALUE &&
        g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
    {
        if (!g_GameWork.config.extraAutoAiming)
        {
            if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & 1))
            {
                func_8005CD38(enemyAttackedIdx, &playerProps.field_122, &g_SysWork.playerCombat, 0x238, Q12(10.0f), 0);
                func_8005D50C(&g_Player_TargetNpcIdx, &D_800C4554, &D_800C4556, &g_SysWork.playerCombat, (*enemyAttackedIdx), Q12_ANGLE(20.0f));
            }
            else
            {
                func_8005CD38(enemyAttackedIdx, &playerProps.field_122, &g_SysWork.playerCombat, 0x238, Q12(3.0f), 0);
                func_8005D50C(&g_Player_TargetNpcIdx, &D_800C4554, &D_800C4556, &g_SysWork.playerCombat, (*enemyAttackedIdx), Q12_ANGLE(20.0f));
            }
        }
        else
        {
            (*enemyAttackedIdx) = g_SysWork.targetNpcIdx;
        }

        if ((*enemyAttackedIdx) == NO_VALUE && (*enemyAttackedIdx) == g_Player_TargetNpcIdx)
        {
            D_800C4556 = NO_VALUE;
            D_800C4554 = NO_VALUE;
        }

        if ((*enemyAttackedIdx) == g_SysWork.targetNpcIdx)
        {
            player->angleToTarget = Q12_FRACT(ratan2((g_SysWork.npcs[(*enemyAttackedIdx)].position.vx + g_SysWork.npcs[(*enemyAttackedIdx)].collision.shapeOffsets.box.vx) - g_SysWork.playerWork.player.position.vx,
                                               (g_SysWork.npcs[(*enemyAttackedIdx)].position.vz + g_SysWork.npcs[(*enemyAttackedIdx)].collision.shapeOffsets.box.vz) - g_SysWork.playerWork.player.position.vz) +
                                        Q12_ANGLE(360.0f));
        }
        else
        {
            player->angleToTarget = player->rotation.vy;
        }

        if (extra->model.stateStep == 0
#ifdef SH_PC_PORT
            /* Only START a new shot while the fire button is actually held.
             * This targeting branch dispatches off weaponAttack+targetNpcIdx
             * alone, bypassing the fire gate's (IsAttacking||IsShooting)
             * check at ~line 5232. Once locked + armed it would otherwise
             * self-sustain — Harry keeps firing after the player releases C
             * (the "fires without holding" latch). lowerBodyState is >= Aim
             * during the Attack state, so IsShooting reflects the live button
             * (see ~line 9726), making this a faithful release check. */
            && (g_Player_IsShooting || g_Player_IsAttacking)
#endif
           )
        {
            extra->model.anim.status = ANIM_STATUS(HarryAnim_Unk30, false);
            extra->model.stateStep++;
#ifdef SH_PC_PORT
            /* Targeting branch: same kf-carryover issue as the Unk11 path.
             * Status is Unk30 BLEND (slot 60, startKf=NO_VALUE) so kf carries
             * over from previous cycle's endKf=604, which both skips the
             * damage window AND trips pcAttackDone on the dispatch frame.
             * Reset kf to (active startKf − 1) = 593 so BlendLinear can
             * transition to active first; next frame damage fires correctly. */
            if (extra->model.anim.status > 0 && extra->model.anim.status < 76)
            {
                s16 pcFireStartKf = HARRY_BASE_ANIM_INFOS[extra->model.anim.status].startKeyframeIdx;
                if (pcFireStartKf <= 0 && (extra->model.anim.status & 1) == 0)
                {
                    u8 activeSt = (u8)(extra->model.anim.status | 1);
                    if (activeSt < 76)
                    {
                        s16 activeStartKf = HARRY_BASE_ANIM_INFOS[activeSt].startKeyframeIdx;
                        if (activeStartKf > 1) {
                            pcFireStartKf = activeStartKf - 1;
                        }
                    }
                }
                if (pcFireStartKf > 0)
                {
                    extra->model.anim.keyframeIdx = pcFireStartKf;
                    extra->model.anim.time        = Q12((s32)pcFireStartKf);
                }
            }
#endif
        }
    }
    else
    {
        if (g_SysWork.targetNpcIdx != NO_VALUE && !g_GameWork.config.extraAutoAiming)
        {
            if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & (1 << 0)))
            {
                func_8005CD38(enemyAttackedIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(3.0f), Q12(3.0f), 5);
            }
            else
            {
                func_8005CD38(enemyAttackedIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(1.0f), Q12(1.0f), 5);
            }

            if ((*enemyAttackedIdx) == g_SysWork.targetNpcIdx)
            {
                temp_a1 = Q12_FRACT(ratan2((g_SysWork.npcs[(*enemyAttackedIdx)].position.vx + g_SysWork.npcs[(*enemyAttackedIdx)].collision.shapeOffsets.box.vx) - g_SysWork.playerWork.player.position.vx,
                                           (g_SysWork.npcs[(*enemyAttackedIdx)].position.vz + g_SysWork.npcs[(*enemyAttackedIdx)].collision.shapeOffsets.box.vz) - g_SysWork.playerWork.player.position.vz) + Q12(1.0f));

                Math_ShortestAngleGet(player->rotation.vy, temp_a1, &ssp20);
                D_800C454C = g_DeltaTime * 0xF;

                if (ABS(ssp20) >= 0x80)
                {
                    if (ssp20 < 0)
                    {
                        D_800C454C = -D_800C454C;
                    }
                }
                else
                {
                    player->angleToTarget = player->rotation.vy = temp_a1;
                    D_800C454C             = 0;
                }
            }
        }
        else
        {
            (*enemyAttackedIdx)                                           = NO_VALUE;
            playerProps.field_122 = Q12_ANGLE(90.0f);
            player->angleToTarget                                            = player->rotation.vy;
        }

        if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
        {
            if ((playerProps.flags & PlayerFlag_Unk11)
#ifdef SH_PC_PORT
                /* TPS/OTS instant fire: Harry already holds the gun extended at
                 * the aim-hold (kf591), so route EVERY shot — including the first
                 * — through the short Unk30 recoil instead of the full Unk36
                 * (gun raise + extend + recoil). The bullet then dispatches as the
                 * recoil starts (kf ~593->594 damage window) instead of after the
                 * 12-frame raise windup — that windup is the "animation finishes
                 * before he fires" delay. The recoil anim itself still plays
                 * (unchanged); between-shots cadence is still its length. */
                || g_DebugThirdPersonCam
#endif
               )
            {
                if (extra->model.stateStep == 0)
                {
                    extra->model.anim.status = g_Player_EquippedWeaponInfo.animAttack - 12;
                    extra->model.stateStep++;
#ifdef SH_PC_PORT
                    /* Handgun Unk11 (follow-up) path: animAttack_7-12 is a
                     * BLEND phase (Unk30 false, slot 60) whose startKf is
                     * NO_VALUE. Without intervention kf carries over from
                     * the previous cycle's endKf=604, and that fails in
                     * two ways:
                     *   - kf=604 is PAST the damage window (594-599) → the
                     *     damage trigger on the dispatch frame never fires,
                     *   - kf=604 >= active endKf=604 → pcAttackDone fires
                     *     immediately, state→Aim, CombatAnimUpdate stops
                     *     running before BlendLinear can transition status
                     *     to active and the damage trigger can re-fire.
                     *
                     * Reset kf to (active startKf − 1), i.e. 593 for
                     * handgun. The dispatch frame then has:
                     *   - kf < 594 → damage trigger skipped (correct: still
                     *     in blend, status bit 0 = 0 anyway),
                     *   - kf < 604 → pcAttackDone skipped, controlState
                     *     advances normally,
                     *   - BlendLinear runs in the anim update and sets
                     *     kf=endKf=594 + status→active(61).
                     * Next CombatAnimUpdate frame: status=61 active, kf=594
                     * in damage window → damage fires, combat dispatcher
                     * keeps field_44.field_0=1, hit applies. */
                    if (extra->model.anim.status > 0 && extra->model.anim.status < 76)
                    {
                        s16 pcFireStartKf = HARRY_BASE_ANIM_INFOS[extra->model.anim.status].startKeyframeIdx;
                        if (pcFireStartKf <= 0 && (extra->model.anim.status & 1) == 0)
                        {
                            u8 activeSt = (u8)(extra->model.anim.status | 1);
                            if (activeSt < 76)
                            {
                                s16 activeStartKf = HARRY_BASE_ANIM_INFOS[activeSt].startKeyframeIdx;
                                if (activeStartKf > 1) {
                                    pcFireStartKf = activeStartKf - 1;
                                }
                            }
                        }
                        if (pcFireStartKf > 0)
                        {
                            extra->model.anim.keyframeIdx = pcFireStartKf;
                            extra->model.anim.time        = Q12((s32)pcFireStartKf);
                        }
                    }
#endif
                }
            }
            else
            {
                if (extra->model.stateStep == 0)
                {
                    extra->model.anim.status = g_Player_EquippedWeaponInfo.animAttack;
                    extra->model.stateStep++;
#ifdef SH_PC_PORT
                    if (extra->model.anim.status > 0 && extra->model.anim.status < 76)
                    {
                        s16 pcFireStartKf = HARRY_BASE_ANIM_INFOS[extra->model.anim.status].startKeyframeIdx;
                        if (pcFireStartKf <= 0 && (extra->model.anim.status & 1) == 0)
                        {
                            u8 activeSt = (u8)(extra->model.anim.status | 1);
                            if (activeSt < 76)
                            {
                                pcFireStartKf = HARRY_BASE_ANIM_INFOS[activeSt].startKeyframeIdx;
                            }
                        }
                        if (pcFireStartKf > 0)
                        {
                            extra->model.anim.keyframeIdx = pcFireStartKf;
                            extra->model.anim.time        = Q12((s32)pcFireStartKf);
                        }
                    }
#endif
                }
            }
        }
        else if (g_Player_IsAttacking && g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
        {
            if (extra->model.stateStep == 0)
            {
#ifdef SH_PC_PORT
                SH_DBG("[MELEE-SS0] SWIPE IsAttacking=%d weaponAttack=%d animIdx=%d",
                       (int)g_Player_IsAttacking, (int)g_SysWork.playerCombat.weaponAttack,
                       (int)(g_Player_EquippedWeaponInfo.animAttack - 4));
#endif
                extra->model.anim.status = g_Player_EquippedWeaponInfo.animAttack - 4;
                extra->model.stateStep++;
            }
        }
        else if (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap) ||
                 g_Player_RockDrill_DirectionAttack == 0)
        {
            if (extra->model.stateStep == 0)
            {
#ifdef SH_PC_PORT
                SH_DBG("[MELEE-SS0] STAB IsAttacking=%d weaponAttack=%d animIdx=%d",
                       (int)g_Player_IsAttacking, (int)g_SysWork.playerCombat.weaponAttack,
                       (int)g_Player_EquippedWeaponInfo.animAttack);
#endif
                extra->model.anim.status = g_Player_EquippedWeaponInfo.animAttack;
                extra->model.stateStep++;
            }
        }
        else if (g_Player_RockDrill_DirectionAttack == NO_VALUE)
        {
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = g_Player_EquippedWeaponInfo.animAttack + 4;
                extra->model.stateStep++;
            }
        }
        else
        {
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = g_Player_EquippedWeaponInfo.animAttack + 2;
                extra->model.stateStep++;
            }
        }
    }

    // Audio effects for attack animations, no ammo audio and removes ammo value.
    // Additionally trigger some special state for the Rock Drill.
    if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
    {
        if (WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) != WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) &&
            WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
        {
            if (extra->model.anim.keyframeIdx >= D_800C44D0 && D_800C44D4 >= extra->model.anim.keyframeIdx)
            {
                if (!(playerProps.flags & PlayerFlag_Unk2))
                {
                    player->field_44.field_0 = 1;

                    func_8005DC1C(g_Player_EquippedWeaponInfo.attackSfx, &player->position, Q8(0.5f), 0);

                    player->properties.player.field_10C                       = 0x40;
                    playerProps.flags |= PlayerFlag_Unk2;
                }
            }
            else if (D_800C44D4 < extra->model.anim.keyframeIdx)
            {
                playerProps.flags &= ~PlayerFlag_Unk2;
            }
        }
        else if (playerProps.gasWeaponPowerTimer == Q12(0.0f))
        {
            if (extra->model.anim.keyframeIdx >= D_800C44D0 && D_800C44D4 >= extra->model.anim.keyframeIdx &&
                !(playerProps.flags & PlayerFlag_Unk2))
            {
                player->field_44.field_0                                     = 1;
                playerProps.flags |= PlayerFlag_Unk2;
            }
        }
        else
        {
            if (player->field_44.field_0 <= 0)
            {
                player->field_44.field_0 = 1;
            }

            player->properties.player.field_10C = 0x40;
        }
    }
    else
    {
        if (extra->model.anim.keyframeIdx >= D_800C44D0 && D_800C44D4 >= extra->model.anim.keyframeIdx &&
            !(playerProps.flags & PlayerFlag_Shooting))
        {
            playerProps.flags |= PlayerFlag_Shooting;

            if (g_SysWork.playerCombat.currentWeaponAmmo != 0 || g_PcInfiniteAmmo)
            {
                player->field_44.field_0 = 1;

                if (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap))
                {
                    if (!g_PcInfiniteAmmo)
                    {
                        g_SysWork.playerCombat.currentWeaponAmmo--;
#ifdef SH_PC_PORT
                        /* Through the cached index this took a round off whatever item
                         * sat in that slot when the index was stale: see
                         * pc_inventory_guard.c. */
                        {
                            s32 pcWeaponSlot = Pc_Inventory_WeaponSlot("fire");

                            if (pcWeaponSlot >= 0)
                            {
                                g_SavegamePtr->items[pcWeaponSlot].count_1--;
                            }
                        }
#else
                        g_SavegamePtr->items[g_SysWork.playerCombat.weaponInventoryIdx].count_1--;
#endif
                    }

                    func_8005DC1C(g_Player_EquippedWeaponInfo.attackSfx, &player->position, Q8(0.5f), 0);
                }
                else
                {
                    func_8005DC1C(g_Player_EquippedWeaponInfo.attackSfx, &player->position, Q8_CLAMPED(0.19f), 0);
                }

                player->properties.player.field_10C = 0xC8;
            }
            else
            {
                func_8005DC1C(g_Player_EquippedWeaponInfo.outOfAmmoSfx, &player->position, Q8(0.5f), 0);

                player->properties.player.field_10C = 32;
                extra->model.anim.keyframeIdx  = D_800C44F0[D_800AF220].field_6 - 3;
                extra->model.anim.time          = Q12(D_800C44F0[D_800AF220].field_6 - 3);

                if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim)
                {
                    player->model.anim.keyframeIdx = D_800C44F0[D_800AF220].field_6 - 3;
                    player->model.anim.time         = Q12(D_800C44F0[D_800AF220].field_6 - 3);
                }
            }
        }
    }

    // Finish attack animation.
    // Though more context about `D_800AF220` and `D_800C44F0` is required,
    // they likely indicate if an attack animation has finished.
#ifdef SH_PC_PORT
    // PC: detect "active fire/recoil anim has finished" using direction-aware end-of-anim. Forward (duration > 0) ends at endKeyframeIdx; backward (e.g. ready-pose Q12(-35)) ends at startKeyframeIdx.
    bool pcAttackDone = false;
    {
        u8 st = extra->model.anim.status;
        /* Anim_PlaybackOnce transitions status AND sets kf=endKf atomically.
         * On the frame the fire anim (73=Unk36 true) ends, we see the blend
         * target status (60=Unk30 false) but kf is still at the fire anim's
         * end frame. Remap blend-phase statuses to their source fire anim so
         * the endKf lookup is correct. */
        u8 lookupSt = st;
        /* Only remap in gun context. Multi-tap melee (knife/pipe) sets
         * anim.status = animAttack_7 - 2 = Unk30(false)=60 as its STARTING
         * status, not as a gun-blend-target. Remapping it to Unk36(true)
         * makes the lookup hit the wrong HARRY_BASE_ANIM_INFOS entry and
         * pcAttackDone fires prematurely — multi-tap combo aborts mid-swing. */
        if ((st == ANIM_STATUS(HarryAnim_Unk30, false) ||
             st == ANIM_STATUS(HarryAnim_Unk36, false)) &&
            g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
        {
            lookupSt = ANIM_STATUS(HarryAnim_Unk36, true);
        }
        if ((lookupSt == ANIM_STATUS(HarryAnim_Unk30, true) ||
             lookupSt == ANIM_STATUS(HarryAnim_Unk36, true) ||
             lookupSt == ANIM_STATUS(HarryAnim_HandgunRecoil, true) ||
             lookupSt == ANIM_STATUS(HarryAnim_Unk29, true) ||
             lookupSt == ANIM_STATUS(HarryAnim_Unk34, true)) &&
            lookupSt < 76)
        {
            const s_AnimInfo* info = &HARRY_BASE_ANIM_INFOS[lookupSt];
            bool isBackward = !info->hasVariableDuration && info->duration.constant < 0;
            s16 doneKf = isBackward ? info->startKeyframeIdx : info->endKeyframeIdx;
            if (doneKf > 0 && (isBackward ? extra->model.anim.keyframeIdx <= doneKf
                                         : extra->model.anim.keyframeIdx >= doneKf))
            {
                pcAttackDone = true;
                SH_DBG("[ATTACK-DONE] st=%d lookupSt=%d kf=%d -> pcAttackDone", (int)st, (int)lookupSt, (int)doneKf);
            }
        }
    }
#endif
    if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
    {
        // Attack anim.
        if (extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk29, true) ||
            extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk30, true) ||
            extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true) ||
            extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk29, true) ||
            extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk30, true) ||
            extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true) ||
            extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk29, true) ||
            extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk30, true) ||
            extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true))
        {
            if (
#ifdef SH_PC_PORT
                /* Rely SOLELY on pcAttackDone (derived from the verified-good
                 * HARRY_BASE_ANIM_INFOS endKeyframeIdx). The old
                 * `keyframeIdx == D_800C44F0[..].field_6` term read the corrupt
                 * PC-reconstructed D_800294F4 table: e.g. for the SteelPipe it
                 * yields 597, which lands INSIDE the 584->613 swing and cut the
                 * swing at waist height. The outer guard only admits the active
                 * swing statuses (Unk29/Unk30/HandgunRecoil = 59/61/63), all
                 * covered by pcAttackDone, which fires at each swing's true end
                 * keyframe — full arc to the ground, FPS-independent. */
                pcAttackDone
#else
                extra->model.anim.keyframeIdx == D_800C44F0[D_800AF220].field_6
#endif
                )
            {
                extra->model.anim.status      = ANIM_STATUS(HarryAnim_HandgunAim, true);
#ifdef SH_PC_PORT
                /* PC fix: use the aim-hold anim's endKf instead of
                 * D_800C44F0[0].field_6 (which for melee weapons is
                 * outside the HandgunAim range — e.g. knife wants
                 * kf=575 but field_6=587). Setting kf out of range
                 * shows a 1-frame snap before Anim_PlaybackOnce
                 * clamps it; the snap looks like the swing got cut
                 * off mid-way during multi-tap combo. */
                extra->model.anim.keyframeIdx = HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_HandgunAim, true)].endKeyframeIdx;
#else
                extra->model.anim.keyframeIdx = D_800C44F0[0].field_6;
#endif
                extra->model.anim.time         = Q12(extra->model.anim.keyframeIdx);

                if (playerProps.flags & PlayerFlag_Unk0)
                {
                    g_SysWork.playerWork.extra.state          = PlayerState_Combat;
                    g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_AimTargetLock;

                    if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Attack)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Aim;
                    }
                }
                else
                {
                    g_SysWork.playerWork.extra.state          = PlayerState_None;
                    g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Aim;
                    extra->model.controlState                          = extra->model.stateStep = 0;

                    if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Attack)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState             = PlayerLowerBodyState_Aim;
                        playerProps.flags &= ~PlayerFlag_Unk10;
                    }
                }

                playerProps.field_104  = 0;
                playerProps.flags &= ~PlayerFlag_Unk2;
                playerProps.flags &= ~PlayerFlag_Shooting;
                g_SysWork.playerCombat.weaponAttack                = WEAPON_ATTACK(WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack), AttackInputType_Tap);
#ifdef SH_PC_PORT
                /* Melee single-tap = single swing: after a melee swing
                 * completes, drain the attack shift register so a stale
                 * IsShooting bit (which persists ~2 game ticks past button
                 * release in the 2-bit register) can't re-open the fire
                 * gate via pcAtEndOfActive and dispatch a phantom STAB
                 * follow-up. The next swing now requires a fresh button
                 * click. Chainsaw / RockDrill keep their continuous-attack
                 * behavior — they reach this branch only when the user has
                 * stopped pressing, so draining their register is harmless.
                 * Gun follow-ups (Unk36 → Unk30) use the line ~3770 branch,
                 * not this one, so this clear doesn't affect handgun. */
                {
                    u8 wid = (u8)WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack);
                    if (wid < EquippedWeaponId_Handgun) {
                        g_Player_IsShooting    = 0;
                        g_Player_IsAttacking   = 0;
                        s_pcMtClickQueue       = 0;
                        if (g_Controller0->heldBtnFlags &
                            g_GameWorkPtr->config.controllerConfig.action)
                        {
                            /* Button still down: keep the FULL hold history
                             * (PSX never drains the register). With 0x1F the
                             * eventual release walks 11110→11100→… which the
                             * tap detector's !(hold & 0x11) mask rejects as
                             * end-of-long-hold — no phantom slash. Draining
                             * to 0 here (old code) made a 1-tick tail of the
                             * continuing hold read as a fresh TAP on release,
                             * which was the "extra swing when you let go at a
                             * bad time" bug. 0x1F also lets hold-jab refill
                             * IsAttacking next tick instead of 4 ticks later. */
                            g_Player_IsHoldAttack = 0x1F;
                        }
                        else
                        {
                            g_Player_IsHoldAttack = 0;
                            s_pcMeleeNeedsRelease = true;
                        }
                    }
                }
#endif
                return true;
            }
        }
    }
    // Attack anim.
    else if (
#ifdef SH_PC_PORT
             pcAttackDone ||
#endif
             ((extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk30, true) ||
              extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk36, true)) &&
             extra->model.anim.keyframeIdx == D_800C44F0[D_800AF220].field_6))
    {
        if (playerProps.flags & PlayerFlag_Unk0)
        {
            g_SysWork.playerWork.extra.state          = PlayerState_Combat;
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_AimTargetLock;

            if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Attack)
            {
                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Aim;
            }
        }
        else
        {
            g_SysWork.playerWork.extra.state          = PlayerState_None;
            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Aim;
            extra->model.controlState                          = extra->model.stateStep = 0;

            if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Attack)
            {
                g_SysWork.playerWork.extra.lowerBodyState             = PlayerLowerBodyState_Aim;
                playerProps.flags &= ~PlayerFlag_Unk10;
                player->model.controlState                                      =
                player->model.stateStep                                  = 0;
            }
        }

        D_800C4556                                                  = NO_VALUE;
        D_800C4554                                                  = NO_VALUE;
        playerProps.field_104  = 0;
        playerProps.flags &= ~PlayerFlag_Shooting;
#ifdef SH_PC_PORT
        /* PSX continuous-fire cadence: on PSX the Aim state handler runs
         * for at least one frame between attack cycles and sets
         * PlayerFlag_Unk11 (status was mid-attack-anim AND fire still held),
         * which routes the next fire through the shorter Unk30 recoil
         * (kf 594→604, just the gun-extension portion) instead of the full
         * Unk36 (kf 582→604, gun raise + extend + recoil). On PC, the fire
         * gate's pc-override re-dispatches the next fire BEFORE the Aim
         * handler ever runs — Unk11 never gets set, every cycle replays
         * Unk36, and we used to snap status back to HandgunAim kf=579 (gun
         * yanked close to body) producing the visible jerk between shots.
         * Set Unk11 here directly so follow-up shots use Unk30 (gun stays
         * extended) and skip the snap entirely. */
        if (g_Player_IsAttacking || g_Player_IsShooting) {
            playerProps.flags |= PlayerFlag_Unk11;
        }
#endif
        return true;
    }

    playerProps.flags |= PlayerFlag_Unk6;

    // Handles multitap attack.
    if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
    {
        if (g_Player_MeleeAttackType == 0 && g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
        {
            if (extra->model.anim.keyframeIdx >= keyframeIdx1 &&
                extra->model.anim.keyframeIdx < keyframeIdx0 &&
                extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true) &&
#ifdef SH_PC_PORT
                s_pcMtClickQueue > 0 && !g_Player_IsMultiTapAttack)
#else
                (g_Player_IsAttacking || g_Player_IsShooting))
#endif
            {
                g_Player_IsMultiTapAttack = true;
#ifdef SH_PC_PORT
                /* Consume the click that triggered this multi-tap. */
                s_pcMtClickQueue--;
#endif
            }
        }
    }

    if (g_Player_IsMultiTapAttack)
    {
        if (extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true) &&
            extra->model.anim.keyframeIdx >= keyframeIdx0)
        {
            extra->model.stateStep = 0;

            if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Attack)
            {
                player->model.stateStep = 0;
            }

            g_Player_AttackAnimIdx                       = g_Player_EquippedWeaponInfo.animAttackHold - 2;
            D_800AF220                                   = (g_Player_EquippedWeaponInfo.field_A >> 4) - 1;
            g_Player_MeleeAttackType                     = 2;
            g_SysWork.playerCombat.weaponAttack = WEAPON_ATTACK(WEAPON_ATTACK_ID_GET(weaponAttack), AttackInputType_Multitap);

            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = g_Player_EquippedWeaponInfo.animAttack - 2;
                extra->model.stateStep++;
            }

            D_800C44D0 = HARRY_BASE_ANIM_INFOS[g_Player_AttackAnimIdx].startKeyframeIdx + D_800AD4C8[g_SysWork.playerCombat.weaponAttack].field_E;
            D_800C44D4 = HARRY_BASE_ANIM_INFOS[g_Player_AttackAnimIdx].startKeyframeIdx + D_800AD4C8[g_SysWork.playerCombat.weaponAttack].field_E +
                         D_800AD4C8[g_SysWork.playerCombat.weaponAttack].field_F;
            g_Player_IsMultiTapAttack = 0;

            playerProps.flags &= ~PlayerFlag_Unk2;
        }
    }

    return false;
}

bool Player_UpperBodyMainUpdate(s_SubCharacter* player, s_PlayerExtra* extra) // 0x80075504
{
    s32        enemyAttackedIdx;
    s16        sp20;
    s16        sp22;
    s32        currentAmmoVar;
    s32        totalAmmoVar;
    s32        temp_s1_2;
    s16        temp_v0_3;
    s16        temp_v1_3;
    s32        i;
    s16        var_s0;
    s32        playerTurn;

#ifdef SH_PC_PORT
    /* Multi-tap click queue + post-swing release latch.
     *
     * Click queue: counts NEW action-button presses (rising edge via joy.c's
     * clickedBtnFlags) so a fast double-tap (both presses before the slash anim
     * even starts) doesn't lose the second press. Slash-start consumes one
     * queued click; the multi-tap window mid-swing consumes another.
     *
     * Release latch: PSX's shift register IsHoldAttack refills as long as
     * the user holds the action button, which lets the fire gate dispatch
     * a "phantom" follow-up swing after a real mash if the user holds C
     * slightly past the swing end. Latch a "needs release" flag on every
     * melee swing's pcAttackDone (see line ~3760), require it cleared
     * (action button physically lifted) before the next melee dispatch.
     * Intentional mashing still works — each release+press cycle re-arms.
     *
     * Click-queue gates:
     *   - Only count when a melee weapon is equipped (multi-tap is melee-only;
     *     handgun has its own continuous-fire gate, not this queue).
     *   - Drop the click when running — clicks while running shouldn't queue
     *     up and dispense as extra swings the moment the player stops sprinting.
     *   - Clear stale queue whenever no melee weapon is equipped, so a
     *     previously-buffered click can't carry across weapon swaps. */
    {
        s8 wa = g_SysWork.playerCombat.weaponAttack;
        bool meleeReady = (wa != (s8)NO_VALUE) &&
                          (wa < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap));
        u16 actionMask = g_GameWorkPtr->config.controllerConfig.action;

        /* Alt cameras fire with the SDL-read mouse/bind (g_PcAltFireHeld),
         * which never reaches the pad's action mask — the queue stayed empty
         * there and multi-tap combos could not trigger. Same edge/held
         * semantics from whichever source is live. */
        extern int g_PcAltFireHeld;
        static int s_pcPrevAltFire = 0;
        int fireHeldNow, fireClickedNow;
        if (g_DebugThirdPersonCam) {
            fireHeldNow    = g_PcAltFireHeld;
            fireClickedNow = g_PcAltFireHeld && !s_pcPrevAltFire;
        } else {
            fireHeldNow    = (g_Controller0->heldBtnFlags & actionMask) != 0;
            fireClickedNow = (g_Controller0->clickedBtnFlags & actionMask) != 0;
        }
        s_pcPrevAltFire = g_PcAltFireHeld;

        /* Fresh rising edge re-arms melee dispatch (clears the post-swing
         * "needs release" latch). See latch comment near declaration. */
        if (fireClickedNow) {
            s_pcMeleeNeedsRelease = false;
        }

        /* Actively clear the queue when conditions don't allow multi-tap.
         * Suppressing increments isn't enough — a click pressed BEFORE the
         * user starts sprinting would already be queued, then dispense the
         * moment sprint ends. Same for weapon swaps. Clearing each frame
         * the gate fails guarantees no stale clicks survive a state change.
         *
         * Also flush the instant the attack button is RELEASED: buffered taps
         * only survive while it's held. Without this, rapidly spamming attack
         * then letting go leaves several queued clicks that keep dispatching
         * "phantom" swings for a second or two (the PSX original required the
         * attack to be live at the multi-tap window, so it stopped on release).
         * Hold-to-repeat is unaffected — that runs through the dispatch gate. */
        if (!meleeReady || g_Player_IsRunning || !fireHeldNow) {
            s_pcMtClickQueue = 0;
        } else if (fireClickedNow) {
            if (s_pcMtClickQueue < 8) s_pcMtClickQueue++;
        }
    }
#endif

    enemyAttackedIdx = NO_VALUE;

    if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimTargetLock && g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_Attack)
    {
        playerProps.field_104 = 0;
    }

    switch (g_SysWork.playerWork.extra.upperBodyState)
    {
        case PlayerUpperBodyState_None:
            if ((extra->model.anim.status == ANIM_STATUS(HarryAnim_WalkForward, true) ||
                 extra->model.anim.status == ANIM_STATUS(HarryAnim_RunForward, true)) &&
                extra->model.stateStep != 0)
            {
                extra->model.stateStep = 0;
            }

            // Set idle animation.
            if (player->properties.player.exhaustionTimer < Q12(10.0f) && player->health >= Q12(30.0f))
            {
                if (extra->model.stateStep == 0)
                {
                    extra->model.anim.status = ANIM_STATUS(HarryAnim_Idle, false);
                    extra->model.stateStep++;
                }

                Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_None, 53, 1);
            }
            else
            {
                player->properties.player.afkTimer = Q12(0.0f);

                // If not normal idle anim, set it and update `upperBodyState`.
                if (extra->model.anim.status != ANIM_STATUS(HarryAnim_Idle, true))
                {
                    if (extra->model.stateStep == 0)
                    {
                        extra->model.anim.status = ANIM_STATUS(HarryAnim_Idle, false);
                        extra->model.stateStep++;
                    }

                    Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_None, 55, 1);
                }
                else
                {
                    extra->model.stateStep = 0;
                    if (extra->model.stateStep == 0)
                    {
                        extra->model.anim.status = ANIM_STATUS(HarryAnim_IdleExhausted, false);
                        extra->model.stateStep++;
                    }
                }
            }

            if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_None)
            {
                player->properties.player.afkTimer = Q12(0.0f);
            }

            player->angleToTarget = player->rotation.vy;

            if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_None)
            {
#ifdef SH_PC_PORT
                /* In this state afkTimer is a FRAME count and the trigger below
                 * is a raw `>= 300`: exactly 10s at the PSX's 30fps, but 5s at
                 * 60 and ~2s at 144, so the AFK look-around fired after a couple
                 * of seconds of standing still. Accumulate at the 30fps-
                 * equivalent rate and only ever add whole steps, so the field
                 * keeps its integer frame-count meaning (it is reused as a Q12
                 * duration in other states) and the trigger stays ~10s at any
                 * framerate. */
                {
                    static q19_12 s_afkFrac = 0;

                    if (player->properties.player.afkTimer == Q12(0.0f))
                    {
                        s_afkFrac = 0;
                    }

                    s_afkFrac += TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(1.0f));
                    while (s_afkFrac >= Q12(1.0f))
                    {
                        s_afkFrac -= Q12(1.0f);
                        player->properties.player.afkTimer++;
                    }
                }
#else
                player->properties.player.afkTimer++;
#endif

#ifdef SH_PC_PORT
                /* FPS: never trip the AFK look-around — its head/body turning
                 * drags the first-person eye and the ±90° mouse-look clamp
                 * basis around on their own. Gate ONLY the trigger, here: the
                 * AFK state itself, its anim, and every other camera keep
                 * exact PSX behavior, and leaving FPS re-arms it naturally
                 * (the timer just restarts its ~10s count). */
                if (g_PcFpsCam)
                    player->properties.player.afkTimer = Q12(0.0f);
#endif

                if (player->properties.player.afkTimer >= 300)
                {
                    if (player->health >= Q12(60.0f))
                    {
                        player->properties.player.afkTimer             = Q12(0.0f);
                        // TODO: `Player_ExtraStateSet` doesn't match?
                        g_SysWork.playerWork.extra.state              = PlayerState_Idle;
                        player->model.controlState = player->model.stateStep = 0;
                        extra->model.controlState = extra->model.stateStep = 0;
                        g_SysWork.playerWork.extra.upperBodyState     = PlayerUpperBodyState_None;
                        g_SysWork.playerWork.extra.lowerBodyState     = PlayerLowerBodyState_None;
                        return true;
                    }
                }
            }
            break;

        default:
            break;

        case PlayerUpperBodyState_WalkForward:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_WalkForward, false);
                extra->model.stateStep++;
            }

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_WalkForward, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_WalkForward, 5, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_RunForward:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_RunForward, false);
                extra->model.stateStep++;
            }

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_RunForward, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_RunForward, 7, 2);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_RunWallStop:
            if (playerProps.flags & PlayerFlag_WallStopRight)
            {
                if (extra->model.stateStep == 0)
                {
                    extra->model.anim.status = ANIM_STATUS(HarryAnim_RunForwardWallStopRight, false);
                    extra->model.stateStep++;
                }
            }
            else if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_RunForwardWallStopLeft, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_RunWallStop, 19, 0);
            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_RunWallStop, 21, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_SidestepRight:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_SidestepRight, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_SidestepRight, 13, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_SidestepLeft:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_SidestepLeft, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_SidestepLeft, 11, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_RunRight:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_RunRight, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_RunRight, 17, 0);
            player->angleToTarget = player->rotation.vy;

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_RunRight, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }
            break;

        case PlayerUpperBodyState_RunLeft:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_RunLeft, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_RunLeft, 15, 0);
            player->angleToTarget = player->rotation.vy;

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_RunLeft, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }
            break;

        case PlayerUpperBodyState_WalkBackward:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_WalkBackward, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_WalkBackward, 9, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_QuickTurnRight:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_QuickTurnRight, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_QuickTurnRight, 29, 0);

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_QuickTurnRight, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }

            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_QuickTurnLeft:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_QuickTurnLeft, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_QuickTurnLeft, 31, 0);

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_QuickTurnLeft, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }

            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_TurnRight:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_TurnRight, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_TurnRight, 27, 3);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_TurnLeft:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_TurnLeft, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_TurnLeft, 25, 4);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_RunJumpBackward:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_JumpBackward, false);
                extra->model.stateStep++;
            }

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_JumpBackward, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_RunJumpBackward, 33, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_LowerBodyStumble:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_RunForwardStumble, false);
                extra->model.stateStep++;
            }

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_RunForwardStumble, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_LowerBodyStumble, 23, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_RunLeftWallStop:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_RunLeftWallStop, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_RunLeftWallStop, 0x25, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_RunRightWallStop:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_RunRightWallStop, false);
                extra->model.stateStep++;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_RunRightWallStop, 41, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_RunLeftStumble:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_RunLeftStumble, false);
                extra->model.stateStep++;
            }

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_RunLeftStumble, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_RunLeftStumble, 39, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_SidestepRightStumble:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_RunRightStumble, false);
                extra->model.stateStep++;
            }

            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_RunRightStumble, true))
            {
                extra->model.anim.time = player->model.anim.time;
            }

            Player_UpperBodyStateUpdate(extra, PlayerUpperBodyState_SidestepRightStumble, 43, 0);
            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_Aim:
            g_SysWork.targetNpcIdx = NO_VALUE;

            if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) ||
                g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
            {
                if (playerProps.gasWeaponPowerTimer != Q12(0.0f))
                {
                    if (player->field_44.field_0 <= 0)
                    {
                        player->field_44.field_0 = 1;
                    }

                    if (extra->model.stateStep == 0)
                    {
                        extra->model.anim.status = ANIM_STATUS(HarryAnim_Unk34, false);
                        extra->model.stateStep++;
                    }
                }
                else
                {
                    extra->model.anim.status      = ANIM_STATUS(HarryAnim_HandgunAim, true);
                    extra->model.anim.keyframeIdx = D_800AF5C6;
                    extra->model.anim.time         = D_800AF5C6 << 12;
                }
            }

            playerProps.flags &= ~PlayerFlag_Unk6;
            player->angleToTarget                                             = player->rotation.vy;

            if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
            {
                // Aim.
                if (extra->model.anim.status != ANIM_STATUS(HarryAnim_HandgunAim, true) &&
                    extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk34, true))
                {
                    if (g_Player_IsAttacking || g_Player_IsShooting)
                    {
                        playerProps.flags |= PlayerFlag_Unk11;
                    }
                    else
                    {
                        playerProps.flags &= ~PlayerFlag_Unk11;

                        if (extra->model.stateStep == 0)
                        {
                            extra->model.anim.status = ANIM_STATUS(HarryAnim_Unk34, false);
                            extra->model.stateStep++;
                        }
                    }
                }
                else
                {
                    playerProps.flags &= ~PlayerFlag_Unk11;
                }
            }
            break;

        case PlayerUpperBodyState_AimTargetLock:
            playerProps.field_104 += g_DeltaTime;
            playerProps.flags &= ~PlayerFlag_Unk6;

            if (g_Player_IsTurningRight)
            {
                playerTurn = 1;
            }
            else
            {
                playerTurn = (g_Player_IsTurningLeft != false) * 2;
            }

#ifdef SH_PC_PORT
            /* Left/Right picks the next target only while the lock-on aim anim
             * holds its ready keyframe. PSX plays one keyframe a tick and stops
             * exactly on field_6; at PC frame rates the hold parks a frame past
             * it, so the exact test failed every frame and the press was thrown
             * away: no target switching in the classic camera. Same
             * reached-or-passed reading as SH_AIM_KF_REACHED. */
            if ((extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk29, true) || extra->model.anim.keyframeIdx < D_800C44F0[1].field_6) &&
                (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk30, true) || extra->model.anim.keyframeIdx < D_800C44F0[2].field_6) &&
                (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk32, true) || extra->model.anim.keyframeIdx < D_800C44F0[4].field_6))
#else
            if ((extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk29, true) || extra->model.anim.keyframeIdx != D_800C44F0[1].field_6) &&
                (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk30, true) || extra->model.anim.keyframeIdx != D_800C44F0[2].field_6) &&
                (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk32, true) || extra->model.anim.keyframeIdx != D_800C44F0[4].field_6))
#endif
            {
                playerTurn = 0;
                player->properties.player.field_100++;
            }
            else
            {
                player->properties.player.field_100 = 0;
            }

            if (playerTurn != 0)
            {
#ifdef SH_PC_PORT
                s32 pcPrevTarget = g_Player_TargetNpcIdx;
#endif
                playerProps.flags &= ~PlayerFlag_Unk9;
                player->properties.player.field_F4                 = g_Player_FlexRotationX;

                if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & (1 << 0)))
                {
                    func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(2.0f / 3.0f), Q12(10.0f), playerTurn);
                }
                else
                {
                    func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(1.0f / 3.0f), Q12(3.0f), playerTurn);
                }
#ifdef SH_PC_PORT
                /* Once per switch attempt (the state leaves AimTargetLock on either
                 * outcome), so a test run says whether the gate opened and what the
                 * selector answered: -1 = no candidate on that side with a clear
                 * line of sight, which drops the lock as retail does. */
                SH_DBG("[AIMSWITCH] dir=%s from npc %d -> %d (status=%d kf=%d)",
                       (playerTurn == 1) ? "right" : "left", (int)pcPrevTarget, (int)g_Player_TargetNpcIdx,
                       (int)extra->model.anim.status, (int)extra->model.anim.keyframeIdx);
#endif

                if (g_Player_TargetNpcIdx == NO_VALUE)
                {
                    playerProps.flags &= ~PlayerFlag_Unk12;
                    player->model.stateStep                                  = 0;
                    playerProps.field_122  = Q12_ANGLE(90.0f);
                    g_SysWork.playerWork.extra.upperBodyState             = PlayerUpperBodyState_Aim;
                    g_Player_IsShooting                                         = false;
                    g_SysWork.playerWork.extra.state                      = PlayerState_None;
                    g_Player_IsAttacking                                        = false;
                    extra->model.controlState                                      = extra->model.stateStep = 0;

                    if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Attack)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Aim;
                        player->model.controlState                          = player->model.stateStep = 0;
                    }
                }
                else
                {
                    g_SysWork.playerWork.extra.upperBodyState         = PlayerUpperBodyState_AimTargetLockSwitch;
                    playerProps.flags |= PlayerFlag_Unk12;
                    extra->model.controlState                                      = extra->model.stateStep = 0;
                }

                g_SysWork.targetNpcIdx = g_Player_TargetNpcIdx;
            }
            else
            {
                if (extra->model.controlState != 0)
                {
                    if (g_TargetEnemyPosition.vx != g_SysWork.npcs[g_SysWork.targetNpcIdx].position.vx ||
                        g_TargetEnemyPosition.vy != g_SysWork.npcs[g_SysWork.targetNpcIdx].position.vy ||
                        g_TargetEnemyPosition.vz != g_SysWork.npcs[g_SysWork.targetNpcIdx].position.vz ||
                        g_Player_PrevPosition.vx != g_SysWork.playerWork.player.position.vx ||
                        g_Player_PrevPosition.vy != g_SysWork.playerWork.player.position.vy ||
                        g_Player_PrevPosition.vz != g_SysWork.playerWork.player.position.vz)
                    {
                        if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & (1 << 0)))
                        {
                            func_8005CD38(&enemyAttackedIdx, &playerProps.field_122, &g_SysWork.playerCombat, 0x238, Q12(10.0f), 0);
                        }
                        else
                        {
                            func_8005CD38(&enemyAttackedIdx, &playerProps.field_122, &g_SysWork.playerCombat, 0x11C, Q12(3.0f), 0);
                        }

                        g_TargetEnemyPosition = g_SysWork.npcs[g_SysWork.targetNpcIdx].position;
                    }
                    else
                    {
                        enemyAttackedIdx = g_SysWork.targetNpcIdx;
                    }
                }
                else
                {
                    enemyAttackedIdx      = g_SysWork.targetNpcIdx;
                    g_TargetEnemyPosition = g_SysWork.npcs[g_SysWork.targetNpcIdx].position;
                }

                if (enemyAttackedIdx == g_SysWork.targetNpcIdx && enemyAttackedIdx != NO_VALUE)
                {
                    player->angleToTarget = Q12_FRACT(ratan2((g_SysWork.npcs[enemyAttackedIdx].position.vx + g_SysWork.npcs[enemyAttackedIdx].collision.shapeOffsets.box.vx) - g_SysWork.playerWork.player.position.vx,
                                                       (g_SysWork.npcs[enemyAttackedIdx].position.vz + g_SysWork.npcs[enemyAttackedIdx].collision.shapeOffsets.box.vz) - g_SysWork.playerWork.player.position.vz) +
                                                Q12_ANGLE(360.0f));
                }
                else
                {
                    playerProps.flags &= ~PlayerFlag_Unk12;
                    player->model.stateStep                                  = 0;
                    playerProps.field_122  = Q12_ANGLE(90.0f);
                    g_SysWork.targetNpcIdx                                 = NO_VALUE;
                    g_SysWork.playerWork.extra.state                      = PlayerState_None;
                    g_SysWork.playerWork.extra.upperBodyState             = PlayerUpperBodyState_Aim;
                    extra->model.controlState                                      = extra->model.stateStep = 0;
                }
            }

            if (extra->model.controlState == 0)
            {
                extra->model.controlState++;
            }
            break;

        case PlayerUpperBodyState_AimStart:
            player->angleToTarget = player->rotation.vy;

            if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) ||
                g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
            {
                if (playerProps.gasWeaponPowerTimer != Q12(0.0f))
                {
                    if (extra->model.stateStep == 0)
                    {
                        extra->model.anim.status = ANIM_STATUS(HarryAnim_Unk33, false);
                        extra->model.stateStep++;
                    }
                }
                else if (extra->model.stateStep == 0)
                {
                    extra->model.anim.status = ANIM_STATUS(HarryAnim_HandgunAim, false);
                    extra->model.stateStep++;
                }

                if (((g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Chainsaw, AttackInputType_Tap) &&
                      extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunAim, true) &&
                      extra->model.anim.keyframeIdx >= (D_800C44F0[0].field_4 + 5)) ||
                     (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap) &&
                      extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunAim, true) &&
                      extra->model.anim.keyframeIdx >= (D_800C44F0[0].field_4 + 9))) &&
                    !(playerProps.flags & PlayerFlag_Unk2))
                {
                    playerProps.gasWeaponPowerTimer = Q12(60.0f);

                    func_8004C564(g_SysWork.playerCombat.weaponAttack, 0);

                    player->properties.player.field_10C                       = 0x40;
                    playerProps.flags |= PlayerFlag_Unk2;
                }
            }
            else if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap))
            {
                if (extra->model.stateStep == 0)
                {
                    extra->model.anim.status = ANIM_STATUS(HarryAnim_Unk29, false);
                    extra->model.stateStep++;
                }
            }
            else
            {
                if (extra->model.stateStep == 0)
                {
                    extra->model.anim.status = ANIM_STATUS(HarryAnim_HandgunAim, false);
                    extra->model.stateStep++;
                }
            }

            if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) ||
                g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
            {
                if (extra->model.anim.keyframeIdx == D_800C44F0[0].field_6 ||
                    extra->model.anim.keyframeIdx == D_800C44F0[5].field_6)
                {
                    if (extra->model.anim.keyframeIdx == D_800C44F0[0].field_6)
                    {
                        func_8004C564(g_SysWork.playerCombat.weaponAttack, 1);
                    }

                    g_SysWork.playerWork.extra.upperBodyState             = PlayerUpperBodyState_Aim;
                    extra->model.controlState                                      = extra->model.stateStep = 0;
                    playerProps.flags &= ~PlayerFlag_Unk2;

                    if (playerProps.gasWeaponPowerTimer != Q12(0.0f))
                    {
                        player->field_44.field_0 = 1;
                    }
                }
#ifdef SH_PC_PORT
                /* Same high-FPS keyframe-skip guard as the non-gas else path below:
                 * at uncapped FPS the gas-weapon aim-start anim (HandgunAim fueling,
                 * or Unk33 when already fuelled) steps OVER D_800C44F0[..].field_6 in
                 * one frame, so the == checks never matched and the chainsaw / rock
                 * drill got stuck in AimStart — the pose was held but Aim was never
                 * reached, so they never fired. Detect "reached or passed" the active
                 * anim's end keyframe. func_8004C564(,1) only on the HandgunAim
                 * (fuelling) completion, matching the == D_800C44F0[0] case above. */
                else if (extra->model.anim.status < 76)
                {
                    const s_AnimInfo* info = &HARRY_BASE_ANIM_INFOS[extra->model.anim.status];
                    bool isBackward = !info->hasVariableDuration && info->duration.constant < 0;
                    s16 doneKf = isBackward ? info->startKeyframeIdx : info->endKeyframeIdx;
                    bool reached = isBackward ? (extra->model.anim.keyframeIdx <= doneKf)
                                              : (extra->model.anim.keyframeIdx >= doneKf);
                    if (doneKf > 0 && reached)
                    {
                        if (ANIM_STATUS_IDX_GET(extra->model.anim.status) == HarryAnim_HandgunAim)
                        {
                            func_8004C564(g_SysWork.playerCombat.weaponAttack, 1);
                        }

                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Aim;
                        extra->model.controlState = extra->model.stateStep = 0;
                        playerProps.flags &= ~PlayerFlag_Unk2;

                        if (playerProps.gasWeaponPowerTimer != Q12(0.0f))
                        {
                            player->field_44.field_0 = 1;
                        }
                    }
                }
#endif
            }
            else
            {
                if (extra->model.anim.keyframeIdx == D_800C44F0[0].field_6 ||
                    extra->model.anim.keyframeIdx == D_800C44F0[1].field_6)
                {
                    g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Aim;
                }
#ifdef SH_PC_PORT
                // Detect anim-finished. Forward playback (duration > 0) ends at endKeyframeIdx; backward playback (negative duration, e.g. Q12(-35)) ends at startKeyframeIdx. Match only the correct bound for the playback direction.
                else if (extra->model.anim.status < 76)
                {
                    const s_AnimInfo* info = &HARRY_BASE_ANIM_INFOS[extra->model.anim.status];
                    bool isBackward = !info->hasVariableDuration && info->duration.constant < 0;
                    s16 doneKf = isBackward ? info->startKeyframeIdx : info->endKeyframeIdx;
                    /* "reached or passed", NOT ==: at uncapped FPS the aim-start anim
                     * steps OVER doneKf in a single frame, so == never matched and
                     * Harry got stuck in AimStart — the aim pose is held but the
                     * aim-RELEASE check only runs in the Aim state, so isAiming never
                     * cleared ("stuck aiming even when not aiming"). Forward playback
                     * ends at/above endKf; backward ends at/below startKf. */
                    bool reached = isBackward ? (extra->model.anim.keyframeIdx <= doneKf)
                                              : (extra->model.anim.keyframeIdx >= doneKf);
                    if (doneKf > 0 && reached)
                    {
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Aim;
                    }
                }
#endif
            }
            break;

        case PlayerUpperBodyState_AimStartTargetLock:
        case PlayerUpperBodyState_AimTargetLockSwitch:
            sp22 = 0;

            if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimStartTargetLock)
            {
                if (g_GameWork.config.extraAutoAiming)
                {
                    if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & (1 << 0)))
                    {
                        func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, 0x238, Q12(10.0f), 0);
                    }
                    else
                    {
                        func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, 0x238, Q12(3.0f), 0);
                    }
                }
                else if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & 1))
                {
                    func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(3.0f), Q12(7.0f), 4);
                }
                else
                {
                    func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(0.9f), Q12(2.1f), 4);
                }

                g_SysWork.targetNpcIdx = g_Player_TargetNpcIdx;
            }

            D_800AF220 = 1;
            player->properties.player.field_100++;

            if (!g_GameWork.config.extraWeaponCtrl)
            {
                g_Player_HasActionInput      = false;
                g_Player_HasMoveInput        = false;
                g_Player_IsShooting          = false;
                g_Player_IsAttacking         = false;
                g_Player_IsHoldAttack        = false;
                g_Player_IsAiming            = false;
                g_Player_IsRunning           = false;
                g_Player_IsMovingBackward    = false;
                g_Player_IsMovingForward     = false;
                g_Player_IsSteppingRightTap  = false;
                g_Player_IsSteppingRightHold = false;
                g_Player_IsTurningRight      = false;
                g_Player_IsSteppingLeftTap   = false;
                g_Player_IsSteppingLeftHold  = false;
                g_Player_IsTurningLeft       = false;
            }

            extra->model.controlState++;

            if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimStartTargetLock)
            {
                if (extra->model.stateStep == 0)
                {
                    extra->model.anim.status = ANIM_STATUS(HarryAnim_Unk32, false);
                    extra->model.stateStep++;
                }
            }
            else if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_Unk29, false);
                extra->model.stateStep++;
            }

            if (g_SysWork.targetNpcIdx == NO_VALUE)
            {
                playerProps.field_122  = Q12_ANGLE(90.0f);
                g_SysWork.playerWork.extra.upperBodyState             = PlayerUpperBodyState_Aim;
                g_SysWork.playerWork.extra.state                      = PlayerState_None;
                playerProps.flags &= ~PlayerFlag_Unk12;
                extra->model.controlState                                      = extra->model.stateStep = 0;
                break;
            }

            if (!g_GameWork.config.extraAutoAiming)
            {
                temp_v0_3 = ratan2((g_SysWork.npcs[g_SysWork.targetNpcIdx].position.vx + g_SysWork.npcs[g_SysWork.targetNpcIdx].collision.shapeOffsets.box.vx) - g_SysWork.playerWork.player.position.vx,
                                   (g_SysWork.npcs[g_SysWork.targetNpcIdx].position.vz + g_SysWork.npcs[g_SysWork.targetNpcIdx].collision.shapeOffsets.box.vz) - g_SysWork.playerWork.player.position.vz);

                temp_s1_2 = Q12_ANGLE_NORM_U(temp_v0_3 + Q12_ANGLE(360.0f));

                switch (extra->model.anim.status)
                {
                    case ANIM_STATUS(HarryAnim_Unk29, true):
                    case ANIM_STATUS(HarryAnim_Unk32, true):
                        /* Reached-or-passed on PC: the switch below completes on that
                         * reading, so the snap has to fire on the same frames or the
                         * body finishes the switch still turning. */
                        if (SH_AIM_KF_REACHED(D_800C44F0[D_800AF220].field_6))
                        {
                            player->rotation.vy = temp_s1_2;
                        }
                        break;
                }

                Math_ShortestAngleGet(player->rotation.vy, temp_s1_2, &sp20);

                D_800C454C = ((extra->model.controlState * 3) + 12) * g_DeltaTime;
                D_800C454C = CLAMP(D_800C454C, 0, 0xFFF);

                if (ABS(sp20) >= Q12_ANGLE(11.25f))
                {
                    if (sp20 < Q12_ANGLE(0.0f))
                    {
                        D_800C454C = -D_800C454C;
                    }
                }
                else
                {
                    player->rotation.vy  = temp_s1_2;
                    D_800C454C             = 0;
                    player->angleToTarget        = temp_s1_2;

                    if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimStartTargetLock)
                    {
                        playerProps.flags &= ~PlayerFlag_Unk8;
                    }
                    else
                    {
                        playerProps.flags |= PlayerFlag_Unk8;
                    }

                    if (playerProps.flags & PlayerFlag_Unk9)
                    {
                        if (SH_AIM_KF_REACHED(D_800C44F0[4].field_6))
                        {
                            g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Attack;

                            if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Attack;
                                player->model.controlState                          =
                                player->model.stateStep                      = 0;
                            }

                            playerProps.flags &= ~PlayerFlag_Unk9;
                            extra->model.controlState                                      =
                            extra->model.stateStep                                  = 0;
                        }
                    }
                    else if (SH_AIM_KF_REACHED(D_800C44F0[4].field_6))
                    {
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_AimTargetLock;
                        extra->model.controlState                          =
                        extra->model.stateStep                      = 0;
                    }
                }

                player->angleToTarget = player->rotation.vy;
                break;
            }

            temp_v0_3 = ratan2((g_SysWork.npcs[g_SysWork.targetNpcIdx].position.vx +
                                g_SysWork.npcs[g_SysWork.targetNpcIdx].collision.shapeOffsets.box.vx) -
                               g_SysWork.playerWork.player.position.vx,
                                (g_SysWork.npcs[g_SysWork.targetNpcIdx].position.vz +
                                 g_SysWork.npcs[g_SysWork.targetNpcIdx].collision.shapeOffsets.box.vz) -
                                g_SysWork.playerWork.player.position.vz);

            temp_s1_2 = Q12_ANGLE_NORM_U(temp_v0_3 + Q12_ANGLE(360.0f));

            Math_ShortestAngleGet(player->rotation.vy, temp_s1_2, &sp20);

            sp20      = CLAMP(sp20, -0x180, 0x180);

            temp_v1_3 = g_DeltaTime * 0xF;
            temp_v1_3 = CLAMP(temp_v1_3, 0, 0xFFF);
            var_s0    = temp_v1_3;

            Math_ShortestAngleGet(player->angleToTarget, temp_s1_2, &sp22);

            if (ABS(sp22) > Q12_ANGLE(11.25f))
            {
                if (sp22 < Q12_ANGLE(0.0f))
                {
                    var_s0 = -var_s0;
                }

                player->angleToTarget = Q12_ANGLE_NORM_U((player->angleToTarget + (var_s0 >> 4)) + Q12_ANGLE(360.0f));
            }
            else
            {
                player->angleToTarget = player->rotation.vy + sp20;

                if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimStartTargetLock)
                {
                    playerProps.flags &= ~PlayerFlag_Unk8;
                }
                else
                {
                    playerProps.flags |= PlayerFlag_Unk8;
                }

                if (playerProps.flags & PlayerFlag_Unk9)
                {
                    if (SH_AIM_KF_REACHED(D_800C44F0[4].field_6))
                    {
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Attack;

                        if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Attack;
                            player->model.controlState                          = player->model.stateStep = 0;
                        }

                        playerProps.flags &= ~PlayerFlag_Unk9;
                        extra->model.controlState                                      = extra->model.stateStep = 0;
                    }
                }
                else if (SH_AIM_KF_REACHED(D_800C44F0[4].field_6))
                {
                    g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_AimTargetLock;
                    extra->model.controlState = extra->model.stateStep = 0;
                }
            }
            break;

        case PlayerUpperBodyState_AimStop:
            D_800AF220 = g_Player_EquippedWeaponInfo.field_A & 0xF;

            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = g_Player_EquippedWeaponInfo.animStopAiming;
                extra->model.stateStep++;
            }

            bool aimStopReady = (extra->model.anim.keyframeIdx == D_800C44F0[D_800AF220].field_4 ||
                ((g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_RunForward || g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_RunRight ||
                  g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_RunLeft) &&
                 (extra->model.anim.keyframeIdx <= D_800C44F0[D_800AF220].field_6)));
#ifdef SH_PC_PORT
            // Direction-aware end-of-anim check (see AimStart fallback).
            if (!aimStopReady && extra->model.anim.status < 76)
            {
                const s_AnimInfo* info = &HARRY_BASE_ANIM_INFOS[extra->model.anim.status];
                bool isBackward = !info->hasVariableDuration && info->duration.constant < 0;
                s16 doneKf = isBackward ? info->startKeyframeIdx : info->endKeyframeIdx;
                if (doneKf > 0 && extra->model.anim.keyframeIdx == doneKf)
                {
                    aimStopReady = true;
                }
            }
#endif
            if (aimStopReady)
            {
                switch (g_SysWork.playerWork.extra.lowerBodyState)
                {
                    case PlayerLowerBodyState_RunForward:
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunForward;
                        break;

                    case PlayerLowerBodyState_RunRight:
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunRight;
                        break;

                    case PlayerLowerBodyState_AimRunLeft:
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunLeft;
                        break;

                    default:
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_None;
                        break;
                }

                extra->model.controlState = extra->model.stateStep = 0;
                if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_None)
                {
                    player->model.controlState = player->model.stateStep = 0;
                }

                g_SysWork.targetNpcIdx = NO_VALUE;
            }

            player->angleToTarget = player->rotation.vy;
            break;

        case PlayerUpperBodyState_Attack:
            if (Player_CombatAnimUpdate(player, extra, &enemyAttackedIdx))
            {
                return true;
            }
            break;

        case PlayerUpperBodyState_Reload:
            if (extra->model.stateStep == 0)
            {
                extra->model.anim.status = ANIM_STATUS(HarryAnim_HandgunRecoil, false);
                extra->model.stateStep++;
#ifdef SH_PC_PORT
                /* On PSX the animation system handles the transition to the
                 * HandgunRecoil keyframe range automatically. On PC, explicitly
                 * snap keyframeIdx to the start so the reload plays correctly
                 * and the completion check (keyframeIdx == D_800AF626) can fire. */
                if (D_800AF624 > 0)
                {
                    extra->model.anim.keyframeIdx = D_800AF624;
                    extra->model.anim.time        = Q12((s32)D_800AF624);
                }
                SH_DBG("[RELOAD_START] blendStatus=%d kfNow=%d kfBlendEnd=%d kfActiveEnd=%d",
                       (int)extra->model.anim.status, (int)extra->model.anim.keyframeIdx,
                       (int)HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_HandgunRecoil, false)].endKeyframeIdx,
                       (int)D_800AF626);
#endif
            }

#ifdef SH_PC_PORT
            /* PSX plays keyframe track continuously through blend (false=62) into
             * active reload (true=63). On PC the anim system may stop at blend end.
             * Explicitly advance status when blend kf range is exhausted. */
            if (extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, false))
            {
                s16 pcBlendEnd = HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_HandgunRecoil, false)].endKeyframeIdx;
                if (pcBlendEnd > 0 && extra->model.anim.keyframeIdx >= pcBlendEnd)
                {
                    extra->model.anim.status = ANIM_STATUS(HarryAnim_HandgunRecoil, true);
                    SH_DBG("[RELOAD_BLEND_DONE] kf=%d -> advancing to active reload st=%d",
                           (int)extra->model.anim.keyframeIdx, (int)extra->model.anim.status);
                }
            }
#endif

            if ((D_800AF624 + g_Player_EquippedWeaponInfo.field_9) <= extra->model.anim.keyframeIdx &&
                !(playerProps.flags & PlayerFlag_Unk2))
            {
                func_8005DC1C(g_Player_EquippedWeaponInfo.reloadSfx, &player->position, Q8(0.5f), 0);

                player->properties.player.field_10C                       = 0x20;
                playerProps.flags |= PlayerFlag_Unk2;
            }

            if (extra->model.anim.keyframeIdx == D_800AF626
#ifdef SH_PC_PORT
                || (D_800AF626 > 0 && extra->model.anim.keyframeIdx >= D_800AF626)
#endif
                )
            {
                g_Player_TargetNpcIdx                                       = NO_VALUE;
                g_SysWork.playerWork.extra.upperBodyState             = PlayerUpperBodyState_Aim;
                g_SysWork.targetNpcIdx                                 = NO_VALUE;
#ifdef SH_PC_PORT
                SH_DBG("[RELOAD_DONE] kf=%d st=%d D_800AF626=%d",
                       (int)extra->model.anim.keyframeIdx, (int)extra->model.anim.status, (int)D_800AF626);
#endif
                g_SysWork.playerWork.extra.state                      = PlayerState_None;
                playerProps.flags &= ~PlayerFlag_Unk2;
#ifdef SH_PC_PORT
                /* PSX sets status=HandgunAim(true) + kf=588 and renders the
                 * .ANM directly at kf=588 (the post-reload settled pose).
                 * On PC, HandgunAim active's kf range is 570-579 — kf=588 is
                 * out of range and Anim_PlaybackOnce clamps it to 579 next
                 * frame, jumping the visual back to the gun-close-to-body
                 * pose and making the reload look cut short.
                 *
                 * Use Unk34(true) instead: that anim's kf range covers 580-592
                 * (forward or backward depending on weapon — handgun has
                 * Q12(-35) backward), so kf=588 is in range and not clamped.
                 * The backward dur=Q12(-35) means kf naturally settles from
                 * 588→580 over ~14 PC frames, giving a smooth "gun comes back
                 * to ready" tail to the reload instead of a snap. */
                extra->model.anim.status                              = ANIM_STATUS(HarryAnim_Unk34, true);
                {
                    s32 _holdKf = Pc_AimHoldKf();
                    extra->model.anim.keyframeIdx                     = _holdKf;
                    extra->model.anim.time                            = Q12(_holdKf);
                }
#else
                extra->model.anim.status                              = ANIM_STATUS(HarryAnim_HandgunAim, true);
                extra->model.anim.keyframeIdx                         = 588;
                extra->model.anim.time                                = Q12(588.0f);
#endif

                if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Reload)
                {
                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Aim;
                }

                if (g_SysWork.playerCombat.totalWeaponAmmo != 0)
                {
                    currentAmmoVar = g_SysWork.playerCombat.currentWeaponAmmo;
                    totalAmmoVar   = g_SysWork.playerCombat.totalWeaponAmmo;

                    Items_AmmoReloadCalculation(&currentAmmoVar, &totalAmmoVar, g_SysWork.playerCombat.weaponAttack);

                    g_SysWork.playerCombat.currentWeaponAmmo = currentAmmoVar;
                    g_SysWork.playerCombat.totalWeaponAmmo   = totalAmmoVar;

                    for (i = 0; i < INV_ITEM_COUNT_MAX; i++)
                    {
                        if (g_SavegamePtr->items[i].id_0 == (g_SysWork.playerCombat.weaponAttack + InvItemId_KitchenKnife))
                        {
                            g_SavegamePtr->items[i].count_1 = g_SysWork.playerCombat.currentWeaponAmmo;
                        }
                        if (g_SavegamePtr->items[i].id_0 == (g_SysWork.playerCombat.weaponAttack + InvItemId_Handgun))
                        {
                            g_SavegamePtr->items[i].count_1 = g_SysWork.playerCombat.totalWeaponAmmo;
                        }
                    }
                }
            }
            break;
    }

    return false;
}

void Player_CombatStateUpdate(s_SubCharacter* player, s_PlayerExtra* extra) // 0x800771BC
{
    s32 currentAmmoVar;
    s32 totalAmmoVar;
    s32 i;

#ifdef SH_PC_PORT
    /* Free-aim run-then-aim fix: pressing aim while ALREADY running leaves the
     * upper body in a Run* state, which the aim-entry switch below doesn't list
     * (classic makes you stop to aim) — so aim never engaged and you just slowed
     * down. In TPS/OTS with a gun, treat a Run* upper body as Walk so it falls
     * into the aim-entry case and snaps to the ready pose, identical whether you
     * started walking or running. Classic 2D movement also uses the shim:
     * its Run* state cannot drain through the native lower-body machine until
     * isAiming is set, so holding aim after a run leaves it stuck indefinitely.
     * Allow the same handoff there, but keep classic tank controls unchanged. */
    if ((g_DebugThirdPersonCam ||
         (g_PcConfig.control2d && !g_PcFpsCam && !(g_SysWork.sysFlags & SysFlag_DemoActive))) &&
        g_Player_IsAiming &&
        g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Tap) &&
        (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_RunForward ||
         g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_RunRight ||
         g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_RunLeft))
    {
        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_WalkForward;
        /* Classic has no AimRunForward handler. Enter AimWalkForward below
         * rather than adding the aim offset to the shim's RunForward state. */
        if (!g_DebugThirdPersonCam &&
            g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_RunForward)
        {
            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_WalkForward;
            player->model.stateStep = 0;
            player->model.controlState = 0;
        }
    }
#endif

    // Lock player view onto enemy.
    switch (g_SysWork.playerWork.extra.upperBodyState)
    {
        case PlayerUpperBodyState_None:
        case PlayerUpperBodyState_WalkForward:
        case PlayerUpperBodyState_SidestepRight:
        case PlayerUpperBodyState_SidestepLeft:
        case PlayerUpperBodyState_WalkBackward:
        case PlayerUpperBodyState_TurnRight:
        case PlayerUpperBodyState_TurnLeft:
            if (!g_Player_IsInWalkToRunTransition)
            {
                if ((g_Player_IsAiming && g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Tap)) ||
                    g_SysWork.playerCombat.isAiming)
                {
                    g_SysWork.playerCombat.isAiming = true;

                    if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                    {
                        g_Player_TargetNpcIdx = NO_VALUE;
                    }
                    else
                    {
                        if (g_GameWork.config.extraAutoAiming)
                        {
                            if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & 1))
                            {
                                func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, 0x238, Q12(10.0f), 0);
                            }
                            else
                            {
                                func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, 0x238, Q12(3.0f), 0);
                            }
                        }
                        else if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & 1))
                        {
                            func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(3.0f), Q12(7.0f), 4);
                        }
                        else
                        {
                            func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(0.9f), Q12(2.1f), 4);
                        }
                    }

#ifdef SH_PC_PORT
                    if (g_DebugThirdPersonCam &&
                        g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                    {
                        /* Instant aim-in (free-aim): skip the AimStart raise windup AND
                         * the auto-target lock. Snap straight to the steady Unk34(true)
                         * gun-forward hold at the per-weapon ready keyframe (Pc_AimHoldKf).
                         * The steady-aim HOLD (Unk34 plays backward and would
                         * otherwise drift to ~580) is enforced after Player_AnimUpdate.
                         * stateStep=1 stops the Aim case re-issuing the slow Unk34(false)
                         * raise. Aim DIRECTION comes from the camera ray in
                         * Player_CombatUpdate; auto-face (D_800C454C) is suppressed. */
                        g_SysWork.targetNpcIdx = NO_VALUE;
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Aim;
                        extra->model.stateStep    = 1;
                        extra->model.controlState = 0;
                        extra->model.anim.status  = ANIM_STATUS(HarryAnim_Unk34, true);
                        {
                            s32 _holdKf = Pc_AimHoldKf();
                            extra->model.anim.keyframeIdx = _holdKf;
                            extra->model.anim.time        = Q12(_holdKf);
                        }
                        playerProps.field_122 = Q12_ANGLE(90.0f);
                    }
                    else
#endif
                    {
                    g_SysWork.targetNpcIdx = g_Player_TargetNpcIdx;
                    if (g_SysWork.targetNpcIdx == NO_VALUE)
                    {
                        g_SysWork.playerWork.extra.upperBodyState            = PlayerUpperBodyState_AimStart;
                        playerProps.field_122 = Q12_ANGLE(90.0f);
                    }
                    else
                    {
                        g_SysWork.playerWork.extra.state          = PlayerState_Combat;
                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_AimStartTargetLock;
                    }
                    }

                    if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_None)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Aim;
                        player->model.stateStep                      = 0;
                        player->model.controlState                          = 0;
                    }
                    else if (g_SysWork.playerWork.extra.lowerBodyState < PlayerLowerBodyState_Aim)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState += PlayerLowerBodyState_Aim;
                    }

                    extra->model.stateStep            = 0;
                    extra->model.controlState                = 0;
                    player->properties.player.field_100 = 0;

#ifdef SH_PC_PORT
                    /* Retail fills the clip from the reserve the moment the gun is
                     * raised, with no animation: every aim is a free, silent
                     * reload, which makes the reload button and the dry-fire
                     * reload meaningless. Kept only under auto_reload = 2. */
                    if (g_SysWork.playerCombat.totalWeaponAmmo != 0 && g_PcConfig.autoReload == 2)
#else
                    if (g_SysWork.playerCombat.totalWeaponAmmo != 0)
#endif
                    {
                        if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                        {
                            currentAmmoVar = g_SysWork.playerCombat.currentWeaponAmmo;
                            totalAmmoVar   = g_SysWork.playerCombat.totalWeaponAmmo;

                            Items_AmmoReloadCalculation(&currentAmmoVar, &totalAmmoVar, g_SysWork.playerCombat.weaponAttack);

                            g_SysWork.playerCombat.currentWeaponAmmo = currentAmmoVar;
                            g_SysWork.playerCombat.totalWeaponAmmo   = totalAmmoVar;
                        }
                    }

                    if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                    {
                        for (i = 0; i < INV_ITEM_COUNT_MAX; i++)
                        {
                            if (g_SavegamePtr->items[i].id_0 == (g_SysWork.playerCombat.weaponAttack + InvItemId_KitchenKnife))
                            {
                                g_SavegamePtr->items[i].count_1 = g_SysWork.playerCombat.currentWeaponAmmo;
                            }
                            if (g_SavegamePtr->items[i].id_0 == (g_SysWork.playerCombat.weaponAttack + InvItemId_Handgun))
                            {
                                g_SavegamePtr->items[i].count_1 = g_SysWork.playerCombat.totalWeaponAmmo;
                            }
                        }
                    }
                }
            }
            break;
    }

    // Execute finishing move on knocked enemies.
    switch (g_SysWork.playerWork.extra.upperBodyState)
    {
        case PlayerUpperBodyState_None:
        case PlayerUpperBodyState_WalkForward:
        case PlayerUpperBodyState_SidestepRight:
        case PlayerUpperBodyState_SidestepLeft:
        case PlayerUpperBodyState_WalkBackward:
        case PlayerUpperBodyState_TurnRight:
        case PlayerUpperBodyState_TurnLeft:
        case PlayerUpperBodyState_Aim:
            if (func_8007F95C())
            {
                if (g_Player_IsAttacking)
                {
                    Player_ExtraStateSet(player, extra, PlayerState_StompEnemy);
                    return;
                }

                if (g_Player_IsShooting)
                {
                    Player_ExtraStateSet(player, extra, PlayerState_KickEnemy);
                    return;
                }
            }
            break;
    }

    // Handle aim state.
    switch (g_SysWork.playerWork.extra.upperBodyState)
    {
        case PlayerUpperBodyState_Aim:
        case PlayerUpperBodyState_AimTargetLock:
            // Stop aiming.
            if (( g_GameWork.config.extraWeaponCtrl && !g_Player_IsAiming) ||
                (!g_GameWork.config.extraWeaponCtrl &&  g_Player_IsAiming))
            {
                player->properties.player.field_F4                        = 0;
                g_SysWork.playerWork.extra.upperBodyState             = PlayerUpperBodyState_AimStop;
                g_SysWork.targetNpcIdx                                 = NO_VALUE;
                playerProps.flags &= ~PlayerFlag_Unk0;
                g_SysWork.playerWork.extra.state                      = PlayerState_None;
                g_SysWork.playerCombat.isAiming                   = false;
                playerProps.flags &= ~PlayerFlag_Unk9;

                if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim ||
                    g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Attack)
                {
                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                    player->model.stateStep                      = 0;
                    player->model.controlState                          = 0;
                    extra->model.stateStep                      = 0;
                    extra->model.controlState                          = 0;
                    break;
                }

                if (g_SysWork.playerWork.extra.lowerBodyState >= PlayerLowerBodyState_AimWalkForward)
                {
                    g_SysWork.playerWork.extra.lowerBodyState -= PlayerLowerBodyState_Aim;
                }

                extra->model.stateStep = 0;
                extra->model.controlState     = 0;
                break;
            }

#ifdef SH_PC_PORT
            if (g_PcReloadRequest)
            {
                g_PcReloadRequest = 0; /* consumed here, where the reload actually starts */
                /* Make manual reload behave identically to auto-reload. Auto
                 * enters case Reload from a post-fire state where:
                 *   1. extra->model.stateStep is 0 (pcAttackDone reset it),
                 *      letting case Reload's setup block fire (RELOAD_START).
                 *   2. extra->model.anim.keyframeIdx is ~604 (end of Unk36/
                 *      Unk30), adjacent to the reload-active startKf=605, so
                 *      the BlendLinear phase covers a 1-kf gap and is visually
                 *      invisible.
                 * Manual reload from idle Aim violates BOTH: stateStep is left
                 * at 1 from AimStart, and kf=579 (HandgunAim end) is 26 kf
                 * away from 605. Fix by resetting stateStep AND pre-seeding kf
                 * to the active reload startKf so the blend phase becomes a
                 * no-op (start==end), matching auto's behavior exactly. */
                s16 reloadStartKf = HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_HandgunRecoil, true)].startKeyframeIdx;
                g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Reload;
                playerProps.flags &= ~PlayerFlag_Unk9;
                extra->model.stateStep                    = 0;
                extra->model.controlState                 = 0;
                if (reloadStartKf > 0)
                {
                    extra->model.anim.keyframeIdx = reloadStartKf;
                    extra->model.anim.time        = Q12((s32)reloadStartKf);
                }
                if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim ||
                    g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Attack)
                {
                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Reload;
                    player->model.stateStep                   = 0;
                    player->model.controlState                = 0;
                }
                break;
            }
#endif

            if ((g_Player_IsAttacking || g_Player_IsShooting) &&
                g_SysWork.playerWork.extra.lowerBodyState != PlayerLowerBodyState_AimQuickTurnRight &&
                g_SysWork.playerWork.extra.lowerBodyState != PlayerLowerBodyState_AimQuickTurnLeft
#ifdef SH_PC_PORT
                /* Block phantom lingering-bit dispatch on melee only.
                 * Cleared by a fresh rising edge (see top of UpperBodyMain). */
                && !(s_pcMeleeNeedsRelease &&
                     g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
#endif
                )
            {
                if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                {
                    if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) ||
                        g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
                    {
                        if ((extra->model.anim.status != ANIM_STATUS(HarryAnim_HandgunAim, true) ||
                             extra->model.anim.keyframeIdx != D_800C44F0[0].field_6) &&
                            (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk29, true) ||
                             extra->model.anim.keyframeIdx != D_800C44F0[1].field_6) &&
                            (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk34, true) ||
                             extra->model.anim.keyframeIdx < D_800C44F0[6].field_4 ||
                             D_800C44F0[6].field_6 < extra->model.anim.keyframeIdx) &&
                            (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk30, true) ||
                             extra->model.anim.keyframeIdx != D_800C44F0[2].field_6) &&
                            (extra->model.anim.status != ANIM_STATUS(HarryAnim_HandgunRecoil, true) ||
                             extra->model.anim.keyframeIdx != D_800C44F0[3].field_6) &&
                            (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk33, true) ||
                             extra->model.anim.keyframeIdx != D_800C44F0[5].field_6))
                        {
#ifdef SH_PC_PORT
                            /* Same exact-keyframe problem the gun gate below had to be
                             * relaxed for, and the reason the rock drill and chainsaw
                             * have never been usable on the port: the unlock is written
                             * as kf == field_6, PC delta-time steps the keyframe OVER
                             * that value, and the equality is then never observed, so
                             * every attack press while aiming was dropped here. PSX
                             * ticks at a fixed 30Hz and lands on it.
                             *
                             * Both tools sit in one of these statuses while held ready
                             * (the drill in Unk29, the chainsaw in HandgunRecoil -- see
                             * the animHold each weapon's ANM carries), so the gate was
                             * closed for the entire time the player could press attack.
                             *
                             * Unk34 is already authored as a window; give the rest the
                             * "reached or passed" form, then fall back to the same
                             * direction-aware end-of-animation test the plain melee
                             * branch uses, which covers the backward-playing ones. */
                            bool pcToolGated = true;

                            switch (extra->model.anim.status)
                            {
                                case ANIM_STATUS(HarryAnim_HandgunAim, true):
                                    pcToolGated = extra->model.anim.keyframeIdx < D_800C44F0[0].field_6;
                                    break;
                                case ANIM_STATUS(HarryAnim_Unk29, true):
                                    pcToolGated = extra->model.anim.keyframeIdx < D_800C44F0[1].field_6;
                                    break;
                                case ANIM_STATUS(HarryAnim_Unk30, true):
                                    pcToolGated = extra->model.anim.keyframeIdx < D_800C44F0[2].field_6;
                                    break;
                                case ANIM_STATUS(HarryAnim_HandgunRecoil, true):
                                    pcToolGated = extra->model.anim.keyframeIdx < D_800C44F0[3].field_6;
                                    break;
                                case ANIM_STATUS(HarryAnim_Unk33, true):
                                    pcToolGated = extra->model.anim.keyframeIdx < D_800C44F0[5].field_6;
                                    break;
                                case ANIM_STATUS(HarryAnim_Unk34, true):
                                    pcToolGated = extra->model.anim.keyframeIdx < D_800C44F0[6].field_4 ||
                                                  extra->model.anim.keyframeIdx > D_800C44F0[6].field_6;
                                    break;
                                default:
                                    break;
                            }

                            if (pcToolGated &&
                                ANIM_STATUS_IS_ACTIVE(extra->model.anim.status) &&
                                extra->model.anim.status < 76)
                            {
                                const s_AnimInfo* info = &HARRY_BASE_ANIM_INFOS[extra->model.anim.status];
                                bool isBackward = !info->hasVariableDuration && info->duration.constant < 0;
                                s16  doneKf     = isBackward ? info->startKeyframeIdx : info->endKeyframeIdx;

                                if (doneKf > 0 && (isBackward ? extra->model.anim.keyframeIdx <= doneKf
                                                              : extra->model.anim.keyframeIdx >= doneKf))
                                {
                                    pcToolGated = false;
                                }
                            }

                            if (pcToolGated)
#endif
                            break;
                        }
                    }
                    else
                    {
                        if ((extra->model.anim.status != ANIM_STATUS(HarryAnim_HandgunAim, true) ||
                             extra->model.anim.keyframeIdx != D_800C44F0[0].field_6) &&
                            (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk29, true) ||
                             extra->model.anim.keyframeIdx != D_800C44F0[1].field_6) &&
                            (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk30, true) ||
                             extra->model.anim.keyframeIdx != D_800C44F0[2].field_6) &&
                            (extra->model.anim.status != ANIM_STATUS(HarryAnim_HandgunRecoil, true) ||
                             extra->model.anim.keyframeIdx != D_800C44F0[3].field_6))
                        {
#ifdef SH_PC_PORT
                            // Direction-aware end-of-active-anim check (see gun fire fallback).
                            bool pcAtEndOfActive = false;
                            if (ANIM_STATUS_IS_ACTIVE(extra->model.anim.status) && extra->model.anim.status < 76)
                            {
                                const s_AnimInfo* info = &HARRY_BASE_ANIM_INFOS[extra->model.anim.status];
                                bool isBackward = !info->hasVariableDuration && info->duration.constant < 0;
                                s16 doneKf = isBackward ? info->startKeyframeIdx : info->endKeyframeIdx;
                                if (doneKf > 0 && (isBackward ? extra->model.anim.keyframeIdx <= doneKf
                                                             : extra->model.anim.keyframeIdx >= doneKf))
                                {
                                    pcAtEndOfActive = true;
                                }
                            }
                            if (!pcAtEndOfActive)
#endif
                            break;
                        }
                    }
                }
                else
                {
                    bool gunFireGated = (extra->model.anim.status != ANIM_STATUS(HarryAnim_HandgunAim, true) ||
                         extra->model.anim.keyframeIdx != D_800C44F0[0].field_6) &&
                        (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk29, true) ||
                         extra->model.anim.keyframeIdx != D_800C44F0[1].field_6) &&
                        (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk30, true) ||
                         extra->model.anim.keyframeIdx != D_800C44F0[2].field_6) &&
                        (extra->model.anim.status != ANIM_STATUS(HarryAnim_HandgunRecoil, true) ||
                         extra->model.anim.keyframeIdx != D_800C44F0[3].field_6) &&
                        (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk32, true) ||
                         extra->model.anim.keyframeIdx != D_800C44F0[4].field_6) &&
                        (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk36, true) ||
                         extra->model.anim.keyframeIdx != D_800C44F0[8].field_6) &&
                        (extra->model.anim.status != ANIM_STATUS(HarryAnim_Unk34, true) ||
                         extra->model.anim.keyframeIdx != D_800C44F0[6].field_4);
#ifdef SH_PC_PORT
                    // PSX gate uses exact == which PC delta-time can skip. Re-open the
                    // gate if the animation has reached or passed the unlock keyframe.
                    if (gunFireGated) {
                        switch (extra->model.anim.status) {
                            case ANIM_STATUS(HarryAnim_HandgunAim,    true): gunFireGated = extra->model.anim.keyframeIdx < D_800C44F0[0].field_6; break;
                            case ANIM_STATUS(HarryAnim_Unk29,         true): gunFireGated = extra->model.anim.keyframeIdx < D_800C44F0[1].field_6; break;
                            case ANIM_STATUS(HarryAnim_Unk30,         true): gunFireGated = extra->model.anim.keyframeIdx < D_800C44F0[2].field_6; break;
                            case ANIM_STATUS(HarryAnim_HandgunRecoil, true): gunFireGated = extra->model.anim.keyframeIdx < D_800C44F0[3].field_6; break;
                            case ANIM_STATUS(HarryAnim_Unk32,         true): gunFireGated = extra->model.anim.keyframeIdx < D_800C44F0[4].field_6; break;
                            case ANIM_STATUS(HarryAnim_Unk36,         true): gunFireGated = extra->model.anim.keyframeIdx < D_800C44F0[8].field_6; break;
                            /* Unk34 is the steady aim-HOLD anim Harry sits in while ready
                             * (kf cycles within a window, not a single fire frame). PSX
                             * allowed fire on the exact kf==field_4; at high FPS that frame
                             * is skipped every cycle, so fire was gated almost always while
                             * simply holding aim — the "can't fire in ready pose" lockup.
                             * Allow fire across the whole ready window [field_4, field_6],
                             * matching the chainsaw/rockdrill gate's range form above. */
                            case ANIM_STATUS(HarryAnim_Unk34,         true):
                                gunFireGated = extra->model.anim.keyframeIdx < D_800C44F0[6].field_4 ||
                                               extra->model.anim.keyframeIdx > D_800C44F0[6].field_6;
                                break;
                            default: break;
                        }
                    }
#endif
                    if (gunFireGated)
                    {
#ifdef SH_PC_PORT
                        // Permit fire when active anim has finished. Forward (duration>0) finishes at endKf; backward (e.g. ready-pose Q12(-35), 592->580) finishes at startKf.
                        bool pcAtEndOfActive = false;
                        s16 pcDoneKf = -1;
                        bool pcIsBackward = false;
                        if (ANIM_STATUS_IS_ACTIVE(extra->model.anim.status) && extra->model.anim.status < 76)
                        {
                            const s_AnimInfo* info = &HARRY_BASE_ANIM_INFOS[extra->model.anim.status];
                            pcIsBackward = !info->hasVariableDuration && info->duration.constant < 0;
                            pcDoneKf = pcIsBackward ? info->startKeyframeIdx : info->endKeyframeIdx;
                            if (pcDoneKf > 0 && (pcIsBackward ? extra->model.anim.keyframeIdx <= pcDoneKf
                                                              : extra->model.anim.keyframeIdx >= pcDoneKf))
                            {
                                pcAtEndOfActive = true;
                            }
                        }
                        (void)pcDoneKf; (void)pcIsBackward;
                        if (!pcAtEndOfActive)
#endif
                        break;
                    }
                }

                playerProps.flags &= ~PlayerFlag_Unk0;

                if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                {
                    if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & (1 << 0)))
                    {
                        func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(3.0f), Q12(3.0f), 5);
                    }
                    else
                    {
                        func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(1.0f), Q12(1.0f), 5);
                    }

                    g_SysWork.targetNpcIdx = g_Player_TargetNpcIdx;
                }
                else
                {
                    if (!(g_SysWork.field_2388.field_154.effectsInfo_0.field_0.s_field_0.field_0 & PlayerFlag_Unk0))
                    {
                        func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(7.0f), Q12(7.0f), 5);
                    }
                    else
                    {
                        func_8005CD38(&g_Player_TargetNpcIdx, &playerProps.field_122, &g_SysWork.playerCombat, Q12(2.1f), Q12(2.1f), 5);
                    }
                }

                switch (g_Player_TargetNpcIdx)
                {
                    default:
                        if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                        {
                            g_SysWork.playerWork.extra.state                      = PlayerState_Combat;
                            playerProps.flags |= PlayerFlag_Unk0 | PlayerFlag_Unk9;

                            if (g_SysWork.targetNpcIdx != g_Player_TargetNpcIdx)
                            {
                                g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_AimTargetLockSwitch;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Attack;

                                if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim)
                                {
                                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Attack;
                                    player->model.stateStep                      = 0;
                                    player->model.controlState                          = 0;
                                }
                            }

                            g_SysWork.targetNpcIdx = g_Player_TargetNpcIdx;
                            break;
                        }

                        g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Attack;

                        if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Attack;
                            player->model.stateStep                      = 0;
                            player->model.controlState                          = 0;
                        }

                    case NO_VALUE:
                        playerProps.field_122  = Q12_ANGLE(90.0f);
                        g_SysWork.playerWork.extra.upperBodyState             = PlayerUpperBodyState_Attack;
                        playerProps.flags &= ~PlayerFlag_Unk9;

                        if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Attack;
                            player->model.stateStep                      = 0;
                            player->model.controlState                          = 0;
                        }
                        break;
                }

                if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                {
                    /* With the automatic reload off this falls through to the
                     * Attack state set above, whose empty-clip branch plays the
                     * dry click, as it does with no reserve at all. */
                    if (g_SysWork.playerCombat.currentWeaponAmmo == 0 &&
                        INV_ITEM_GROUP(g_SavegamePtr->equippedWeapon) == InvItemGroup_GunWeapons &&
                        g_SysWork.playerCombat.totalWeaponAmmo != 0
#ifdef SH_PC_PORT
                        && Pc_AutoReloadEnabled()
#endif
                        )
                    {
                        g_SysWork.playerWork.extra.upperBodyState              = PlayerUpperBodyState_Reload;
                        playerProps.flags &= ~PlayerFlag_Unk9;

#ifdef SH_PC_PORT
                        /* One-time Reload entry setup, mirroring the manual
                         * (R-key) path above. The case-Reload init is gated on
                         * extra stateStep==0, but arriving here from aim-hold
                         * leaves stateStep=1 — and the just-set-Reload guard
                         * below (correctly) skips the generic reset, so the
                         * reload anim never started: Harry stuck aiming with
                         * an empty clip (SilentHill_autoaim.log). Seed kf to
                         * the active reload start so the blend is a no-op. */
                        {
                            s16 reloadStartKf = HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_HandgunRecoil, true)].startKeyframeIdx;
                            extra->model.stateStep    = 0;
                            extra->model.controlState = 0;
                            if (reloadStartKf > 0)
                            {
                                extra->model.anim.keyframeIdx = reloadStartKf;
                                extra->model.anim.time        = Q12((s32)reloadStartKf);
                            }
                        }
#endif

                        if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim ||
                            g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Attack)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Reload;
                            player->model.stateStep                          = 0;
                            player->model.controlState                       = 0;
                        }
                    }
                }
                else
                {
                    g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_Attack;

                    if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_Aim ||
                        WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_SteelPipe ||
                        WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_Hammer    ||
                        WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_RockDrill ||
                        WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_Katana)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Attack;
                        player->model.stateStep                      = 0;
                        player->model.controlState                          = 0;
                    }
                }

#ifdef SH_PC_PORT
                /* Don't reset extra->model.stateStep when Reload was just set:
                 * Player_UpperBodyMainUpdate uses stateStep to gate the reload
                 * animation init (stateStep==0 → setup, stateStep==1 → wait for
                 * completion).  Resetting it every frame caused the setup block to
                 * re-run each frame, preventing the animation from ever advancing
                 * to the completion keyframe. */
                if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_Reload)
#endif
                {
                    extra->model.stateStep = 0;
                    extra->model.controlState     = 0;
                }
            }
            else
            {
                playerProps.flags &= ~PlayerFlag_Unk9;
            }
            break;
    }
}

void Player_StepWallStop_MovementCancel(s_SubCharacter* player, s32 animStatus0, s32 animStatus1, s32 keyframeIdx, e_PlayerLowerBodyState lowerBodyState, s32 headingAngle, s32 aimState) // 0x80077BB8
{
    q3_12 headingAngleCpy;

    if (playerProps.moveSpeed != Q12(0.0f))
    {
        playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) >> 1;
        if ((playerProps.moveSpeed >> 16) & (1 << 0))
        {
            playerProps.moveSpeed = Q12(0.0f);
        }
    }

    if (player->model.stateStep == 0)
    {
        player->model.anim.status = animStatus0;
        player->model.stateStep++;
    }

    if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStartTargetLock)
    {
        if (player->model.anim.status == animStatus1 && player->model.anim.keyframeIdx >= keyframeIdx)
        {
            g_SysWork.playerWork.extra.lowerBodyState = aimState;
            Player_MovementStateReset(player, lowerBodyState);
        }

        Player_CharaRotate(2);
    }

    if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_None)
    {
        playerProps.headingAngle = Q12_ANGLE(0.0f);
        g_Player_HeadingAngle                                             = Q12_ANGLE(0.0f);
    }
    else
    {
        headingAngleCpy                                                   = headingAngle;
        playerProps.headingAngle = headingAngleCpy;
        g_Player_HeadingAngle                                             = headingAngleCpy;
    }
}

void Player_LowerBodyUpdate(s_SubCharacter* player, s_PlayerExtra* extra) // 0x80077D00
{
    #define MOVE_DIST_MAX Q12(1000000.0f)
    #define MOVE_DIST_MIN 1

    // Used for `player.runDistance`.
    #define GET_MOVE_SPEED(zoneType)                      \
        (((zoneType) == SpeedZoneType_Fast) ? Q12(5.0f) : \
                                              (((zoneType) == SpeedZoneType_Slow) ? Q12(3.5f) : Q12(4.0f)))

    // Used for `player.runDistance`.
    #define GET_VAL(val) \
        (((val) < Q12(3.5f)) ? (((g_DeltaTime) * Q12(0.75f)) / TIMESTEP_30_FPS) : (((g_DeltaTime) + (((g_DeltaTime) < 0) ? 3 : 0)) >> 2))

    q19_12                 speedX;
    q19_12                 speedZ;
    s32                    travelDistStep;
    s32                    speedZoneType; // `e_SpeedZoneType`
    e_PlayerLowerBodyState temp_s3;       // runningState?
    s32                    var_a3;
    s32                    aimState;

    if (g_SysWork.playerWork.extra.lowerBodyState < PlayerLowerBodyState_Aim)
    {
        aimState = 0;
    }
    else
    {
        aimState = 20;
    }

    // Compute move distance step.
    temp_s3        = func_8007D6F0(player, &D_800C45C8);
    speedZoneType  = Map_SpeedZoneTypeGet(player->position.vx, player->position.vz);
    speedX         = SQUARE(player->position.vx - g_Player_PrevPosition.vx);
    speedZ         = SQUARE(player->position.vz - g_Player_PrevPosition.vz);
    travelDistStep = SquareRoot0(speedX + speedZ);


#ifdef SH_PC_PORT
    /* Claim the results-screen distance for this frame so the shim's fallback in
     * func_8007C0D8 stands down. Set even for the no-accrual states below: "the
     * native machine decided nothing moves" is still a decision. */
    g_PcNativeDistAccrued = 1;
#endif

    switch (g_SysWork.playerWork.extra.lowerBodyState)
    {
        case PlayerLowerBodyState_None:
        case PlayerLowerBodyState_Aim:
        case PlayerLowerBodyState_Attack:
            break;

        case PlayerLowerBodyState_WalkForward:
        case PlayerLowerBodyState_WalkBackward:
        case PlayerLowerBodyState_SidestepRight:
        case PlayerLowerBodyState_SidestepLeft:
        case PlayerLowerBodyState_AimWalkForward:
        case PlayerLowerBodyState_AimWalkBackward:
        case PlayerLowerBodyState_AimSidestepRight:
        case PlayerLowerBodyState_AimSidestepLeft:
            g_SavegamePtr->walkDistance += travelDistStep;
            g_SavegamePtr->walkDistance  = CLAMP(g_SavegamePtr->walkDistance, MOVE_DIST_MIN, MOVE_DIST_MAX);
            break;

        default:
            g_SavegamePtr->runDistance += travelDistStep;
            g_SavegamePtr->runDistance  = CLAMP(g_SavegamePtr->runDistance, MOVE_DIST_MIN, MOVE_DIST_MAX);
            break;
    }

    switch (g_SysWork.playerWork.extra.lowerBodyState)
    {
        case PlayerLowerBodyState_None:
        case PlayerLowerBodyState_Aim:
            if (player->model.anim.status == ANIM_STATUS(HarryAnim_WalkForward, true))
            {
                player->model.stateStep = 0;
            }

            // Check if player is aiming.
            if (aimState != 0)
            {
                if (playerProps.moveSpeed != Q12(0.0f))
                {
                    playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                    if ((playerProps.moveSpeed >> 16) & 1)
                    {
                        playerProps.moveSpeed = Q12(0.0f);
                    }
                }
            }
            else if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) * 2;
                if ((playerProps.moveSpeed >> 16) & 1)
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            // Sets animations during specific idle states while aiming or standing.
            if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_None)
            {
                // Aim to idle.
                if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimStop)
                {
                    if (!g_SysWork.playerCombat.isAiming && player->model.stateStep == 0)
                    {
                        player->model.anim.status = g_Player_EquippedWeaponInfo.animStopAiming;
                        player->model.stateStep++;
                    }
                }
                // Check if player has >= 30% or < 10% health to determine level of exertion.
                else if (player->properties.player.exhaustionTimer < Q12(10.0f) && player->health >= Q12(30.0f))
                {
                    if (player->model.stateStep == 0)
                    {
                        player->model.anim.status = ANIM_STATUS(HarryAnim_Idle, false);
                        player->model.stateStep++;
                    }
                }
                else if (player->model.stateStep == 0)
                {
                    player->model.anim.status = ANIM_STATUS(HarryAnim_IdleExhausted, false);
                    player->model.stateStep++;
                }
            }
            else
            {
                if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimStop)
                {
                    if (!g_SysWork.playerCombat.isAiming && player->model.stateStep == 0)
                    {
                        player->model.anim.status = g_Player_EquippedWeaponInfo.animStopAiming;
                        player->model.stateStep++;
                    }
                }
                // Melee weapon.
                else if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                {
                    if ((g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) ||
                         g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap)) &&
                        playerProps.gasWeaponPowerTimer != Q12(0.0f))
                    {
                        if (player->model.stateStep == 0)
                        {
                            player->model.anim.status = ANIM_STATUS(HarryAnim_Unk33, false);
                            player->model.stateStep++;
                        }
                    }
                    else if (player->model.stateStep == 0)
                    {
                        player->model.anim.status = ANIM_STATUS(HarryAnim_HandgunAim, false);
                        player->model.stateStep++;
                    }
                }
                else if (playerProps.flags & PlayerFlag_Unk6)
                {
                    if (player->model.stateStep == 0)
                    {
                        player->model.anim.status = ANIM_STATUS(HarryAnim_Unk34, false);
                        player->model.stateStep++;
                    }
                }
                else if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimStartTargetLock)
                {
                    if (player->model.stateStep == 0)
                    {
                        player->model.anim.status = ANIM_STATUS(HarryAnim_Unk32, false);
                        player->model.stateStep++;
                    }
                }
                else if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap))
                {
                    if (player->model.stateStep == 0)
                    {
                        player->model.anim.status = ANIM_STATUS(HarryAnim_Unk29, false);
                        player->model.stateStep++;
                    }
                }
                else
                {
                    if (player->model.stateStep == 0)
                    {
                        player->model.anim.status = ANIM_STATUS(HarryAnim_HandgunAim, false);
                        player->model.stateStep++;
                    }
                }

                playerProps.flags &= ~PlayerFlag_Unk6;
            }

            // Set idle to move depending on user input.
            if (g_SysWork.playerWork.extra.state == PlayerState_Combat) // Aiming at or shooting enemy.
            {
                if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status) &&
                    ANIM_STATUS_IS_ACTIVE(extra->model.anim.status))
                {
                    if (player->model.anim.status >= ANIM_STATUS(HarryAnim_Unk29, false) ||
                        SH_AIM_KF_REACHED_P(D_800C44F0[0].field_6) ||
                        SH_AIM_KF_REACHED_P(D_800C44F0[5].field_6))
                    {
                        if (g_Player_IsMovingForward)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimWalkForward;
                        }
                        else if (g_Player_IsMovingBackward)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimWalkBackward;
                        }
                    }
                }

                Player_MovementStateReset(player, aimState);
            }
            // Aiming at nothing, or shooting at nothing, or idle.
            else
            {
                if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status) &&
                    ANIM_STATUS_IS_ACTIVE(extra->model.anim.status))
                {
                    if ((aimState == 0 && playerProps.moveSpeed == Q12(0.0f))||
                        player->model.anim.status >= ANIM_STATUS(HarryAnim_Unk29, false) ||
                        SH_AIM_KF_REACHED_P(D_800C44F0[0].field_6) ||
                        /* PC: aim-at-nothing reaches its aim-ready pose on the [5]
                         * keyframe, not [0]; without this the idle-aim -> aim-walk
                         * transition never fired when not locked onto an enemy, so
                         * you could not start walking after aiming from a standstill.
                         * Mirrors the locked-on (Combat) branch which already checks [5]. */
                        SH_AIM_KF_REACHED_P(D_800C44F0[5].field_6))
                    {
                        if (g_Player_IsMovingForward)
                        {
                            // Restrict aiming when going from idle to run.
                            if ((g_Player_IsRunning && temp_s3 == PlayerLowerBodyState_None) &&
                                (aimState == 0 || (( g_GameWork.config.extraWeaponCtrl && !g_Player_IsAiming) ||
                                                   (!g_GameWork.config.extraWeaponCtrl &&  g_Player_IsAiming)) &&
                                 WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_SteelPipe))
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunForward;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_WalkForward;
                            }
                        }
                        else if (g_Player_IsMovingBackward)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_WalkBackward;
                        }
                        else if (g_Player_IsSteppingRightHold)
                        {
                            player->headingAngle = player->headingAngle + Q12_ANGLE(90.0f);
                            temp_s3                = func_8007D6F0(player, &D_800C45C8);

                            if (g_Player_IsRunning && aimState == 0 && temp_s3 == PlayerLowerBodyState_None)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunRight;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_SidestepRight;
                            }
                        }
                        else if (g_Player_IsSteppingLeftHold)
                        {
                            player->headingAngle -= Q12_ANGLE(90.0f);
                            temp_s3                 = func_8007D6F0(player, &D_800C45C8);

                            if (g_Player_IsRunning && aimState == 0 && temp_s3 == PlayerLowerBodyState_None)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunLeft;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_SidestepLeft;
                            }
                        }

                        if (aimState == 0 && !g_SysWork.playerCombat.isAiming)
                        {
                            if (( g_GameWork.config.extraWalkRunCtrl && !g_Player_IsRunning) ||
                                (!g_GameWork.config.extraWalkRunCtrl &&  g_Player_IsRunning))
                            {
                                if (g_Player_IsMovingBackward)
                                {
                                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_JumpBackward;
                                    g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunJumpBackward;
                                    extra->model.stateStep                      = 0;
                                    extra->model.controlState                          = 0;
                                }
                            }
                        }

                        if (g_SysWork.playerWork.extra.lowerBodyState == aimState && !g_Player_IsInWalkToRunTransition)
                        {
                            Player_CharaTurn_0(player, aimState);
                        }
                    }
                }

                Player_MovementStateReset(player, aimState);

                if (g_Player_IsRunning)
                {
                    Player_CharaRotate(10);
                }
                else
                {
                    Player_CharaRotate(7);
                }

                if (aimState != 0 && g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_Aim)
                {
                    if (D_800C454C != Q12(0.0f))
                    {
                        // TODO: Convert hex to clean floats.
                        // Determine speed if using certain weapons while moving?
                        switch (g_SysWork.playerCombat.weaponAttack)
                        {
                            case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Tap):
                                playerProps.moveSpeed = (u32)(D_800C454C * 0x465) >> 9;
                                break;

                            case WEAPON_ATTACK(EquippedWeaponId_Chainsaw, AttackInputType_Tap):
                            case WEAPON_ATTACK(EquippedWeaponId_Katana,   AttackInputType_Tap):
                            case WEAPON_ATTACK(EquippedWeaponId_Axe,      AttackInputType_Tap):
                                playerProps.moveSpeed = (u32)(D_800C454C * 0x15F9) >> 11;
                                break;

                            case WEAPON_ATTACK(EquippedWeaponId_SteelPipe, AttackInputType_Tap):
                            case WEAPON_ATTACK(EquippedWeaponId_Hammer,    AttackInputType_Tap):
                                playerProps.moveSpeed = ((u32)(D_800C454C * 0xD2F) >> 10);
                                break;

                            case WEAPON_ATTACK(EquippedWeaponId_RockDrill,    AttackInputType_Tap):
                            case WEAPON_ATTACK(EquippedWeaponId_Handgun,      AttackInputType_Tap):
                            case WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap):
                            case WEAPON_ATTACK(EquippedWeaponId_Shotgun,      AttackInputType_Tap):
                            case WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap):
                                playerProps.moveSpeed = (-(D_800C454C * 0x87F0) >> 14);
                                break;
                        }

                        if (g_DeltaTime != Q12(0.0f))
                        {
                            playerProps.moveSpeed = ((playerProps.moveSpeed * 0x88) / g_DeltaTime);
                        }

                        // Restart timer for idle animation.
                        if (D_800C454C != Q12(0.0f))
                        {
                            player->properties.player.afkTimer = Q12(0.0f);
                        }
                    }
                }
                // Move without aiming.
                else if (D_800C454C != Q12(0.0f))
                {
                    player->properties.player.afkTimer = Q12(0.0f);
                }

                // Turn if idle.
                if (g_Player_IsTurningLeft && player->model.stateStep == 1 &&
                    (player->model.anim.status == ANIM_STATUS(HarryAnim_Idle, true) ||
                     player->model.anim.status == ANIM_STATUS(HarryAnim_IdleExhausted, true)))
                {
                    player->model.stateStep      = 2;
                    player->model.anim.status = ANIM_STATUS(HarryAnim_TurnLeft, false);
                }
                else if (g_Player_IsTurningRight && player->model.stateStep == 1 &&
                         (player->model.anim.status == ANIM_STATUS(HarryAnim_Idle, true) ||
                          player->model.anim.status == ANIM_STATUS(HarryAnim_IdleExhausted, true)))
                {
                    player->model.stateStep      = 2;
                    player->model.anim.status = ANIM_STATUS(HarryAnim_TurnRight, false);
                }

                if (!g_Player_IsTurningLeft && !g_Player_IsTurningRight && player->model.stateStep == 2 &&
                    (player->model.anim.status == ANIM_STATUS(HarryAnim_TurnRight, true) ||
                     player->model.anim.status == ANIM_STATUS(HarryAnim_TurnLeft, true)))
                {
                    player->model.anim.status = ANIM_STATUS(HarryAnim_Idle, false);
                    player->model.stateStep      = 0;
                }
            }

            if (playerProps.moveSpeed == Q12(0.0f) ||
                 g_Player_IsTurningLeft || g_Player_IsTurningRight)
            {
                playerProps.headingAngle = Q12_ANGLE(0.0f);
                g_Player_HeadingAngle                                             = Q12_ANGLE(0.0f);
            }
            break;

        case PlayerLowerBodyState_WalkForward:
        case PlayerLowerBodyState_AimWalkForward:
            if (!g_Player_IsMovingForward)
            {
                g_SysWork.playerStopFlags |= PlayerStopFlag_StopWalking;
            }

            if ((g_SysWork.playerStopFlags & PlayerStopFlag_StopWalking) &&
                g_SysWork.playerWork.extra.lowerBodyState < PlayerLowerBodyState_Aim &&
                g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStop)
            {
                if (playerProps.moveSpeed != Q12(0.0f))
                {
                    playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) * 2;

                    if ((playerProps.moveSpeed >> 16) & (1 << 0))
                    {
                        playerProps.moveSpeed = Q12(0.0f);
                    }
                }
            }
            // Walking.
            else
            {
                if (g_Controller0->sticks_20.sticks_0.leftY <= -STICK_THRESHOLD)
                {
#ifdef SH_PC_PORT
                    D_800AF216 = Pc_StickMoveDeflection();
#else
                    D_800AF216 = ABS(g_Controller0->sticks_20.sticks_0.leftY);
#endif
                    func_80070B84(player, Q12(0.75f), Q12(1.4f), 2);
                }
                // Stopped walking.
                else
                {
                    if (D_800AF216 != 0)
                    {
                        func_80070B84(player, Q12(0.75f), Q12(1.4f), 2);
                    }
                    // Reduce speed if going too fast while walking.
                    else if (playerProps.moveSpeed > Q12(1.4f))
                    {
                        playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) * 2;
                        if (playerProps.moveSpeed < Q12(1.4f))
                        {
                            playerProps.moveSpeed = Q12(1.4f);
                        }
                    }
                    else if (playerProps.moveSpeed < Q12(1.4f))
                    {
                        if (player->model.anim.keyframeIdx >= 2)
                        {
                            playerProps.moveSpeed += TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                        }

                        playerProps.moveSpeed = CLAMP(playerProps.moveSpeed,
                                                                                                        Q12(0.0f),
                                                                                                        Q12(1.4f));
                    }

                    if (g_Controller0->heldBtnFlags & ControllerFlag_LStickUp)
                    {
                        D_800AF216 = 0;
                    }
                }
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_WalkForward, false);
                player->model.stateStep++;
            }

            // Something related to anim and states when aiming or attacking while moving.
            if (g_SysWork.playerWork.extra.state == PlayerState_Combat)
            {
                if (g_SysWork.playerStopFlags & PlayerStopFlag_StopWalking)
                {
                    if ((g_SysWork.playerWork.extra.lowerBodyState < PlayerLowerBodyState_Aim &&
                         g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStop) ||
                         (player->model.anim.keyframeIdx >= 10 && player->model.anim.keyframeIdx <= 11) ||
                          player->model.anim.keyframeIdx == 22 || player->model.anim.keyframeIdx == 21)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Aim;
                    }
                }

                Player_MovementStateReset(player, aimState | (1 << 0));

                if (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap))
                {
                    Player_CharaRotate(5);
                }
            }
            else
            {
                if (!(g_SysWork.playerStopFlags & PlayerStopFlag_StopWalking))
                {
                    // Code to change the player's state to running.
                    if (g_Player_IsRunning)
                    {
                        if (aimState == 0 && temp_s3 == PlayerLowerBodyState_None &&
                            (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_WalkForward ||
                             g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimStop))
                        {
                            if (player->model.anim.keyframeIdx >= 10 && player->model.anim.keyframeIdx <= 11)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunForward;
                                HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 36;
                                HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_RunForward, true);
                                playerProps.flags |= PlayerFlag_Unk5;
                            }
                            else if (player->model.anim.keyframeIdx >= 21 && player->model.anim.keyframeIdx <= 22)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunForward;
                                HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 26;
                                HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_RunForward, true);
                            }
                        }
                    }
                }
                else if ((g_SysWork.playerWork.extra.lowerBodyState < PlayerLowerBodyState_Aim &&
                          g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStop) ||
                         (player->model.anim.keyframeIdx >= 10 && player->model.anim.keyframeIdx <= 11) ||
                          player->model.anim.keyframeIdx == 22 || player->model.anim.keyframeIdx == 21)
                {
                    // Aparently, code intended to change player's state if the player stop walking while either aiming or attacking.
                    if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
                        aimState != 0)
                    {
                        if (((extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk29, true) ||
                              extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk30, true)) &&
                            (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) &&
                             g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))) ||
                            extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true))
                        {
                            playerProps.flags |= PlayerFlag_Unk10;
                            player->model.stateStep                                  = 0;
                            player->model.controlState                                      = 0;
                            g_SysWork.playerWork.extra.lowerBodyState             = PlayerLowerBodyState_Attack;
                        }
                        else
                        {
                            g_SysWork.playerWork.extra.lowerBodyState             = aimState;
                            playerProps.flags &= ~PlayerFlag_Unk10;
                        }
                    }
                    else
                    {
                        g_SysWork.playerWork.extra.lowerBodyState             = aimState;
                        playerProps.flags &= ~PlayerFlag_Unk10;
                    }
                }

                if (g_SysWork.playerWork.extra.lowerBodyState == (aimState + PlayerLowerBodyState_WalkForward) && !g_Player_IsInWalkToRunTransition)
                {
                    Player_CharaTurn_0(player, aimState);
                }

                Player_MovementStateReset(player, aimState | (1 << 0));
                Player_CharaRotate(5);
            }

            playerProps.headingAngle = Q12_ANGLE(0.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(0.0f);

            if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_RunForward)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_Still, false);
                player->model.stateStep++;
                g_Player_IsInWalkToRunTransition = true;
            }
            break;

        case PlayerLowerBodyState_RunForward:
            player->properties.player.exhaustionTimer += g_DeltaTime;

            if (g_Controller0->sticks_20.sticks_0.leftY <= -STICK_THRESHOLD)
            {
#ifdef SH_PC_PORT
                D_800AF216 = Pc_StickMoveDeflection();
#else
                D_800AF216 = ABS(g_Controller0->sticks_20.sticks_0.leftY);
#endif

                speedX = GET_MOVE_SPEED(speedZoneType);

                if (playerProps.moveSpeed < Q12(3.5f))
                {
                    var_a3 = TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.75f));
                }
                else
                {
                    speedZ   = g_DeltaTime;
                    speedZ  += (speedZ < 0) ? 3 : 0;
                    var_a3 = speedZ >> 2;
                }

                func_80070CF0(player, Q12(2.0f), speedX, var_a3, TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f)));
            }
            // Stopped running.
            else
            {
                if (D_800AF216 != 0)
                {
                    speedX = GET_MOVE_SPEED(speedZoneType);

                    if (playerProps.moveSpeed < Q12(3.5f))
                    {
                        var_a3 = TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.75f));
                    }
                    else
                    {
                        speedZ   = g_DeltaTime;
                        speedZ  += (speedZ < Q12(0.0f)) ? 3 : Q12(0.0f);
                        var_a3 = speedZ >> 2;
                    }

                    func_80070CF0(player, Q12(2.0f), speedX, var_a3, TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f)));
                }
                else if (playerProps.moveSpeed > GET_MOVE_SPEED(speedZoneType))
                {
                    playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                    if (playerProps.moveSpeed < GET_MOVE_SPEED(speedZoneType))
                    {
                        playerProps.moveSpeed = GET_MOVE_SPEED(speedZoneType);
                    }
                }
                else
                {
                    if (playerProps.moveSpeed < GET_MOVE_SPEED(speedZoneType))
                    {
                        playerProps.moveSpeed += GET_VAL(playerProps.moveSpeed);
                        playerProps.moveSpeed  = CLAMP(playerProps.moveSpeed, 0, GET_MOVE_SPEED(speedZoneType));
                    }
                }

                if (g_Controller0->heldBtnFlags & ControllerFlag_LStickUp)
                {
                    D_800AF216 = 0;
                }
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_RunForward, false);
                player->model.stateStep++;
            }

            if ((player->model.anim.keyframeIdx == 43 || player->model.anim.keyframeIdx == 33) &&
                player->position.vy == player->properties.player.groundHeight)
            {
                player->fallSpeed = Q12(-1.25f);
            }

            // Running.
            if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStartTargetLock &&
                player->model.anim.status == ANIM_STATUS(HarryAnim_RunForward, true))
            {
                // TODO: What does `func_8007D6F0` do?
                switch (temp_s3)
                {
                    case PlayerLowerBodyState_WalkForward:
                        if (player->properties.player.runDistance >= (u32)Q12(10.0f))
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Stumble;
                        }
                        else if (player->model.anim.keyframeIdx >= 30 &&
                                 player->model.anim.keyframeIdx <= 31)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = temp_s3;
                            HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 8;
                            HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_WalkForward, true);
                        }
                        else if (player->model.anim.keyframeIdx >= 41 &&
                                 player->model.anim.keyframeIdx <= 42)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = temp_s3;
                            HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 20;
                            HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_WalkForward, true);
                        }
                        break;

                    case PlayerLowerBodyState_RunForward:
                        if (player->properties.player.runDistance >= (u32)Q12(10.0f)
#ifdef SH_PC_PORT
                            /* Invisible-wall ROOT FIX: only play the run-into-wall
                             * "hands up + stop" (RunForwardWallStop) when Harry is
                             * ACTUALLY blocked this frame, not merely because the
                             * forward-anticipation raycast (func_8007D6F0) saw a surface
                             * ahead. travelDistStep is his realized per-frame displacement;
                             * g_Player_LastMoveStep is what that SAME integration intended
                             * before collision clamped it, so this is a dt/speed/tilt-
                             * consistent "blocked to under half my step" test. On open
                             * ground he keeps moving so the smack is suppressed; a real
                             * wall collides his movement to ~0 first, so it still fires. */
                            && travelDistStep < (g_Player_LastMoveStep >> 1)
#endif
                            )
                        {
#ifdef SH_PC_PORT
                            SH_DBG("[WALLANIM] pathA travel=%d intended=%d runDist=%d spdProp=%d spdTop=%d dt=%d rayHit=%d rayAng=%d rayGH=%d pos=(%d,%d)",
                                   (int)travelDistStep, (int)g_Player_LastMoveStep,
                                   (int)player->properties.player.runDistance,
                                   (int)playerProps.moveSpeed, (int)player->moveSpeed, (int)g_DeltaTime,
                                   (int)g_Player_WallRayHitDist, (int)g_Player_WallRayAngleDelta, (int)g_Player_WallRayGroundHeight,
                                   (int)player->position.vx, (int)player->position.vz);
#endif
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunForwardWallStop;
                        }
                        else if (player->model.anim.keyframeIdx >= 30 &&
                                 player->model.anim.keyframeIdx <= 31)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_WalkForward;
                            HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 8;
                            HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_WalkForward, true);
                        }
                        else if (player->model.anim.keyframeIdx >= 41 &&
                                 player->model.anim.keyframeIdx <= 42)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_WalkForward;
                            HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 20;
                            HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_WalkForward, true);
                        }
                        break;

                    default:
                        if (!g_Player_IsRunning || !g_Player_IsMovingForward)
                        {
                            // Change state from running to walking.
                            if (g_Player_IsMovingForward)
                            {
                                if (player->model.anim.keyframeIdx >= 30 &&
                                    player->model.anim.keyframeIdx <= 31)
                                {
                                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_WalkForward;
                                    HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 8;
                                    HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_WalkForward, true);
                                }
                                else if (player->model.anim.keyframeIdx >= 41 &&
                                         player->model.anim.keyframeIdx <= 42)
                                {
                                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_WalkForward;
                                    HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 20;
                                    HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_WalkForward, true);
                                }
                            }
                            // Set stumble anim if crashed into a wall.
                            else if (player->properties.player.runStepSfxCount >= 5 &&
                                     playerProps.moveSpeed >= Q12(3.125f))
                            {
                                if (player->model.anim.keyframeIdx >= 33 &&
                                    player->model.anim.keyframeIdx <= 34)
                                {
#ifdef SH_PC_PORT
                                    SH_DBG("[WALLANIM] pathB kf=%d travel=%d intended=%d runStepSfx=%d spdProp=%d pos=(%d,%d)",
                                           (int)player->model.anim.keyframeIdx, (int)travelDistStep, (int)g_Player_LastMoveStep,
                                           (int)player->properties.player.runStepSfxCount, (int)playerProps.moveSpeed,
                                           (int)player->position.vx, (int)player->position.vz);
#endif
                                    g_SysWork.playerWork.extra.lowerBodyState             = PlayerLowerBodyState_RunForwardWallStop;
                                    playerProps.flags &= ~PlayerFlag_WallStopRight;
                                }
                                else if (player->model.anim.keyframeIdx >= 43 &&
                                         player->model.anim.keyframeIdx <= 44)
                                {
#ifdef SH_PC_PORT
                                    SH_DBG("[WALLANIM] pathB kf=%d travel=%d intended=%d runStepSfx=%d spdProp=%d pos=(%d,%d)",
                                           (int)player->model.anim.keyframeIdx, (int)travelDistStep, (int)g_Player_LastMoveStep,
                                           (int)player->properties.player.runStepSfxCount, (int)playerProps.moveSpeed,
                                           (int)player->position.vx, (int)player->position.vz);
#endif
                                    g_SysWork.playerWork.extra.lowerBodyState             = PlayerLowerBodyState_RunForwardWallStop;
                                    playerProps.flags |= PlayerFlag_WallStopRight;
                                }
                            }
                            // Change state from running to walking. Difference with first conditional is this only triggers if
                            // walking is abruptly stopped wall crash anim was not triggered.
                            // In-game, appears as though player goes directly to idle. Mechanically, it goes through this state, then to idle.
                            else
                            {
                                if (player->model.anim.keyframeIdx >= 30 &&
                                    player->model.anim.keyframeIdx <= 31)
                                {
                                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_WalkForward;
                                    HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 8;
                                    HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_WalkForward, true);
                                }
                                else if (player->model.anim.keyframeIdx >= 41 &&
                                         player->model.anim.keyframeIdx <= 42)
                                {
                                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_WalkForward;
                                    HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].endKeyframeIdx = 20;
                                    HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_Still, false)].linkStatus         = ANIM_STATUS(HarryAnim_WalkForward, true);
                                }
                            }
                        }
                        break;
                }
            }

            if (g_SysWork.playerWork.extra.lowerBodyState != PlayerLowerBodyState_RunForward)
            {
                Player_MovementStateReset(player, PlayerLowerBodyState_RunForward);
            }

            Player_CharaRotate(4);

            g_Player_HeadingAngle                                             = Q12_ANGLE(0.0f);
            playerProps.headingAngle = Q12_ANGLE(0.0f);

            if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_WalkForward)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_Still, false);
                player->model.stateStep++;
                g_Player_IsInWalkToRunTransition = true;
            }
            break;

        case PlayerLowerBodyState_RunForwardWallStop:
            if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) >> 1;
                if ((playerProps.moveSpeed >> 16) & (1 << 0))
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            // Depending on frame of gait cycle, set left or right wall stop anim variant.
            if (playerProps.flags & PlayerFlag_WallStopRight)
            {
                if (player->model.stateStep == 0)
                {
                    player->model.anim.status = ANIM_STATUS(HarryAnim_RunForwardWallStopRight, false);
                    player->model.stateStep++;
                }
            }
            else if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_RunForwardWallStopLeft, false);
                player->model.stateStep++;
            }

            if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStartTargetLock)
            {
                if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunForwardWallStopLeft, true) &&
                    player->model.anim.keyframeIdx >= 168 ||
                    player->model.anim.status == ANIM_STATUS(HarryAnim_RunForwardWallStopRight, true) &&
                    player->model.anim.keyframeIdx >= 158)
                {
                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                    Player_MovementStateReset(player, PlayerLowerBodyState_RunForwardWallStop);
                }

                Player_CharaRotate(4);
            }
            break;

        case PlayerLowerBodyState_WalkBackward:
        case PlayerLowerBodyState_AimWalkBackward:
            if (!g_Player_IsMovingBackward)
            {
                g_SysWork.playerStopFlags |= PlayerStopFlag_StopRunning;
            }

            if ((g_SysWork.playerStopFlags & PlayerStopFlag_StopRunning) &&
                g_SysWork.playerWork.extra.lowerBodyState < PlayerLowerBodyState_Aim &&
                g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStop)
            {
                if (playerProps.moveSpeed != Q12(0.0f))
                {
                    playerProps.moveSpeed -= ((TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) * 2);
                    if ((playerProps.moveSpeed >> 16) & (1 << 0))
                    {
                        playerProps.moveSpeed = Q12(0.0f);
                    }
                }
            }
            // Walking backward.
            else if (g_Controller0->sticks_20.sticks_0.leftY >= STICK_THRESHOLD)
            {
#ifdef SH_PC_PORT
                D_800AF216 = Pc_StickMoveDeflection();
#else
                D_800AF216 = ABS(g_Controller0->sticks_20.sticks_0.leftY);
#endif
                func_80070B84(player, Q12(0.75f), Q12(1.15f), 2);
            }
            // Stop walking backward.
            else
            {
                if (D_800AF216 != 0)
                {
                    func_80070B84(player, Q12(0.75f), Q12(1.15f), 2);
                }
                else if (playerProps.moveSpeed > Q12(1.15f))
                {
                    playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) * 2;
                    if (playerProps.moveSpeed < Q12(1.15f))
                    {
                        playerProps.moveSpeed = Q12(1.15f);
                    }
                }
                else if (playerProps.moveSpeed < Q12(1.15f))
                {
                    if (player->model.anim.keyframeIdx >= 2)
                    {
                        playerProps.moveSpeed += TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                    }

                    playerProps.moveSpeed = CLAMP(playerProps.moveSpeed,
                                                                                                    Q12(0.0f),
                                                                                                    Q12(1.15f));
                }

                if (g_Controller0->heldBtnFlags & ControllerFlag_LStickDown)
                {
                    D_800AF216 = 0;
                }
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_WalkBackward, false);
                player->model.stateStep++;
            }

            if (g_SysWork.playerWork.extra.state == PlayerState_Combat)
            {
                if (g_SysWork.playerStopFlags & PlayerStopFlag_StopRunning)
                {
                    if ((g_SysWork.playerWork.extra.lowerBodyState < PlayerLowerBodyState_Aim &&
                         g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStop) ||
                         (player->model.anim.keyframeIdx >= 56 &&
                          player->model.anim.keyframeIdx <= 57) ||
                         player->model.anim.keyframeIdx == 67 ||
                         player->model.anim.keyframeIdx == 66)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_Aim;
                    }
                }

                Player_MovementStateReset(player, aimState + PlayerLowerBodyState_WalkBackward);

                if (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap))
                {
                    Player_CharaRotate(5);
                }
            }
            else
            {
                if (!(g_SysWork.playerStopFlags & PlayerStopFlag_StopRunning))
                {
                    if (((player->model.anim.keyframeIdx >= 66 &&
                          player->model.anim.keyframeIdx <= 67) ||
                         player->model.anim.keyframeIdx == 46 ||
                         player->model.anim.keyframeIdx == 47) &&
                        aimState == 0 && g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStop)
                    {
                        if (( g_GameWork.config.extraWalkRunCtrl && !g_Player_IsRunning) ||
                            (!g_GameWork.config.extraWalkRunCtrl &&  g_Player_IsRunning))
                        {
                            if (g_Player_IsMovingBackward)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_JumpBackward;
                                g_SysWork.playerWork.extra.upperBodyState = PlayerUpperBodyState_RunJumpBackward;
                                extra->model.stateStep                      = 0;
                                extra->model.controlState                          = 0;
                            }
                        }
                    }
                }
                else if ((g_SysWork.playerWork.extra.lowerBodyState < PlayerLowerBodyState_Aim &&
                          g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStop) ||
                         (player->model.anim.keyframeIdx >= 56 && player->model.anim.keyframeIdx <= 57) ||
                          player->model.anim.keyframeIdx == 67 || player->model.anim.keyframeIdx == 66)
                {
                    if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
                        aimState != 0)
                    {
                        if (((extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk29, true) ||
                              extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk30, true)) &&
                             (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) &&
                              g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))) ||
                            extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true))
                        {
                            playerProps.flags |= PlayerFlag_Unk10;
                            player->model.stateStep                                  = 0;
                            player->model.controlState                                      = 0;
                            g_SysWork.playerWork.extra.lowerBodyState             = PlayerLowerBodyState_Attack;
                        }
                        else
                        {
                            g_SysWork.playerWork.extra.lowerBodyState             = aimState;
                            playerProps.flags &= ~PlayerFlag_Unk10;
                        }
                    }
                    else
                    {
                        g_SysWork.playerWork.extra.lowerBodyState             = aimState;
                        playerProps.flags &= ~PlayerFlag_Unk10;
                    }
                }

                if (g_SysWork.playerWork.extra.lowerBodyState == (aimState + PlayerLowerBodyState_WalkBackward) &&
                    !g_Player_IsInWalkToRunTransition)
                {
                    Player_CharaTurn_0(player, aimState);
                }

                Player_MovementStateReset(player, aimState + PlayerLowerBodyState_WalkBackward);
                Player_CharaRotate(4);
            }

            playerProps.headingAngle = Q12_ANGLE(180.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(180.0f);
            break;

        case PlayerLowerBodyState_SidestepRight:
        case PlayerLowerBodyState_AimSidestepRight:
            if (playerProps.moveSpeed > Q12(1.25f))
            {
                playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f)));
                if (playerProps.moveSpeed < Q12(1.25f))
                {
                    playerProps.moveSpeed = Q12(1.25f);
                }
            }
            else
            {
                if (player->model.anim.keyframeIdx >= 100 &&
                    player->model.anim.keyframeIdx <= 111)
                {
                    playerProps.moveSpeed += TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                }
                else if (player->model.anim.keyframeIdx >= 112)
                {
                    playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                }

                playerProps.moveSpeed = CLAMP(playerProps.moveSpeed,
                                                                                                Q12(0.0f),
                                                                                                Q12(1.25f));
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_SidestepRight, false);
                player->model.stateStep++;
            }

            if (player->model.anim.status == ANIM_STATUS(HarryAnim_SidestepRight, true) &&
                player->model.anim.keyframeIdx >= 117)
            {
                // Stopped sidestepping while attacking.
                // If attacking with gun, dispatches to idle aim state instead of attack state.
                if (!g_Player_IsSteppingRightHold)
                {
                    if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
                        aimState != 0)
                    {
                        // Some melee weapons allow attack while sidestepping.
                        if (((extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk29, true) ||
                              extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk30, true)) &&
                             (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) &&
                              g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))) ||
                              extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true))
                        {
                            playerProps.flags |= PlayerFlag_Unk10;
                            player->model.stateStep                                  = 0;
                            player->model.controlState                                      = 0;
                            g_SysWork.playerWork.extra.lowerBodyState             = PlayerLowerBodyState_Attack;
                        }
                        else
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = aimState;
                        }
                    }
                    else
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = aimState;
                    }
                }
                else if (g_Player_IsRunning != 0 && aimState == 0 && temp_s3 == PlayerLowerBodyState_None)
                {
                    if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStop)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunRight;
                    }
                }
            }

            Player_CharaTurn_0(player, aimState);
            Player_MovementStateReset(player, aimState + PlayerLowerBodyState_SidestepRight);
            Player_CharaRotate(3);

            playerProps.headingAngle = Q12_ANGLE(90.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(90.0f);
            break;

        case PlayerLowerBodyState_SidestepLeft:
        case PlayerLowerBodyState_AimSidestepLeft:
            if (playerProps.moveSpeed > Q12(1.25f))
            {
                playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                if (playerProps.moveSpeed < Q12(1.25f))
                {
                    playerProps.moveSpeed = Q12(1.25f);
                }
            }
            else
            {
                if (player->model.anim.keyframeIdx >= 75 &&
                    player->model.anim.keyframeIdx <= 86)
                {
                    playerProps.moveSpeed += TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                }
                else if (player->model.anim.keyframeIdx >= 87)
                {
                    playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                }

                playerProps.moveSpeed = CLAMP(playerProps.moveSpeed,
                                                                                                Q12(0.0f),
                                                                                                Q12(1.25f));
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_SidestepLeft, false);
                player->model.stateStep++;
            }

            if (player->model.anim.status == ANIM_STATUS(HarryAnim_SidestepLeft, true) &&
                player->model.anim.keyframeIdx >= 92)
            {
                // Stopped stepping while attacking.
                // If attacking with gun, dispatches to idle aim state instead of attack state.
                if (!g_Player_IsSteppingLeftHold)
                {
                    if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
                        aimState != 0)
                    {
                        if (((extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk29, true) ||
                              extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk30, true)) &&
                             (g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_Chainsaw,  AttackInputType_Tap) &&
                              g_SysWork.playerCombat.weaponAttack != WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))) ||
                             extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true))
                        {
                            playerProps.flags |= PlayerFlag_Unk10;
                            player->model.stateStep                                  = 0;
                            player->model.controlState                                      = 0;
                            g_SysWork.playerWork.extra.lowerBodyState             = PlayerLowerBodyState_Attack;
                        }
                        else
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = aimState;
                        }
                    }
                    else
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = aimState;
                    }
                }
                else if (g_Player_IsRunning != 0 && aimState == 0 && temp_s3 == PlayerLowerBodyState_None)
                {
                    if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStop)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunLeft;
                    }
                }
            }

            Player_CharaTurn_1(player, aimState);
            Player_MovementStateReset(player, aimState + PlayerLowerBodyState_SidestepLeft);
            Player_CharaRotate(3);

            playerProps.headingAngle = Q12_ANGLE(-90.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(-90.0f);
            break;

        case PlayerLowerBodyState_RunRight:
            player->properties.player.exhaustionTimer += g_DeltaTime;
            if (playerProps.moveSpeed > Q12(3.1739f))
            {
                playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                if (playerProps.moveSpeed < Q12(3.1739f))
                {
                    playerProps.moveSpeed = Q12(3.1739f);
                }
            }
            else if (playerProps.moveSpeed < Q12(3.1739f))
            {
                playerProps.moveSpeed += TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.75f));
                playerProps.moveSpeed  = CLAMP(playerProps.moveSpeed,
                                                                                                 Q12(0.0f),
                                                                                                 Q12(3.1739f));
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_RunRight, false);
                player->model.stateStep++;
            }

            if ((player->model.anim.keyframeIdx == 139 ||
                 player->model.anim.keyframeIdx == 145) &&
                player->position.vy == player->properties.player.groundHeight)
            {
                player->fallSpeed = Q12(-1.0f);
            }

            if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStartTargetLock)
            {
                switch (temp_s3)
                {
                    case PlayerLowerBodyState_WalkForward:
                        if (player->properties.player.runDistance >= (u32)Q12(10.0f))
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunRightStumble;
                        }
                        else
                        {
                            if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunRight, true) &&
                                player->model.anim.keyframeIdx >= 147)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                            }
                        }
                        break;

                    case PlayerLowerBodyState_RunForward:
                        if (player->properties.player.runDistance >= (u32)Q12(10.0f))
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunRightWallStop;
                        }
                        else
                        {
                            if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunRight, true) &&
                                player->model.anim.keyframeIdx >= 147)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                            }
                        }
                        break;

                    default:
                        if (player->properties.player.runStepSfxCount >= 5 &&
                            playerProps.moveSpeed >= Q12(3.125f))
                        {
                            if (player->model.anim.keyframeIdx >= 144 && (!g_Player_IsRunning || !g_Player_IsSteppingRightHold))
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunRightWallStop;
                            }
                        }
                        else if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunRight, true) &&
                                 player->model.anim.keyframeIdx >= 147 &&
                                 (!g_Player_IsRunning || !g_Player_IsSteppingRightHold))
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                        }
                        break;
                }
            }

            Player_MovementStateReset(player, PlayerLowerBodyState_RunRight);
            Player_CharaRotate(4);

            playerProps.headingAngle = Q12_ANGLE(90.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(90.0f);
            break;

        case PlayerLowerBodyState_RunLeft:
            player->properties.player.exhaustionTimer += g_DeltaTime;
            if (playerProps.moveSpeed > Q12(3.1739f))
            {
                playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                if (playerProps.moveSpeed < Q12(3.1739f))
                {
                    playerProps.moveSpeed = Q12(3.1739f);
                }
            }
            else if (playerProps.moveSpeed < Q12(3.1739f))
            {
                playerProps.moveSpeed += TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.75f));
                playerProps.moveSpeed  = CLAMP(playerProps.moveSpeed,
                                                                                                 Q12(0.0f),
                                                                                                 Q12(3.1739f));
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_RunLeft, false);
                player->model.stateStep++;
            }

            if ((player->model.anim.keyframeIdx == 125 || player->model.anim.keyframeIdx == 132) &&
                player->position.vy == player->properties.player.groundHeight)
            {
                player->fallSpeed = Q12(-1.0f);
            }

            if (g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStartTargetLock)
            {
                switch (temp_s3)
                {
                    case PlayerLowerBodyState_WalkForward:
                        if (player->properties.player.runDistance >= (u32)Q12(10.0f))
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunLeftStumble;
                        }
                        else
                        {
                            if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunLeft, true) &&
                                player->model.anim.keyframeIdx >= 132)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                            }
                        }
                        break;

                    case PlayerLowerBodyState_RunForward:
                        if (player->properties.player.runDistance >= (u32)Q12(10.0f))
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunLeftWallStop;
                        }
                        else
                        {
                            if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunLeft, true) &&
                                player->model.anim.keyframeIdx >= 132)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                            }
                        }
                        break;

                    default:
                        if (player->properties.player.runStepSfxCount >= 5 &&
                            playerProps.moveSpeed >= Q12(3.125f))
                        {
                            if (player->model.anim.keyframeIdx > 128 && (!g_Player_IsRunning || !g_Player_IsSteppingLeftHold))
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunLeftWallStop;
                            }
                        }
                        else if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunLeft, true) && player->model.anim.keyframeIdx >= 132 &&
                                 (!g_Player_IsRunning || !g_Player_IsSteppingLeftHold))
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                        }
                        break;
                }
            }

            Player_MovementStateReset(player, PlayerLowerBodyState_RunLeft);
            Player_CharaRotate(4);

            playerProps.headingAngle = Q12_ANGLE(-90.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(-90.0f);
            break;

        case PlayerLowerBodyState_QuickTurnRight:
        case PlayerLowerBodyState_AimQuickTurnRight:
            g_Player_HeadingAngle = Q12_ANGLE(0.0f);

            if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.5f));
                if ((playerProps.moveSpeed >> 16) & (1 << 0))
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            if (player->model.controlState == 0)
            {
                playerProps.quickTurnHeadingAngle = player->rotation.vy;
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_QuickTurnRight, false);
                player->model.stateStep++;
            }

            if (player->model.controlState == 0)
            {
                player->model.controlState++;
            }

            if (player->model.anim.status == ANIM_STATUS(HarryAnim_QuickTurnRight, true) && player->model.anim.keyframeIdx >= 206)
            {
                D_800C454C = g_DeltaTime * 24;
            }
            else
            {
                D_800C454C = Q12(0.0f);
            }

            if (ABS_DIFF(playerProps.quickTurnHeadingAngle, player->rotation.vy) > (Q12_ANGLE(180.0f) - ((s32)(g_DeltaTime * 24) >> 4)))
            {
                if (ABS_DIFF(playerProps.quickTurnHeadingAngle, player->rotation.vy) < (((g_DeltaTime * 24) >> 4) + Q12_ANGLE(180.0f)))
                {
                    player->rotation.vy                                                   = playerProps.quickTurnHeadingAngle + Q12_ANGLE(180.0f);
                    playerProps.moveSpeed = Q12(1.4f);
                    D_800C454C                                                              = Q12(0.0f);

                    // State change.
                    if (player->model.anim.keyframeIdx >= 213)
                    {
                        if (g_Player_IsMovingForward)
                        {
                            if (g_Player_IsRunning && aimState == 0)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunForward;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_WalkForward;
                            }

                            player->model.stateStep = 0;
                            player->model.controlState     = 0;
                        }
                        else if (g_Player_IsMovingBackward)
                        {
                            if (g_Player_IsRunning && aimState == 0)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_JumpBackward;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_WalkBackward;
                            }

                            player->model.stateStep = 0;
                            player->model.controlState     = 0;
                        }
                        else if (g_Player_IsSteppingRightHold)
                        {
                            player->headingAngle += Q12_ANGLE(90.0f);

                            if (g_Player_IsRunning && aimState == 0)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunRight;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_SidestepRight;
                            }

                            player->model.stateStep = 0;
                            player->model.controlState     = 0;
                        }
                        else if (g_Player_IsSteppingLeftHold)
                        {
                            player->headingAngle -= Q12_ANGLE(90.0f);

                            if (g_Player_IsRunning && aimState == 0)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunLeft;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_SidestepLeft;
                            }

                            player->model.stateStep = 0;
                            player->model.controlState     = 0;
                        }
                        else if (player->model.anim.keyframeIdx >= 216)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = aimState;
                            player->model.stateStep                      = 0;
                            player->model.controlState                          = 0;
                        }
                    }
                }
            }

            playerProps.headingAngle = Q12_ANGLE(0.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(0.0f);
            break;

        case PlayerLowerBodyState_QuickTurnLeft:
        case PlayerLowerBodyState_AimQuickTurnLeft:
            g_Player_HeadingAngle = Q12_ANGLE(0.0f);

            if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.5f));
                if ((playerProps.moveSpeed >> 16) & (1 << 0))
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            if (player->model.controlState == 0)
            {
                playerProps.quickTurnHeadingAngle = player->rotation.vy;
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_QuickTurnLeft, false);
                player->model.stateStep++;
            }

            if (player->model.controlState == 0)
            {
                player->model.controlState++;
            }

            if (player->model.anim.status == ANIM_STATUS(HarryAnim_QuickTurnLeft, true) && player->model.anim.keyframeIdx >= 219)
            {
                D_800C454C = -(g_DeltaTime * 24);
            }
            else
            {
                D_800C454C = Q12(0.0f);
            }

            if (ABS_DIFF(playerProps.quickTurnHeadingAngle, player->rotation.vy) > (Q12_ANGLE(180.0f) - ((g_DeltaTime * 24) >> 4)))
            {
                if (ABS_DIFF(playerProps.quickTurnHeadingAngle, player->rotation.vy) < (((g_DeltaTime * 24) >> 4) + Q12_ANGLE(180.0f)))
                {
                    player->rotation.vy                                                   = playerProps.quickTurnHeadingAngle + Q12_ANGLE(180.0f);
                    playerProps.moveSpeed = Q12(1.4f);
                    D_800C454C                                                              = Q12(0.0f);

                    // State change.
                    if (player->model.anim.keyframeIdx >= 226)
                    {
                        if (g_Player_IsMovingForward)
                        {
                            if (g_Player_IsRunning && aimState == 0)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunForward;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_WalkForward;
                            }

                            player->model.stateStep = 0;
                            player->model.controlState     = 0;
                        }
                        else if (g_Player_IsMovingBackward)
                        {
                            if (g_Player_IsRunning && aimState == 0)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_JumpBackward;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_WalkBackward;
                            }

                            player->model.stateStep = 0;
                            player->model.controlState     = 0;
                        }
                        else if (g_Player_IsSteppingRightHold)
                        {
                            player->headingAngle += Q12_ANGLE(90.0f);

                            if (g_Player_IsRunning && aimState == 0)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunRight;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_SidestepRight;
                            }

                            player->model.stateStep = 0;
                            player->model.controlState     = 0;
                        }
                        else if (g_Player_IsSteppingLeftHold)
                        {
                            player->headingAngle -= Q12_ANGLE(90.0f);

                            if (g_Player_IsRunning && aimState == 0)
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_RunLeft;
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = aimState + PlayerLowerBodyState_SidestepLeft;
                            }

                            player->model.stateStep = 0;
                            player->model.controlState     = 0;
                        }
                        else if (player->model.anim.keyframeIdx >= 229)
                        {
                            g_SysWork.playerWork.extra.lowerBodyState = aimState;
                            player->model.stateStep                      = 0;
                            player->model.controlState                          = 0;
                        }
                    }
                }
            }

            playerProps.headingAngle = Q12_ANGLE(0.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(0.0f);
            break;

        case PlayerLowerBodyState_JumpBackward:
            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_JumpBackward, false);
                player->model.stateStep++;
            }

            // Jump backward.
            if ((player->model.anim.status >= ANIM_STATUS(HarryAnim_JumpBackward, false) &&
                 player->model.anim.status <= ANIM_STATUS(HarryAnim_JumpBackward, true)) &&
                player->model.anim.keyframeIdx < 245)
            {
                if (player->model.controlState == 0)
                {
                    player->fallSpeed = Q12(-2.0f);
                }

                player->model.controlState++;
                playerProps.moveSpeed = Q12(2.25f);
                D_800C4550                                                              = Q12(2.25f);
            }
            else
            {
                if (playerProps.moveSpeed != 0)
                {
                    playerProps.moveSpeed -= ((TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) * 2);
                    if ((playerProps.moveSpeed >> 16) & (1 << 0))
                    {
                        playerProps.moveSpeed = Q12(0.0f);
                    }
                }

                D_800C4550 = playerProps.moveSpeed;
            }

            if (player->model.anim.status == ANIM_STATUS(HarryAnim_JumpBackward, true) && player->model.anim.keyframeIdx == 246)
            {
                if (
#ifdef SH_PC_PORT
                    /* THE "lands in the air, then falls backward every jump"
                     * bug. This native landing check runs at keyframe 246 and
                     * is the real trigger -- ahead of the PC hop wrapper's own
                     * end. On flat ground the -2.0 leap has not fully settled at
                     * kf246, so position.vy sits a sub-unit ABOVE groundHeight
                     * (-Y is up) and the strict `< groundHeight` read it as
                     * airborne and fired FallBackward on every hop. Require the
                     * same 0.65 drop the generic ledge check uses (line ~9651),
                     * so flat ground never falls but a real ledge still does. */
                    player->properties.player.groundHeight - player->position.vy >= Q12(0.65f)
#else
                    player->position.vy < player->properties.player.groundHeight
#endif
                )
                {
                    Player_ExtraStateSet(player, extra, PlayerState_FallBackward);

                    playerProps.moveSpeed = Q12(1.25f);
                }
                else
                {
                    g_SysWork.playerWork.extra.lowerBodyState = aimState;
                    player->model.stateStep                      = 0;
                    player->model.controlState                   = 0;
                    player->fallSpeed                                 = Q12(0.0f);
                }
            }

            playerProps.headingAngle = Q12_ANGLE(180.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(180.0f);
            break;

        case PlayerLowerBodyState_Stumble:
            if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= ((TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) * 2) / 3;
                if ((playerProps.moveSpeed >> 16) & (1 << 0))
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            if (D_800C45C8.field_14 <= Q12(0.5f) &&
                playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) * 4;
                if ((playerProps.moveSpeed >> 16) & (1 << 0))
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_RunForwardStumble, false);
                player->model.stateStep++;
            }

            if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunForwardStumble, true) && player->model.anim.keyframeIdx == 179)
            {
                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                Player_MovementStateReset(player, PlayerLowerBodyState_Stumble);
            }
            break;

        case PlayerLowerBodyState_RunLeftWallStop:
            Player_StepWallStop_MovementCancel(player, 36, 37, 335, PlayerLowerBodyState_RunLeftWallStop, Q12_ANGLE(-90.0f), aimState);
            break;

        case PlayerLowerBodyState_RunRightWallStop:
            Player_StepWallStop_MovementCancel(player, 40, 41, 364, PlayerLowerBodyState_RunRightWallStop, Q12_ANGLE(90.0f), aimState);
            break;

        case PlayerLowerBodyState_RunLeftStumble:
            if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) >> 2;
                if ((playerProps.moveSpeed >> 16) & (1 << 0))
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            if (D_800C45C8.field_14 < Q12(0.3401f))
            {
                playerProps.moveSpeed = Q12(0.0f);
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_RunLeftStumble, false);
                player->model.stateStep++;
            }

            if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunLeftStumble, true) && player->model.anim.keyframeIdx == 349)
            {
                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                Player_MovementStateReset(player, 15);
            }

            if (g_SysWork.playerWork.extra.lowerBodyState != PlayerLowerBodyState_None)
            {
                playerProps.headingAngle = Q12_ANGLE(-90.0f);
                g_Player_HeadingAngle                                             = Q12_ANGLE(-90.0f);
                break;
            }

            playerProps.headingAngle = Q12_ANGLE(0.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(0.0f);
            break;

        case PlayerLowerBodyState_RunRightStumble:
            if (playerProps.moveSpeed != Q12(0.0f))
            {
                playerProps.moveSpeed -= (TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f))) >> 2;
                if ((playerProps.moveSpeed >> 16) & (1 << 0))
                {
                    playerProps.moveSpeed = Q12(0.0f);
                }
            }

            if (D_800C45C8.field_14 < Q12(0.3401f))
            {
                playerProps.moveSpeed = Q12(0.0f);
            }

            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_RunRightStumble, false);
                player->model.stateStep++;
            }

            if (player->model.anim.status == ANIM_STATUS(HarryAnim_RunRightStumble, true) && player->model.anim.keyframeIdx == 378)
            {
                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_None;
                Player_MovementStateReset(player, 16);
            }

            if (g_SysWork.playerWork.extra.lowerBodyState == PlayerLowerBodyState_None)
            {
                playerProps.headingAngle = Q12_ANGLE(0.0f);
                g_Player_HeadingAngle                                             = Q12_ANGLE(0.0f);
                break;
            }

            playerProps.headingAngle = Q12_ANGLE(90.0f);
            g_Player_HeadingAngle                                             = Q12_ANGLE(90.0f);
            break;

        case PlayerLowerBodyState_Attack:
            // If weapon is katana.
            if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
                WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_Katana)
            {
                if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Katana, AttackInputType_Hold))
                {
                    if (playerProps.moveSpeed == Q12(0.0f) &&
                        (extra->model.anim.keyframeIdx >= D_800C44F0[D_800AF220].field_4 + 7))
                    {
                        playerProps.moveSpeed = Q12(5.0f);
                        g_Player_HeadingAngle                                                   = Q12_ANGLE(0.0f);
                    }
                }
                else if (player->model.stateStep == 0 && !g_Player_IsAttacking)
                {
                    playerProps.moveSpeed = Q12(5.0f);
                    g_Player_HeadingAngle                                                   = Q12_ANGLE(0.0f);
                }
            }

            if (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
                WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_Katana)
            {
                if (playerProps.moveSpeed != Q12(0.0f))
                {
                    playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, 0x444);
                    if ((playerProps.moveSpeed >> 16) & (1 << 0))
                    {
                        playerProps.moveSpeed = Q12(0.0f);
                    }
                }
            }
            else
            {
                if (playerProps.moveSpeed != Q12(0.0f))
                {
                    playerProps.moveSpeed -= TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12(0.4f));
                    if ((playerProps.moveSpeed >> 16) & (1 << 0))
                    {
                        playerProps.moveSpeed = Q12(0.0f);
                    }
                }
            }

            if (g_SysWork.targetNpcIdx == NO_VALUE ||
                g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
            {
                if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
                {
                    if (playerProps.flags & PlayerFlag_Unk11)
                    {
                        if (player->model.stateStep == 0)
                        {
                            player->model.anim.status = g_Player_EquippedWeaponInfo.animAttack - 12;
                            player->model.stateStep++;
                        }
                    }
                    else
                    {
                        if (player->model.stateStep == 0)
                        {
                            player->model.anim.status = g_Player_EquippedWeaponInfo.animAttack;
                            player->model.stateStep++;
                        }
                    }
                }
                else if (playerProps.flags & PlayerFlag_Unk10)
                {
                    if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Chainsaw, AttackInputType_Tap) ||
                        g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
                    {
                        if (player->model.stateStep == 0)
                        {
                            player->model.anim.status = g_Player_EquippedWeaponInfo.animAttack;
                            player->model.stateStep++;
                        }
                    }
                    else if (player->model.stateStep == 0)
                    {
                        player->model.anim.status = ANIM_STATUS(HarryAnim_HandgunAim, false);
                        player->model.stateStep++;
                    }

                    if (SH_AIM_KF_REACHED_P(D_800C44F0[0].field_6) || SH_AIM_KF_REACHED_P(D_800C44F0[5].field_6))
                    {
                        player->model.anim.status      = extra->model.anim.status;
                        player->model.anim.keyframeIdx = extra->model.anim.keyframeIdx;
                        player->model.anim.time         = extra->model.anim.time;
                        player->model.stateStep++;
                    }
                }
                else if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
                {
                    if (g_Player_RockDrill_DirectionAttack == 1)
                    {
                        if (player->model.stateStep == 0)
                        {
                            player->model.anim.status = g_Player_EquippedWeaponInfo.animAttack + 2;
                            player->model.stateStep++;
                        }
                    }
                    else if (g_Player_RockDrill_DirectionAttack == NO_VALUE)
                    {
                        if (player->model.stateStep == 0)
                        {
                            player->model.anim.status = g_Player_EquippedWeaponInfo.animAttack + 4;
                            player->model.stateStep++;
                        }
                    }
                    else
                    {
                        if (player->model.stateStep == 0)
                        {
                            player->model.anim.status = g_Player_EquippedWeaponInfo.animAttack;
                            player->model.stateStep++;
                        }
                    }
                }
                else
                {
                    if (extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk30, true))
                    {
                        player->model.anim.status      = extra->model.anim.status;
                        player->model.anim.keyframeIdx = extra->model.anim.keyframeIdx;
                        player->model.anim.time         = extra->model.anim.time;
                        player->model.stateStep++;
                    }
                    else if (g_Player_IsAttacking || extra->model.anim.status == ANIM_STATUS(HarryAnim_Unk29, true))
                    {
                        if (player->model.stateStep == 0)
                        {
                            player->model.anim.status = g_Player_EquippedWeaponInfo.animAttack - 4;
                            player->model.stateStep++;
                        }
                    }
                    else if (g_Player_IsShooting || extra->model.anim.status == ANIM_STATUS(HarryAnim_HandgunRecoil, true))
                    {
                        if (player->model.stateStep == 0)
                        {
                            player->model.anim.status = g_Player_EquippedWeaponInfo.animAttack;
                            player->model.stateStep++;
                        }
                    }
                }
            }
            else if (player->model.stateStep == 0)
            {
                player->model.anim.status = g_Player_EquippedWeaponInfo.animAttackHold - 1;
                player->model.stateStep++;
            }

            if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) ||
                (WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) != EquippedWeaponId_SteelPipe &&
                 WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) != EquippedWeaponId_Hammer    &&
                 WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) != EquippedWeaponId_RockDrill &&
                 WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) != EquippedWeaponId_Katana))
            {
                if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status) && ANIM_STATUS_IS_ACTIVE(extra->model.anim.status) &&
                    (player->model.anim.status >= ANIM_STATUS(HarryAnim_Unk29, false) || SH_AIM_KF_REACHED_P(D_800C44F0[0].field_6)))
                {
                    if (!g_Player_IsMovingForward)
                    {
                        if (g_Player_IsMovingBackward)
                        {
                            if (playerProps.moveSpeed == Q12(0.0f))
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimWalkBackward;
                            }
                        }
                        else if (g_SysWork.playerWork.extra.state != PlayerState_Combat)
                        {
                            if (!g_Player_IsSteppingRightHold)
                            {
                                if (g_Player_IsSteppingLeftHold)
                                {
                                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimSidestepLeft;
                                }
                            }
                            else
                            {
                                g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimSidestepRight;
                            }
                        }
                    }
                    else
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimWalkForward;
                    }

                    if (g_SysWork.playerWork.extra.lowerBodyState != PlayerLowerBodyState_Attack)
                    {
                        Player_MovementStateReset(player, PlayerLowerBodyState_Aim);
                        break;
                    }
                }
            }
            break;

        case PlayerLowerBodyState_Reload:
            if (player->model.stateStep == 0)
            {
                player->model.anim.status = ANIM_STATUS(HarryAnim_HandgunRecoil, false);
                player->model.stateStep++;
            }

            if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status) && ANIM_STATUS_IS_ACTIVE(extra->model.anim.status) &&
                (player->model.anim.status >= ANIM_STATUS(HarryAnim_Unk29, false) || SH_AIM_KF_REACHED_P(D_800C44F0[0].field_6)))
            {
                if (g_Player_IsMovingForward)
                {
                    g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimWalkForward;
                }
                else if (g_Player_IsMovingBackward)
                {
                    if (playerProps.moveSpeed == Q12(0.0f))
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimWalkBackward;
                    }
                }
                else if (g_SysWork.playerWork.extra.state != PlayerState_Combat)
                {
                    if (g_Player_IsSteppingRightHold)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimSidestepRight;
                    }
                    else if (g_Player_IsSteppingLeftHold)
                    {
                        g_SysWork.playerWork.extra.lowerBodyState = PlayerLowerBodyState_AimSidestepLeft;
                    }
                }

                if (g_SysWork.playerWork.extra.lowerBodyState != PlayerLowerBodyState_Reload)
                {
                    Player_MovementStateReset(player, PlayerLowerBodyState_Aim);
                }
            }
            break;
    }

    func_8007B924(player, extra);
}

void func_8007B924(s_SubCharacter* player, s_PlayerExtra* extra) // 0x8007B924
{
    e_SfxId sfxId;
    s8      pitch0;
    s8      pitch1;

    Player_FootstepSfxGet(D_800C4590.surface.groundType, &sfxId, &pitch0, &pitch1);

    // This entire conditional is the reason why movement stop working when removing this function call.
    if (g_SysWork.playerWork.extra.lowerBodyState != PlayerLowerBodyState_JumpBackward &&
        g_SysWork.playerWork.extra.lowerBodyState != PlayerLowerBodyState_Reload)
    {
        D_800C4550 = playerProps.moveSpeed;
    }

    switch (g_SysWork.playerWork.extra.lowerBodyState)
    {
        case PlayerLowerBodyState_RunForward:
        case PlayerLowerBodyState_RunRight:
        case PlayerLowerBodyState_RunLeft:
#ifdef SH_PC_PORT
        /* Sprinting with a weapon up (alternate cameras only) tires Harry at the
         * same rate as sprinting without one. These three are unused by the
         * original, so classic reaches them never. */
        case PlayerLowerBodyState_Unk22:     /* AimRunForward */
        case PlayerLowerBodyState_AimRunRight:
        case PlayerLowerBodyState_AimRunLeft:
#endif
            if (ANIM_STATUS_IS_ACTIVE(player->model.anim.status) && player->model.anim.status >= ANIM_STATUS(HarryAnim_RunForward, true))
            {
                player->properties.player.exhaustionTimer += g_DeltaTime;
            }
            break;

        case PlayerLowerBodyState_None:
        case PlayerLowerBodyState_RunForwardWallStop:
        case PlayerLowerBodyState_Stumble:
        case PlayerLowerBodyState_RunLeftStumble:
        case PlayerLowerBodyState_RunRightStumble:
        case PlayerLowerBodyState_Aim:
            player->properties.player.exhaustionTimer -= g_DeltaTime * 2;
            break;

        default:
            player->properties.player.exhaustionTimer -= g_DeltaTime;
            break;
    }

    player->properties.player.exhaustionTimer = CLAMP(player->properties.player.exhaustionTimer, Q12(0.0f), Q12(35.0f));

    // Check if player has >=30% or <10% of health to determine exertion level.
    if (player->model.anim.status == ANIM_STATUS(HarryAnim_IdleExhausted, true))
    {
        if (player->properties.player.exhaustionTimer < Q12(10.0f) &&
            player->health >= Q12(30.0f))
        {
            player->model.stateStep = 0;
            player->model.controlState     = 0;
            extra->model.stateStep = 0;
            extra->model.controlState     = 0;
        }
    }

    // Plays movement sounds.
    switch (g_SysWork.playerWork.extra.lowerBodyState)
    {
        case PlayerLowerBodyState_None:
        case PlayerLowerBodyState_Aim:
            // Turn right.
            if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_TurnRight)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_TurnRight, true), player, 204, 200, sfxId, pitch0);
            }
            // Turn left.
            else if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_TurnLeft)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_TurnLeft, true), player, 187, 191, sfxId, pitch0);
            }

            if ((playerProps.flags & PlayerFlag_Moving) &&
                ((player->model.anim.status >= ANIM_STATUS(HarryAnim_Idle, true) &&
                  player->model.anim.status <= ANIM_STATUS(HarryAnim_IdleExhausted, false)) ||
                 player->model.anim.status == ANIM_STATUS(HarryAnim_HandgunAim, true)))
            {
                func_8005DD44(sfxId, &player->position, Q8_CLAMPED(0.095f), pitch0);

                player->properties.player.field_10C                        = pitch0 + 0x10;
                playerProps.flags &= ~PlayerFlag_Moving;
            }

            if (player->model.anim.keyframeIdx == 246 &&
                !(playerProps.flags & PlayerFlag_Unk5))
            {
                func_8005DD44(sfxId, &player->position, Q8(0.5f), pitch1);

                player->properties.player.field_10C                       = pitch1 + 0x20;
                playerProps.flags |= PlayerFlag_Unk5;
            }
            break;

        default:
            break;

        case PlayerLowerBodyState_WalkBackward:
        case PlayerLowerBodyState_AimWalkBackward:
            Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_WalkBackward, true), player, 52, 63, sfxId, pitch0);
            playerProps.flags |= PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_AimWalkForward:
        case PlayerLowerBodyState_WalkForward:
            Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_WalkForward, true), player, 18, 6, sfxId, pitch0);
            playerProps.flags |= PlayerFlag_Moving;
            break;

#ifdef SH_PC_PORT
        /* Aim variants (movement state + PlayerLowerBodyState_Aim). The
         * original has no case for these, so moving while aiming was silent;
         * the alternate cameras now set them (player_control.c ~2560) and the
         * leg anim is the same as the non-aiming state, so the same keyframes
         * apply. Gated on the alternate cameras: classic sets AimSidestep*
         * too, and on PSX that combination genuinely plays no footstep.
         * AimRunForward/AimRunLeft/AimRunRight are unused by the original. */
        case PlayerLowerBodyState_Unk22:     /* AimRunForward  */
        case PlayerLowerBodyState_AimRunRight:
        case PlayerLowerBodyState_AimRunLeft:
        case PlayerLowerBodyState_AimSidestepRight:
        case PlayerLowerBodyState_AimSidestepLeft:
            if (!g_DebugThirdPersonCam) break;
            /* fallthrough to the matching movement case below */
            switch (g_SysWork.playerWork.extra.lowerBodyState)
            {
                case PlayerLowerBodyState_Unk22:
                    if (Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunForward, true), player, 31, 41, sfxId, pitch1))
                        player->properties.player.runStepSfxCount++;
                    break;
                case PlayerLowerBodyState_AimRunRight:
                    if (Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunRight, true), player, 145, 139, sfxId, pitch1))
                        player->properties.player.runStepSfxCount++;
                    break;
                case PlayerLowerBodyState_AimRunLeft:
                    if (Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunLeft, true), player, 131, 125, sfxId, pitch1))
                        player->properties.player.runStepSfxCount++;
                    break;
                case PlayerLowerBodyState_AimSidestepRight:
                    Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_SidestepRight, true), player, 118, 108, sfxId, pitch0);
                    break;
                default:
                    Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_SidestepLeft, true), player, 93, 83, sfxId, pitch0);
                    break;
            }
            playerProps.flags |= PlayerFlag_Moving;
            break;
#endif

        case PlayerLowerBodyState_RunForward:
            if (Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunForward, true), player, 31, 41, sfxId, pitch1))
            {
                player->properties.player.runStepSfxCount++;
            }

            playerProps.flags |= PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_SidestepRight:
            Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_SidestepRight, true), player, 118, 108, sfxId, pitch0);
            playerProps.flags |= PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_SidestepLeft:
            Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_SidestepLeft, true), player, 93, 83, sfxId, pitch0);
            playerProps.flags |= PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_RunRight:
            if (Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunRight, true), player, 145, 139, sfxId, pitch1))
            {
                player->properties.player.runStepSfxCount++;
            }

            playerProps.flags |= PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_RunLeft:
            if (Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunLeft, true), player, 131, 125, sfxId, pitch1))
            {
                player->properties.player.runStepSfxCount++;
            }

            playerProps.flags |= PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_RunForwardWallStop:
            if (playerProps.flags & PlayerFlag_WallStopRight)
            {
                if (player->model.anim.keyframeIdx < 152)
                {
                    Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunForwardWallStopRight, true), player, 151, 154, sfxId, pitch1);
                }
                else
                {
                    Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunForwardWallStopRight, true), player, 156, 154, sfxId, pitch1);
                }
            }
            else
            {
                if (player->model.anim.keyframeIdx < 162)
                {
                    Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunForwardWallStopLeft, true), player, 164, 161, sfxId, pitch1);
                }
                else
                {
                    Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunForwardWallStopLeft, true), player, 164, 166, sfxId, pitch1);
                }
            }

            playerProps.flags &= ~PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_RunLeftWallStop:
            if (player->model.anim.keyframeIdx < 323)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunLeftWallStop, true), player, 322, 324, sfxId, pitch1);
            }
            else
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunLeftWallStop, true), player, 327, 324, sfxId, pitch1);
            }

            playerProps.flags &= ~PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_RunRightWallStop:
            if (player->model.anim.keyframeIdx < 352)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunRightWallStop, true), player, 353, 351, sfxId, pitch1);
            }
            else
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunRightWallStop, true), player, 353, 356, sfxId, pitch1);
            }

            playerProps.flags &= ~PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_Stumble:
            if (player->model.anim.keyframeIdx < 172)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunForwardStumble, true), player, 171, 174, sfxId, pitch1);
            }
            else
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunForwardStumble, true), player, 176, 174, sfxId, pitch1);
            }

            playerProps.flags &= ~PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_RunLeftStumble:
            if (player->model.anim.keyframeIdx < 338)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunLeftStumble, true), player, 337, 341, sfxId, pitch0);
            }
            else if (player->model.anim.keyframeIdx < 344)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunLeftStumble, true), player, 343, 341, sfxId, pitch0);
            }
            else
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunLeftStumble, true), player, 356, 346, sfxId, pitch1);
            }

            playerProps.flags &= ~PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_RunRightStumble:
            if (player->model.anim.keyframeIdx < 367)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunRightStumble, true), player, 366, 370, sfxId, pitch0);
            }
            else if (player->model.anim.keyframeIdx < 373)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunRightStumble, true), player, 372, 370, sfxId, pitch0);
            }
            else
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_RunRightStumble, true), player, 385, 375, sfxId, pitch1);
            }

            playerProps.flags &= ~PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_QuickTurnLeft:
        case PlayerLowerBodyState_AimQuickTurnLeft:
            Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_QuickTurnLeft, true), player, 222, 224, sfxId, pitch0);
            playerProps.flags &= ~PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_QuickTurnRight:
        case PlayerLowerBodyState_AimQuickTurnRight:
            Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_QuickTurnRight, true), player, 209, 211, sfxId, pitch0);
            playerProps.flags &= ~PlayerFlag_Moving;
            break;

        case PlayerLowerBodyState_JumpBackward:
        case PlayerLowerBodyState_Unk31:
            if (player->model.anim.keyframeIdx < 243)
            {
                playerProps.flags &= ~PlayerFlag_Unk5;
            }

            if (player->position.vy == D_800C4590.surface.groundHeight)
            {
                Player_FootstepSfxPlay(ANIM_STATUS(HarryAnim_JumpBackward, true), player, 243, 245, sfxId, pitch1);
            }

            playerProps.flags &= ~PlayerFlag_Moving;
            break;
    }
}

void func_8007C0D8(s_SubCharacter* player, s_PlayerExtra* extra, GsCOORDINATE2* coords) // 0x8007C0D8
{
    s_CollisionSurface coll;
    VECTOR3     offset;
    VECTOR3     sp30; // Q19.12
    VECTOR3     sp40; // Q19.12
    s16         temp_v0;
    q3_12       someAngle;
    s16         temp_s0;
    s32         temp_s0_2;
    s32         temp_s2;
    s32         temp_s2_2;
    s32         temp_s3;
    s32         temp_s3_2;
    s32         temp_v0_3;
    s16         temp_v1;
    s32         posY;
    u32         temp;

    g_Player_PrevPosition = player->position;

    Collision_SurfaceGet(&coll, player->position.vx, player->position.vz);

    temp_s3 = Q12_MULT(player->moveSpeed, Math_Sin(player->headingAngle));
    temp_s2 = Q12_MULT(player->moveSpeed, Math_Cos(player->headingAngle));

    temp_s0 = Math_Cos(ABS(coll.tiltAngleX) >> 3);
    temp_v0 = Math_Cos(ABS(coll.tiltAngleZ) >> 3);

    temp_v1 = Q12_MULT(Q12_MULT(temp_s3, temp_s0), temp_s0);
    someAngle = Q12_MULT(Q12_MULT(temp_s2, temp_v0), temp_v0);

    if (player->moveSpeed >= Q12(0.0f))
    {
        player->moveSpeed = SquareRoot0(SQUARE(temp_v1) + SQUARE(someAngle));
    }
    else
    {
        player->moveSpeed = -SquareRoot0(SQUARE(temp_v1) + SQUARE(someAngle));
    }

    temp_s0_2 = Q12_MULT_PRECISE(player->moveSpeed, g_DeltaTime);

#ifdef SH_PC_PORT
    /* Intended horizontal step this frame, before collision clamps `offset`.
     * The RunForward wall-smack gate compares the realized displacement against
     * half of this. See g_Player_LastMoveStep. */
    g_Player_LastMoveStep = ABS(temp_s0_2);
#endif

    temp_v0_3 = player->headingAngle;
    temp      = temp_s0_2 + SHRT_MAX;
    temp_s2_2 = (temp > (SHRT_MAX * 2)) * 4;
    temp_s3_2 = temp_s2_2 >> 1;

    offset.vx = Q12_MULT_PRECISE((temp_s0_2 >> temp_s3_2), Math_Sin(temp_v0_3) >> temp_s3_2);
    offset.vx <<= temp_s2_2;

    offset.vz = Q12_MULT_PRECISE((temp_s0_2 >> temp_s3_2), Math_Cos(temp_v0_3) >> temp_s3_2);
    offset.vz <<= temp_s2_2;

    offset.vy = Q12_MULT_PRECISE(player->fallSpeed, g_DeltaTime);

    if (g_SavegamePtr->mapIdx == MapIdx_MAP1_S05)
    {
        offset.vx = offset.vx + D_800C45B0.vx;
        sp30.vx = offset.vx;
        offset.vz = offset.vz + D_800C45B0.vz;
        sp30.vz = offset.vz;
    }

#ifdef SH_PC_PORT
    /* Wall collision with debug toggle. With the IPD_COLL_FIELD34_OFS fix,
     * func_8006CC44 inside Collision_WallDetect should now return correct
     * ground heights. Let WallDetect compute its own field_C. */
    {
        if (!g_DebugNoWallCollision) {
            Collision_WallDetect(&D_800C4590, &offset, player);
        } else {
            D_800C4590.offset = offset;
            D_800C4590.surface.groundHeight  = coll.groundHeight;
            D_800C4590.surface.groundType = coll.groundType;
            D_800C4590.surface.tiltAngleZ = 0;
            D_800C4590.surface.tiltAngleX = 0;
            D_800C4590.ceilingHeight = 0xFFFF0000;
        }
    }
#else
    Collision_WallDetect(&D_800C4590, &offset, player);
#endif

#ifdef SH_PC_PORT
    /* WallDetect can leave field_C=0 on PC because IPD sub-collision data
     * isn't always resolved inside it. Collision_SurfaceGet above already found
     * the correct floor height -- use it as the authoritative ground. */
    if (D_800C4590.surface.groundHeight == 0 && coll.groundHeight != 0)
    {
        D_800C4590.surface.groundHeight = coll.groundHeight;
    }

    /* Clamp ground-height delta to prevent fall-through and ceiling-teleport
     * at cell boundaries on PC. At 60fps: Down 2.0 units/frame, Up 1.5
     * (steepest climbable stair). Scaled by deltaTime so 30fps gets 4.0/3.0
     * per frame and matches the same wall-time max climb rate — otherwise
     * stairs walkable at 60fps would block the player at 30fps.
     * Q12(8.0f) is the "no floor found" sentinel from Collision_SurfaceGet — treat
     * it as "keep current floor" so Harry doesn't sink into mesh gaps. */
    {
        q19_12 prevGround = player->properties.player.groundHeight;
        q19_12 newGround  = D_800C4590.surface.groundHeight;
        q19_12 maxDownDelta = TIMESTEP_SCALE_60_FPS(g_DeltaTime, Q12(2.0f));
        q19_12 maxUpDelta   = TIMESTEP_SCALE_60_FPS(g_DeltaTime, Q12(1.5f));

        if (newGround == Q12(8.0f)) {
            D_800C4590.surface.groundHeight = prevGround;
        } else if (newGround < player->position.vy - Q12(2.0f)) {
            extern int g_PhantomRejectCount; g_PhantomRejectCount++;
            /* Phantom floor far ABOVE Harry's feet (-Y is up): a surface 2+ units
             * over his head is not a floor he's standing on. The map2_s00 kitchen
             * spot has one whose ground flips -11840<->0 (~2.9u up) as you cross it;
             * selecting it snaps his ground/Y up and hitches the sprint == invisible
             * wall on flat floor. Compared to his actual Y (not a per-frame delta)
             * so it also catches the 30fps case where the climb limit is looser.
             * Keep the real floor he was already on. */
            D_800C4590.surface.groundHeight = prevGround;
        } else {
            s32 delta = newGround - prevGround;
            if (delta > maxDownDelta) {
                D_800C4590.surface.groundHeight = prevGround + maxDownDelta;
            } else if (delta < -maxUpDelta) {
                D_800C4590.surface.groundHeight = prevGround - maxUpDelta;
            }
        }
    }
#endif

    if (g_SavegamePtr->mapIdx == MapIdx_MAP1_S05)
    {
        if (D_800C45B0.vx != 0 && (DIFF_SIGN(sp30.vx, D_800C4590.offset.vx) || abs(sp30.vx) >= ABS(D_800C4590.offset.vx)))
        {
            sp40.vx = sp30.vx - D_800C4590.offset.vx;
        }
        else
        {
            sp40.vx = Q12(0.0f);
        }

        if (D_800C45B0.vz != 0 && (DIFF_SIGN(sp30.vz, D_800C4590.offset.vz) || abs(sp30.vz) >= ABS(D_800C4590.offset.vz)))
        {
            sp40.vz = sp30.vz - D_800C4590.offset.vz;
        }
        else
        {
            sp40.vz = Q12(0.0f);
        }

        g_MapOverlayHdr.func_158(-sp40.vx, -sp40.vz);
    }

    player->position.vx += D_800C4590.offset.vx;
    player->position.vy += D_800C4590.offset.vy;
    player->position.vz += D_800C4590.offset.vz;

    if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_RunForward ||
        g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_RunRight ||
        g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_RunLeft)
    {
        player->properties.player.runDistance += SquareRoot0(SQUARE(D_800C4590.offset.vx) +
                                                                SQUARE(D_800C4590.offset.vy) +
                                                                SQUARE(D_800C4590.offset.vz));
    }
    else
    {
        player->properties.player.runDistance = 0;
    }

#ifdef SH_PC_PORT
    /* Results-screen totals for the frames the PC shim owned. Horizontal only and
     * clamped exactly as Player_LowerBodyUpdate does, so a run mixing both paths
     * still sums to the same numbers the classic camera reports. */
    if (!g_PcNativeDistAccrued)
    {
        s32 step = SquareRoot0(SQUARE(D_800C4590.offset.vx) + SQUARE(D_800C4590.offset.vz));

        if (g_Player_IsRunning)
        {
            g_SavegamePtr->runDistance += step;
            g_SavegamePtr->runDistance  = CLAMP(g_SavegamePtr->runDistance, 1, Q12(1000000.0f));
        }
        else
        {
            g_SavegamePtr->walkDistance += step;
            g_SavegamePtr->walkDistance  = CLAMP(g_SavegamePtr->walkDistance, 1, Q12(1000000.0f));
        }
    }
    g_PcNativeDistAccrued = 0;
#endif

    if (g_SavegamePtr->mapIdx == MapIdx_MAP1_S00 && g_SavegamePtr->mapRoomIdx == 13)
    {
        D_800C4590.surface.groundHeight = 0;
    }

    if (D_800C4590.surface.groundType == 0)
    {
        D_800C4590.surface.groundHeight = player->properties.player.groundHeight;
    }

    if (player->position.vy > D_800C4590.surface.groundHeight)
    {
#ifdef SH_PC_PORT
        if (!g_DebugNoFloorCollision) {
#endif
        player->position.vy = D_800C4590.surface.groundHeight;
        player->fallSpeed   = Q12(0.0f);
#ifdef SH_PC_PORT
        }
#endif
    }

    someAngle = Q12_ANGLE_NORM_U(ratan2(player->position.vx - g_Player_PrevPosition.vx, player->position.vz - g_Player_PrevPosition.vz) + Q12_ANGLE(360.0f));

    if (!(g_SysWork.playerWork.extra.state >= PlayerState_FallForward && g_SysWork.playerWork.extra.state < PlayerState_KickEnemy))
    {
        if (!g_Player_IsInWalkToRunTransition
#ifdef SH_PC_PORT
            /* Don't trigger fall detection when the collision system has no
             * valid ground data (field_14==0). On PC, this happens frequently
             * because IPD ground type isn't always resolved. Triggering a fall
             * with unreliable data causes Harry to clip through the floor. */
            && D_800C4590.surface.groundType != 0
#endif
        )
        {
            posY = player->position.vy;
            if ((D_800C4590.surface.groundHeight - posY) >= Q12(0.65f))
            {
                if (ABS_DIFF(player->rotation.vy, someAngle) >= Q12_ANGLE(90.0f) &&
                    ABS_DIFF(player->rotation.vy, someAngle) <  Q12_ANGLE(270.0f))
                {
                    if (g_SysWork.playerWork.extra.lowerBodyState != PlayerLowerBodyState_JumpBackward)
                    {
                        Player_ExtraStateSet(player, extra, PlayerState_FallBackward);
                    }
                }
                else
                {
                    Player_ExtraStateSet(player, extra, PlayerState_FallForward);
                }

                g_SysWork.playerCombat.isAiming = false;
            }
        }
    }

    player->properties.player.groundHeight = D_800C4590.surface.groundHeight;
    coords->coord.t[0]                        = Q12_TO_Q8(player->position.vx);
    coords->coord.t[1]                        = Q12_TO_Q8(player->position.vy);
    coords->coord.t[2]                        = Q12_TO_Q8(player->position.vz);
}

void Player_ReceiveDamage(s_SubCharacter* player, s_PlayerExtra* extra) // 0x8007C800
{
    q3_12 headingAngle;
    q4_12 enemyRotY;
    s32   i;
    s32   sfxId;
    s32   angleState;

#ifdef SH_PC_PORT
    /* Trace the damage pipeline whenever attackReceived is set. Lets us
     * verify the AS-HIT-PROX → vanilla state-machine path actually runs
     * through to Player_ExtraStateSet. Logged once per (attackReceived,
     * state) edge so we don't spam the log. */
    {
        static s8  s_prevAttack = -2;
        static s32 s_prevState  = -1;
        s32 curState = (s32)g_SysWork.playerWork.extra.state;
        if (player->attackReceived != s_prevAttack || curState != s_prevState) {
            if (player->attackReceived != NO_VALUE) {
            }
            s_prevAttack = player->attackReceived;
            s_prevState  = curState;
        }
    }
#endif

    // Set damage SFX according to something.
    sfxId = Sfx_Unk1326;
    if (player->attackReceived != NO_VALUE)
    {
        switch (D_800AD4C8[player->attackReceived].field_11)
        {
            case 2:
                sfxId = Sfx_Unk1327;
                break;

            case 4:
                sfxId = Sfx_Unk1328;
                break;

            case 5:
                sfxId = Sfx_Unk1329;
                break;

            case 0:
                break;
        }
    }

    if (g_Player_DisableControl || g_Player_DisableDamage)
    {
        player->damage.amount = Q12(0.0f);
        return;
    }

    switch (g_SysWork.playerWork.extra.state)
    {
#ifdef SH_PC_PORT
        /* PC: don't suppress damage anim for FallForward/FallBackward when
         * the attack is an active bite (Unk68/Unk69). The PSX-vanilla case
         * break here was preventing visible reactions during AS combat at
         * the cafe — Harry frequently gets stuck in FallBackward (state=4)
         * after the AS-window cutscene transition, and the AS keeps biting
         * but the player sees no anim because this case `break`s out of the
         * switch before reaching the case-69 angleState calculation. HP is
         * still deducted at line 7763, but the user perceives "AS doesn't
         * damage me." Letting bite attacks fall through into the default
         * case lets DamageTorsoX play, providing the visual reaction the
         * vanilla code intended. Other "during-fall" attacks (DamageThrown
         * etc.) keep the original PSX behavior. */
        case PlayerState_FallForward:
        case PlayerState_FallBackward:
            if (player->attackReceived >= 68 && player->attackReceived < 70) {
                goto pc_default_damage_path;
            }
            break;
        case PlayerState_EnemyReleasePinnedFront:
        case PlayerState_EnemyReleasePinnedBack:
        case PlayerState_DamageThrownFront:
        case PlayerState_DamageThrownBack:
        case PlayerState_GetUpFront:
        case PlayerState_GetUpBack:
            break;
#else
        case PlayerState_FallForward:
        case PlayerState_FallBackward:
        case PlayerState_EnemyReleasePinnedFront:
        case PlayerState_EnemyReleasePinnedBack:
        case PlayerState_DamageThrownFront:
        case PlayerState_DamageThrownBack:
        case PlayerState_GetUpFront:
        case PlayerState_GetUpBack:
            break;
#endif

        case PlayerState_Death:
        case PlayerState_InstantDeath:
            return;

        // Grab states.
        case PlayerState_EnemyGrabTorsoFront:
        case PlayerState_EnemyGrabTorsoBack:
        case PlayerState_EnemyGrabLegsFront:
        case PlayerState_EnemyGrabLegsBack:
        case PlayerState_EnemyGrabNeckFront:
        case PlayerState_EnemyGrabNeckBack:
        case PlayerState_EnemyGrabPinnedFront:
        case PlayerState_EnemyGrabPinnedBack:
        case PlayerState_OnFloorFront:
        case PlayerState_OnFloorBehind:
            // Related to enemy grabbing.
            if (player->damage.amount != Q12(0.0f) && !(playerProps.flags & PlayerFlag_DamageReceived))
            {
                playerProps.flags |= PlayerFlag_DamageReceived;
                func_8005DC1C(sfxId, &player->position, Q8(1.0f / 8.0f), 0);
                player->properties.player.field_10C = 64;
            }

            if (player->damage.amount == Q12(0.0f))
            {
                playerProps.flags &= ~PlayerFlag_DamageReceived;
            }

            func_80089494();
            break;

        case PlayerState_Unk7:
        case PlayerState_EnemyReleaseUpperFront:
        case PlayerState_Unk17:
        case PlayerState_Unk18:
        case PlayerState_DamageHead:
        case PlayerState_EnemyReleaseUpperBack:
        case PlayerState_EnemyReleaseLowerFront:
        case PlayerState_EnemyReleaseLowerBack:
        case PlayerState_DamageTorsoBack:
        case PlayerState_DamageTorsoFront:
        case PlayerState_DamageTorsoRight:
        case PlayerState_DamageTorsoLeft:
        case PlayerState_DamageFeetFront:
        case PlayerState_DamageFeetBack:
        case PlayerState_Unk35:
        case PlayerState_EnemyGrabPinnedFrontStart:
        case PlayerState_EnemyGrabPinnedBackStart:
            player->damage.position.vz = Q12(0.0f);
            player->damage.position.vy = Q12(0.0f);
            player->damage.position.vx = Q12(0.0f);

            if (player->attackReceived == 47)
            {
                g_SysWork.playerWork.player.collision.cylinder.field_2 = Q12(0.0f);
                Player_ExtraStateSet(player, extra, PlayerState_InstantDeath);
                return;
            }

            if (player->attackReceived >= 68 &&
                player->attackReceived <  70)
            {
                player->damage.amount = Q12(0.0f);
            }
            break;

        default:
#ifdef SH_PC_PORT
        pc_default_damage_path:
#endif
            if (g_Player_IsInWalkToRunTransition)
            {
                D_800C4560 = player->attackReceived;
                return;
            }

            if (D_800C4560 != NO_VALUE)
            {
                player->attackReceived = D_800C4560;
                D_800C4560 = NO_VALUE;
            }

            if (player->attackReceived <= 0)
            {
                break;
            }

            g_SysWork.targetNpcIdx                  = NO_VALUE;
            g_SysWork.playerCombat.weaponAttack = (g_SavegamePtr->equippedWeapon == InvItemId_Unequipped) ? NO_VALUE : (g_SavegamePtr->equippedWeapon - InvItemId_KitchenKnife);

            if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap))
            {
                func_8004C564(2, 3);
            }

            if (g_SysWork.playerWork.extra.state >= PlayerState_FallForward &&
                g_SysWork.playerWork.extra.state <  PlayerState_Unk7)
            {
                g_SysWork.playerWork.player.collision.box.top   = Q12(-1.6f);
                g_SysWork.playerWork.player.collision.box.bottom   = Q12(0.0f);
                g_SysWork.playerWork.player.collision.box.offsetY   = Q12(-1.1f);
                g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
                g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
                g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
                g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);
            }

            enemyRotY = g_SysWork.npcs[player->field_40].rotation.vy;
            if (player->attackReceived >= 64 && player->attackReceived < 66)
            {
                enemyRotY -= Q12_ANGLE(90.0f);
            }
            else if (player->attackReceived == 69)
            {
                enemyRotY = Q12_ANGLE(90.0f);
            }
            else if (player->attackReceived == 68)
            {
                enemyRotY = player->damage.position.vy;
            }

            enemyRotY = Q12_ANGLE_NORM_U((enemyRotY - player->rotation.vy) + Q12_ANGLE(360.0f));

            switch (player->attackReceived)
            {
                case 67:
                    Player_ExtraStateSet(player, extra, PlayerState_Unk7);
                    break;

                case 63:
                    playerProps.moveSpeed = Q12(1.5f);
                    Math_ShortestAngleGet(player->rotation.vy, g_SysWork.npcs[0].rotation.vy, &headingAngle);
                    g_Player_HeadingAngle = headingAngle;

                    if (enemyRotY >= Q12_ANGLE(90.0f) && enemyRotY < Q12_ANGLE(270.0f))
                    {
                        Player_ExtraStateSet(player, extra, PlayerState_DamageThrownFront);
                    }
                    else
                    {
                        Player_ExtraStateSet(player, extra, PlayerState_DamageThrownBack);
                    }
                    break;

                case 60:
                case 62:
                    player->damage.amount = Q12(10.0f);
                    Player_ExtraStateSet(player, extra, PlayerState_DamageHead);
                    break;

                case 41:
                case 42:
                    Player_ExtraStateSet(player, extra, PlayerState_DamageHead);
                    break;

                case 49: // Leg grab.
                case 54: // Romper grab.
                case 56: // Torso grab.
                case 66:
#ifdef SH_PC_PORT
                    /* A console-SPAWNed or pool-placed monster can land a grab
                     * in a map that never hosts it, and field_38 only carries
                     * the grab/release rows its OWN natives need. With no row,
                     * func_8007FB94 leaves controlState at 0 and D_800AF220
                     * stale, so the release state waits on a keyframe from an
                     * unrelated animation and the player is held for the rest of
                     * the session. Substitute the ordinary torso reaction — or
                     * drop the hit when the map cannot animate that either. */
                    {
                        int isFrontal = enemyRotY >= Q12_ANGLE(90.0f) &&
                                        enemyRotY <  Q12_ANGLE(270.0f);

                        if (!Pc_GrabGuard_GrabIsPlayable(player->attackReceived, isFrontal))
                        {
                            SH_DBG("[GRABGUARD] attack %d (%s) has no reaction rows in this map — no grab",
                                   player->attackReceived, isFrontal ? "front" : "back");

                            if (Pc_GrabGuard_DamageFallbackIsPlayable(isFrontal))
                            {
                                Player_ExtraStateSet(player, extra,
                                                     isFrontal ? PlayerState_DamageTorsoFront
                                                               : PlayerState_DamageTorsoBack);
                            }

                            player->attackReceived = NO_VALUE;
                            break;
                        }
                    }
#endif
                    if (enemyRotY >= Q12_ANGLE(90.0f) &&
                        enemyRotY <  Q12_ANGLE(270.0f))
                    {
                        g_SysWork.npcIdxs[0] = player->field_40;

                        switch (player->attackReceived)
                        {
                            case 54:
                                Player_ExtraStateSet(player, extra, PlayerState_EnemyGrabPinnedFrontStart);
                                break;

                            case 45:
                            case 56:
                                Player_ExtraStateSet(player, extra, PlayerState_EnemyGrabTorsoFront);
                                break;

                            case 49:
                                Player_ExtraStateSet(player, extra, PlayerState_EnemyGrabLegsFront);
                                break;

                            case 66:
                                Player_ExtraStateSet(player, extra, PlayerState_EnemyGrabNeckFront);
                                break;

                        }
                    }
                    else
                    {
                        g_SysWork.npcIdxs[1] = player->field_40;

                        switch (player->attackReceived)
                        {
                            case 54:
                                Player_ExtraStateSet(player, extra, PlayerState_EnemyGrabPinnedBackStart);
                                break;

                            case 45:
                            case 56:
                                Player_ExtraStateSet(player, extra, PlayerState_EnemyGrabTorsoBack);
                                break;

                            case 49:
                                Player_ExtraStateSet(player, extra, PlayerState_EnemyGrabLegsBack);
                                break;

                            case 66:
                                Player_ExtraStateSet(player, extra, PlayerState_EnemyGrabNeckBack);
                                break;
                        }
                    }
                    break;

                case 47:
                    player->health        = NO_VALUE;
                    player->collision.cylinder.field_2 = Q12(0.0f);
                    Player_ExtraStateSet(player, extra, PlayerState_InstantDeath);
                    return;

                case 69:
                    playerProps.moveSpeed = Q12(1.6f);
                    Math_ShortestAngleGet(player->rotation.vy, Q12_ANGLE(90.0f), &headingAngle);
                    g_Player_HeadingAngle = headingAngle;

                case 68:
                    if (player->attackReceived != 69)
                    {
                        playerProps.moveSpeed = Q12(4.0f);
                        Math_ShortestAngleGet(player->rotation.vy, (s16)player->damage.position.vy, &headingAngle);
                        g_Player_HeadingAngle = headingAngle;
                    }

                case 40:
                case 43:
                case 44:
                case 45:
                case 46:
                case 48:
                case 50:
                case 52:
                case 57:
                case 58:
                case 59:
                case 61:
                case 64:
                case 65:
                    // Left harm animation.
                    if (enemyRotY >= Q12_ANGLE(45.0f) && enemyRotY < Q12_ANGLE(135.0f))
                    {
                        angleState = PlayerState_DamageTorsoLeft;
                    }
                    // Front harm animation.
                    else if (enemyRotY >= Q12_ANGLE(135.0f) && enemyRotY < Q12_ANGLE(225.0f))
                    {
                        angleState = PlayerState_DamageTorsoFront;
                    }
                    // Right harm animation.
                    else if (enemyRotY >= Q12_ANGLE(225.0f) && enemyRotY < Q12_ANGLE(315.0f))
                    {
                        angleState = PlayerState_DamageTorsoRight;
                    }
                    // Back harm animation.
                    else
                    {
                        angleState = PlayerState_DamageTorsoBack;
                    }

                    Player_ExtraStateSet(player, extra, angleState);
                    break;

                case 53:
                    if (enemyRotY < Q12_ANGLE(179.95f))
                    {
                        angleState = PlayerState_DamageFeetFront;
                    }
                    else
                    {
                        angleState = PlayerState_DamageFeetBack;
                    }

                    Player_ExtraStateSet(player, extra, angleState);
                    break;
            }

            if ((u32)g_SysWork.playerWork.extra.state >= PlayerState_FallForward)
            {
                player->properties.player.afkTimer                     = Q12(0.0f);
                player->properties.player.field_F4                        = 0;
                playerProps.flags &= ~PlayerFlag_Unk12;
                g_SysWork.playerCombat.isAiming                   = false;
                playerProps.flags &= ~PlayerFlag_Unk9;
                player->field_44.field_0                                     = NO_VALUE;
            }
            break;
    }

    if (g_SysWork.playerWork.extra.state == PlayerState_Death)
    {
        Chara_DamageClear(player);
        return;
    }

    if (player->damage.amount != Q12(0.0f))
    {
#ifdef SH_PC_PORT
        /* god mode (`god` console cmd): absorb the hit before it reaches HP. The
         * flinch/SFX below still fire so a landed hit still reads, but health is
         * never reduced. */
        {
            extern int g_PcGodMode;
            if (g_PcGodMode)
                player->damage.amount = Q12(0.0f);
        }
#endif
        playerProps.flags &= ~PlayerFlag_Unk2;
        if (!(playerProps.flags & PlayerFlag_DamageReceived))
        {
            func_8005DC1C(sfxId, &player->position, Q8(1.0f / 8.0f), 0);
            playerProps.flags |= PlayerFlag_DamageReceived;
            player->properties.player.field_10C = 0x40;
        }

        if (g_SavegamePtr->mapIdx == MapIdx_MAP0_S00)
        {
            player->health -= player->damage.amount * 2;
        }
        else
        {
            switch (g_SavegamePtr->gameDifficulty)
            {
                case GameDifficulty_Easy:
                    player->damage.amount = (player->damage.amount * 3) >> 2; // `/ 4`.
                    break;

                case GameDifficulty_Hard:
                    player->damage.amount = (player->damage.amount * 6) >> 2; // `/ 4`.
                    break;
            }

            player->health -= player->damage.amount;
        }

        if (player->health < Q12(0.0f))
        {
            player->health = NO_VALUE;
            g_Player_IsDead  = true;
        }

#ifdef SH_PC_PORT
        /* Ragdoll push: the knockback, damage and attacker are only valid
         * here, before the hit-reaction states clear them. */
        {
            extern void Pc_SkinChara_NoteHit(const VECTOR3* knock, const VECTOR3* from, s32 amount);
            Pc_SkinChara_NoteHit(&player->damage.position,
                                 (player->field_40 >= 0 && player->field_40 < NPC_COUNT_MAX) ?
                                     &g_SysWork.npcs[player->field_40].position : NULL,
                                 player->damage.amount);
        }
#endif

#ifdef SH_PC_PORT
        /* Randomizer score penalty: the damage actually deducted, after the
         * difficulty scaling above. No-op unless a run is live. */
        {
            extern void Pc_Rando_OnDamageTaken(s32 amount);
            Pc_Rando_OnDamageTaken(player->damage.amount);
        }
#endif

        func_800893D0(player->damage.amount);
        player->damage.amount = Q12(0.0f);
    }

    if (player->health <= Q12(0.0f) && g_SysWork.playerWork.extra.state != PlayerState_Death &&
        g_SysWork.playerWork.extra.state != PlayerState_Unk36 && g_SysWork.playerWork.extra.state != PlayerState_EnemyGrabPinnedFront &&
        g_SysWork.playerWork.extra.state != PlayerState_EnemyGrabPinnedBack && g_SysWork.playerWork.extra.state != PlayerState_OnFloorFront &&
        g_SysWork.playerWork.extra.state != PlayerState_OnFloorBehind && !g_Player_IsInWalkToRunTransition)
    {
        player->field_40                     = NO_VALUE;
        g_SavegamePtr->healthSaturation = Q12(0.0f);

        for (i = 0; i < 4; i++)
        {
            g_SysWork.npcIdxs[i] = NO_VALUE;
        }

        if (player->attackReceived == 66)
        {
            Player_ExtraStateSet(player, extra, PlayerState_Unk36);
        }
        else
        {
            Player_ExtraStateSet(player, extra, PlayerState_Death);
        }
    }
}

void func_8007D090(s_SubCharacter* player, s_PlayerExtra* extra, GsCOORDINATE2* coords) // 0x8007D090
{
    #define FLEX_ROT_X_RANGE Q12_ANGLE(56.25f)
    #define FLEX_ROT_Y_RANGE Q12_ANGLE(33.75f)

    q19_12 flexRotStep;
    s32    temp_v0;
    q19_12 flexRotMax;
    q19_12 var_a2;
    s32    var_a3;
    q19_12 var_v1;

    switch (g_SysWork.playerWork.extra.state)
    {
        case PlayerState_Combat:
            switch (g_SysWork.playerCombat.weaponAttack)
            {
                case WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap):
                    var_a2 = 20;
                    var_a3 = 2;
                    break;

                case WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap):
                    var_a2 = 18;
                    var_a3 = 6;
                    break;

                case WEAPON_ATTACK(EquippedWeaponId_Shotgun, AttackInputType_Tap):
                    var_a2 = 26;
                    var_a3 = 3;
                    break;

                case WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap):
                    var_a2 = 30;
                    var_a3 = 0;
                    break;

                default:
                    var_a2 = 12;
                    var_a3 = 6;
                    break;
            }

            if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_Reload ||
                g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
            {
                g_Player_FlexRotationX = Q12_ANGLE(0.0f);
                g_Player_FlexRotationY = Q12_ANGLE(0.0f);
            }
            else
            {
                g_Player_FlexRotationX = playerProps.field_122 - Q12_ANGLE(90.0f);

                if (ABS(player->angleToTarget - player->rotation.vy) > Q12_ANGLE(180.0f))
                {
                    if (player->angleToTarget > player->rotation.vy)
                    {
                        g_Player_FlexRotationY = -Q12_ANGLE_NORM_U((player->rotation.vy + Q12_ANGLE(360.0f)) - player->angleToTarget);
                    }
                    else
                    {
                        g_Player_FlexRotationY = Q12_ANGLE_NORM_U((player->angleToTarget + Q12_ANGLE(360.0f)) - player->rotation.vy);
                    }
                }
                else
                {
                    g_Player_FlexRotationY = player->angleToTarget - player->rotation.vy;
                }

                if (player->properties.player.field_100 != 0 || g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimStartTargetLock ||
                    g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_AimTargetLockSwitch)
                {
                    if (playerProps.flags & PlayerFlag_Unk8)
                    {
                        var_v1 = Q12_ANGLE(0.0f);
                    }
                    else
                    {
                        var_v1 = var_a3;
                    }

                    if (player->properties.player.field_F4 != 0)
                    {
                        flexRotStep = player->properties.player.field_F4 - g_Player_FlexRotationX;
                        if (g_Player_FlexRotationX < player->properties.player.field_F4)
                        {
                            flexRotMax = player->properties.player.field_100 * TIMESTEP_SCALE_30_FPS(g_DeltaTime, var_a2 + player->properties.player.field_100);
                            if (flexRotMax < flexRotStep)
                            {
                                g_Player_FlexRotationX = player->properties.player.field_F4 - flexRotMax;
                            }
                        }
                        else
                        {
                            flexRotMax = -(player->properties.player.field_100 * TIMESTEP_SCALE_30_FPS(g_DeltaTime, var_a2 + player->properties.player.field_100));
                            if (flexRotStep < flexRotMax)
                            {
                                g_Player_FlexRotationX = player->properties.player.field_F4 - flexRotMax;
                            }
                        }
                    }
                    else
                    {
                        if (player->properties.player.field_100 < var_v1)
                        {
                            g_Player_FlexRotationY = Q12_ANGLE(0.0f);
                            g_Player_FlexRotationX = Q12_ANGLE(0.0f);
                        }
                        else
                        {
                            temp_v0     = player->properties.player.field_100 + 1;
                            flexRotStep = temp_v0 - var_v1;
                            flexRotMax  = Q12_ANGLE(0.4f);
                            flexRotMax  = flexRotStep * TIMESTEP_SCALE_30_FPS(g_DeltaTime, var_a2 + ((flexRotStep * 2) + flexRotMax));

                            // Clamp X-axis flex angle.
                            if (g_Player_FlexRotationX > Q12_ANGLE(0.0f))
                            {
                                if (flexRotMax < g_Player_FlexRotationX)
                                {
                                    g_Player_FlexRotationX = flexRotMax;
                                }
                            }
                            else if (g_Player_FlexRotationX < Q12_ANGLE(0.0f))
                            {
                                if (g_Player_FlexRotationX < -flexRotMax)
                                {
                                    g_Player_FlexRotationX = -flexRotMax;
                                }
                            }

                            // Clamp Y-axis flex angle.
                            if (g_Player_FlexRotationY > Q12_ANGLE(0.0f))
                            {
                                if (flexRotMax < g_Player_FlexRotationY)
                                {
                                    g_Player_FlexRotationY = flexRotMax;
                                }
                            }
                            else if (g_Player_FlexRotationY < Q12_ANGLE(0.0f))
                            {
                                if (g_Player_FlexRotationY < -flexRotMax)
                                {
                                    g_Player_FlexRotationY = -flexRotMax;
                                }
                            }
                        }
                    }
                }

                g_Player_FlexRotationX = CLAMP(g_Player_FlexRotationX, -FLEX_ROT_X_RANGE, FLEX_ROT_X_RANGE);
                g_Player_FlexRotationY = CLAMP(g_Player_FlexRotationY, -FLEX_ROT_Y_RANGE, FLEX_ROT_Y_RANGE);

                // Apply flex rotation to torso and arms.
                func_80044F14(&coords[HarryBone_Torso], Q12_ANGLE(0.0f), g_Player_FlexRotationX >> 1, g_Player_FlexRotationY);
#ifdef SH_PC_PORT
                /* COMPOSE the upper-arm elevation onto the animated arm pose rather
                 * than OVERWRITING it. Math_RotMatrixZ replaces the bone's whole
                 * local rotation with a pure Z-rotation; on PSX the upper-arm's
                 * animated local rotation is ~identity (the arm pose lives on the
                 * shoulder/forearm) so overwrite == compose, but on our reformatted
                 * anim data the upper arm CARRIES the pose, so overwriting reverts
                 * it toward bind -> the arms snap out into a T-pose. func_80044F14
                 * with rotZ builds the identical Z matrix (Math_RotMatrixZxyNeg
                 * reduces to it when rotX=rotY=0) but MulMatrix-composes it,
                 * preserving the anim's gun-forward pose and adding the elevation. */
                func_80044F14(&coords[HarryBone_LeftUpperArm],  g_Player_FlexRotationX >> 1, Q12_ANGLE(0.0f), Q12_ANGLE(0.0f));
                func_80044F14(&coords[HarryBone_RightUpperArm], g_Player_FlexRotationX >> 1, Q12_ANGLE(0.0f), Q12_ANGLE(0.0f));
#else
                Math_RotMatrixZ(g_Player_FlexRotationX >> 1, &coords[HarryBone_LeftUpperArm].coord);
                Math_RotMatrixZ(g_Player_FlexRotationX >> 1, &coords[HarryBone_RightUpperArm].coord);
#endif
            }
            break;

        case PlayerState_None:
            // Pre-modulate X-axis flex angle.
            if (g_Player_FlexRotationX > Q12_ANGLE(0.0f))
            {
                g_Player_FlexRotationX -= Q12_ANGLE(2.9f);
            }
            else if (g_Player_FlexRotationX < Q12_ANGLE(0.0f))
            {
                g_Player_FlexRotationX += Q12_ANGLE(2.9f);
            }

            flexRotStep = TIMESTEP_SCALE_30_FPS(g_DeltaTime, Q12_ANGLE(2.15f));

            // Modulate X-axis flex angle.
            if (g_Player_FlexRotationX > Q12_ANGLE(0.0f))
            {
                g_Player_FlexRotationX -= flexRotStep;
                if (g_Player_FlexRotationX < Q12_ANGLE(0.0f))
                {
                    g_Player_FlexRotationX = Q12_ANGLE(0.0f);
                }
            }
            else if (g_Player_FlexRotationX < Q12_ANGLE(0.0f))
            {
                g_Player_FlexRotationX += flexRotStep;
                if (g_Player_FlexRotationX > Q12_ANGLE(0.0f))
                {
                    g_Player_FlexRotationX = Q12_ANGLE(0.0f);
                }
            }

            // Modulate Y-axis flex angle.
            if (g_Player_FlexRotationY > Q12_ANGLE(0.0f))
            {
                g_Player_FlexRotationY -= flexRotStep;
                if (g_Player_FlexRotationY < Q12_ANGLE(0.0f))
                {
                    g_Player_FlexRotationY = Q12_ANGLE(0.0f);
                }
            }
            else if (g_Player_FlexRotationY < Q12_ANGLE(0.0f))
            {
                g_Player_FlexRotationY += flexRotStep;
                if (g_Player_FlexRotationY > Q12_ANGLE(0.0f))
                {
                    g_Player_FlexRotationY = Q12_ANGLE(0.0f);
                }
            }

            // Apply flex rotation to torso and arms.
            func_80044F14(&coords[HarryBone_Torso], Q12_ANGLE(0.0f), g_Player_FlexRotationX >> 1, g_Player_FlexRotationY);
#ifdef SH_PC_PORT
            /* Compose (not overwrite) the upper-arm rotation -- see the Combat case
             * above. Here flex decays to 0 in the None state, so this is a no-op on
             * the arms while walking; overwriting would T-pose them every frame. */
            func_80044F14(&coords[HarryBone_LeftUpperArm],  g_Player_FlexRotationX >> 1, Q12_ANGLE(0.0f), Q12_ANGLE(0.0f));
            func_80044F14(&coords[HarryBone_RightUpperArm], g_Player_FlexRotationX >> 1, Q12_ANGLE(0.0f), Q12_ANGLE(0.0f));
#else
            Math_RotMatrixZ(g_Player_FlexRotationX >> 1, &coords[HarryBone_LeftUpperArm].coord);
            Math_RotMatrixZ(g_Player_FlexRotationX >> 1, &coords[HarryBone_RightUpperArm].coord);
#endif
            break;

        case PlayerState_Unk180:
            if (g_Player_FlexRotationY != Q12_ANGLE(0.0f))
            {
                func_80044F14(&coords[HarryBone_Torso], Q12_ANGLE(0.0f), Q12_ANGLE(0.0f),  Q12_ANGLE(16.9f));
                func_80044F14(&coords[HarryBone_Head],  Q12_ANGLE(0.0f), Q12_ANGLE(28.2f), Q12_ANGLE(19.7f));
            }
            break;

        default:
            if (g_SysWork.playerWork.extra.state >= PlayerState_Unk52 &&
                g_SysWork.playerWork.extra.state <  PlayerState_Unk59)
            {
                func_80044F14(&coords[HarryBone_Head], Q12_ANGLE(0.0f), Q12_ANGLE(0.0f), g_Player_FlexRotationY);
            }
            else
            {
                g_Player_FlexRotationY = Q12_ANGLE(0.0f);
                g_Player_FlexRotationX = Q12_ANGLE(0.0f);
            }
            break;
    }

#ifdef SH_PC_PORT
    if (Pc_MatchArmWeight() > 0 && g_SysWork.playerWork.extra.state < PlayerState_Unk58)
    {
        Pc_MatchArmPose();
    }
#else
    if (g_SysWork.enablePlayerMatchAnim && g_SysWork.playerWork.extra.state < PlayerState_Unk58)
    {
        func_80044F14(&g_SysWork.playerBoneCoords[HarryBone_RightUpperArm], Q12_ANGLE(0.0f),   Q12_ANGLE(63.3f), Q12_ANGLE(-8.8f));
        func_80044F14(&g_SysWork.playerBoneCoords[HarryBone_RightForearm],  Q12_ANGLE(-14.1f), Q12_ANGLE(22.5f), Q12_ANGLE(-30.8f));
        func_80044F14(&g_SysWork.playerBoneCoords[HarryBone_RightHand],     Q12_ANGLE(13.2f),  Q12_ANGLE(0.0f),  Q12_ANGLE(0.0f));
    }
#endif
}

void Player_FlexRotationYReset(void) // 0x8007D6E0
{
    g_Player_FlexRotationY = Q12_ANGLE(0.1f);
}

s32 func_8007D6F0(s_SubCharacter* player, s_800C45C8* arg1) // 0x8007D6F0
{
    s_RayTrace rays[2];
    VECTOR3   vecs[4];
    bool      ret[2];
    s32       temp_lo;
    s32       temp_s0;
    s32       temp_s1;
    s32       temp_s3;
    s32       temp_s4;
    s32       temp_s5;
    q3_12     angle;
    q4_12     angleDelta;

    temp_s0  = playerProps.moveSpeed >> 3;
    temp_s0 += Q12(0.75f);
    temp_s1  = Q12(-0.6f);
    temp_s1 -= playerProps.moveSpeed >> 4;

    temp_s4 = Q12_MULT(Math_Cos(player->headingAngle), Q12(0.2f)); // Maybe meters?
    temp_s3 = Q12_MULT(Math_Sin(player->headingAngle), Q12(0.2f)); // Maybe meters?
    temp_s5 = Q12_MULT(temp_s0, Math_Sin(player->headingAngle));
    temp_lo = Q12_MULT(temp_s0, Math_Cos(player->headingAngle));

    temp_s1 -= Q12(0.4f);

    vecs[0].vy = player->position.vy + temp_s1;
    vecs[0].vx = (player->position.vx + temp_s4) + temp_s5;

    vecs[0].vz = (player->position.vz - temp_s3) + temp_lo;
    vecs[2].vy = player->position.vy - Q12(0.4f);
    vecs[2].vx = player->position.vx + temp_s4;
    vecs[2].vz = player->position.vz - temp_s3;

    /* Merge mis-mapped the fork's Ray_LineCheck (0x8006D90C, two-point world line
     * check) to Ray_LosHitCheck (0x8006DB3C, point+delta). vecs[0]/vecs[1] are
     * absolute points, not deltas — Ray_TraceQuery is the correct 0x8006D90C match. */
    ret[0] = Ray_TraceQuery(&rays[0], &vecs[2], &vecs[0]);

    if (ret[0])
    {
        vecs[1].vy = vecs[0].vy;
        vecs[1].vx = (player->position.vx - temp_s4) + temp_s5;
        vecs[1].vz = (player->position.vz + temp_s3) + temp_lo;
        vecs[3].vy = vecs[2].vy;
        vecs[3].vx = player->position.vx - temp_s4;
        vecs[3].vz = player->position.vz + temp_s3;

        ret[1] = Ray_TraceQuery(&rays[1], &vecs[3], &vecs[1]);

        if (ret[1])
        {
            arg1->field_14 = (rays[0].hitDistance + rays[1].hitDistance) >> 1;
            arg1->groundType  = rays[0].groundType;

            angle      = Q12_ANGLE_NORM_U(((rays[0].field_1C + rays[1].field_1C) >> 1) + Q12_ANGLE(360.0f));
            angleDelta = ABS_DIFF(angle, player->headingAngle);

#ifdef SH_PC_PORT
            g_Player_WallRayHitDist      = arg1->field_14;
            g_Player_WallRayAngleDelta   = angleDelta;
            g_Player_WallRayGroundHeight = rays[0].groundHeight;
#endif

            if (angleDelta > Q12_ANGLE(160.0f) && angleDelta < Q12_ANGLE(200.0f))
            {
                if ((player->position.vy - Q12(1.3f)) < rays[0].groundHeight || rays[0].groundType == 0 || rays[0].groundType == 12)
                {
                    if ((player->position.vy - Q12(0.3f)) >= rays[0].groundHeight)
                    {
                        return PlayerLowerBodyState_RunForward;
                    }
                }
                else
                {
                    return PlayerLowerBodyState_WalkForward;
                }
            }
        }
    }

    return PlayerLowerBodyState_None;
}

void Player_CombatUpdate(s_SubCharacter* player, GsCOORDINATE2* coord) // 0x8007D970
{
    VECTOR                sp20; // Q19.12
    VECTOR                sp30; // Q19.12
    VECTOR                sp40; // Q19.12
    MATRIX                sp50;
    VECTOR                sp70; // Q23.8
    VECTOR                sp80; // Q23.8
    SVECTOR               sp90;
    DVECTOR               unkRot;
    s32                   temp_s0;
    q23_8                 temp_v0_5;
    q23_8                 temp_v0_6;
    q3_12                 unkAngle;
    VECTOR*               vec;  // Q19.12
    VECTOR*               vec2; // Q19.12
    VECTOR*               vec3; // Q19.12
    s_Model*              model;
    static s32            __pad_bss_800C44D8[2];
    static VECTOR3        D_800C44E0;
    static s32            __pad_bss_800C44EC;

    #define playerExtra  g_SysWork.playerWork.extra
    #define playerCombat g_SysWork.playerCombat

    model = &playerExtra.model;

    if (playerExtra.lowerBodyState < PlayerLowerBodyState_Aim)
    {
        vec     = &playerCombat.attackPosition;
        vec->vx = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightFoot].workm.t[0]);
        vec->vy = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightFoot].workm.t[1]);
        vec->vz = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightFoot].workm.t[2]);
    }
    else
    {
        switch (playerCombat.weaponAttack)
        {
            case NO_VALUE:
            case 8:
            case 9:
                vec2     = &playerCombat.attackPosition;
                vec2->vx = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightFoot].workm.t[0]);
                vec2->vy = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightFoot].workm.t[1]);
                vec2->vz = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightFoot].workm.t[2]);
                break;

            default:
                vec3     = &playerCombat.attackPosition;
                vec3->vx = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightHand].workm.t[0]);
                vec3->vy = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightHand].workm.t[1]);
                vec3->vz = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightHand].workm.t[2]);
                break;
        }
    }

    if (playerProps.gasWeaponPowerTimer != Q12(0.0f))
    {
        g_SysWork.timer_2C++;

        if (playerProps.moveSpeed >= Q12(3.1739f) ||
            (g_SysWork.timer_2C & (1 << 0)))
        {
            func_8006342C(g_SavegamePtr->equippedWeapon - InvItemId_KitchenKnife,
                          Q12_ANGLE(0.0f), Q12_ANGLE(0.0f), coord);
        }
    }
    if (!(playerExtra.state >= PlayerState_Unk7 && playerExtra.state < PlayerState_Unk51) &&
        ((playerExtra.state >= PlayerState_None && playerExtra.state < PlayerState_Idle) ||
        playerExtra.state == PlayerState_KickEnemy ||
        playerExtra.state == PlayerState_StompEnemy))
    {
        if (playerCombat.weaponAttack >= EquippedWeaponId_Handgun &&
            playerExtra.lowerBodyState >= PlayerLowerBodyState_Aim)
        {
            if (playerExtra.state == PlayerState_Combat && g_Player_TargetNpcIdx != NO_VALUE)
            {
                unkRot.vx = ratan2((g_SysWork.npcs[g_Player_TargetNpcIdx].position.vx + g_SysWork.npcs[g_Player_TargetNpcIdx].collision.shapeOffsets.box.vx) - playerCombat.attackPosition.vx,
                                 (g_SysWork.npcs[g_Player_TargetNpcIdx].position.vz + g_SysWork.npcs[g_Player_TargetNpcIdx].collision.shapeOffsets.box.vz) - playerCombat.attackPosition.vz);
            }
            else
            {
                // @hack Required for match.
                do { player->angleToTarget = player->rotation.vy; } while (false);

                unkRot.vx = player->angleToTarget;
            }

            unkRot.vy  = playerProps.field_122;
            unkAngle = unkRot.vy;
            if (unkAngle >= Q12_ANGLE(33.75f))
            {
                if (unkAngle > Q12_ANGLE(146.25f))
                {
                    unkAngle = Q12_ANGLE(146.25f);
                }
            }
            else
            {
                unkAngle = Q12_ANGLE(33.75f);
            }

#ifdef SH_PC_PORT
            /* Free-aim (OTS/TPS): override the auto-target/facing aim with the
             * CAMERA RAY so the bullet + muzzle particle go where the reticle
             * (screen center = camera forward) points. Raycast from the camera eye
             * along its forward; the hit point (or a far point if nothing is hit)
             * is the aim target, and we aim Harry's hand AT it (converges past the
             * OTS shoulder offset). Forcing D_800C4554/D_800C4556=NO_VALUE makes the
             * damage dispatch (~9337) use these unkRot angles instead of a lock;
             * field_122 keeps the upper-body aim pose pitch in sync. Ranged only
             * (the enclosing branch already gates weaponAttack>=Handgun). */
            if (g_DebugThirdPersonCam)
            {
                extern VECTOR3 g_TpsCamPos;
                extern VECTOR3 g_TpsCamFwd;
                extern s32     g_TpsCamPitch;
                s_RayTrace _tr;
                VECTOR3    _off, _P;
                VECTOR3*   _hand = &playerCombat.attackPosition;
                s32        _pitch;
                #define SH_AIM_RANGE Q12(60.0f)
                _off.vx = (s32)(((s64)g_TpsCamFwd.vx * SH_AIM_RANGE) >> 12);
                _off.vy = (s32)(((s64)g_TpsCamFwd.vy * SH_AIM_RANGE) >> 12);
                _off.vz = (s32)(((s64)g_TpsCamFwd.vz * SH_AIM_RANGE) >> 12);
                #undef SH_AIM_RANGE
                if (Ray_CharaTraceQuery(&_tr, &g_TpsCamPos, &_off, player))
                {
                    _P = _tr.target;
                }
                else
                {
                    /* No enemy on the camera ray (free-aim / no monsters around):
                     * aim at the ACTUAL surface the reticle is over, not a fixed
                     * 60-units-ahead point. The bullet fires from the hand (below
                     * the camera), so aiming at a fixed distance makes it converge
                     * ONLY at that distance and land off the reticle everywhere
                     * else — below it for the common closer-than-60u surfaces,
                     * and the error grows with the distance mismatch. Ray_TraceQuery
                     * fills _wtr.target with the world hit point, or (on a miss)
                     * with the endpoint, so it is always the correct aim point. */
                    s_RayTrace _wtr;
                    VECTOR3    _end;
                    _end.vx = g_TpsCamPos.vx + _off.vx;
                    _end.vy = g_TpsCamPos.vy + _off.vy;
                    _end.vz = g_TpsCamPos.vz + _off.vz;
                    Ray_TraceQuery(&_wtr, &g_TpsCamPos, &_end);
                    _P = _wtr.target;
                }
                /* Aim assist: if the reticle is over (mouse) or near (controller
                 * auto-aim) an enemy's body, redirect the aim point onto the
                 * enemy's axis so the bullet hits anywhere on the body, not just
                 * the narrow collision strip the raw screen-center ray needs. */
                /* Not in first person: FPS is meant to be raw manual aim down the
                 * view ray, so the body-snap/auto-aim would fight the player. */
                if (g_PcConfig.aimAssist && !g_PcFpsCam)
                {
                    extern s32 Pc_AimAssistFind(const VECTOR3*, const VECTOR3*, s32, VECTOR3*);
                    VECTOR3 _aim;
                    if (Pc_AimAssistFind(&g_TpsCamPos, &g_TpsCamFwd, Q12(60.0f), &_aim) != NO_VALUE)
                    {
                        _P = _aim;
                    }
                }
                /* Yaw: heading from the hand to the aim point (matches the engine's
                 * ratan2(dx,dz) heading convention used just above). */
                unkRot.vx = ratan2(_P.vx - _hand->vx, _P.vz - _hand->vz);
                /* Pitch: aim from the HAND to the camera-ray hit point P so the
                 * bullet (and muzzle particle) actually go THROUGH the reticle. The
                 * camera sits above/behind the hand, so using the camera's own pitch
                 * makes shots under/overshoot the target (bullets missed an enemy
                 * the reticle was dead-on). The old reason for using camera pitch
                 * (arms thrown over the head) is gone — the aim pose no longer
                 * rotates the arms, only the torso leans. Convention: 90 = level,
                 * <90 = down, >90 = up; horiz>0 keeps ratan2 in the 0..180 range. */
                {
                    s32 _dx6   = (_P.vx - _hand->vx) >> 6;
                    s32 _dz6   = (_P.vz - _hand->vz) >> 6;
                    s32 _dy6   = (_P.vy - _hand->vy) >> 6;
                    s32 _horiz = SquareRoot0((u32)(SQUARE(_dx6) + SQUARE(_dz6)));
                    _pitch = (_horiz != 0 || _dy6 != 0) ? ratan2(_horiz, _dy6)
                                                        : Q12_ANGLE(90.0f);
                }
                /* DAMAGE pitch stays unclamped, like the PSX lock path (its
                 * D_800C4554 pitch reaches the dispatch raw; only the particle
                 * angle is clamped). Clamping the damage ray to 56.25 deg from
                 * level made point-blank shots at low enemies (dogs/crawlers)
                 * pass over their collision band with the reticle dead-on. */
                unkRot.vy = _pitch;
                if (_pitch < Q12_ANGLE(33.75f))  _pitch = Q12_ANGLE(33.75f);
                if (_pitch > Q12_ANGLE(146.25f)) _pitch = Q12_ANGLE(146.25f);
                unkAngle              = _pitch;
                playerProps.field_122 = _pitch;
                g_PcFreeAimPitch      = _pitch;
                (void)g_TpsCamPitch;
                D_800C4554 = NO_VALUE;
                D_800C4556 = NO_VALUE;
            }
#endif

            if (player->field_44.field_0 > 0)
            {
                func_8006342C(playerCombat.weaponAttack, unkAngle, unkRot.vx, coord);
            }
        }
        else
        {
            switch (playerCombat.weaponAttack)
            {
                case NO_VALUE:
                case EquippedWeaponId_Kick:
                case EquippedWeaponId_Stomp:
                    Math_SetSVectorFast(&sp90, 0, 60, 134);
                    Vw_CoordHierarchyMatrixCompute(&coord[17], &sp50);
                    break;

                default:
                    if (playerExtra.lowerBodyState < PlayerLowerBodyState_Aim)
                    {
                        Math_SetSVectorFast(&sp90, 0, 60, 134);
                        Vw_CoordHierarchyMatrixCompute(&coord[17], &sp50);
                    }
                    else
                    {
                        switch (WEAPON_ATTACK_ID_GET(playerCombat.weaponAttack))
                        {
                            case EquippedWeaponId_KitchenKnife:
                                Math_SetSVectorFastSum(&sp90, Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0xF),
                                                        -FP_MULTIPLY(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x4B, Q12_SHIFT - 1),
                                                         Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x4B) >> 1);
                                break;

                            case EquippedWeaponId_SteelPipe:
                                Math_SetSVectorFastSum(&sp90, Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0xF),
                                                        -(Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0xE1) >> 1),
                                                         FP_MULTIPLY(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x2D, Q12_SHIFT - 2));
                                break;

                            case EquippedWeaponId_Chainsaw:
                                Math_SetSVectorFastSum(&sp90, Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0xF) >> 1,
                                                        -(Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x87) >> 1),
                                                         (Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x1EF) >> 1));
                                break;

                            case EquippedWeaponId_RockDrill:
                                Math_SetSVectorFastSum(&sp90, 0,
                                                        -(Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x2D)),
                                                         FP_MULTIPLY(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x2D, Q12_SHIFT - 2));
                                break;

                            case EquippedWeaponId_Axe:
                                Math_SetSVectorFastSum(&sp90, 0,
                                                        -(Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x2C1) >> 1),
                                                         Q12_MULT((u32)D_800AD4C8[playerCombat.weaponAttack].field_0, 0xC3));
                                break;

                            case EquippedWeaponId_Hammer:
                                Math_SetSVectorFastSum(&sp90, (Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0xF) >> 1),
                                                        -(Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x69)),
                                                         Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x13B) >> 1);
                                break;

                            case EquippedWeaponId_Katana:
                                Math_SetSVectorFastSum(&sp90, (Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0xF) >> 1),
                                                        -(Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0x13B) >> 1),
                                                         Q12_MULT(D_800AD4C8[playerCombat.weaponAttack].field_0, 0xF));
                                break;
                        }

                        Vw_CoordHierarchyMatrixCompute(&coord[10], &sp50);
                    }
                    break;
            }

            gte_SetRotMatrix(&sp50);
            gte_SetTransMatrix(&sp50);
            gte_ldv0(&sp90);
            gte_rt();
            gte_stlvnl(&sp70);

            temp_v0_5 = Q12_TO_Q8(playerCombat.attackPosition.vx) - sp70.vx;
            temp_v0_6 = Q12_TO_Q8(playerCombat.attackPosition.vz) - sp70.vz;
            temp_s0   = SquareRoot0(SQUARE(temp_v0_5) + SQUARE(temp_v0_6));

            unkRot.vx = ratan2(sp70.vx - Q12_TO_Q8(playerCombat.attackPosition.vx),
                               sp70.vz - Q12_TO_Q8(playerCombat.attackPosition.vz));
            unkRot.vy = ratan2(temp_s0, sp70.vy - Q12_TO_Q8(playerCombat.attackPosition.vy));
        }

        if (playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap) &&
            playerCombat.isAiming &&
            model->anim.status >= ANIM_STATUS(HarryAnim_HandgunAim, true) && model->anim.keyframeIdx >= 574)
        {
            if (playerExtra.state < PlayerState_Idle)
            {
                if (playerExtra.state == PlayerState_None && g_SysWork.targetNpcIdx != NO_VALUE)
                {
                    g_SysWork.targetNpcIdx = NO_VALUE;
                }

                Math_SetSVectorFast(&sp90, 0, -39, 87);
                sp90.vz = 87;

                Vw_CoordHierarchyMatrixCompute(&coord[10], &sp50);
                gte_SetRotMatrix(&sp50);
                gte_SetTransMatrix(&sp50);
                gte_ldv0(&sp90);
                gte_rt();
                gte_stlvnl(&sp80);

                sp20.vx = Q8_TO_Q12(sp80.vx);
                sp20.vy = Q8_TO_Q12(sp80.vy);
                sp20.vz = Q8_TO_Q12(sp80.vz);

                if (g_GameWork.config.extraAutoAiming)
                {
                    unkRot.vx = player->angleToTarget;
                }

                g_MapOverlayHdr.particleHyperBlasterBeamDraw(&sp20, &unkRot.vx, &unkRot.vy);
            }
        }

        if (playerExtra.state < PlayerState_Idle)
        {
            if ((playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_Chainsaw, AttackInputType_Tap) &&
                 model->anim.keyframeIdx >= 572 && model->anim.keyframeIdx < 584) ||
                (playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap) &&
                 player->model.anim.keyframeIdx >= 577 && model->anim.keyframeIdx < 583))
            {
                Math_SetSVectorFast(&sp90, 0, 0, 0);
                Vw_CoordHierarchyMatrixCompute(&coord[10], &sp50);
                gte_SetRotMatrix(&sp50);
                gte_SetTransMatrix(&sp50);
                gte_ldv0(&sp90);
                gte_rt();
                gte_stlvnl(&sp80);

                Math_SetSVectorFast(&sp90, 0, 0, 0);
                sp30.vx = Q8_TO_Q12(sp80.vx);
                sp30.vy = Q8_TO_Q12(sp80.vy);
                sp30.vz = Q8_TO_Q12(sp80.vz);

                Vw_CoordHierarchyMatrixCompute(&coord[6], &sp50);
                gte_SetRotMatrix(&sp50);
                gte_SetTransMatrix(&sp50);
                gte_ldv0(&sp90);
                gte_rt();
                gte_stlvnl(&sp80);

                sp40.vx = Q8_TO_Q12(sp80.vx);
                sp40.vy = Q8_TO_Q12(sp80.vy);
                sp40.vz = Q8_TO_Q12(sp80.vz);
                g_MapOverlayHdr.particleBeamDraw(&sp30, &sp40);
            }
        }

        if (playerExtra.upperBodyState != PlayerUpperBodyState_AimStop)
        {
#ifdef SH_PC_PORT
            extern int g_SH_PostFireTrace;
            if (player->field_44.field_0 > 0) {
                g_SH_PostFireTrace = 8;
            }
#endif
            if (playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
            {
                if (D_800C4554 != NO_VALUE || D_800C4556 != D_800C4554)
                {
                    func_8008A0E4(player->field_44.field_0, playerCombat.weaponAttack, player, &D_800C44E0, &g_SysWork.npcs[0], D_800C4556, D_800C4554);
                }
                else
                {
                    func_8008A0E4(player->field_44.field_0, playerCombat.weaponAttack, player, &D_800C44E0, &g_SysWork.npcs[0], unkRot.vx, unkRot.vy);
                }
            }
            else
            {
                func_8008A0E4(player->field_44.field_0, playerCombat.weaponAttack, player, &playerCombat.attackPosition, &g_SysWork.npcs[0], unkRot.vx, unkRot.vy);
            }
            D_800C42D2 = unkRot.vx;
            D_800C42D0 = unkRot.vy;
        }
    }

    D_800C44E0 = playerCombat.attackPosition;

    #undef playerExtra
    #undef playerCombat
}

void Game_SavegameResetPlayer(void) // 0x8007E530
{
    #define DEFAULT_INV_SLOT_COUNT 8

    s32 i;

    g_SavegamePtr->inventorySlotCount = DEFAULT_INV_SLOT_COUNT;

    for (i = 0; i < INV_ITEM_COUNT_MAX; i++)
    {
        g_SavegamePtr->items[i].id_0    = NO_VALUE;
        g_SavegamePtr->items[i].count_1 = 0;
    }

    g_SavegamePtr->playerHealth      = Q12(100.0f);
    g_SavegamePtr->field_A0              = 0;
    g_SavegamePtr->equippedWeapon     = InvItemId_Unequipped;
    g_SavegamePtr->healthSaturation  = Q12(0.0f);
    g_SavegamePtr->gameplayTimer     = Q12(0.0f);
    g_SavegamePtr->runDistance       = Q12(0.0f);
    g_SavegamePtr->walkDistance      = Q12(0.0f);
    g_SavegamePtr->pickedUpItemCount = 0;
    g_SavegamePtr->clearGameCount    = 0;
    g_SavegamePtr->add290Hours     = 0;

    #undef DEFAULT_INV_SLOT_COUNT
}

void Game_PlayerInfoInit(void) // 0x8007E5AC
{
    s32      i;
    u32      itemGroupId;
    s_Model* model;
    s_Model* extraModel;

    SysWork_SavegameReadPlayer();

    g_SysWork.playerWork.player.model.charaId  = Chara_Harry;
    g_SysWork.playerWork.extra.model.charaId = Chara_Harry;
    g_SysWork.playerWork.player.collision.cylinder.radius  = Q12(0.3f);
    g_SysWork.playerWork.player.collision.cylinder.field_2   = Q12(0.23f);

    extraModel = &g_SysWork.playerWork.player.model;
    model      = &g_SysWork.playerWork.extra.model;

    g_SysWork.enablePlayerMatchAnim = false;
#ifdef SH_PC_PORT
    {
        extern void Pc_Match_Reset(void);
        Pc_Match_Reset();
    }
#endif

    extraModel->anim.flags |= AnimFlag_Unlocked | AnimFlag_Visible;
    model->anim.flags      |= AnimFlag_Unlocked | AnimFlag_Visible;

    g_SysWork.playerWork.player.collision.state = 3;
    g_Inventory_EquippedItem                    = g_SavegamePtr->equippedWeapon;

    itemGroupId = INV_ITEM_GROUP(g_SavegamePtr->equippedWeapon);

    // Check the bound before reading an item: reserve ammo may be absent.
    i = INV_ITEM_COUNT_MAX;
    if (itemGroupId == InvItemGroup_MeleeWeapons || itemGroupId == InvItemGroup_GunWeapons)
    {
        for (i = 0; i < INV_ITEM_COUNT_MAX && g_SavegamePtr->items[i].id_0 != g_SavegamePtr->equippedWeapon; i++);
    }

    // Assign the saved weapon only if it exists in the inventory.
    if (i < INV_ITEM_COUNT_MAX)
    {
        g_SysWork.playerCombat.weaponAttack        = g_SavegamePtr->equippedWeapon + InvItemId_KitchenKnife;
        g_SysWork.playerCombat.currentWeaponAmmo  = g_SavegamePtr->items[i].count_1;
        g_SysWork.playerCombat.weaponInventoryIdx = i;

        if (itemGroupId == InvItemGroup_MeleeWeapons)
        {
            g_SysWork.playerCombat.totalWeaponAmmo = 0;
        }
        else
        {
            for (i = 0;
                 i < INV_ITEM_COUNT_MAX && g_SavegamePtr->items[i].id_0 != (g_SavegamePtr->equippedWeapon + InvItemId_HealthDrink);
                 i++);

            if (i == INV_ITEM_COUNT_MAX)
            {
                g_SysWork.playerCombat.totalWeaponAmmo = 0;
            }
            else
            {
                g_SysWork.playerCombat.totalWeaponAmmo = (s8)g_SavegamePtr->items[i].count_1;
            }
        }
    }
    else
    {
        if (itemGroupId == InvItemGroup_MeleeWeapons || itemGroupId == InvItemGroup_GunWeapons)
        {
            // A missing saved weapon must not leave an invalid inventory index.
            g_SavegamePtr->equippedWeapon = InvItemId_Unequipped;
            g_Inventory_EquippedItem      = InvItemId_Unequipped;
        }

        g_SysWork.playerCombat.weaponAttack        = NO_VALUE;
        g_SysWork.playerCombat.currentWeaponAmmo  = 0;
        g_SysWork.playerCombat.totalWeaponAmmo    = 0;
        g_SysWork.playerCombat.weaponInventoryIdx = NO_VALUE;
    }

    g_SysWork.playerCombat.isAiming = false;
    g_Player_GrabReleaseInputTimer        = Q12(0.0f);
    D_800C4588                            = 0;
    D_800C457C                            = 0;
    g_Player_DisableControl               = false;

    switch (g_SavegamePtr->gameDifficulty)
    {
        case GameDifficulty_Easy:
            D_800C45EC = Q12(5.0f);
            break;

        case GameDifficulty_Normal:
            D_800C45EC = Q12(2.5f);
            break;

        case GameDifficulty_Hard:
            D_800C45EC = Q12(1.8f);
            break;
    }

    g_Player_LastWeaponSelected = NO_VALUE;
    g_GameWork.mapAnimIdx   = NO_VALUE;

    g_SavegamePtr->inventorySlotCount       = CLAMP(g_SavegamePtr->inventorySlotCount, INV_ITEM_COUNT_MAX / 5, INV_ITEM_COUNT_MAX);
    g_SysWork.playerWork.player.health = CLAMP(g_SysWork.playerWork.player.health, 1, Q12(100.0f));
}

void func_8007E860(void) // 0x8007E860
{
    s32 i;
    s32 startIdx;

    for (i = 0; i < 8; i++)
    {
        startIdx                            = 92;
        HARRY_BASE_ANIM_INFOS[startIdx + i] = g_MapOverlayHdr.harryMapAnimInfos[i + 16];
    }
}

void func_8007E8C0(void) // 0x8007E8C0
{
    s32             i;
    s_AnimInfo*     animInfos;
    s_SubCharacter* chara;

    chara     = &g_SysWork.playerWork.player;
    animInfos = g_MapOverlayHdr.harryMapAnimInfos;

    for (i = 76; animInfos->playbackFunc != NULL; i++, animInfos++)
    {
        HARRY_BASE_ANIM_INFOS[i] = g_MapOverlayHdr.harryMapAnimInfos[i - 76];
    }

    if (g_SavegamePtr->mapIdx == MapIdx_MAP0_S01)
    {
        g_SysWork.enablePlayerMatchAnim = false;
    }

    chara->properties.player.exhaustionTimer      = Q12(0.0f);
    g_SysWork.playerWork.player.collision.box.top   = Q12(-1.6f);
    g_SysWork.playerWork.player.collision.box.bottom   = Q12(0.0f);
    g_SysWork.playerWork.player.collision.box.offsetY   = Q12(-1.1f);
    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
    g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
    g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
    g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);
    chara->collision.cylinder.radius                            = Q12(0.3f);
    chara->collision.cylinder.field_2                             = Q12(0.23f);
    g_GameWork.mapAnimIdx                           = NO_VALUE;

    func_8007E9C4();
}

void func_8007E9C4(void) // 0x8007E9C4
{
    s_SubCharacter* chara;

    chara = &g_SysWork.playerWork.player;

    g_Player_IsInWalkToRunTransition                         = false;
    g_SysWork.playerWork.extra.state               = PlayerState_None;
    g_SysWork.playerWork.extra.upperBodyState      = PlayerUpperBodyState_None;
    g_SysWork.playerWork.extra.lowerBodyState      = PlayerLowerBodyState_None;
    g_SysWork.playerWork.extra.model.stateStep    = 0;
    g_SysWork.playerWork.extra.model.controlState = 0;

    chara->model.stateStep            = 0;
    chara->model.controlState         = 0;
    g_SysWork.playerStopFlags        = PlayerStopFlag_None;
    g_Player_FlexRotationY                = Q12_ANGLE(0.0f);
    g_Player_FlexRotationX                = Q12_ANGLE(0.0f);
    D_800C4560                            = NO_VALUE;
    g_SysWork.playerCombat.isAiming = false;

    func_8004C564(0, NO_VALUE);

    chara->angleToTarget         = Q12_ANGLE(90.0f);
    g_Player_IsDead         = false;
    g_Player_DisableDamage  = false;
    g_Player_HasActionInput = false;
    g_Player_HasMoveInput   = false;
    g_Player_IsShooting     = false;
    g_Player_IsAttacking    = false;

    chara->properties.player.afkTimer      = Q12(0.0f);
    chara->properties.player.field_F4         = 0;
    chara->properties.player.runStepSfxCount      = Q12(0.0f);
    chara->properties.player.field_100        = 0;
    chara->properties.player.field_104        = 0;
    chara->properties.player.runDistance     = Q12(0.0f);
    chara->properties.player.timer_110        = 0;
    chara->properties.player.flags        = 0;
    chara->properties.player.moveSpeed = 0;

    Chara_DamageClear(chara);

    g_Player_IsHoldAttack       = false;
    chara->flags            &= ~CharaFlag_Unk4;
    g_Player_PrevPosition       = chara->position;
    g_SysWork.targetNpcIdx = NO_VALUE;
    chara->field_40             = NO_VALUE;
    chara->attackReceived    = NO_VALUE;

    g_SysWork.npcIdxs[3] = NO_VALUE;
    g_SysWork.npcIdxs[2] = NO_VALUE;
    g_SysWork.npcIdxs[1] = NO_VALUE;
    g_SysWork.npcIdxs[0] = NO_VALUE;
    chara->collision.cylinder.field_2   = Q12(0.23f);

    g_Player_IsAiming            = false;
    g_Player_IsRunning           = false;
    g_Player_IsMovingBackward    = false;
    g_Player_IsMovingForward     = false;
    g_Player_IsSteppingRightTap  = false;
    g_Player_IsSteppingRightHold = false;
    g_Player_IsTurningRight      = false;
    g_Player_IsSteppingLeftTap   = false;
    g_Player_IsSteppingLeftHold  = false;
    g_Player_IsTurningLeft       = false;
}

void GameFs_PlayerMapAnimLoad(s32 mapIdx) // 0x8007EB64
{
    #define BASE_FILE_IDX FILE_ANIM_HB_M0S00_ANM

    if (g_GameWork.mapAnimIdx != mapIdx ||
        mapIdx == (FILE_ANIM_HB_M6S04_ANM - BASE_FILE_IDX) ||
        mapIdx == (FILE_ANIM_HB_M7S01_ANM - BASE_FILE_IDX) ||
        mapIdx == (FILE_ANIM_HB_M7S02_ANM - BASE_FILE_IDX))
    {
        g_GameWork.mapAnimIdx = mapIdx;
        Fs_QueueStartRead(BASE_FILE_IDX + mapIdx, FS_BUFFER_4);
    }

#ifdef SH_PC_PORT
        /* Per-map g_MapHeaderTable_38 fix. Only 7 of 43 maps define their own
         * g_MapHeaderTable_38; the other 36 map DLLs reference it without
         * defining it, so the linker resolves their header's field_38 to the
         * statically-linked map0_s00 copy — giving those maps map0's death/grab/
         * getup keyframe ranges against their own anim file, so Harry "shakes"
         * through those animations. The correct per-map table lives inside the
         * map's overlay binary (VIN/MAP*.BIN), just loaded into g_OvlDynamic:
         * the overlay is PSX-layout, so its header's field_38 (PSX offset 0x38)
         * holds the PSX pointer to that map's real table. Drain so the overlay
         * (queued earlier in GameBoot_MapLoad) and this anim file are in memory,
         * then redirect field_38 to the overlay's table. The DLL header may be
         * read-only, so patch a writable copy and repoint g_pMapOverlayHeader.
         *
         * This block deliberately sits OUTSIDE the mapAnimIdx-changed guard:
         * the DLL loader resets g_pMapOverlayHeader to the fresh UNPATCHED
         * header on every map (re)load, so any load where the anim idx is
         * unchanged (death retry / reload inside the same map) used to skip
         * the re-patch and leave field_38 on map0_s00's linked table — whose
         * missing rows made scripted poses no-ops (the KeyOfWoodman pickup
         * freeze: state 59's 0x12C row exists only in the map's own table).
         * Re-derive the patch on every call; it is idempotent. */
        {
            extern void Fs_QueueWaitForEmpty(void);
            extern void* g_OvlDynamic;
            extern s_MapOverlayHdr* g_pMapOverlayHeader;
            static s_MapOverlayHdr s_patchedMapHeader;

            Fs_QueueWaitForEmpty();

            if (g_pMapOverlayHeader != NULL && g_OvlDynamic != NULL) {
                /* PSX-layout overlay header: byte 0x38 holds the harryMapAnimInfos
                 * pointer and byte 0x3C holds g_MapHeaderTable_38 (verified vs
                 * configs/USA/maps/sym.*.txt — e.g. map1_s00 g_MapHeaderTable_38
                 * = 0x800DA61C, which is the 0x3C field). g_OvlDynamic loads at
                 * the overlay's link base (USA 0x800C9578), so PSX_ADDR converts
                 * the stored pointer directly. */
                u32 psxField38 = *(u32*)((u8*)g_OvlDynamic + 0x3C);
                /* EUR overlays are linked for base 0x800CB370, JAP Rev 0 for
                 * 0x800CBAA8 and Rev 1/2 for 0x800CBBD0, but all load at
                 * the US base 0x800C9578 —
                 * rebase overlay-internal pointers by the link delta or they
                 * resolve past the real table. */
                if (g_GameRegion == Region_EUR && psxField38 >= 0x800CB370u) {
                    psxField38 -= 0x800CB370u - 0x800C9578u;
                }
                else if (g_GameRegion == Region_JPN && psxField38 >= PcPort_GetJpnOverlayLinkBase()) {
                    psxField38 -= PcPort_GetJpnOverlayLinkBase() - 0x800C9578u;
                }
                else if (g_GameRegion == Region_USA) {
                    /* A REBUILT USA disc (Brazilian re-translation) relinks each
                     * overlay to a per-map base BELOW 0x800C9578; the same delta
                     * shifts both the message table (0x34) and this field_38
                     * pointer. Detect the current overlay's base the way the
                     * message path does and rebase — vanilla / in-place (Spanish)
                     * discs detect 0x800C9578, so the delta is 0 and this is a
                     * no-op. Without it, field_38 resolves into garbage on a
                     * rebuilt disc and Harry's map anim table is corrupt. */
                    extern unsigned int Pc_UsaOverlayLinkBase(const void* ovl, int mapIdx);
                    psxField38 += 0x800C9578u - Pc_UsaOverlayLinkBase(g_OvlDynamic, mapIdx);
                }
                if (psxField38 >= 0x80000000u && psxField38 < 0x80200000u) {
                    s_patchedMapHeader            = *g_pMapOverlayHeader;
                    s_patchedMapHeader.field_38   = (s_UnkStruct3_Mo*)PSX_ADDR(psxField38);
                    g_pMapOverlayHeader           = &s_patchedMapHeader;
                }
            }
        }
#endif

    #undef BASE_FILE_IDX
}

void GameFs_WeaponInfoUpdate(void) // 0x8007EBBC
{
    s32 relAnimInfoIdx;
    s32 relKeyframeIdx;
    s32 i;

    relAnimInfoIdx = 0;
    relKeyframeIdx = 0;

    g_SysWork.targetNpcIdx = NO_VALUE;

    switch (g_SysWork.playerCombat.weaponAttack)
    {
        case NO_VALUE:
            g_Player_EquippedWeaponInfo = D_800AFBF4[0];
            return;

        case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Tap):
            relAnimInfoIdx                                    = 30;
            relKeyframeIdx                                    = 15;
            g_Player_EquippedWeaponInfo                       = D_800AFBF4[1];
            g_SysWork.playerWork.player.collision.box.field_8 = -0x1030;
            break;

        default:
            return;

        case WEAPON_ATTACK(EquippedWeaponId_Axe, AttackInputType_Tap):
            relAnimInfoIdx                                    = 0;
            relKeyframeIdx                                    = 0;
            g_Player_EquippedWeaponInfo                       = D_800AFBF4[3];
            g_SysWork.playerWork.player.collision.box.field_8 = -0xFD0;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_SteelPipe, AttackInputType_Tap):
        case WEAPON_ATTACK(EquippedWeaponId_Hammer, AttackInputType_Tap):
            g_Player_EquippedWeaponInfo = D_800AFBF4[2];
            switch (g_SysWork.playerCombat.weaponAttack)
            {
                case WEAPON_ATTACK(EquippedWeaponId_Hammer, AttackInputType_Tap):
                    relAnimInfoIdx = 10;
                    relKeyframeIdx = 5;
                    break;

                case WEAPON_ATTACK(EquippedWeaponId_SteelPipe, AttackInputType_Tap):
                    relAnimInfoIdx = 20;
                    relKeyframeIdx = 10;
                    break;
            }

            g_SysWork.playerWork.player.collision.box.field_8 = -0xEC0;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Chainsaw, AttackInputType_Tap):
            relAnimInfoIdx                                    = 50;
            relKeyframeIdx                                    = 25;
            g_Player_EquippedWeaponInfo                       = D_800AFBF4[4];
            g_SysWork.playerWork.player.collision.box.field_8 = -0xE90;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap):
            relAnimInfoIdx                                    = 64;
            relKeyframeIdx                                    = 32;
            g_Player_EquippedWeaponInfo                       = D_800AFBF4[5];
            g_SysWork.playerWork.player.collision.box.field_8 = -0x12E0;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Katana, AttackInputType_Tap):
            relAnimInfoIdx                                    = 40;
            relKeyframeIdx                                    = 20;
            g_Player_EquippedWeaponInfo                       = D_800AFBF4[10];
            g_SysWork.playerWork.player.collision.box.field_8 = -0xF20;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap):
            relAnimInfoIdx                                    = 78;
            relKeyframeIdx                                    = 39;
            g_Player_EquippedWeaponInfo                       = D_800AFBF4[6];
            g_SysWork.playerWork.player.collision.box.field_8 = -0x1600;
#ifdef SH_PC_PORT
            SH_DBG("[WEP_DBG] handgun pre-copy D_800AFBF4[6]: sfx0=%d sfx2=%d sfx4=%d aim6=%d att7=%d hold8=%d f9=%d fA=%d fB=%d sizeof=%d",
                   (int)D_800AFBF4[6].attackSfx,
                   (int)D_800AFBF4[6].reloadSfx,
                   (int)D_800AFBF4[6].outOfAmmoSfx,
                   (int)D_800AFBF4[6].animStopAiming,
                   (int)D_800AFBF4[6].animAttack,
                   (int)D_800AFBF4[6].animAttackHold,
                   (int)D_800AFBF4[6].field_9,
                   (int)D_800AFBF4[6].field_A,
                   (int)D_800AFBF4[6].__pad_B,
                   (int)sizeof(D_800AFBF4[6]));
            SH_DBG("[WEP_DBG] handgun post-copy g_Player_EquippedWeaponInfo: sfx0=%d sfx2=%d sfx4=%d aim6=%d att7=%d hold8=%d f9=%d fA=%d fB=%d sizeof=%d",
                   (int)g_Player_EquippedWeaponInfo.attackSfx,
                   (int)g_Player_EquippedWeaponInfo.reloadSfx,
                   (int)g_Player_EquippedWeaponInfo.outOfAmmoSfx,
                   (int)g_Player_EquippedWeaponInfo.animStopAiming,
                   (int)g_Player_EquippedWeaponInfo.animAttack,
                   (int)g_Player_EquippedWeaponInfo.animAttackHold,
                   (int)g_Player_EquippedWeaponInfo.field_9,
                   (int)g_Player_EquippedWeaponInfo.field_A,
                   (int)g_Player_EquippedWeaponInfo.__pad_B,
                   (int)sizeof(g_Player_EquippedWeaponInfo));
#endif
            break;

        case WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap):
            relAnimInfoIdx                                    = 96;
            relKeyframeIdx                                    = 48;
            g_Player_EquippedWeaponInfo                       = D_800AFBF4[7];
            g_SysWork.playerWork.player.collision.box.field_8 = -0x1180;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Shotgun, AttackInputType_Tap):
            relAnimInfoIdx                                    = 114;
            relKeyframeIdx                                    = 57;
            g_Player_EquippedWeaponInfo                       = D_800AFBF4[8];
            g_SysWork.playerWork.player.collision.box.field_8 = -0x1600;
            break;

        case WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap):
            relAnimInfoIdx                                    = 132;
            relKeyframeIdx                                    = 66;
            g_Player_EquippedWeaponInfo                       = D_800AFBF4[9];
            g_SysWork.playerWork.player.collision.box.field_8 = -0x1610;
            break;
    }

    for (i = 56; i < 76; i++)
    {
#ifdef SH_PC_PORT
        /* The HyperBlaster block (relAnimInfoIdx 132) is only 18 entries, so
         * this fixed 20-entry copy reads D_80028B94[150..151] — past the end of
         * the array (the @bug note at its definition). On PSX that read landed
         * in the adjacent ROM table and filled two status-37 slots the
         * HyperBlaster never plays; on PC it's UB over unrelated .rodata. Keep
         * those slots' previous contents instead. */
        if ((i - 56) + relAnimInfoIdx >= D_80028B94_COUNT)
        {
            continue;
        }
#endif
        HARRY_BASE_ANIM_INFOS[i] = D_80028B94[(i - 56) + relAnimInfoIdx];
    }

    for (i = 0; i < 10; i++)
    {
        D_800C44F0[i] = D_800294F4[i + relKeyframeIdx];
    }

#ifdef SH_PC_PORT
    /* D_800AF624/D_800AF626 are the start/end keyframes of the HandgunRecoil
     * (reload) animation. On PSX these were ROM-initialized; in the decomp they
     * default to 0. Derive them here from the freshly-loaded HARRY_BASE_ANIM_INFOS
     * so the Reload state can advance to the correct completion keyframe. */
    if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
    {
        D_800AF624 = HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_HandgunRecoil, false)].startKeyframeIdx;
        /* Use the ACTIVE reload anim (true=63) end kf, not the blend (false=62).
         * The blend plays first (kf 595→605), then the active reload (605→endKf).
         * Using the blend's endKf=605 fired completion at the TRANSITION, before
         * the actual reload animation (63) played at all. */
        D_800AF626 = HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_HandgunRecoil, true)].endKeyframeIdx;
        SH_DBG("[RELOAD_KF] weap=%d blendStart=%d blendEnd=%d activeEnd=%d",
               (int)g_SysWork.playerCombat.weaponAttack, (int)D_800AF624,
               (int)HARRY_BASE_ANIM_INFOS[ANIM_STATUS(HarryAnim_HandgunRecoil, false)].endKeyframeIdx,
               (int)D_800AF626);
    }
#endif

    if (g_SysWork.playerCombat.weaponAttack != NO_VALUE && g_Player_LastWeaponSelected != g_SysWork.playerCombat.weaponAttack)
    {
        g_Player_LastWeaponSelected = g_SysWork.playerCombat.weaponAttack;
        func_8007F14C(g_SysWork.playerCombat.weaponAttack);

#ifdef SH_PC_PORT
        SH_DBG("[WEP_LOAD] weaponAttack=%d FS_BUFFER_12=%p — queuing weapon ANM",
               (int)g_SysWork.playerCombat.weaponAttack, (void*)FS_BUFFER_12);
#endif

        switch (g_SysWork.playerCombat.weaponAttack)
        {
            case EquippedWeaponId_KitchenKnife:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP3_ANM, FS_BUFFER_12);
                break;

            case EquippedWeaponId_Axe:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP1_ANM, FS_BUFFER_12);
                break;

            case EquippedWeaponId_SteelPipe:
            case EquippedWeaponId_Hammer:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP2_ANM, FS_BUFFER_12);
                break;

            case EquippedWeaponId_Chainsaw:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP6_ANM, FS_BUFFER_12);
                break;

            case EquippedWeaponId_RockDrill:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP8_ANM, FS_BUFFER_12);
                break;

            case EquippedWeaponId_Katana:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP9_ANM, FS_BUFFER_12);
                break;

            case EquippedWeaponId_Handgun:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP4_ANM, FS_BUFFER_12);
                break;

            case EquippedWeaponId_HuntingRifle:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP51_ANM, FS_BUFFER_12);
                break;

            case EquippedWeaponId_Shotgun:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP52_ANM, FS_BUFFER_12);
                break;

            case EquippedWeaponId_HyperBlaster:
                Fs_QueueStartRead(FILE_ANIM_HB_WEP53_ANM, FS_BUFFER_12);
                break;
        }

#ifdef SH_PC_PORT
        /* Wait for the weapon ANM to actually finish loading. The switch
         * just queued the read; without waiting, the next anim playback
         * might happen against the old/empty FS_BUFFER_12 contents and
         * Harry's torso bones get garbage rotation data. The wait is
         * cheap (typically a few hundred ms for a 14KB file) and only
         * fires on weapon change. */
        Fs_QueueWaitForEmpty();
        {
            const u8* p = (const u8*)FS_BUFFER_12;
            SH_DBG("[WEP_LOAD] post-load FS_BUFFER_12 first 16 bytes: "
                   "%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
                   p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
                   p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]);
            /* Confirm slots 56/57 are now patched to weapon-specific entries */
            SH_DBG("[WEP_LOAD] HARRY_BASE_ANIM_INFOS[56] status=%d hasVar=%d link=%d sk=%d ek=%d",
                   HARRY_BASE_ANIM_INFOS[56].status,
                   HARRY_BASE_ANIM_INFOS[56].hasVariableDuration,
                   HARRY_BASE_ANIM_INFOS[56].linkStatus,
                   HARRY_BASE_ANIM_INFOS[56].startKeyframeIdx,
                   HARRY_BASE_ANIM_INFOS[56].endKeyframeIdx);
            SH_DBG("[WEP_LOAD] HARRY_BASE_ANIM_INFOS[57] status=%d hasVar=%d link=%d sk=%d ek=%d",
                   HARRY_BASE_ANIM_INFOS[57].status,
                   HARRY_BASE_ANIM_INFOS[57].hasVariableDuration,
                   HARRY_BASE_ANIM_INFOS[57].linkStatus,
                   HARRY_BASE_ANIM_INFOS[57].startKeyframeIdx,
                   HARRY_BASE_ANIM_INFOS[57].endKeyframeIdx);
            /* Sanity check — animAttack_7 should be 72 for handgun, 62 for
             * knife, etc. If this prints 0 here while D_800AFBF4[6]
             * source clearly has 72, there's a struct alignment / layout
             * mismatch on PC. */
            SH_DBG("[WEP_LOAD] g_Player_EquippedWeaponInfo: attackSfx=%d animStop=%d animAttack=%d animHold=%d sizeof=%d",
                   (int)g_Player_EquippedWeaponInfo.attackSfx,
                   (int)g_Player_EquippedWeaponInfo.animStopAiming,
                   (int)g_Player_EquippedWeaponInfo.animAttack,
                   (int)g_Player_EquippedWeaponInfo.animAttackHold,
                   (int)sizeof(g_Player_EquippedWeaponInfo));
        }
#endif
    }
}

void func_8007F14C(u8 weaponAttack) // 0x8007F14C
{
    switch (weaponAttack)
    {
        case WEAPON_ATTACK(EquippedWeaponId_KitchenKnife, AttackInputType_Tap):
        case WEAPON_ATTACK(EquippedWeaponId_SteelPipe,    AttackInputType_Tap):
        case WEAPON_ATTACK(EquippedWeaponId_Hammer,       AttackInputType_Tap):
        case WEAPON_ATTACK(EquippedWeaponId_Katana,       AttackInputType_Tap):
        case WEAPON_ATTACK(EquippedWeaponId_Axe,          AttackInputType_Tap):
            SD_Call(164);
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Chainsaw, AttackInputType_Tap):
            SD_Call(169);
            break;

        case WEAPON_ATTACK(EquippedWeaponId_RockDrill, AttackInputType_Tap):
            SD_Call(163);
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap):
            SD_Call(166);
            break;

        case WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap):
            SD_Call(167);
            break;

        case WEAPON_ATTACK(EquippedWeaponId_Shotgun, AttackInputType_Tap):
            SD_Call(168);
            break;

        case WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap):
            SD_Call(165);
            break;
    }
}

void Game_PlayerMovementsReset(void) // 0x8007F1CC
{
    g_Player_HasActionInput          = false;
    g_Player_HasMoveInput            = false;
    g_Player_IsShooting              = false;
    g_Player_IsAttacking             = false;
    g_Player_IsHoldAttack            = false;
    g_Player_IsAiming                = false;
    g_Player_IsRunning               = false;
    g_Player_IsMovingBackward        = false;
    g_Player_IsMovingForward         = false;
    g_Player_IsSteppingRightTap      = false;
    g_Player_IsSteppingRightHold     = false;
    g_Player_IsTurningRight          = false;
    g_Player_IsSteppingLeftTap       = false;
    g_Player_IsSteppingLeftHold      = false;
    g_Player_IsTurningLeft           = false;
    g_Player_IsInWalkToRunTransition = false;
}

void Player_DisableDamage(u8* playerIsDead, u8 disableDamage) // 0x8007F250
{
    *playerIsDead          = g_Player_IsDead;
    g_Player_DisableDamage = disableDamage;
}

bool Player_IsAttacking(void) // 0x8007F26C
{
    if (g_SysWork.playerWork.extra.upperBodyState == PlayerUpperBodyState_Attack ||
        g_SysWork.playerWork.extra.state == PlayerState_KickEnemy ||
        g_SysWork.playerWork.extra.state == PlayerState_StompEnemy)
    {
        return true;
    }

    return false;
}

bool Player_IsBusy(void) // 0x8007F2AC
{
    if (g_SysWork.playerWork.player.health <= Q12(0.0f) ||
        g_SysWork.playerCombat.isAiming ||
        g_SysWork.playerWork.extra.state == PlayerState_KickEnemy ||
        g_SysWork.playerWork.extra.state == PlayerState_StompEnemy ||
        (g_SysWork.playerWork.extra.state >= PlayerState_Unk7 &&
         g_SysWork.playerWork.extra.state <= PlayerState_GetUpBack))
    {
        return true;
    }

    return false;
}

s16 Player_AnimGetSomething(void) // 0x8007F308
{
    return HARRY_BASE_ANIM_INFOS[g_SysWork.playerWork.player.model.anim.status].startKeyframeIdx;
}

void Player_Controller(void) // 0x8007F32C
{
    s32 attackBtnInput;

#ifdef SH_PC_PORT
    /* Age the forward-input history at 30 Hz, not per render frame (#42). This is
     * a 2-bit shift register {prevTick, currTick} of the forward input; the
     * RunForward case reads !g_Player_IsMovingForward (BOTH bits clear) as "player
     * released forward" to play the skid-stop RunForwardWallStop — the random
     * "ran into an invisible wall" hands-up smack. Aged per PC frame it reaches 0
     * after only 2 frames (~8 ms at 240 fps), so a transient stick/key gap while
     * the player is still holding forward fires the skid on open ground. PSX ages
     * it once per 30 Hz tick (needs ~66 ms of genuine release). The current-input
     * OR below stays per frame, so forward held in ANY sub-frame keeps bit0 set.
     * Same throttle the attack shift register uses further down. */
    static int s_moveFwdShiftAccum = 0;
    if (PC_Tick30HzReady(&s_moveFwdShiftAccum))
#endif
    {
        g_Player_IsMovingForward = (g_Player_IsMovingForward * 2) & 0x3;
    }
#ifdef SH_PC_PORT
    /* Same 30 Hz ageing as the forward register above and the attack one below,
     * which these two were left out of. They are 6-bit shift registers of the
     * sidestep TAP, and the sidestep plays for as long as any bit is still set.
     * PSX shifts once per 30 Hz tick, so a tap lasts ~200 ms. Aged per render
     * frame it lasts 6 frames however long that is: 100 ms at 60, 50 ms on a
     * 120 Hz phone, 25 ms at 240. That is the reported "sidestep plays for a
     * frame and stops", and why it is worse the faster the display runs. */
    static int s_stepTapShiftAccum = 0;
    if (PC_Tick30HzReady(&s_stepTapShiftAccum))
#endif
    {
        g_Player_IsSteppingLeftTap  = (g_Player_IsSteppingLeftTap * 2) & 0x3F;
        g_Player_IsSteppingRightTap = (g_Player_IsSteppingRightTap * 2) & 0x3F;
    }

    if (g_Controller0->sticks_20.sticks_0.leftY < -STICK_THRESHOLD || g_Controller0->sticks_20.sticks_0.leftY >= STICK_THRESHOLD ||
        g_Controller0->sticks_20.sticks_0.leftX < -STICK_THRESHOLD || g_Controller0->sticks_20.sticks_0.leftX >= STICK_THRESHOLD)
    {
        g_Player_IsTurningLeft    = g_Controller0->sticks_20.sticks_0.leftX < -STICK_THRESHOLD ? ABS(g_Controller0->sticks_20.sticks_0.leftX + STICK_THRESHOLD) : 0;
        g_Player_IsTurningRight   = g_Controller0->sticks_20.sticks_0.leftX >= STICK_THRESHOLD ? (g_Controller0->sticks_20.sticks_0.leftX - (STICK_THRESHOLD - 1)) : 0;
        g_Player_IsMovingForward |= g_Controller0->sticks_20.sticks_0.leftY < -STICK_THRESHOLD;
        g_Player_IsMovingBackward = g_Controller0->sticks_20.sticks_0.leftY >= STICK_THRESHOLD;
        g_Player_HasMoveInput     = g_Controller0->clickedBtnFlags & (g_GameWorkPtr->config.controllerConfig.stepLeft |
                                                                              (ControllerFlag_LStickUp2 | ControllerFlag_LStickRight2 | ControllerFlag_LStickDown2 | ControllerFlag_LStickLeft2) |
                                                                              g_GameWorkPtr->config.controllerConfig.stepRight | g_GameWorkPtr->config.controllerConfig.aim);
    }
    else
    {
        g_Player_IsTurningLeft    = ((g_Controller0->heldBtnFlags & (ControllerFlag_LStickRight | ControllerFlag_LStickLeft)) == ControllerFlag_LStickLeft) << 6;
        g_Player_IsTurningRight   = ((g_Controller0->heldBtnFlags & (ControllerFlag_LStickRight | ControllerFlag_LStickLeft)) == ControllerFlag_LStickRight) << 6;
        g_Player_IsMovingForward |= (g_Controller0->heldBtnFlags & (ControllerFlag_LStickUp | ControllerFlag_LStickDown)) == ControllerFlag_LStickUp;
        g_Player_IsMovingBackward = (g_Controller0->heldBtnFlags & (ControllerFlag_LStickUp | ControllerFlag_LStickDown)) == ControllerFlag_LStickDown;
        g_Player_HasMoveInput     = g_Controller0->clickedBtnFlags & (g_GameWorkPtr->config.controllerConfig.stepLeft |
                                                                              (ControllerFlag_LStickUp | ControllerFlag_LStickRight | ControllerFlag_LStickDown | ControllerFlag_LStickLeft) |
                                                                              g_GameWorkPtr->config.controllerConfig.stepRight | g_GameWorkPtr->config.controllerConfig.aim);
    }

    g_Player_IsSteppingLeftHold  = (g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.stepLeft) &&
                                  !(g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.stepRight);

    g_Player_IsSteppingRightHold = (g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.stepRight) &&
                                  !(g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.stepLeft);

    g_Player_IsSteppingLeftTap  |= (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.stepLeft)  != 0;
    g_Player_IsSteppingRightTap |= (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.stepRight) != 0;

#ifdef SH_PC_PORT
    /* [STEPDIAG] Edge-triggered, NOT per frame: one line whenever the stepping
     * state changes, so a sidestep that starts and dies shows which half broke.
     * Prints the binds too, because an empty or duplicated bind makes Hold
     * impossible while Tap still fires, and that is indistinguishable on screen.
     * Remove once the mobile sidestep report is closed. */
    {
        static u32 s_stepDiagPrev = 0xFFFFFFFFu;
        const u16  bindL = g_GameWorkPtr->config.controllerConfig.stepLeft;
        const u16  bindR = g_GameWorkPtr->config.controllerConfig.stepRight;
        const u32  now   = ((u32)(g_Player_IsSteppingLeftHold  ? 1 : 0)) |
                           ((u32)(g_Player_IsSteppingRightHold ? 1 : 0) << 1) |
                           ((u32)(g_Player_IsSteppingLeftTap   ? 1 : 0) << 2) |
                           ((u32)(g_Player_IsSteppingRightTap  ? 1 : 0) << 3) |
                           ((u32)((g_Controller0->heldBtnFlags & (bindL | bindR)) != 0) << 4);

        if (now != s_stepDiagPrev)
        {
            s_stepDiagPrev = now;
            SH_DBG("[STEPDIAG] holdL=%d holdR=%d tapL=0x%02X tapR=0x%02X "
                   "held=0x%08X bindL=0x%04X bindR=0x%04X",
                   g_Player_IsSteppingLeftHold ? 1 : 0,
                   g_Player_IsSteppingRightHold ? 1 : 0,
                   (unsigned)g_Player_IsSteppingLeftTap,
                   (unsigned)g_Player_IsSteppingRightTap,
                   (unsigned)g_Controller0->heldBtnFlags,
                   (unsigned)bindL, (unsigned)bindR);
        }
    }
#endif

    if (g_GameWork.config.extraWalkRunCtrl)
    {
        g_Player_IsRunning = !(g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.run);
    }
    else
    {
        g_Player_IsRunning = g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.run;
    }

    if (g_GameWork.config.extraWeaponCtrl)
    {
        g_Player_IsAiming = g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.aim;
    }
    else
    {
        g_Player_IsAiming = g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.aim;
    }
#ifdef SH_PC_PORT
    {
        extern int g_PcRearLookActive;
        if (g_PcRearLookActive)
            g_Player_IsAiming = false;
    }
#endif

    if (g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
        g_SysWork.playerWork.extra.lowerBodyState >= PlayerLowerBodyState_Aim
#ifdef SH_PC_PORT
        /* Reject fire input ONLY during the gun-raising animations.
         * Original gate was a positive-list "Aim || AimTargetLock"
         * but that excluded the AimTargetLockSwitch (23) state that
         * auto-aim cycles through every time a locked enemy moves
         * (constantly with a flying AS), making fire feel broken in
         * combat — user observed "shooting only seems to work outside
         * of combat". Negative-list approach: allow fire in every
         * upper-body state >= Aim EXCEPT the two raising states
         * (AimStart=21, AimStartTargetLock=22) which are gun-raising
         * animations where the firing pose isn't visually ready. */
        && g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStart
        && g_SysWork.playerWork.extra.upperBodyState != PlayerUpperBodyState_AimStartTargetLock
#endif
        )
    {
        g_Player_IsShooting  = g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.action;
        g_Player_IsAttacking = g_Player_IsShooting;
    }
    else
    {
#ifdef SH_PC_PORT
        /* Throttle the attack shift register to PSX game-tick rate (30Hz).
         * The shift register's 4-bit hold detector assumes one bit per
         * 1/30s; at PC framerates (60-240Hz) it fills in 17ms instead of
         * 133ms, so even a quick tap is read as a hold — breaking the
         * tap=slash / hold=jab distinction from the PSX. Skipping the
         * shift on sub-tick PC frames leaves the existing values cached
         * for the gate at line ~4960 to see, matching PSX behavior. */
        static int s_attackShiftAccum = 0;
        if (PC_Tick30HzReady(&s_attackShiftAccum))
#endif
        {
            attackBtnInput = g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.action;

            g_Player_IsHoldAttack = (g_Player_IsHoldAttack * 2) & 0x1F;
            g_Player_IsAttacking  = (g_Player_IsAttacking * 2) & 0x3;
            g_Player_IsShooting   = (g_Player_IsShooting * 2) & 0x3;

            g_Player_IsHoldAttack |= (attackBtnInput & 0xFFFF) != false;
            g_Player_IsAttacking  |= (g_Player_IsHoldAttack & 0xF) == 0xF;

            g_Player_IsShooting |= g_Player_IsHoldAttack != false && !(g_Player_IsHoldAttack & 0x11);

            if (g_Player_IsShooting)
            {
                g_Player_IsHoldAttack = false;
            }
        }
    }

#ifdef SH_PC_PORT
    /* DIAG (temporary): firing-lock glitch. When the player holds Action with a
     * gun, aiming, but isn't shooting, log the gate inputs — suspected the
     * upper-body state is stuck in the gun-raise states (AimStart=21 /
     * AimStartTargetLock=22) which the fire gate above rejects, so fire never
     * dispatches until an inventory toggle resets the upper-body state. */
    if ((g_Controller0->heldBtnFlags & g_GameWorkPtr->config.controllerConfig.action) &&
        g_SysWork.playerCombat.weaponAttack >= WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
        g_SysWork.playerWork.extra.lowerBodyState >= PlayerLowerBodyState_Aim &&
        !g_Player_IsShooting)
    {
        static int s_flLog = 0;
        if (s_flLog < 120) {
            s_flLog++;
        }
    }
#endif

    g_Player_HasActionInput = g_Controller0->clickedBtnFlags & (g_GameWorkPtr->config.controllerConfig.run | g_GameWorkPtr->config.controllerConfig.action);

    if (g_SysWork.sysState != SysState_Gameplay)
    {
        g_Player_IsShooting   = false;
        g_Player_IsAttacking  = false;
        g_Player_IsHoldAttack = false;
    }

    if (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_HyperBlaster, AttackInputType_Tap))
    {
        switch (Inventory_HyperBlasterFunctionalTest())
        {
            case 0: // Player has weapon (not unlocked).
                g_Player_IsAiming = false;
                break;

            case 1: // Konami gun controller.
                g_Player_IsAiming    = g_Controller1->heldBtnFlags & ControllerFlag_Cross;
                g_Player_IsShooting  = g_Controller1->heldBtnFlags & ControllerFlag_Square;
                g_Player_IsAttacking = g_Player_IsShooting;
                break;

            case 2: // Player has weapon (unlocked).
                break;
        }
    }

    // This is the conditional that makes impossible to move when aiming with specific weapons.
    if (g_SysWork.playerCombat.isAiming && (g_SysWork.playerCombat.weaponAttack == WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap) ||
                                                      (g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap) &&
                                                       (WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_Hammer ||
                                                        WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_RockDrill ||
                                                        WEAPON_ATTACK_ID_GET(g_SysWork.playerCombat.weaponAttack) == EquippedWeaponId_Katana))))
    {
        if (g_Player_IsMovingForward)
        {
            g_Player_RockDrill_DirectionAttack = 1;
        }
        else if (g_Player_IsMovingBackward)
        {
            g_Player_RockDrill_DirectionAttack = NO_VALUE;
        }
        else
        {
            g_Player_RockDrill_DirectionAttack = 0;
        }

        g_Player_IsRunning           = false;
        g_Player_IsSteppingRightTap  = false;
        g_Player_IsSteppingRightHold = false;
        g_Player_IsSteppingLeftTap   = false;
        g_Player_IsSteppingLeftHold  = false;
        g_Player_IsMovingBackward    = false;
        g_Player_IsMovingForward     = false;
    }
}

bool func_8007F95C(void) // 0x8007F95C
{
    VECTOR3         pos0;
    VECTOR3         pos1;
    u16             sp30;
    s32             i;
    u16             temp;
    q19_12          radius;
    s_SubCharacter* curNpc1;
    s_SubCharacter* curNpc0;

    if (g_Player_IsInWalkToRunTransition)
    {
        return false;
    }

    pos0.vx = g_SysWork.playerWork.player.position.vx;
    pos0.vy = g_SysWork.playerWork.player.position.vy;
    pos0.vz = g_SysWork.playerWork.player.position.vz;

    if (!g_SysWork.playerCombat.isAiming ||
        g_SysWork.playerCombat.weaponAttack < WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap))
    {
        for (i = 0, curNpc0 = g_SysWork.npcs, curNpc1 = g_SysWork.npcs;
             i < ARRAY_SIZE(g_SysWork.npcs);
             i++, curNpc0++, curNpc1++)
        {
            if (curNpc1->model.charaId != Chara_None)
            {
                if (curNpc1->model.charaId == Chara_AirScreamer ||
                    curNpc1->model.charaId == Chara_NightFlutter)
                {
                    radius = Q12(1.2f);
                }
                else
                {
                    if (curNpc1->model.charaId == Chara_Creeper)
                    {
                        radius = Q12(0.65f);
                    }
                    else
                    {
                        radius = Q12(0.85f);
                    }
                }

                pos1.vx = curNpc0->position.vx + curNpc0->collision.shapeOffsets.box.vx;
                pos1.vy = curNpc0->position.vy;
                pos1.vz = curNpc0->position.vz + curNpc0->collision.shapeOffsets.box.vz;

                if (!Math_Distance2dCheck(&pos0, &pos1, radius) && ABS(pos1.vy - pos0.vy) < Q12(0.3f) &&
                    curNpc0->health > Q12(0.0f) && (curNpc0->flags & CharaFlag_Unk2))
                {
                    Math_ShortestAngleGet(g_SysWork.playerWork.player.rotation.vy,
                                          Q12_ANGLE_NORM_U(ratan2(pos1.vx - pos0.vx, pos1.vz - pos0.vz) + Q12_ANGLE(360.0f)),
                                          &sp30);

                    temp = sp30 + Q12_ANGLE(89.98f);
                    if (temp < Q12_ANGLE(202.49f))
                    {
                        g_SysWork.targetNpcIdx = i;
                        return true;
                    }
                }
            }
        }
    }

    g_SysWork.targetNpcIdx = NO_VALUE;
    return false;
}

void Math_ShortestAngleGet(q3_12 angleFrom, q3_12 angleTo, q3_12* shortestAngle) // 0x8007FB34
{
    q3_12 adjAngle;

    if (angleTo > angleFrom)
    {
        if ((angleTo - angleFrom) < Q12_ANGLE(180.0f))
        {
            *shortestAngle = angleTo - angleFrom;
        }
        else
        {
            adjAngle       = angleTo  - Q12_ANGLE(360.0f);
            *shortestAngle = adjAngle - angleFrom;
        }
    }
    else
    {
        if ((angleFrom - angleTo) < Q12_ANGLE(180.0f))
        {
            *shortestAngle = angleTo - angleFrom;
        }
        else
        {
            adjAngle       = angleFrom - Q12_ANGLE(360.0f);
            *shortestAngle = angleTo   - adjAngle;
        }
    }
}

void func_8007FB94(s_SubCharacter* chara, s_PlayerExtra* extra, s32 animStatus) // 0x8007FB94
{
    s32 i;

    if (extra->model.controlState != 0)
    {
        return;
    }

    for (i = 0; i < 40; i++)
    {
        if (g_MapOverlayHdr.field_38[i].status_2 != animStatus)
        {
            continue;
        }

        if (extra->model.stateStep == 0)
        {
            extra->model.anim.status = g_MapOverlayHdr.field_38[i].status;
            extra->model.stateStep++;
        }

        if (chara->model.stateStep == 0)
        {
            chara->model.anim.status = g_MapOverlayHdr.field_38[i].status;
            chara->model.stateStep++;
        }

        D_800AF220 = i;
        i          = 41;

        extra->model.controlState++;
    }
}

void func_8007FC48(s_SubCharacter* chara, s_PlayerExtra* extra, s32 animStatus) // 0x8007FC48
{
    s32 i;

    if (extra->model.controlState != 0)
    {
        return;
    }

    // TODO: 40 of what?
    for (i = 0; i < 40; i++)
    {
        if (g_MapOverlayHdr.field_38[i].status_2 != animStatus)
        {
            continue;
        }

        // Set active anim index.
        extra->model.anim.status = g_MapOverlayHdr.field_38[i].status + 1; // TODO: There's a macro for anim status++.
        chara->model.anim.status = g_MapOverlayHdr.field_38[i].status + 1;

        // Increment state step.
        extra->model.stateStep++;
        chara->model.stateStep++;

        // Set anim time.
        extra->model.anim.time = Q12(g_MapOverlayHdr.field_38[i].time);
        D_800AF220                   = i;
        chara->model.anim.time = Q12(g_MapOverlayHdr.field_38[i].time);
        i                            = 41;

        // Increment state.
        extra->model.controlState++;
    }
}

s32 func_8007FD2C(void) // 0x8007FD2C
{
    return playerProps.field_104;
}

q19_12 Game_GasWeaponPowerTimerValue(void) // 0x8007FD3C
{
    return playerProps.gasWeaponPowerTimer;
}

void func_8007FD4C(bool cond) // 0x8007FD4C
{
    s32             i;
    s_SubCharacter* chara;

    chara = &g_SysWork.playerWork.player;

    g_Player_GrabReleaseInputTimer = Q12(0.0f);
    chara->field_40                = NO_VALUE;

    playerProps.flags &= ~PlayerFlag_DamageReceived;

    for (i = 0; i < ARRAY_SIZE(g_SysWork.npcIdxs); i++)
    {
        g_SysWork.npcIdxs[i] = NO_VALUE;
    }

    if (cond)
    {
        g_SysWork.playerWork.player.collision.cylinder.radius   = Q12(0.3f);
        g_SysWork.playerWork.player.collision.cylinder.field_2   = Q12(0.23f);
        g_SysWork.playerWork.player.collision.box.top   = Q12(-1.6f);
        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vz = Q12(0.0f);
        g_SysWork.playerWork.player.collision.shapeOffsets.cylinder.vx = Q12(0.0f);
        g_SysWork.playerWork.player.collision.shapeOffsets.box.vz = Q12(0.0f);
        g_SysWork.playerWork.player.collision.shapeOffsets.box.vx = Q12(0.0f);
        g_SysWork.playerWork.player.collision.box.bottom   = Q12(0.0f);
        g_SysWork.playerWork.player.collision.box.offsetY   = Q12(-1.1f);
    }
}

void Player_FootstepSfxGet(s8 arg0, e_SfxId* sfxId, s8* pitch0, s8* pitch1) // 0x8007FDE0
{
    // `arg0` usually comes from `s_CollisionSurface::field_8`, maybe floor type?
    s32 mapOverlayId;

    switch (arg0)
    {
        case 8:
            mapOverlayId = g_SavegamePtr->mapIdx;
            *sfxId       = Sfx_Unk1330;

#ifndef SH_PC_PORT
            // @hack Odd redundant load of `mapIdx`, likely there was some optimized-out code above that left side-effects?
            // This just sets `mapOverlayId` to `g_SavegamePtr->mapIdx` (again).
            asm volatile(
                "lui   $2, %%hi(g_SavegamePtr)\n"
                "lw    $2, %%lo(g_SavegamePtr)($2)\n"
                "nop\n"
                "lb    $3, 164($2)\n"
                :
                :
                : "memory");
#endif

            if (mapOverlayId == MapIdx_MAP2_S00)
            {
                if (g_SysWork.playerWork.player.position.vx >= Q12(95.0f)  && g_SysWork.playerWork.player.position.vx <= Q12(105.0f) &&
                    g_SysWork.playerWork.player.position.vz >= Q12(-33.0f) && g_SysWork.playerWork.player.position.vz <= Q12(-28.0f))
                {
                    *sfxId = Sfx_Unk1389;
                }
            }
            break;

        case 3:
            *sfxId = Sfx_FootstepGrass;
            break;

        case 4:
            *sfxId = Sfx_Unk1313;
            break;

        case 5:
            if (g_SavegamePtr->mapIdx == MapIdx_MAP4_S02)
            {
                *sfxId = Sfx_Unk1543;
            }
            else
            {
                *sfxId = Sfx_Unk1557;
            }
            break;

        case 6:
        case 10:
        case 11:
            *sfxId = Sfx_FootstepMetal;
            break;

        case 9:
            if (g_SavegamePtr->mapIdx == MapIdx_MAP0_S02)
            {
                *sfxId = Sfx_Unk1388;
            }
            else
            {
                *sfxId = Sfx_Unk1331;
            }
            break;

        case 2:
            *sfxId = Sfx_Unk1389;
            break;

        default:
        case 0:
        case 1:
        case 7:
            *sfxId = Sfx_FootstepConcrete;
            break;
    }

    switch (g_SavegamePtr->mapIdx)
    {
        case MapIdx_MAP6_S02:
            switch (g_SavegamePtr->mapRoomIdx)
            {
                case 20:
                    if (g_SysWork.playerWork.player.position.vy > Q12(0.0f))
                    {
                        *sfxId = Sfx_Unk1346;
                    }
                    break;

                case 21:
                    if (arg0 != 1)
                    {
                        *sfxId = Sfx_Unk1346;
                    }
                    break;
            }
            break;

        case MapIdx_MAP4_S03:
            if ((g_SysWork.playerWork.player.position.vx >= Q12(165.0f)   &&
                 g_SysWork.playerWork.player.position.vz >= Q12(58.5f)    && g_SysWork.playerWork.player.position.vz <= Q12(61.5f)) ||
                (g_SysWork.playerWork.player.position.vx <= Q12(112.1f)   &&
                 g_SysWork.playerWork.player.position.vz >= Q12(-101.45f) && g_SysWork.playerWork.player.position.vz <= Q12(-98.5f)))
            {
                *sfxId = Sfx_Unk1565;
            }

        case MapIdx_MAP6_S00:
            if ((g_SysWork.playerWork.player.position.vx >= Q12(-160.1f)  && g_SysWork.playerWork.player.position.vx <= Q12(-158.5f)  &&
                 g_SysWork.playerWork.player.position.vz >= Q12(26.8f)    && g_SysWork.playerWork.player.position.vz <= Q12(27.4f))   ||
                (g_SysWork.playerWork.player.position.vx >= Q12(-160.1f)  && g_SysWork.playerWork.player.position.vx <= Q12(-158.5f)  &&
                 g_SysWork.playerWork.player.position.vz >= Q12(16.8f)    && g_SysWork.playerWork.player.position.vz <= Q12(17.5f))   ||
                (g_SysWork.playerWork.player.position.vx >= Q12(-170.0f)  && g_SysWork.playerWork.player.position.vx <= Q12(-165.8f)  &&
                 g_SysWork.playerWork.player.position.vz >= Q12(-16.4f)   && g_SysWork.playerWork.player.position.vz <= Q12(-14.35f)) ||
                (g_SysWork.playerWork.player.position.vx >= Q12(-172.7f)  && g_SysWork.playerWork.player.position.vx <= Q12(-170.9f)  &&
                 g_SysWork.playerWork.player.position.vz >= Q12(-24.9f)   && g_SysWork.playerWork.player.position.vz <= Q12(-21.25f)) ||
                (g_SysWork.playerWork.player.position.vx >= Q12(-170.28f) && g_SysWork.playerWork.player.position.vx <= Q12(-165.85f) &&
                 g_SysWork.playerWork.player.position.vz >= Q12(-35.4f)   && g_SysWork.playerWork.player.position.vz <= Q12(-34.35f)))
            {
                *sfxId = Sfx_Unk1600;
            }
            break;

        case MapIdx_MAP6_S01:
            if (g_SavegamePtr->mapRoomIdx == 18)
            {
                *sfxId = Sfx_Unk1608;
            }
            break;

        case MapIdx_MAP6_S04:
            *sfxId = Sfx_FootstepMetal;
            break;
    }

    // TODO: Use range-based rand macro.
    switch (arg0)
    {
        case 5:
        case 6:
        case 10:
        case 11:
            *pitch0 = (Rng_Rand16() % 8) - 4;
            *pitch1 = (Rng_Rand16() % 16) + 56;
            break;

        default:
            *pitch0 = (Rng_Rand16() % 32) - 16;
            *pitch1 = (Rng_Rand16() % 64) + 32;
            break;
    }
}

q19_12 Math_DistanceGet(const VECTOR3* from, const VECTOR3* to) // 0x800802CC
{
    q19_12 deltaX;
    q19_12 deltaY;
    q19_12 deltaZ;

    deltaX = to->vx - from->vx;
    deltaY = to->vy - from->vy;
    deltaZ = to->vz - from->vz;
    return SquareRoot12(Q12_MULT_PRECISE(deltaX, deltaX) +
                        Q12_MULT_PRECISE(deltaY, deltaY) +
                        Q12_MULT_PRECISE(deltaZ, deltaZ));
}

q19_12 Math_Distance2dGet(const VECTOR3* from, const VECTOR3* to) // 0x8008037C
{
    q19_12 deltaX;
    q19_12 deltaZ;

    deltaX = to->vx - from->vx;
    deltaZ = to->vz - from->vz;
    return SquareRoot12(Q12_MULT_PRECISE(deltaX, deltaX) +
                        Q12_MULT_PRECISE(deltaZ, deltaZ));
}

void func_800803FC(VECTOR3* pos, s32 idx) // 0x800803FC
{
    q19_12 posX;
    q19_12 posZ;

    posX = g_MapOverlayHdr.charaSpawnInfos[0][idx].positionX;
    posZ = g_MapOverlayHdr.charaSpawnInfos[0][idx].positionZ;

    pos->vx = posX;
    pos->vy = Collision_GroundHeightGet(posX, posZ);
    pos->vz = posZ;
}

void Input_SelectClickSet(void) // 0x80080458
{
    g_Controller1->clickedBtnFlags |= ControllerFlag_Select;
}

q19_12 func_80080478(const VECTOR3* pos0, const VECTOR3* pos1) // 0x80080478
{
    q19_12 x0;
    q19_12 x1;
    q19_12 y1;
    q19_12 y0;
    q19_12 z0;
    q19_12 z1;
    q19_12 deltaX;
    q19_12 deltaZ;
    u16    atan2Delta;
    s32    unk;

    x0 = pos0->vx;
    x1 = pos1->vx;
    y0 = pos0->vy;
    y1 = pos1->vy;
    z0 = pos0->vz;
    z1 = pos1->vz;

    deltaX     = x1 - x0;
    deltaZ     = z1 - z0;
    atan2Delta = ratan2(deltaX, deltaZ);

    unk = func_8008A058(func_80080540(deltaX, Q12(0.0f), deltaZ));
    return (ratan2(unk, y1 - y0) << 16) | atan2Delta;
}

q19_12 Rng_RandQ12(void) // 0x80080514
{
    s32 rand16;

    rand16 = Rng_Rand16();
    return Q12_ANGLE_NORM_U(((rand16 * 2) ^ rand16) >> 3);
}

s32 func_80080540(s32 arg0, s32 arg1, s32 arg2) // 0x80080540
{
#ifdef SH_PC_PORT
    /* Each arg is squared, then the 64-bit result is shifted to extract a fixed-point value:
       hi<<20 | lo>>12, equivalent to (arg*arg) >> 12 as a 32-bit fixed-point operation */
    s64 sq0 = (s64)arg0 * (s64)arg0;
    s64 sq1 = (s64)arg1 * (s64)arg1;
    s64 sq2 = (s64)arg2 * (s64)arg2;

    s32 r0 = (s32)(((u32)(sq0 >> 32) << 20) | ((u32)sq0 >> 12));
    s32 r1 = (s32)(((u32)(sq1 >> 32) << 20) | ((u32)sq1 >> 12));
    s32 r2 = (s32)(((u32)(sq2 >> 32) << 20) | ((u32)sq2 >> 12));

    return r0 + r1 + r2;
#else
    s32 v0;

    __asm__ volatile(
        "mult %0, %0\n"
        "mflo $4\n"
        "mfhi $3\n"
        "srl  $4, $4, 0xc\n"
        "sll  $3, $3, 0x14\n"

        "mult %1, %1\n"
        "or   %3, $3, %0\n"
        "mflo $4\n"
        "mfhi $3\n"
        "srl  $4, $4, 0xc\n"
        "sll  $3, $3, 0x14\n"

        "mult %2, %2\n"
        "or   %1, $3, %0\n"
        "mflo $4\n"
        "mfhi $3\n"
        "srl  $4, $4, 0xc\n"
        "sll  $3, $3, 0x14\n"
        "or   %2, $3, $4\n"

        : "r="(arg0), "r="(arg1), "r="(arg2), "r="(v0)
        : "r"(arg0), "r"(arg1), "r"(arg2));

    return v0 + arg1 + arg2;
#endif
}

s32 Math_PreservedSignSubtract(s32 val, s32 subtractor) // 0x80080594
{
    s32 signBit;
    s32 absDiff;

    signBit = val >> 31;
    absDiff = ((val ^ signBit) - signBit) - subtractor;
    return ((absDiff & ~(absDiff >> 31)) ^ signBit) - signBit;
}

void func_800805BC(VECTOR3* pos, SVECTOR* rot, GsCOORDINATE2* rootCoord, s32 arg3) // 0x800805BC
{
    MATRIX mat;
    VECTOR vec;

    Vw_CoordHierarchyMatrixCompute(rootCoord, &mat);
    gte_SetRotMatrix(&mat);
    gte_SetTransMatrix(&mat);

    while (arg3 > 0)
    {
        gte_ldv0(rot);
        gte_rt();
        gte_stlvnl(&vec);

        pos->vx = Q8_TO_Q12(vec.vx);
        pos->vy = Q8_TO_Q12(vec.vy);
        pos->vz = Q8_TO_Q12(vec.vz);

        arg3--;
        rot++;
        pos++;
    }
}

bool func_800806AC(s32 arg0, s32 arg1, s32 arg2, s32 arg3) // 0x800806AC
{
    bool result;
    //static s_CollisionSurface D_800C4620;

    result = arg0 != 0;
    if (!result)
    {
        return result;
    }

    result = arg0 == NO_VALUE;
    if (result)
    {
        return result;
    }

    Collision_SurfaceGet(&D_800C4620, arg1, arg3);

    result = arg2 < D_800C4620.groundHeight;
    if (result)
    {
        result = D_800C4620.groundType != NO_VALUE;
        if (result)
        {
            result = (arg0 & (1 << D_800C4620.groundType));
            return result != false;
        }
    }

    return result;
}

bool func_8008074C(s32 arg0, s32 arg1, s32 arg2, s32 arg3) // 0x8008074C
{
    return func_800806AC(arg0, arg1, 1 << 31, arg3);
}

void Collision_Fill(q19_12 posX, q19_12 posZ) // 0x8008076C
{
    q19_12       groundHeight;
    s32          count;
    q19_12       collX;
    q19_12       collZ;
    s_CollisionSurface* coll;

    coll = &g_CollisionPointCache.surface;

    collX = g_CollisionPointCache.position.vx;
    collZ = g_CollisionPointCache.position.vz;
    if (g_CollisionPointCache.groundType != NO_VALUE && collX == posX && collZ == posZ)
    {
        return;
    }

    Collision_SurfaceGet(coll, posX, posZ);
    g_CollisionPointCache.position.vx = posX;
    g_CollisionPointCache.position.vz = posZ;

    count = coll->groundType;
    switch (coll->groundType)
    {
        case 0:
            groundHeight = Q12(8.0f);
            switch (g_SavegamePtr->mapIdx)
            {
                case MapIdx_MAP5_S01:
#if VERSION_EQUAL_OR_NEWER(USA)
                    if (posZ <= Q12(0.0f))
#endif
                    {
                        groundHeight = Q12(4.0f);
#if VERSION_EQUAL_OR_NEWER(USA)
                        count = 7;
#else
                        coll->field_8 = 7;
#endif
                    }
                    break;

                case MapIdx_MAP6_S00:
                    groundHeight = Q12(4.0f);
#if VERSION_EQUAL_OR_NEWER(USA)
                    count = 7;
#else
                    coll->field_8 = 7;
#endif
                    break;
            }
            break;

        case 12:
            groundHeight = Q12(8.0f);
            switch (g_SavegamePtr->mapIdx)
            {
                case MapIdx_MAP6_S00:
                    groundHeight = Q12(4.0f);
#if VERSION_EQUAL_OR_NEWER(USA)
                    count = 7;
#else
                    coll->field_8 = 7;
#endif
                    break;
            }
            break;

        default:
            groundHeight = coll->groundHeight;
            break;
    }

    g_CollisionPointCache.position.vy = groundHeight;
    g_CollisionPointCache.groundType      = count;
}

q19_12 Collision_GroundHeightGet(q19_12 posX, q19_12 posZ) // 0x80080884
{
    Collision_Fill(posX, posZ);
    return g_CollisionPointCache.position.vy;
}

s32 func_800808AC(q19_12 posX, q19_12 posZ) // 0x800808AC
{
    Collision_Fill(posX, posZ);
    return g_CollisionPointCache.groundType;
}

s32 Math_MulFixed(s32 val0, s32 val1, s32 shift) // 0x800808D4
{
#ifdef SH_PC_PORT
    s64 res = (s64)val0 * (s64)val1;
    s32 hi  = (s32)(res >> 32);
    u32 lo  = (u32)res;
    return (hi << (32 - shift)) | (lo >> shift);
#else
    u32 lo;

    // Use inline asm to fetch high/low parts of mult.
    // Only method found to allow C to keep same insn/reg order so far.
    __asm__ volatile(
        "mult %0, %1\n" // Multiply `val0` and `val1`.
        "mfhi %0\n"     // Move high result back into `val0`?
        "mflo %2\n"     // Move low result to lo.
        : "=r"(val0), "=r"(val1), "=r"(lo)
        : "0"(val0), "1"(val1));

#if 0
    // Equivalent C version of above (non-matching).
    s64 res = (s64)val0 * (s64)val1;
    val0    = (u32)(res >> 32);
    lo      = (u32)res;
#endif

    return (val0 << (32 - shift)) | (lo >> shift);
#endif
}

s32 Math_MagnitudeShiftGet(s32 mag) // 0x800808F8
{
    #define THRESHOLD_0 (1 << 14)
    #define THRESHOLD_1 ((1 << 18) - 1)
    #define THRESHOLD_2 ((1 << 22) - 1)

    s32 shift;

    if (mag < THRESHOLD_0)
    {
        return 0;
    }

    if (mag > THRESHOLD_1)
    {
        if (mag > THRESHOLD_2)
        {
            return Q12_SHIFT;
        }

        shift = Q8_SHIFT;
        return shift;
    }

    shift = Q4_SHIFT;
    return shift;
}

INCLUDE_RODATA("bodyprog/nonmatchings/player_control", hack_D_8002A844_fix);

#undef playerProps

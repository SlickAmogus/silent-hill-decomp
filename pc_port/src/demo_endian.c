/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * demo_endian.c - byte-swap the attract-demo disc structs in place.
 *
 * MISC/DEMO****.DAT is read STRAIGHT ONTO s_DemoWork (demo.c:
 * Fs_QueueStartRead(g_Demo_DemoFileIdx, DEMO_WORK())) with no reformat walker
 * anywhere, so on a big-endian host every multi-byte field in it is reversed.
 * Same shape as the ANM and TIM bugs, same remedy: convert once at the load
 * chokepoint so everything downstream sees native values.
 *
 * This is what kept the PS3 world empty. The blob's s_Savegame is the demo's
 * starting state, and SysWork_SavegameReadPlayer copies playerPositionX/Z out
 * of it into the player. Measured live before the fix:
 *
 *     playerPos raw = (e5bf0900, 9a130800)
 *
 * which byte-reversed are 0x0009bfe5 and 0x0008139a -- Q12 156.0 and 129.2,
 * ordinary Silent Hill world coordinates. Left reversed they are -440465152
 * and -1710028800, so Ipd_ChunkInit floored them to cell (-2689,-10437), no
 * chunk in the map ever matched, and NOTHING loaded: [IPD-DRAW] VOID total=4
 * loaded=0. The renderer was fine; it had nothing to draw.
 *
 * BITFIELDS ARE NOT HANDLED HERE. The three bitfield groups these structs
 * carry (savegame 0x25C and 0x260, s_AnalogController byte 1) are fixed the
 * way the rest of the project fixes them -- by reversing the DECLARATION order
 * under big-endian in the header, so the compiler lays them out to match the
 * disc. A byte-swap cannot fix a single-byte group, and doing both would
 * double-correct the 0x260 word.
 */
#include <stddef.h>
#include <stdint.h>

#include "demo_endian.h"

/* The offsets below are written as literals so they read against savegame.h's
 * and demo.h's offset comments. That is only safe if it is checked: pin every
 * one of them to the struct it claims to describe, so moving a field turns a
 * silent mis-swap into a build error. */
/* savegame.h FIRST: demo.h declares s_OptionsConfig and s_Savegame members
 * without including anything, so on its own it parses into a struct of the
 * wrong size and every offset below shifts. */
#include "game.h"
#include "bodyprog/savegame.h"
#include "bodyprog/demo.h"

_Static_assert(offsetof(s_Savegame, savegameCount)    == 0x0A6, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, itemToggleFlags)  == 0x0AC, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, ovlEnemyStates)   == 0x0B0, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, paperMapFlags)    == 0x164, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, eventFlags)       == 0x168, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, healthSaturation) == 0x238, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, pickedUpItemCount)== 0x23C, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, playerHealth)     == 0x240, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, playerPositionX)  == 0x244, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, playerRotationY)  == 0x248, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, playerPositionZ)  == 0x24C, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, gameplayTimer)    == 0x250, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, walkDistance)     == 0x258, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, meleeKillCount)   == 0x25D, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, firedShotCount)   == 0x264, "savegame layout moved");
_Static_assert(offsetof(s_Savegame, field_278)        == 0x278, "savegame layout moved");
_Static_assert(sizeof(s_Savegame)                     == 636,   "savegame size changed");

_Static_assert(offsetof(s_OptionsConfig, seenGameOverTips) == 0x2E, "options layout moved");
_Static_assert(offsetof(s_OptionsConfig, palLanguageId)    == 0x34, "options layout moved");
_Static_assert(sizeof(s_ControllerConfig)                  == 28,   "controller size changed");

_Static_assert(offsetof(s_DemoWork, config)     == 0x000, "demowork layout moved");
_Static_assert(offsetof(s_DemoWork, savegame)   == 0x100, "demowork layout moved");
_Static_assert(offsetof(s_DemoWork, frameCount) == 0x7F8, "demowork layout moved");
_Static_assert(offsetof(s_DemoWork, randSeed)   == 0x7FC, "demowork layout moved");

_Static_assert(offsetof(s_DemoFrameData, randSeed) == 0xC, "demoframe layout moved");
_Static_assert(sizeof(s_DemoFrameData)             == 16,  "demoframe size changed");

#if defined(__BIG_ENDIAN__) || (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)

static void Swap16(void* p)
{
    uint8_t* b = (uint8_t*)p;
    uint8_t  t = b[0];
    b[0] = b[1];
    b[1] = t;
}

static void Swap32(void* p)
{
    uint8_t* b = (uint8_t*)p;
    uint8_t  t;
    t = b[0]; b[0] = b[3]; b[3] = t;
    t = b[1]; b[1] = b[2]; b[2] = t;
}

static void Swap16n(void* p, int n)
{
    uint8_t* b = (uint8_t*)p;
    int      i;
    for (i = 0; i < n; i++)
        Swap16(b + i * 2);
}

static void Swap32n(void* p, int n)
{
    uint8_t* b = (uint8_t*)p;
    int      i;
    for (i = 0; i < n; i++)
        Swap32(b + i * 4);
}

/* Offsets are written out literally rather than taken through the structs so
 * this file stays readable against savegame.h's offset comments, which are the
 * authority on the on-disc layout. */
void Savegame_SwapForBigEndian(void* addr)
{
    uint8_t* s = (uint8_t*)addr;

    if (s == NULL)
        return;

    /* 0x000 items[40]: four u8 each, nothing to do.
     * 0x0A0..0x0A5 flags and indices: all s8/u8. */
    Swap16(s + 0x0A6);          /* savegameCount        */
    /* 0x0A8..0x0AB: all s8/u8. */
    Swap32(s + 0x0AC);          /* itemToggleFlags      */
    Swap32n(s + 0x0B0, 45);     /* ovlEnemyStates[45]   */
    Swap32(s + 0x164);          /* paperMapFlags        */
    Swap32n(s + 0x168, 52);     /* eventFlags[52]       */
    Swap32(s + 0x238);          /* healthSaturation     */
    Swap16(s + 0x23C);          /* pickedUpItemCount    */
    /* 0x23E unused, 0x23F inventoryItemFlags: u8. */
    Swap32(s + 0x240);          /* playerHealth         */
    Swap32(s + 0x244);          /* playerPositionX      */
    Swap16(s + 0x248);          /* playerRotationY      */
    /* 0x24A clearGameCount, 0x24B clearGameEndings: u8. */
    Swap32(s + 0x24C);          /* playerPositionZ      */
    Swap32(s + 0x250);          /* gameplayTimer        */
    Swap32(s + 0x254);          /* runDistance          */
    Swap32(s + 0x258);          /* walkDistance         */
    /* 0x25C bitfield byte + three u8 kill counts: no swap. */
    Swap32(s + 0x260);          /* field_260 : gameDifficulty (reversed in the header) */
    Swap16n(s + 0x264, 11);     /* firedShotCount .. field_278 */
    /* 0x27A field_27A, 0x27B continueCount: s8/u8. */
}

static void OptionsConfig_Swap(uint8_t* c)
{
    Swap16n(c + 0x00, 14);      /* s_ControllerConfig: 28 bytes of u16 */
    /* 0x1C..0x2D: all s8/u8. */
    Swap16(c + 0x2E);           /* seenGameOverTips[1]  */
    /* 0x30 unk_30[4]: u8. */
    Swap32(c + 0x34);           /* palLanguageId        */
}

void DemoWork_SwapForBigEndian(void* addr)
{
    uint8_t* d = (uint8_t*)addr;

    if (d == NULL)
        return;

    OptionsConfig_Swap(d + 0x000);      /* config    */
    /* 0x038 unk_38[200]: opaque. */
    Savegame_SwapForBigEndian(d + 0x100);
    /* 0x37C unk_37C[1148]: opaque. */
    Swap32(d + 0x7F8);                  /* frameCount */
    Swap16(d + 0x7FC);                  /* randSeed   */
}

void DemoFrames_SwapForBigEndian(void* addr, int byteSize)
{
    uint8_t* f = (uint8_t*)addr;
    int      i;

    if (f == NULL || byteSize < 16)
        return;

    for (i = 0; i + 16 <= byteSize; i += 16)
    {
        /* s_AnalogController: status u8, bitfield u8, then digitalButtons. */
        Swap16(f + i + 0x2);
        /* rightX/rightY/leftX/leftY and gameStateExpected..unk_A are all u8. */
        Swap32(f + i + 0xC);            /* randSeed */
    }
}

#else /* little-endian: the disc format is already host order */

void Savegame_SwapForBigEndian(void* addr)                { (void)addr; }
void DemoWork_SwapForBigEndian(void* addr)                { (void)addr; }
void DemoFrames_SwapForBigEndian(void* addr, int byteSize) { (void)addr; (void)byteSize; }

#endif

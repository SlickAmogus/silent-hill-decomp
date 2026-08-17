/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ipd_endian.c - byte-swap the IPD arrays ipd_reformat.c does not parse.
 *
 * Same split as lm_endian.c: ipd_reformat.c converts the structs that CONTAIN
 * POINTERS and aims the leaf arrays straight into the raw disc buffer --
 *
 *     dst->field_10         = (SVECTOR*)(base + field10_off);
 *     dst->subcellPositions = (SVECTOR*)(base + field14_off);
 *
 * -- with the comment "raw data in buffer, no reformatting needed", which is
 * true only on a little-endian host.
 *
 * THIS IS WHAT KEPT THE PS3 STREET INVISIBLE. subcellPositions is the rectangle
 * Gfx_ChunkSubcellVisibleCheck tests the viewer against:
 *
 *     if (p->vx < subcellX && subcellX < p->vy && p->vz < subcellZ && subcellZ < p->pad)
 *
 * With every s16 byte-reversed those comparisons cannot succeed, so the check
 * returned false for EVERY model buffer the PVS selected. Measured as
 * "[IPD-DRAW] pvsRun=20 pvsVisible=0" -- twenty buffers offered per second,
 * none of them accepted -- while the chunks themselves were loaded and matched
 * (loaded=4 cellMatch=4 drawn=4). Only Harry and the snow reached the screen.
 *
 * field_10 is the billboard position array Ipd_ChunkDraw walks alongside it,
 * and has the same shape and the same problem.
 *
 * NOT handled here: the collision sub-arrays in ParseIpdCollisionData
 * (splitVertices, surfaces, subcells, subcellRanges, ptr_18/28/2C) are aimed at
 * the raw buffer in exactly the same way and need the same treatment before
 * collision is trustworthy. They are a separate, larger surface and are
 * deliberately left for their own pass rather than bundled in blind.
 */
#include <stddef.h>
#include <stdint.h>

#include "game.h"
#include "bodyprog/bodyprog.h"   /* s_IpdModelBuffer */
#include "ipd_endian.h"
#include "sh_log.h"

#if defined(__BIG_ENDIAN__) || (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)

/* One IPD holds a few hundred model buffers at most; 4096 is far past any
 * retail file. On overflow keep converting rather than silently leaving
 * geometry in disc order -- a duplicate is possible in theory, invisible world
 * is certain otherwise -- and say so once. */
#define IPD_SEEN_MAX 4096
static const void* s_seen[IPD_SEEN_MAX];
static int         s_seenN;
static int         s_overflowLogged;

static void SwapU16Array(void* p, int n)
{
    uint8_t* b = (uint8_t*)p;
    int      i;

    for (i = 0; i < n; i++)
    {
        uint8_t t = b[i * 2];
        b[i * 2]     = b[i * 2 + 1];
        b[i * 2 + 1] = t;
    }
}

/* Returns 1 if this pointer was already converted in the current window. */
static int SeenOrAdd(const void* p)
{
    int i;

    if (p == NULL)
        return 1;

    for (i = 0; i < s_seenN; i++)
    {
        if (s_seen[i] == p)
            return 1;
    }

    if (s_seenN < IPD_SEEN_MAX)
    {
        s_seen[s_seenN++] = p;
    }
    else if (!s_overflowLogged)
    {
        s_overflowLogged = 1;
        SH_DBG("[IPD-ENDIAN] seen-set overflow at %d buffers; duplicates possible", IPD_SEEN_MAX);
    }

    return 0;
}

void Ipd_SwapPayloadBegin(void)
{
    s_seenN = 0;
}

void Ipd_SwapModelBufferPayload(struct _IpdModelBuffer* bufRaw)
{
    s_IpdModelBuffer* buf = (s_IpdModelBuffer*)bufRaw;

    if (buf == NULL)
        return;

    /* Both are SVECTOR arrays: four s16 each. subcellPositions uses them as a
     * rectangle (vx,vy = x range, vz,pad = z range), field_10 as a position
     * plus a type tag in `pad` -- the tag is a byte read through an s8 cast, so
     * swapping the halfword it lives in is what puts it back where the switch
     * in Ipd_ChunkDraw reads it. */
    if (buf->subcellPositions != NULL && buf->subcellCount > 0 &&
        !SeenOrAdd(buf->subcellPositions))
    {
        SwapU16Array(buf->subcellPositions, buf->subcellCount * 4);
    }

    if (buf->field_10 != NULL && buf->field_1 > 0 && !SeenOrAdd(buf->field_10))
    {
        SwapU16Array(buf->field_10, buf->field_1 * 4);
    }
}

#else /* little-endian: the disc format is already host order */

void Ipd_SwapPayloadBegin(void)                                  { }
void Ipd_SwapModelBufferPayload(struct _IpdModelBuffer* bufRaw)  { (void)bufRaw; }

#endif

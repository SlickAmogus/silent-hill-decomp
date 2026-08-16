/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * demo_endian.h - byte-swap the attract-demo disc structs after they are read.
 *
 * Big-endian consoles only (360, PS3). On little-endian hosts the entry points
 * still exist but are no-ops, so call sites need no #ifdef of their own.
 */
#ifndef DEMO_ENDIAN_H
#define DEMO_ENDIAN_H

#ifdef __cplusplus
extern "C" {
#endif

/* MISC/DEMO****.DAT -> s_DemoWork (config + savegame + frameCount + seed).
 * `addr` is the 2048-byte read buffer, i.e. DEMO_WORK(). */
void DemoWork_SwapForBigEndian(void* addr);

/* MISC/PLAY****.DAT -> s_DemoFrameData[]. `byteSize` is the file size; a
 * partial trailing record is ignored rather than half-swapped. */
void DemoFrames_SwapForBigEndian(void* addr, int byteSize);

/* The savegame alone, for the memcard path, which reads the same struct off a
 * save file rather than out of a demo blob. */
void Savegame_SwapForBigEndian(void* addr);

#ifdef __cplusplus
}
#endif

#endif /* DEMO_ENDIAN_H */

/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PC_BUILTIN_HIRES_H
#define PC_BUILTIN_HIRES_H

#ifdef __cplusplus
extern "C" {
#endif

/* The port's own hi-res textures and material maps, shipped in one packed
 * file (gamedata/hires.dat, written by tools/pack_builtin_hires.py). Entries
 * are named as the same file would be under gamedata/load ("BG/HP1F012/
 * 0_160_47_255.png"), so a loose file of that name replaces one. */

enum { PC_BUILTIN_HIRES_OFF = 0, PC_BUILTIN_HIRES_BEFORE_PACK = 1, PC_BUILTIN_HIRES_AFTER_PACK = 2 };

/* What applies now: the config value, or what the simple-mode preset says
 * (off on Original). Cached; PcBuiltinHires_ModeRefresh re-reads it. */
int  PcBuiltinHires_Mode(void);
void PcBuiltinHires_ModeRefresh(void);

int         PcBuiltinHires_Count(void);
const char* PcBuiltinHires_Name(int index);

/* The whole of one entry, by name (case-insensitive). Caller frees. */
unsigned char* PcBuiltinHires_Read(const char* name, long* outSize);

#ifdef __cplusplus
}
#endif

#endif

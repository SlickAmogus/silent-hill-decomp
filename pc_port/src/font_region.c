/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "font_region.h"
#include "lang_text.h"
#include "main/fsqueue.h"
#include <stdlib.h>
#include "lang_ru.h"
#include "lang_ar.h"
#include "pc_title_style.h"

#include <string.h> /* memcpy */
#include <math.h>
#include "stb_truetype.h"

#include "game.h"
#include "bodyprog/bodyprog.h"           /* g_Font16AtlasImg */
#include "bodyprog/text/text_draw.h"     /* GLYPH_TABLE_ASCII_OFFSET, FONT_12X16_* */
#include "main/fileinfo.h"               /* g_GameRegion */
#include "hires_override.h"             /* the pinned grid override */
#include "pc_big_lm.h"                  /* Pc_LooseFOpen */
#include "pc_config.h"
#include "sh_log.h"

/* US kerning table — must stay byte-identical to FONT_12X16_GLYPH_WIDTHS in
 * text_draw.c (the draw sites read it through g_FontLayout on PC). */
static const unsigned char s_GlyphWidths_USA[84] = {
    3,  7,  7,  11, 11, 4,  10, 4,  6,  10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 4,  4,
    10, 11, 10, 8,  13, 12, 12, 12, 13, 11, 11, 13, 12, 9,  9,  12, 12, 13, 12, 13, 11,
    13, 12, 10, 11, 13, 12, 12, 12, 11, 12, 6,  4,  6,  8,  0,  3,  9,  10, 9,  9,  9,
    7,  11, 11, 6,  6,  10, 6,  13, 11, 10, 11, 10, 8,  8,  7,  10, 10, 12, 10, 10, 9
};

/* EUR: cells 0-83 identical to US; 84-119 accents, extracted from the
 * decrypted SLES-01514 BODYPROG at 0x8002689C (widths 0 = unused cells and
 * the zero-advance combining marks 114/119). */
static const unsigned char s_GlyphWidths_EUR[120] = {
    3,  7,  7,  11, 11, 4,  10, 4,  6,  10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 4,  4,
    10, 11, 10, 8,  13, 12, 12, 12, 13, 11, 11, 13, 12, 9,  9,  12, 12, 13, 12, 13, 11,
    13, 12, 10, 11, 13, 12, 12, 12, 11, 12, 6,  4,  6,  8,  0,  3,  9,  10, 9,  9,  9,
    7,  11, 11, 6,  6,  10, 6,  13, 11, 10, 11, 10, 8,  8,  7,  10, 10, 12, 10, 10, 9,
    11, 9,  9,  9,  9,  9,  0,  0,  9,  9,  9,  9,  9,  6,  6,  6,  6,  0,  11, 10,
    10, 10, 10, 10, 11, 0,  10, 10, 10, 10, 0,  8,  7,  12, 12, 0
};

/* Polish (pc_port/assets/gamedata/lang/pl.lang) is on no retail disc, so its
 * glyphs are built into the FONT16 atlas at load time — see
 * Font_PatchPolishGlyphs. Four blank accent cells (90/91/101/109, width 0 in
 * retail) and four of the six cells past the 120-glyph count but inside the
 * 21x6 grid take the new letterforms; the rest of Polish composes from the
 * existing acute mark. Widths mirror each glyph's base letter. This layout is
 * installed only while the Polish pack is active, so every other language
 * keeps the retail table byte-for-byte. */
static const unsigned char s_GlyphWidths_EUR_PL[126] = {
    3,  7,  7,  11, 11, 4,  10, 4,  6,  10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 4,  4,
    10, 11, 10, 8,  13, 12, 12, 12, 13, 11, 11, 13, 12, 9,  9,  12, 12, 13, 12, 13, 11,
    13, 12, 10, 11, 13, 12, 12, 12, 11, 12, 6,  4,  6,  8,  0,  3,  9,  10, 9,  9,  9,
    7,  11, 11, 6,  6,  10, 6,  13, 11, 10, 11, 10, 8,  8,  7,  10, 10, 12, 10, 10, 9,
    11, 9,  9,  9,  9,  9,  9,  9,  9,  9,  9,  9,  9,  6,  6,  6,  6,  6,  11, 10,
    10, 10, 10, 10, 11, 9,  10, 10, 10, 10, 0,  8,  7,  12, 12, 0,
    /* 120-125: A-ogonek, E-ogonek, L-stroke, combining dot, spare, spare. */
    12, 11, 12, 0,  0,  0
};

/* Russian needs sixty-six letterforms, which no amount of free cells in the
 * retail atlas can hold, so its pack replaces the atlas outright with the one
 * the consolgames.ru PAL translation drew -- uppercase Cyrillic over the Latin
 * capitals, lowercase over the accent block. lang_ru.c already carries the byte
 * table for that layout, and those bytes deliberately avoid 0x96/0x9C/0xA1, the
 * three the retail EUR scheme special-cases, so Font_MapChar's existing
 * arithmetic (cell = byte - 0x27) addresses every one of them unchanged.
 * Latin CAPITALS are gone while this is active, exactly as on the fan disc; the
 * atlas is re-read on a language switch, so stepping off Russian restores it. */
#include "font_ru.inc"

static const s_FontLayout s_FontLayout_USA    = { 84,  240, 1, 0x10, 0x7FD3, 30, s_GlyphWidths_USA };
static const s_FontLayout s_FontLayout_EUR    = { 120, 128, 6, 0x0C, 0x3FF3, 31, s_GlyphWidths_EUR };
static const s_FontLayout s_FontLayout_EUR_PL = { 126, 128, 6, 0x0C, 0x3FF3, 31, s_GlyphWidths_EUR_PL };
/* Not const: a TrueType face brings its own letter spacing (Font_RuTtfLive). */
static s_FontLayout       s_FontLayout_EUR_RU = { 126, 128, 6, 0x0C, 0x3FF3, 31, FONT_RU_WIDTHS };

const s_FontLayout* g_FontLayout = &s_FontLayout_USA;

/* The Polish pack's byte window (0xA2-0xB3) overlaps letters a Cyrillic PAL
 * repaint puts in the same range, so the pack's decode branch is keyed on the
 * pack actually being active rather than on a wide glyph count — a fan disc
 * that extends the atlas to 126 cells reaches the same count. */
static int s_PolishLayoutActive;

/* Portuguese pack active: its accented CAPITALS draw as a combining mark plus
 * the base capital, the way retail builds A-acute and E-acute. */
static int s_PtLayoutActive;
static int s_RussianLayoutActive;
static unsigned char s_RuTtfWidths[126];
/* The Cyrillic advances in force. Text encoded while a TrueType face supplied
 * the font sends its two extra letters to cells 94 and 108 (s_RuYoCells), and
 * keeps doing so if the face is switched off before the next language load,
 * so the disc atlas then has to answer for those cells too. */
static unsigned char s_RuWidths[126];
static int           s_RuYoCells;
static void          FontRuWidthsSync(void);

/* The PAL cell grid on a disc that does not carry it.
 *
 * Its 126 cells are what every pack language draws through -- the accents the
 * four PAL languages need, and the cells Polish and Russian build their
 * letters into. On a USA or Japanese disc its VRAM home (768,128) belongs to
 * other art (Font_EurGridBacked), so the atlas is never UPLOADED there: it is
 * registered as a hi-res override keyed to the grid's tpage and CLUT -- the GL
 * texture the draw samples instead of VRAM -- and pinned, so the uploads that
 * own those cells (KONAMI, BG_ETC, TV2) neither stale it nor evict it. VRAM is
 * untouched, so the trees keep their texels and the font keeps its letters.
 *
 * Source: the installed HD font pack when it is PAL-shaped, else
 * gamedata/font/eur16.tim at native size. Russian always takes the TIM: its
 * pack replaces every cell with Cyrillic and a hi-res pack is Latin art. */
static unsigned char*     s_HiresGridHd; /* decoded PAL-shaped pack, pristine */
static int                s_HiresGridHdW, s_HiresGridHdH;
static int                s_HiresGridHdProbed;
static unsigned char*     s_HiresRuHd; /* decoded FONT16_RU, pristine */
static int                s_HiresRuHdW, s_HiresRuHdH;
static int                s_HiresRuHdProbed;
static int                s_HiresGridTimSeen;
static int                s_HiresGridLive;
/* Still registered after the layout leaves the grid. The frames already built
 * when a language switch lands carry the grid's tpage and CLUT, and two of them
 * are drawn after the switch; deleting the entry made those sample the art that
 * really lives at (768,128) -- a two-frame flash of coloured blocks. */
static int                s_HiresGridRegistered;
static unsigned long long s_HiresGridHash; /* source + pack flags it was built for */

#define EUR_ATLAS_PATH "gamedata/font/eur16.tim"
#define HD_FONT_PATH   "gamedata/load/1ST/FONT16.png"
/* Cyrillic HD: a PAL-shaped (21x6 cell) image carrying the Russian atlas's
 * cells in its own order (font_ru.inc). Separate from FONT16.png because the
 * Russian layout replaces every cell, so neither file can serve the other. */
#define HD_FONT_RU_PATH "gamedata/load/1ST/FONT16_RU.png"

/* The grid's retail PAL home and palette: tpage 12 at v 128, 64 units by 96
 * rows at 4bpp, CLUT (816,255). The override key must be exactly what
 * s_FontLayout_EUR's prims resolve to (tpageBase 0x0C, packedClut 0x3FF3). */
#define GRID_VRAM_X 768
#define GRID_VRAM_Y 128
#define GRID_VRAM_W 64
#define GRID_VRAM_H 96
#define GRID_CLUT_X 816
#define GRID_CLUT_Y 255

/* == FONT_12X16_LINE_COUNT_MAX (see font_region.h). Region-independent default
 * so USA and NTSC-J evaluate every site exactly as before; Font_ApplyRegionPatches
 * raises it to retail PAL's ten. */
int g_PcMapMsgLineMax = FONT_12X16_LINE_COUNT_MAX;

/* Atlas cells the Polish patch writes. */
#define PL_CELL_a_OGONEK 90
#define PL_CELL_e_OGONEK 91
#define PL_CELL_l_STROKE 101
#define PL_CELL_z_DOT    109
#define PL_CELL_A_OGONEK 120
#define PL_CELL_E_OGONEK 121
#define PL_CELL_L_STROKE 122
#define PL_CELL_DOT_MARK 123
#define PL_CELL_ACUTE    119 /* retail combining acute, reused for c/n/s/z */

/* Portuguese capital marks. They reuse the POLISH cells: Portuguese text never
 * contains a Polish letter, and Pc_LangInit re-reads FONT16 from the disc on
 * every language switch, so each language gets a clean atlas to build into. */
#define PT_CELL_A_TILDE  90
#define PT_CELL_O_TILDE  91
#define PT_CELL_A_CIRC   101
#define PT_CELL_E_CIRC   109
#define PT_CELL_O_CIRC   120
#define PT_CELL_A_GRAVE  121
#define PT_CELL_I_ACUTE  122
#define PT_CELL_U_ACUTE  123
#define CELL_NTILDE      102

/* Polish text bytes. The pack loader emits these; 0xA2..0xB3 are bytes the
 * retail EUR drawer sends to atlas cells 130..147 — past the grid, so it
 * draws nothing — and no PAL disc string contains them. `base` 0 means the
 * cell is a finished glyph; otherwise `cell` is a combining mark drawn 3px
 * above `base`, exactly how retail builds its uppercase accents. */
typedef struct {
    unsigned char byte;
    unsigned char cell;
    char          base;
} s_PolishChar;

static const s_PolishChar s_PolishChars[] = {
    { 0xA2, PL_CELL_a_OGONEK, 0   }, /* a-ogonek */
    { 0xA3, PL_CELL_ACUTE,    'c' }, /* c-acute  */
    { 0xA4, PL_CELL_e_OGONEK, 0   }, /* e-ogonek */
    { 0xA5, PL_CELL_l_STROKE, 0   }, /* l-stroke */
    { 0xA6, PL_CELL_ACUTE,    'n' }, /* n-acute  */
    { 0xA7, 104,              0   }, /* o-acute -- retail Latin-1 cell */
    { 0xA8, PL_CELL_ACUTE,    's' }, /* s-acute  */
    { 0xA9, PL_CELL_ACUTE,    'z' }, /* z-acute  */
    { 0xAA, PL_CELL_z_DOT,    0   }, /* z-dot    */
    { 0xAB, PL_CELL_A_OGONEK, 0   }, /* A-ogonek */
    { 0xAC, PL_CELL_ACUTE,    'C' }, /* C-acute  */
    { 0xAD, PL_CELL_E_OGONEK, 0   }, /* E-ogonek */
    { 0xAE, PL_CELL_L_STROKE, 0   }, /* L-stroke */
    { 0xAF, PL_CELL_ACUTE,    'N' }, /* N-acute  */
    { 0xB0, PL_CELL_ACUTE,    'O' }, /* O-acute  */
    { 0xB1, PL_CELL_ACUTE,    'S' }, /* S-acute  */
    { 0xB2, PL_CELL_ACUTE,    'Z' }, /* Z-acute  */
    { 0xB3, PL_CELL_DOT_MARK, 'Z' }  /* Z-dot    */
};

/* Fan-translation patches repaint FONT16 glyphs on the disc and retune the
 * BODYPROG kerning table to match (e.g. the Spanish fandub turns ';' into a
 * full-width 'á'). Swap in the disc's widths, everything else unchanged.
 *
 * `count` comes from the disc too, because a patch can also make the atlas
 * BIGGER: retail PAL declares 120 glyphs but its grid is 21x6, and the Russian
 * consolgames.ru repaint fills the six spare cells (120-125) with ъ ы ь э ю я
 * and extends the kerning table to match. Rendered at the retail count those
 * six letters fail Font_MapChar's range check and vanish from every line of
 * text on the disc. */
void Font_SetGlyphWidths(const unsigned char* widths, int count)
{
    static s_FontLayout  s_overrideLayout;
    static unsigned char s_overrideWidths[FONT_ATLAS_CELL_MAX];

    if (count < 1)
        return;
    if (count > FONT_ATLAS_CELL_MAX)
        count = FONT_ATLAS_CELL_MAX;

    memcpy(s_overrideWidths, widths, (size_t)count);
    s_overrideLayout             = *g_FontLayout;
    s_overrideLayout.glyphCount  = count;
    s_overrideLayout.glyphWidths = s_overrideWidths;
    g_FontLayout                 = &s_overrideLayout;
}

int Font_MapChar(unsigned int charCode, s_GlyphEmit emits[2])
{
    const s_FontLayout* layout = g_FontLayout;
    int                 cell;

    if (charCode < 0x80)
    {
        cell = (int)charCode - GLYPH_TABLE_ASCII_OFFSET;
    }
    else if (layout->glyphCount <= FONT_12X16_GLYPH_COUNT)
    {
        /* No accent cells in the US atlas. Fan-translated USA discs unlock
         * the port's Latin-1 menu translations (lang_menu.c), so instead of
         * silently dropping the byte, render the unaccented base letter —
         * "Vibracion" beats "Vibracin". Inverted punctuation has no base and
         * is dropped. Vanilla US text never contains bytes >= 0x80, so this
         * path can't affect it. */
        switch (charCode)
        {
            case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE4: cell = 'a'; break;
            case 0xE7:                                  cell = 'c'; break;
            case 0xE8: case 0xE9: case 0xEA: case 0xEB: cell = 'e'; break;
            case 0xEC: case 0xED: case 0xEE: case 0xEF: cell = 'i'; break;
            case 0xF1:                                  cell = 'n'; break;
            case 0xF2: case 0xF3: case 0xF4: case 0xF5: case 0xF6: cell = 'o'; break;
            case 0xF9: case 0xFA: case 0xFB: case 0xFC: cell = 'u'; break;
            case 0xC0: case 0xC1: case 0xC2: case 0xC3: case 0xC4: cell = 'A'; break;
            case 0xC7:                                  cell = 'C'; break;
            case 0xC8: case 0xC9: case 0xCA: case 0xCB: cell = 'E'; break;
            case 0xCC: case 0xCD:                       cell = 'I'; break;
            case 0xD1:                                  cell = 'N'; break;
            case 0xD2: case 0xD3: case 0xD5: case 0xD6: cell = 'O'; break;
            case 0xD9: case 0xDA: case 0xDC:            cell = 'U'; break;
            case 0x9C:                                  cell = 'o'; break;
            case 0x96:                                  cell = '-'; break;
            /* The PAL languages now run on this atlas too (their packs), and
             * these three are common enough that dropping them would be read
             * as missing text: Spanish opens 342 sentences with an inverted
             * question mark and German writes 191 sharp s. The inverted
             * exclamation has no home here -- the US atlas starts above '!'
             * and the drawer rewrites that byte anyway -- so it still goes. */
            case 0xBF:                                  cell = '?'; break;
            case 0x85:                                  cell = '.'; break;
            case 0xDF:
            {
                /* No sharp s in this atlas, and "ss" is what German itself
                 * writes without one. Two emissions, both advancing. */
                int ss = 's' - GLYPH_TABLE_ASCII_OFFSET;

                emits[0].cell    = ss;
                emits[0].dy      = 0;
                emits[0].advance = layout->glyphWidths[ss];
                emits[1].cell    = ss;
                emits[1].dy      = 0;
                emits[1].advance = layout->glyphWidths[ss];
                return 2;
            }
            default: return 0;
        }
        cell -= GLYPH_TABLE_ASCII_OFFSET;
    }
    else
    {
        /* Portuguese accented capitals: a combining mark plus the base
         * capital, exactly how retail draws A-acute and E-acute. Ahead of the
         * retail scheme, which would otherwise fold these into its 0x80-0xBF
         * arithmetic and lose them. */
        if (s_PtLayoutActive)
        {
            int mark = -1;
            int base = 0;

            switch (charCode)
            {
                case 0xC3: mark = PT_CELL_A_TILDE; base = 'A'; break;
                case 0xD5: mark = PT_CELL_O_TILDE; base = 'O'; break;
                case 0xC2: mark = PT_CELL_A_CIRC;  base = 'A'; break;
                case 0xCA: mark = PT_CELL_E_CIRC;  base = 'E'; break;
                case 0xD4: mark = PT_CELL_O_CIRC;  base = 'O'; break;
                case 0xC0: mark = PT_CELL_A_GRAVE; base = 'A'; break;
                case 0xCD: mark = PT_CELL_I_ACUTE; base = 'I'; break;
                case 0xDA: mark = PT_CELL_U_ACUTE; base = 'U'; break;
                default: break;
            }
            if (mark >= 0)
            {
                base             -= GLYPH_TABLE_ASCII_OFFSET;
                emits[0].cell    = mark;
                emits[0].dy      = -3; /* the lift retail gives its own A-acute */
                emits[0].advance = 0;
                emits[1].cell    = base;
                emits[1].dy      = 0;
                emits[1].advance = layout->glyphWidths[base];
                return 2;
            }
        }

        /* Polish, when its pack is active. Ahead of the retail scheme because
         * these bytes would otherwise fall into the 0x80-0xBF arithmetic and
         * be dropped. */
        if (s_PolishLayoutActive && charCode >= 0xA2 && charCode <= 0xB3)
        {
            const s_PolishChar* pc = &s_PolishChars[charCode - 0xA2];
            int                 base;

            if (pc->base == 0)
            {
                emits[0].cell    = pc->cell;
                emits[0].dy      = 0;
                emits[0].advance = layout->glyphWidths[pc->cell];
                return 1;
            }

            base             = pc->base - GLYPH_TABLE_ASCII_OFFSET;
            emits[0].cell    = pc->cell;
            /* Marks sit at the top of their own cell, so a capital (ink from
             * y=0) needs them lifted clear the way retail does it, while a
             * lowercase letter (x-height starts at y=4) wants them in place —
             * that is where retail bakes the accent on its own o-acute. */
            emits[0].dy      = (pc->base >= 'A' && pc->base <= 'Z') ? -3 : 0;
            emits[0].advance = 0;
            emits[1].cell    = base;
            emits[1].dy      = 0;
            emits[1].advance = layout->glyphWidths[base];
            return 2;
        }

        /* Retail EUR accent scheme (from the SLES BODYPROG text drawer):
         * a few cp1252/legacy pre-remaps, direct Latin-1 lowercase cells at
         * byte-0x8B, and two-emission combining marks for uppercase. */
        switch (charCode)
        {
            case 0x96: cell = '-' - GLYPH_TABLE_ASCII_OFFSET; break; /* en dash */
            case 0x9C: cell = 118; break;                           /* oe ligature */
            case 0xA1: cell = 116; break;                           /* inverted ! */
            case 0xBF: cell = 115; break;                           /* inverted ? */
            case 0xC7: cell = 117; break;                           /* C cedilla */

            default:
                if (charCode >= 0xDF && charCode != 0xFD)
                {
                    cell = (int)charCode - 0x8B;
                }
                else if (charCode >= 0xC0)
                {
                    /* 0xFD (y-acute) rides this path too — retail quirk:
                     * it degrades to diaeresis mark + '*' like the
                     * unsupported uppercase accents. */
                    /* Uppercase accent: zero-advance mark above, then the base
                     * letter (only A-acute/E-acute/A-O-U-diaeresis have real
                     * bases; the rest degrade to '*' exactly like retail). */
                    int base;

                    /* The PAL Arabic patch edits three constants of this
                     * scheme in its BODYPROG: every mark comes from cell 119,
                     * and 0xCD (not 0xD6) gets a real base, 'I'. */
                    if (Pc_ArDisc() == AR_DISC_PAL_AHMED)
                    {
                        switch (charCode)
                        {
                            case 0xC1:
                            case 0xC4: base = 'A' - GLYPH_TABLE_ASCII_OFFSET; break;
                            case 0xC9: base = 'E' - GLYPH_TABLE_ASCII_OFFSET; break;
                            case 0xCD: base = 'I' - GLYPH_TABLE_ASCII_OFFSET; break;
                            case 0xDC: base = 'U' - GLYPH_TABLE_ASCII_OFFSET; break;
                            default:   base = '*' - GLYPH_TABLE_ASCII_OFFSET; break;
                        }

                        emits[0].cell    = 119;
                        emits[0].dy      = -3;
                        emits[0].advance = 0;
                        emits[1].cell    = base;
                        emits[1].dy      = 0;
                        emits[1].advance = layout->glyphWidths[base];
                        return 2;
                    }

                    switch (charCode)
                    {
                        case 0xC1:
                        case 0xC4: base = 'A' - GLYPH_TABLE_ASCII_OFFSET; break;
                        case 0xC9: base = 'E' - GLYPH_TABLE_ASCII_OFFSET; break;
                        case 0xD6: base = 'O' - GLYPH_TABLE_ASCII_OFFSET; break;
                        case 0xDC: base = 'U' - GLYPH_TABLE_ASCII_OFFSET; break;
                        default:   base = '*' - GLYPH_TABLE_ASCII_OFFSET; break;
                    }

                    emits[0].cell    = (charCode == 0xC1 || charCode == 0xC9) ? 119 : 114;
                    emits[0].dy      = -3;
                    emits[0].advance = 0;
                    emits[1].cell    = base;
                    emits[1].dy      = 0;
                    emits[1].advance = layout->glyphWidths[base];
                    return 2;
                }
                else
                {
                    cell = (int)charCode - GLYPH_TABLE_ASCII_OFFSET; /* Retail arithmetic for 0x80-0xBF. */
                }
                break;
        }
    }

    if (cell < 0 || cell >= layout->glyphCount)
    {
        return 0;
    }

    emits[0].cell    = cell;
    emits[0].dy      = 0;
    emits[0].advance = layout->glyphWidths[cell];
    return 1;
}

/* One overlaid pixel of a built glyph: palette index `v` at cell-local x/y. */
typedef struct {
    unsigned char x, y, v;
} s_GlyphPix;

typedef struct {
    unsigned char cell;     /* destination atlas cell */
    short         srcCell;  /* base letter to copy first, -1 = start blank */
    unsigned char pixOff;   /* into s_PolishPix */
    unsigned char pixCount;
} s_GlyphBuild;

/* Diacritics follow the atlas's own idioms so the additions sit right next to
 * retail glyphs: the ogonek is the c-cedilla hook (cell 92) moved under the
 * letter's right side, the z-dot is the 'i' tittle (cell 66), and both keep
 * the font's 1-index drop shadow. */
static const s_GlyphPix s_PolishPix[] = {
    /* U+0105 a-ogonek */ { 7,13,0xA}, { 5,14,0xA}, { 6,14,0xA}, { 8,14,0x1}, { 6,15,0x1}, { 7,15,0x1},
    /* U+0119 e-ogonek */ { 6,13,0xA}, { 4,14,0xA}, { 5,14,0xA}, { 7,14,0x1}, { 5,15,0x1}, { 6,15,0x1},
    /* U+0142 l-stroke */ { 4, 5,0xA}, { 4, 6,0xA}, { 3, 6,0xA}, { 3, 7,0xA}, { 0, 7,0xA}, { 0, 8,0xA}, { 5, 5,0x1}, { 5, 6,0x1}, { 1, 9,0x1},
    /* U+017C z-dot    */ { 2, 1,0xA}, { 3, 1,0xA}, { 2, 2,0xB}, { 3, 2,0xB}, { 4, 2,0x1}, { 2, 3,0x1}, { 3, 3,0x1},
    /* U+0104 A-ogonek */ { 9,13,0xA}, { 7,14,0xA}, { 8,14,0xA}, {10,14,0x1}, { 8,15,0x1}, { 9,15,0x1},
    /* U+0118 E-ogonek */ { 7,13,0xA}, { 5,14,0xA}, { 6,14,0xA}, { 8,14,0x1}, { 6,15,0x1}, { 7,15,0x1},
    /* U+0141 L-stroke */ { 4, 5,0xA}, { 4, 6,0xA}, { 3, 6,0xA}, { 3, 7,0xA}, { 0, 7,0xA}, { 0, 8,0xA}, { 5, 5,0x1}, { 5, 6,0x1}, { 1, 9,0x1},
    /* combining dot   */ { 4, 0,0xA}, { 5, 0,0xA}, { 4, 1,0xB}, { 5, 1,0xB}, { 6, 1,0x1}, { 4, 2,0x1}, { 5, 2,0x1}
};

/* Copying the base letter (rather than shipping whole bitmaps) keeps the
 * letterform whatever the loaded FONT16 actually draws, so a repainted or
 * fan-patched atlas stays self-consistent. */
static const s_GlyphBuild s_PolishGlyphs[] = {
    { PL_CELL_a_OGONEK, 58, 0,  6 }, /* 'a' */
    { PL_CELL_e_OGONEK, 62, 6,  6 }, /* 'e' */
    { PL_CELL_l_STROKE, 69, 12, 9 }, /* 'l' */
    { PL_CELL_z_DOT,    83, 21, 7 }, /* 'z' */
    { PL_CELL_A_OGONEK, 26, 28, 6 }, /* 'A' */
    { PL_CELL_E_OGONEK, 30, 34, 6 }, /* 'E' */
    { PL_CELL_L_STROKE, 37, 40, 9 }, /* 'L' */
    { PL_CELL_DOT_MARK, -1, 49, 7 }
};

/* consolgames' uppercase Э, and the spare cell it is copied to. */
#define RU_CELL_E_OBERT 87
#define RU_CELL_E_ALT   90

#define ATLAS_COLS 21
#define CELL_W     12
#define CELL_H     16
#define FONT_PAGE_PX 256 /* one 4bpp texture page; 21 cells of 12 use 252 of it */

static unsigned int PixGet(const unsigned char* p, int stride, int x, int y)
{
    unsigned char b = p[(y * stride) + (x >> 1)];
    return (x & 1) ? (unsigned int)(b >> 4) : (unsigned int)(b & 0xF);
}

static void PixSet(unsigned char* p, int stride, int x, int y, unsigned int v)
{
    unsigned char* b = &p[(y * stride) + (x >> 1)];

    *b = (x & 1) ? (unsigned char)((*b & 0x0F) | (v << 4))
                 : (unsigned char)((*b & 0xF0) | (v & 0xF));
}

/* ---- Portuguese letterforms, built from the atlas's own accents ----------
 *
 * Contributed with the pt translation. Portuguese needs 24 accented letters;
 * retail PAL draws all but ten. a-tilde and o-tilde have cells reserved
 * (88, 106) with real advances but ship BLANK, because no PAL language uses
 * them -- so pack text came out "N o" and "Op es". The eight accented capitals
 * degrade to a mark and a '*'.
 *
 * Every stroke is cut from the loaded atlas rather than drawn, so the ink,
 * the shadow and the palette match the font exactly and a repainted FONT16 is
 * followed for free. Cells that already hold ink are left alone, so a fan
 * repaint that fills them wins. */

static int CellBlank(const unsigned char* p, int stride, int cell)
{
    int ox = (cell % ATLAS_COLS) * CELL_W, oy = (cell / ATLAS_COLS) * CELL_H, x, y;

    for (y = 0; y < CELL_H; y++)
        for (x = 0; x < CELL_W; x++)
            if (PixGet(p, stride, ox + x, oy + y))
                return 0;
    return 1;
}

/* Twice the horizontal ink centre of a cell over rows y0.., or -1 if empty.
 * Doubled so the midpoint stays exact without a divide. */
static int CellInkCentre2(const unsigned char* p, int stride, int cell, int y0)
{
    int ox = (cell % ATLAS_COLS) * CELL_W, oy = (cell / ATLAS_COLS) * CELL_H;
    int mn = CELL_W, mx = -1, x, y;

    for (y = y0; y < CELL_H; y++)
        for (x = 0; x < CELL_W; x++)
            if (PixGet(p, stride, ox + x, oy + y))
            {
                if (x < mn) mn = x;
                if (x > mx) mx = x;
            }
    return (mx < 0) ? -1 : (mn + mx);
}

/* Ink bounding box of a cell over rows [y0, y1). Zero if those rows are empty. */
static int CellInkBox(const unsigned char* p, int stride, int cell, int y0, int y1,
                      int* x0, int* x1, int* yt, int* yb)
{
    int ox = (cell % ATLAS_COLS) * CELL_W, oy = (cell / ATLAS_COLS) * CELL_H, x, y, any = 0;

    *x0 = CELL_W; *x1 = -1; *yt = CELL_H; *yb = -1;
    for (y = y0; y < y1; y++)
        for (x = 0; x < CELL_W; x++)
            if (PixGet(p, stride, ox + x, oy + y))
            {
                any = 1;
                if (x < *x0) *x0 = x;
                if (x > *x1) *x1 = x;
                if (y < *yt) *yt = y;
                if (y > *yb) *yb = y;
            }
    return any;
}

/* a-tilde and o-tilde, built the way retail builds n-tilde: copy the base
 * letter, then lay n-tilde's own tilde over it, re-centred. The tilde is the
 * ink above the 'n' x-height, which is where the top of 'n' tells us to cut. */
static void Font_BuildTildeGlyphs(unsigned char* p, int stride)
{
    static const struct { unsigned char cell; char base; } s_Tilde[] = {
        { 88, 'a' }, { 106, 'o' }
    };
    int nCell = 'n' - GLYPH_TABLE_ASCII_OFFSET;
    int nOx   = (nCell % ATLAS_COLS) * CELL_W, nOy = (nCell / ATLAS_COLS) * CELL_H;
    int tOx   = (CELL_NTILDE % ATLAS_COLS) * CELL_W;
    int tOy   = (CELL_NTILDE / ATLAS_COLS) * CELL_H;
    int top   = CELL_H, ntC, i, x, y;

    for (y = 0; y < CELL_H && top == CELL_H; y++)
        for (x = 0; x < CELL_W; x++)
            if (PixGet(p, stride, nOx + x, nOy + y)) { top = y; break; }

    if (top < 2 || top == CELL_H || CellBlank(p, stride, CELL_NTILDE))
        return;
    ntC = CellInkCentre2(p, stride, CELL_NTILDE, top);

    for (i = 0; i < (int)(sizeof(s_Tilde) / sizeof(s_Tilde[0])); i++)
    {
        int bCell = s_Tilde[i].base - GLYPH_TABLE_ASCII_OFFSET;
        int bOx   = (bCell % ATLAS_COLS) * CELL_W, bOy = (bCell / ATLAS_COLS) * CELL_H;
        int dOx   = (s_Tilde[i].cell % ATLAS_COLS) * CELL_W;
        int dOy   = (s_Tilde[i].cell / ATLAS_COLS) * CELL_H;
        int bC, dx;

        if (!CellBlank(p, stride, s_Tilde[i].cell))
            continue;
        bC = CellInkCentre2(p, stride, bCell, top);
        if (bC < 0 || ntC < 0)
            continue;
        dx = (bC - ntC) >> 1;

        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++)
                PixSet(p, stride, dOx + x, dOy + y, PixGet(p, stride, bOx + x, bOy + y));

        for (y = 0; y < top; y++)
            for (x = 0; x < CELL_W; x++)
            {
                unsigned int v = PixGet(p, stride, tOx + x, tOy + y);

                if (v && x + dx >= 0 && x + dx < CELL_W)
                    PixSet(p, stride, dOx + x + dx, dOy + y, v);
            }
    }
}

/* One combining-mark cell per accented capital, so each accent is centred on
 * its own letter rather than sharing one mark. Each is dropped so its bottom
 * row matches the retail acute's: Font_MapChar then emits it with the same
 * dy of -3 retail uses for A-acute, and it lands at exactly that height. */
static void Font_BuildPtCapitalMarks(unsigned char* p, int stride)
{
    static const struct { unsigned char dst, src; char lowerBase, capital; } s_Marks[] = {
        { PT_CELL_A_TILDE, CELL_NTILDE,   'n', 'A' },
        { PT_CELL_O_TILDE, CELL_NTILDE,   'n', 'O' },
        { PT_CELL_A_CIRC,  87,            'a', 'A' },
        { PT_CELL_E_CIRC,  87,            'a', 'E' },
        { PT_CELL_O_CIRC,  87,            'a', 'O' },
        { PT_CELL_A_GRAVE, 85,            'a', 'A' },
        { PT_CELL_I_ACUTE, PL_CELL_ACUTE, 0,   'I' },
        { PT_CELL_U_ACUTE, PL_CELL_ACUTE, 0,   'U' }
    };
    int ax0, ax1, ayt, ayb, i, x, y;

    if (!CellInkBox(p, stride, PL_CELL_ACUTE, 0, CELL_H, &ax0, &ax1, &ayt, &ayb))
        return;

    for (i = 0; i < (int)(sizeof(s_Marks) / sizeof(s_Marks[0])); i++)
    {
        int src = s_Marks[i].src, dst = s_Marks[i].dst;
        int cap = s_Marks[i].capital - GLYPH_TABLE_ASCII_OFFSET;
        int lim = CELL_H;
        int mx0, mx1, myt, myb, cx0, cx1, cyt, cyb, dx, dy;
        int sOx = (src % ATLAS_COLS) * CELL_W, sOy = (src / ATLAS_COLS) * CELL_H;
        int dOx = (dst % ATLAS_COLS) * CELL_W, dOy = (dst / ATLAS_COLS) * CELL_H;

        if (s_Marks[i].lowerBase)
        {
            int lb = s_Marks[i].lowerBase - GLYPH_TABLE_ASCII_OFFSET;
            int bx0, bx1, byt, byb;

            if (!CellInkBox(p, stride, lb, 0, CELL_H, &bx0, &bx1, &byt, &byb))
                continue;
            lim = byt; /* the accent is whatever sits above the base's x-height */
        }
        if (!CellInkBox(p, stride, src, 0, lim, &mx0, &mx1, &myt, &myb) ||
            !CellInkBox(p, stride, cap, 0, CELL_H, &cx0, &cx1, &cyt, &cyb))
            continue;

        dy = ayb - myb;
        dx = ((cx0 + cx1) - (mx0 + mx1)) >> 1;

        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++)
                PixSet(p, stride, dOx + x, dOy + y, 0);

        for (y = 0; y < lim; y++)
            for (x = 0; x < CELL_W; x++)
            {
                unsigned int v = PixGet(p, stride, sOx + x, sOy + y);

                if (v && x + dx >= 0 && x + dx < CELL_W && y + dy >= 0 && y + dy < CELL_H)
                    PixSet(p, stride, dOx + x + dx, dOy + y + dy, v);
            }
    }
}

/* Portuguese: the two tildes every sentence needs, then the capital marks. */
void Font_PatchPortugueseGlyphs(void* pixels, int widthWords, int height)
{
    unsigned char* p      = (unsigned char*)pixels;
    int            stride = widthWords * 2;

    if (pixels == NULL || (widthWords * 4) < (ATLAS_COLS * CELL_W) || height < (6 * CELL_H))
        return;

    Font_BuildTildeGlyphs(p, stride);
    Font_BuildPtCapitalMarks(p, stride);
    SH_LOG("[FONT] Portuguese glyphs built into FONT16");
}

void Font_UsePortugueseLayout(void)
{
    /* From the PAL base ONLY. These layouts draw from the PAL grid at
     * (768,128); accepting the US base promoted a disc that has nothing there
     * into reading it anyway, which is why every non-English Latin language
     * was corrupt on a US disc whether or not a font pack was installed. */
    if (g_FontLayout == &s_FontLayout_EUR)
    {
        /* The 126-cell layout, same as Polish: the capital marks live in cells
         * 120..123, past the 120 the plain PAL layout counts. */
        g_FontLayout     = &s_FontLayout_EUR_PL;
        s_PtLayoutActive = 1;
    }
}

/* Build the Polish letterforms into the freshly-read FONT16 pixel block,
 * before it is uploaded. Patching the source data rather than VRAM covers
 * every reload site (boot, Konami logo, title, save-select) for free and
 * needs no readback. `widthWords` is the TIM's 16-bit width; at 4bpp that is
 * 4 pixels per word. */
void Font_PatchPolishGlyphs(void* pixels, int widthWords, int height)
{
    unsigned char* p      = (unsigned char*)pixels;
    int            stride = widthWords * 2;
    int            i;

    /* Retail PAL FONT16 is a 21x6 grid of 12x16 cells = 252x96. */
    if (pixels == NULL || (widthWords * 4) < (ATLAS_COLS * CELL_W) || height < (6 * CELL_H))
    {
        SH_WARN("[FONT] Polish glyph patch skipped: atlas is %dx%d, need %dx%d",
                widthWords * 4, height, ATLAS_COLS * CELL_W, 6 * CELL_H);
        return;
    }

    for (i = 0; i < (int)(sizeof(s_PolishGlyphs) / sizeof(s_PolishGlyphs[0])); i++)
    {
        const s_GlyphBuild* g    = &s_PolishGlyphs[i];
        int                 dstX = (g->cell % ATLAS_COLS) * CELL_W;
        int                 dstY = (g->cell / ATLAS_COLS) * CELL_H;
        int                 x, y, j;

        for (y = 0; y < CELL_H; y++)
        {
            for (x = 0; x < CELL_W; x++)
            {
                unsigned int v = 0;

                if (g->srcCell >= 0)
                {
                    v = PixGet(p, stride,
                               ((g->srcCell % ATLAS_COLS) * CELL_W) + x,
                               ((g->srcCell / ATLAS_COLS) * CELL_H) + y);
                }
                PixSet(p, stride, dstX + x, dstY + y, v);
            }
        }

        for (j = 0; j < g->pixCount; j++)
        {
            const s_GlyphPix* q = &s_PolishPix[g->pixOff + j];

            PixSet(p, stride, dstX + q->x, dstY + q->y, q->v);
        }
    }

    SH_LOG("[FONT] Polish glyphs built into FONT16 (%d cells)",
           (int)(sizeof(s_PolishGlyphs) / sizeof(s_PolishGlyphs[0])));
}

void Font_UsePolishLayout(void)
{
    /* From the PAL base ONLY. These layouts draw from the PAL grid at
     * (768,128); accepting the US base promoted a disc that has nothing there
     * into reading it anyway, which is why every non-English Latin language
     * was corrupt on a US disc whether or not a font pack was installed. */
    if (g_FontLayout == &s_FontLayout_EUR)
    {
        g_FontLayout         = &s_FontLayout_EUR_PL;
        s_PolishLayoutActive = 1;
    }
}

/* Can a draw pointed at the PAL cell grid find the PAL atlas there?
 *
 * On a PAL disc the grid is real VRAM at (768,128). On a US or JP one that
 * address belongs to other art and always will: KONAMI.TIM (768,0 96x384) and
 * BG_ETC.TIM (768,0) cover it at boot, and from the mall onward map4_s03
 * re-uploads TV2.TIM to (800,0 64x256) on every visit -- its relocation away
 * from the font is `if (g_GameRegion == Region_EUR)` only (map4_s03.c:3891).
 * Whoever writes last wins, and the font cannot win a fight it has to keep
 * winning all session. So there the grid is backed without any upload, by a
 * pinned override built from eur16.tim (Font_HiresGridSync) -- which makes
 * that file the whole condition, opt-out through crossRegionLanguages.
 *
 * This is the one predicate that decides it, so the rule has a single owner.
 * Nothing may point the draw at that grid while this returns 0. */
int Font_EurGridBacked(void)
{
    if (g_GameRegion == Region_EUR)
        return 1;
    if (!g_PcConfig.crossRegionLanguages)
        return 0;
    if (!s_HiresGridTimSeen)
    {
        FILE* probe = fopen(EUR_ATLAS_PATH, "rb");

        if (probe == NULL)
        {
            static int s_warned;

            if (!s_warned)
            {
                s_warned = 1;
                SH_WARN("[FONT] %s is missing - a pack language draws base "
                        "letters from this disc's own atlas", EUR_ATLAS_PATH);
            }
            return 0;
        }
        fclose(probe);
        s_HiresGridTimSeen = 1;
    }
    return 1;
}

/* Draw from the PAL cell grid on a disc that does not carry it. No-op on a
 * PAL disc, which already does. Only the draw address moves: FONT16's
 * descriptor stays at this disc's own home, because the grid is fed by
 * Font_HiresGridSync and never by an upload. */
void Font_UseEurAtlas(void)
{
    if (g_GameRegion == Region_EUR)
        return;

    if (!Font_EurGridBacked())
    {
        SH_LOG("[FONT] keeping this disc's atlas: the PAL cell grid is not backed "
               "on this disc, so a pack language draws base letters");
        return;
    }

    if (g_FontLayout == &s_FontLayout_USA)
        g_FontLayout = &s_FontLayout_EUR;
}

int Font_RussianLayoutActive(void)
{
    return s_RussianLayoutActive;
}

void Font_UseRussianLayout(void)
{
    /* From the PAL base ONLY. These layouts draw from the PAL grid at
     * (768,128); accepting the US base promoted a disc that has nothing there
     * into reading it anyway, which is why every non-English Latin language
     * was corrupt on a US disc whether or not a font pack was installed. */
    if (g_FontLayout == &s_FontLayout_EUR)
    {
        s_RuYoCells                     = Font_RuTtfLive();
        FontRuWidthsSync();
        s_FontLayout_EUR_RU.glyphWidths = s_RuWidths;
        g_FontLayout                    = &s_FontLayout_EUR_RU;
        s_RussianLayoutActive           = 1;
    }
}

/* Replace the atlas with the Cyrillic one, cell for cell. */
static void FontPatchRussianGlyphs(void* pixels, int widthWords, int height)
{
    unsigned char* p      = (unsigned char*)pixels;
    int            stride = widthWords * 2;
    int            cell;

    if (pixels == NULL || (widthWords * 4) < (ATLAS_COLS * CELL_W) || height < (6 * CELL_H))
    {
        SH_WARN("[FONT] Cyrillic atlas skipped: FONT16 is %dx%d, need %dx%d",
                widthWords * 4, height, ATLAS_COLS * CELL_W, 6 * CELL_H);
        return;
    }

    for (cell = 0; cell < (int)(sizeof(FONT_RU_ATLAS) / sizeof(FONT_RU_ATLAS[0])); cell++)
    {
        const unsigned char* src  = FONT_RU_ATLAS[cell];
        int                  dstX = (cell % ATLAS_COLS) * CELL_W;
        int                  dstY = (cell / ATLAS_COLS) * CELL_H;
        int                  x, y;

        for (y = 0; y < CELL_H; y++)
        {
            for (x = 0; x < CELL_W; x++)
            {
                unsigned char b = src[(y * CELL_W + x) >> 1];

                PixSet(p, stride, dstX + x, dstY + y, (x & 1) ? (b >> 4) : (b & 0x0F));
            }
        }
    }
    if (s_RuYoCells)
    {
        static const unsigned char s_Yo[2][2] = { { 94, 31 }, { 108, 62 } }; /* to, from: capital and small ie */
        int i, x, y;

        for (i = 0; i < 2; i++)
            for (y = 0; y < CELL_H; y++)
                for (x = 0; x < CELL_W; x++)
                    PixSet(p, stride, (s_Yo[i][0] % ATLAS_COLS) * CELL_W + x, (s_Yo[i][0] / ATLAS_COLS) * CELL_H + y,
                           PixGet(p, stride, (s_Yo[i][1] % ATLAS_COLS) * CELL_W + x,
                                  (s_Yo[i][1] / ATLAS_COLS) * CELL_H + y));
    }

    SH_LOG("[FONT] Cyrillic atlas built into FONT16 (%d cells)",
           (int)(sizeof(FONT_RU_ATLAS) / sizeof(FONT_RU_ATLAS[0])));
}

/* The FONT16 upload site calls this for whichever pack is active: the hook
 * fires for any pack at all, so it cannot assume Polish. */

/* ---- The same built letters, on a hi-res font pack ----------------------
 *
 * Font_PatchPackGlyphs edits the native 4bpp atlas, but a hi-res pack replaces
 * that atlas through the override path instead, so its cells are whatever the
 * artist drew -- and nobody draws a-tilde or the Polish letters, because no
 * disc has them. Checked against the EU HD pack: the cells these cut FROM
 * (n-tilde, a-circumflex, a-grave, the acute mark) all have ink, and every
 * cell they write INTO is blank. So the same operations work; they just have
 * to run on the RGBA image.
 *
 * Everything here is a whole-cell copy, so it is scale-independent: the pack's
 * own scale is read off its size and the same cell arithmetic applies. No
 * second asset, nothing for an artist to redraw, and a pack painted tomorrow
 * picks the letters up for free.
 *
 * `scale` is pixels per atlas pixel (10 for a 2560x960 pack). */

#define HD_PIX(img, w, x, y) ((img) + (((size_t)(y) * (w) + (x)) * 4))

static void HdCellCopy(unsigned char* img, int w, int scale,
                       int dstCell, int srcCell)
{
    int sx = (srcCell % ATLAS_COLS) * CELL_W * scale;
    int sy = (srcCell / ATLAS_COLS) * CELL_H * scale;
    int dx = (dstCell % ATLAS_COLS) * CELL_W * scale;
    int dy = (dstCell / ATLAS_COLS) * CELL_H * scale;
    int y;

    for (y = 0; y < CELL_H * scale; y++)
        memcpy(HD_PIX(img, w, dx, dy + y), HD_PIX(img, w, sx, sy + y),
               (size_t)CELL_W * scale * 4);
}

/* Overlay the non-transparent pixels of rows [0, limit) of one cell onto
 * another, shifted by dx/dy atlas pixels. */
static void HdCellOverlay(unsigned char* img, int w, int scale,
                          int dstCell, int srcCell, int limit, int dx, int dy)
{
    int sx = (srcCell % ATLAS_COLS) * CELL_W * scale;
    int sy = (srcCell / ATLAS_COLS) * CELL_H * scale;
    int ox = (dstCell % ATLAS_COLS) * CELL_W * scale;
    int oy = (dstCell / ATLAS_COLS) * CELL_H * scale;
    int x, y;

    for (y = 0; y < limit * scale; y++)
        for (x = 0; x < CELL_W * scale; x++)
        {
            const unsigned char* s = HD_PIX(img, w, sx + x, sy + y);
            int                  tx = x + dx * scale;
            int                  ty = y + dy * scale;

            if (s[3] == 0 || tx < 0 || ty < 0 ||
                tx >= CELL_W * scale || ty >= CELL_H * scale)
                continue;
            memcpy(HD_PIX(img, w, ox + tx, oy + ty), s, 4);
        }
}

static int HdCellBlank(const unsigned char* img, int w, int scale, int cell)
{
    int ox = (cell % ATLAS_COLS) * CELL_W * scale;
    int oy = (cell / ATLAS_COLS) * CELL_H * scale;
    int x, y;

    for (y = 0; y < CELL_H * scale; y++)
        for (x = 0; x < CELL_W * scale; x++)
            if (HD_PIX(img, w, ox + x, oy + y)[3] != 0)
                return 0;
    return 1;
}

/* Ink box of a cell in ATLAS pixels, over atlas rows [y0, y1). */
static int HdCellInkBox(const unsigned char* img, int w, int scale, int cell,
                        int y0, int y1, int* x0, int* x1, int* yb)
{
    int ox = (cell % ATLAS_COLS) * CELL_W * scale;
    int oy = (cell / ATLAS_COLS) * CELL_H * scale;
    int x, y, any = 0;

    *x0 = CELL_W; *x1 = -1; *yb = -1;
    for (y = y0 * scale; y < y1 * scale; y++)
        for (x = 0; x < CELL_W * scale; x++)
            if (HD_PIX(img, w, ox + x, oy + y)[3] != 0)
            {
                int ax = x / scale, ay = y / scale;

                any = 1;
                if (ax < *x0) *x0 = ax;
                if (ax > *x1) *x1 = ax;
                if (ay > *yb) *yb = ay;
            }
    return any;
}

/* Build whatever the active language needs into a hi-res atlas. Mirrors
 * Font_PatchPackGlyphs, cell for cell. Returns non-zero if it changed it. */
/* Pixels per atlas pixel for an image already in the ACTIVE layout's shape,
 * or 0 if it is not a whole multiple of it. */
int Font_HiresAtlasScale(int w, int h)
{
    /* A texture page is 256 pixels at 4bpp (64 VRAM units), and 21 cells of 12
     * occupy 252 of them -- so the atlas is page-sized, NOT cell-sized. The US
     * strip is four pages across and one cell tall; the PAL grid is one page
     * across, and a converted pack carries only its first four rows, which is
     * every cell the strip can hold. */
    int us    = (g_FontLayout->rowsPerPage == 1);
    int baseW = us ? (FONT_PAGE_PX * 4) : FONT_PAGE_PX;
    int baseH = us ? CELL_H : (CELL_H * 4);
    int s     = (baseW > 0) ? (w / baseW) : 0;

    if (s < 1 || w % baseW != 0 || h < baseH * s)
        return 0;
    return s;
}

int Font_PatchPackGlyphsHires(unsigned char* rgba, int w, int h, int scale)
{
    int top, i, dummy;
    int nx0, nx1, nyb, tx0, tx1, tyb, ax0, ax1, ayb;

    if (rgba == NULL || scale < 1 || !(s_PtLayoutActive || s_PolishLayoutActive))
        return 0;
    if (w < ATLAS_COLS * CELL_W * scale || h < 4 * CELL_H * scale)
        return 0;

    /* a-tilde / o-tilde: the tilde is the ink above the 'n' x-height. */
    if (HdCellInkBox(rgba, w, scale, 'n' - GLYPH_TABLE_ASCII_OFFSET, 0, CELL_H,
                     &nx0, &nx1, &nyb))
    {
        int nTop = CELL_H;

        for (top = 0; top < CELL_H; top++)
        {
            if (HdCellInkBox(rgba, w, scale, 'n' - GLYPH_TABLE_ASCII_OFFSET,
                             top, top + 1, &dummy, &dummy, &dummy))
            {
                nTop = top;
                break;
            }
        }
        if (nTop >= 2 && nTop < CELL_H &&
            HdCellInkBox(rgba, w, scale, CELL_NTILDE, nTop, CELL_H, &tx0, &tx1, &tyb))
        {
            static const struct { unsigned char cell; char base; } s_T[] = {
                { 88, 'a' }, { 106, 'o' }
            };

            for (i = 0; i < (int)(sizeof(s_T) / sizeof(s_T[0])); i++)
            {
                int bc = s_T[i].base - GLYPH_TABLE_ASCII_OFFSET;
                int bx0, bx1, byb;

                if (!HdCellBlank(rgba, w, scale, s_T[i].cell))
                    continue;
                if (!HdCellInkBox(rgba, w, scale, bc, nTop, CELL_H, &bx0, &bx1, &byb))
                    continue;
                HdCellCopy(rgba, w, scale, s_T[i].cell, bc);
                HdCellOverlay(rgba, w, scale, s_T[i].cell, CELL_NTILDE, nTop,
                              ((bx0 + bx1) - (tx0 + tx1)) >> 1, 0);
            }
        }
    }

    if (!s_PtLayoutActive)
        return 1; /* Polish builds its own letters; only the tildes are shared */

    /* The accented capitals, each mark dropped to the retail acute's baseline. */
    if (HdCellInkBox(rgba, w, scale, PL_CELL_ACUTE, 0, CELL_H, &ax0, &ax1, &ayb))
    {
        static const struct { unsigned char dst, src; char lowerBase, capital; } s_M[] = {
            { PT_CELL_A_TILDE, CELL_NTILDE,   'n', 'A' },
            { PT_CELL_O_TILDE, CELL_NTILDE,   'n', 'O' },
            { PT_CELL_A_CIRC,  87,            'a', 'A' },
            { PT_CELL_E_CIRC,  87,            'a', 'E' },
            { PT_CELL_O_CIRC,  87,            'a', 'O' },
            { PT_CELL_A_GRAVE, 85,            'a', 'A' },
            { PT_CELL_I_ACUTE, PL_CELL_ACUTE, 0,   'I' },
            { PT_CELL_U_ACUTE, PL_CELL_ACUTE, 0,   'U' }
        };

        for (i = 0; i < (int)(sizeof(s_M) / sizeof(s_M[0])); i++)
        {
            int cap = s_M[i].capital - GLYPH_TABLE_ASCII_OFFSET;
            int lim = CELL_H;
            int mx0, mx1, myb, cx0, cx1, cyb, bx0, bx1, byb;
            int ox = (s_M[i].dst % ATLAS_COLS) * CELL_W * scale;
            int oy = (s_M[i].dst / ATLAS_COLS) * CELL_H * scale;
            int y;

            if (s_M[i].lowerBase)
            {
                int lb = s_M[i].lowerBase - GLYPH_TABLE_ASCII_OFFSET;
                int t;

                lim = CELL_H;
                for (t = 0; t < CELL_H; t++)
                    if (HdCellInkBox(rgba, w, scale, lb, t, t + 1, &bx0, &bx1, &byb))
                    {
                        lim = t;
                        break;
                    }
            }
            if (!HdCellInkBox(rgba, w, scale, s_M[i].src, 0, lim, &mx0, &mx1, &myb) ||
                !HdCellInkBox(rgba, w, scale, cap, 0, CELL_H, &cx0, &cx1, &cyb))
                continue;

            for (y = 0; y < CELL_H * scale; y++)
                memset(HD_PIX(rgba, w, ox, oy + y), 0, (size_t)CELL_W * scale * 4);

            HdCellOverlay(rgba, w, scale, s_M[i].dst, s_M[i].src, lim,
                          ((cx0 + cx1) - (mx0 + mx1)) >> 1, ayb - myb);
        }
    }
    return 1;
}

void Font_PatchPackGlyphs(void* pixels, int widthWords, int height)
{
    if (s_RussianLayoutActive)
    {
        FontPatchRussianGlyphs(pixels, widthWords, height);
        return;
    }
    if (s_PtLayoutActive)
    {
        Font_PatchPortugueseGlyphs(pixels, widthWords, height);
        return;
    }
    if (s_PolishLayoutActive)
    {
        Font_PatchPolishGlyphs(pixels, widthWords, height);
        return;
    }

    /* No pack, but a Russian-patched disc whose atlas puts Э on the byte this
     * engine reads as '~'. Copy that glyph to cell 90 -- a duplicate the
     * charset never addresses -- so the encoder can write it as 0x81 instead.
     * Without this the port's own Russian menu rows lose every capital Э
     * ("ЭЛТ", "Эйсес") and eat the letter after it. */
    if (Pc_RuDiscNeedsEFix() && pixels != NULL &&
        (widthWords * 4) >= (ATLAS_COLS * CELL_W) && height >= (6 * CELL_H))
    {
        unsigned char* p      = (unsigned char*)pixels;
        int            stride = widthWords * 2;
        int            sx     = (RU_CELL_E_OBERT % ATLAS_COLS) * CELL_W;
        int            sy     = (RU_CELL_E_OBERT / ATLAS_COLS) * CELL_H;
        int            dx     = (RU_CELL_E_ALT % ATLAS_COLS) * CELL_W;
        int            dy     = (RU_CELL_E_ALT / ATLAS_COLS) * CELL_H;
        int            x, y;

        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++)
                PixSet(p, stride, dx + x, dy + y, PixGet(p, stride, sx + x, sy + y));
    }
}

/* Back to the region's pristine base layout. Pc_LangInit is re-entrant (the
 * options menu re-runs it on every language step) and each run has to derive
 * fan-patch override vs Polish layout from scratch: EurFanFontInit judges the
 * disc table against the CURRENT layout's glyph count, and Font_UsePolishLayout
 * only installs over the untouched EUR base. Left as they were, stepping off
 * Polish (126 cells) made EurFanFontInit install a 120-cell override, and
 * stepping back onto Polish then refused the Polish layout -- its letters drew
 * with zero advance and folded into the next glyph until a restart. */
void Font_ResetLayout(void)
{
    s_PolishLayoutActive = 0;
    s_RussianLayoutActive = 0;
    s_PtLayoutActive = 0;

    g_FontLayout = (g_GameRegion == Region_EUR) ? &s_FontLayout_EUR : &s_FontLayout_USA;
}

void Font_ApplyRegionPatches(void)
{
    s_PolishLayoutActive = 0;
    s_RussianLayoutActive = 0;

    if (g_GameRegion != Region_EUR)
    {
        return;
    }

    g_FontLayout = &s_FontLayout_EUR;

    /* Retail PAL lays out ten message lines, not nine (see font_region.h). */
    g_PcMapMsgLineMax = 10;

    /* PAL FONT16.TIM is a 21x6 grid that cannot sit at the US strip home
     * (0,496): retail SLES places it at (768,128) in tpage 12, CLUT (816,255). */
    g_Font16AtlasImg.tPage[0] = 0;
    g_Font16AtlasImg.tPage[1] = 12;
    g_Font16AtlasImg.u        = 0;
    g_Font16AtlasImg.v        = 128;
    g_Font16AtlasImg.clutX    = 816;
    g_Font16AtlasImg.clutY    = 255;

    Gfx_StringLightGreyColorPatch(64, 64, 64);

    /* PAL TITLE_E.TIM is a 4bpp 320x96 logo+copyright block (the US one is a
     * full 8bpp 320x480 title picture) — retail SLES loads it tpage-aligned
     * at (896,0) and composes the title as black + logo + fog. The 16-entry
     * CLUT keeps the US title-CLUT home (224,15). The matching draw is
     * Pc_TitleLogoDrawEur() in title.c. */
    Pc_TitleStyleApplyDesc();

    /* Exterior tree/branch billboards (Gfx_BillboardDraw) sample BG_ETC
     * texels (0..63,128..191) — on PAL that band is resliced to
     * (128..191,0..63) and its old home is the FONT16 atlas. Move the UV
     * table (same reslice transform as the particle sprite band). */
    {
        int i;
        for (i = 0; i < 3; i++)
        {
            D_800AE4DC[i].field_8 += 128; /* u  0   -> 128 */
            D_800AE4DC[i].field_A += 128; /* u  63  -> 191 */
            D_800AE4DC[i].field_9 -= 128; /* v  128 -> 0   */
            D_800AE4DC[i].field_B -= 128; /* v  191 -> 63  */
        }
    }

    /* PAL item-model packs (IT_00x.TMD / UNQxx.TMD) bake their palette ids at
     * the EUR retail CLUT homes — retail SLES moved this whole desc family to
     * the bottom-right VRAM block because PAL's taller 256-line framebuffers
     * cover the US homes. The PAL TMDs are NOT byte-identical to US: every
     * textured prim's clut word is the US id + the home delta. Upload the
     * item palettes where those prims point or every inventory/pickup preview
     * samples an empty palette (renders black). Values byte-verified against
     * the decrypted EUR BODYPROG desc cluster. */
    {
        extern s_FsImageDesc g_InventoryKeyItemTextureImg; /* TIM01..06, per-map key items */
        extern s_FsImageDesc g_FirstAidKitItemTextureImg;  /* TIM00, common items */
        extern s_FsImageDesc D_800A9074;                   /* TIM07, always-loaded pack */
        extern s_FsImageDesc D_800A907C;                   /* FOOK, map5_s01 meat hook */

        g_InventoryKeyItemTextureImg.clutX = 912; g_InventoryKeyItemTextureImg.clutY = 480;
        g_FirstAidKitItemTextureImg.clutX  = 928; g_FirstAidKitItemTextureImg.clutY  = 480;
        D_800A9074.clutX                   = 896; D_800A9074.clutY                   = 480;
        D_800A907C.clutX                   = 896; D_800A907C.clutY                   = 488;
        /* Do NOT retarget D_800A9084 (BLD, combat-blood texture) into this family.
         * It looks like an item CLUT but its ONLY consumer is the blood-particle
         * emit (func_80060044/func_800611C0/func_80062708 in bodyprog_8005E0DC.c),
         * which HARD-CODES the CLUT word to VRAM X=304 (low-6 field 0x13) and never
         * reads the desc. Moving the upload to (944,480) — as 534b12d6b did — left the
         * emit sampling an empty (304,row) CLUT on EUR, so all spray/pool/cloud blood
         * rendered invisible (subtract/add of zero = nothing). (304,0..15) is safe on
         * the port (framebuffers start at y=32), so its US home is correct for EUR too.
         * Unlike the item descs above, whose PAL TMD data BAKES the (896..928,480) homes. */
    }

    SH_LOG("[FONT] EUR layout installed: FONT16 -> (768,128) tpage 12, clut (816,255); item CLUTs -> (896..928,480)");
}

/* Re-read FONT16 and upload it NOW, rather than queueing it.
 *
 * A language switch changes the layout (the glyph widths, and for Russian the
 * whole atlas) the instant it happens, but the queued re-read lands a frame or
 * more later -- so for those frames the old pixels are drawn at the new
 * language's advances, which is the "delayed change" a Russian switch showed.
 * Doing the read and the LoadImage inline keeps the two in step. */
static unsigned char* FontReadFile(const char* path, unsigned int* outSize, long cap)
{
    FILE*          f = fopen(path, "rb");
    long           n;
    unsigned char* buf;

    if (f == NULL)
    {
        SH_WARN("[FONT] %s is missing", path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (n > 0 && n < cap) ? (unsigned char*)malloc((size_t)n) : NULL;
    if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n)
    {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *outSize = (unsigned int)n;
    return buf;
}

void Font_AtlasReloadNow(void)
{
    const s_FileInfo*   info = &g_FileTable[FILE_1ST_FONT16_TIM];
    unsigned int        size = (unsigned int)info->blockCount << 8;
    unsigned char*      raw;
    TIM_IMAGE           tim;
    RECT                rect;

    if (size == 0)
        return;

    raw = Pc_LangReadDiscFile(info->startSector, size);
    if (raw == NULL)
    {
        SH_WARN("[FONT] could not re-read FONT16 - the atlas keeps the old language's glyphs");
        return;
    }

    OpenTIM((u_long*)raw);
    if (ReadTIM(&tim) != NULL)
    {
        Font_PatchPackGlyphs(tim.paddr, tim.prect->w, tim.prect->h);

        rect   = *tim.prect;
        rect.x = g_Font16AtlasImg.u + ((g_Font16AtlasImg.tPage[1] & 0xF) << 6);
        rect.y = g_Font16AtlasImg.v + ((g_Font16AtlasImg.tPage[1] << 4) & 0x100);
        LoadImage(&rect, (u_long*)tim.paddr);

        if (tim.caddr != NULL)
        {
            rect   = *tim.crect;
            rect.x = g_Font16AtlasImg.clutX;
            rect.y = g_Font16AtlasImg.clutY;
            LoadImage(&rect, (u_long*)tim.caddr);
        }
        DrawSync(0);
    }
    free(raw);
}

/* Re-lay a FONT16 atlas into the shape of the home it is about to be uploaded
 * to -- the DISC's shape, not the active layout's. On a US or JP disc the
 * layout can be the PAL grid while the upload still goes to the US strip at
 * (0,496): the grid there is a pinned override (Font_HiresGridSync), and the
 * native strip stays a strip, or 64 grid rows written from row 496 run off
 * the bottom of VRAM and leave the strip holding cells 0..20 only.
 *
 * A font pack replaces 1ST/FONT16.TIM wholesale, but the two regions store the
 * same glyphs in different shapes: the US atlas is one strip 256 VRAM units
 * wide and 16 rows tall, holding four pages of 21 glyphs; the PAL one is a
 * 64x96 grid of 21 glyphs per row. The upload DESTINATION comes from the image
 * descriptor rather than from the file, so a pack built for the other region
 * is written at the wrong shape and smears across VRAM. That is what "the font
 * pack has to match your disc" has always meant.
 *
 * Nothing is lost in between. Cell N is cell N in both -- only its position
 * differs -- so a pack can simply be re-laid-out. Only the 84 cells the US
 * strip can hold are moved; converting TO the PAL grid therefore writes just
 * its first four rows, leaving rows 4 and 5 (the accents, which a US pack has
 * no opinion about) as they were in VRAM.
 *
 * A pack already in the right shape is left completely alone, so no existing
 * pack changes behaviour. Returns non-zero when it converted. */
#define FONT_CELL_UNITS 3                      /* 12px at 4bpp */
#define FONT_CELL_BYTES (FONT_CELL_UNITS * 2)
#define FONT_US_UNITS   256
#define FONT_EUR_UNITS  64
#define FONT_COLS       21

static unsigned char s_AtlasFit[FONT_EUR_UNITS * 2 * 64];

int Font_FitAtlasToLayout(void** pixels, int* w, int* h)
{
    const unsigned char* src = (const unsigned char*)*pixels;
    int  wantEur = (g_GameRegion == Region_EUR);
    int  isUs    = (*w == FONT_US_UNITS && *h == 16);
    int  isEur   = (*w == FONT_EUR_UNITS && *h >= 64);
    int  c;

    if (src == NULL || (isUs == isEur))
        return 0; /* not a shape this knows; leave it be */
    if (isUs == !wantEur)
        return 0; /* already what this disc's home wants -- the common case */

    for (c = 0; c < FONT_COLS * 4; c++)
    {
        int  col = c % FONT_COLS;
        int  row = c / FONT_COLS;
        int  r;

        for (r = 0; r < 16; r++)
        {
            const unsigned char* from;
            unsigned char*       to;

            if (isUs) /* strip -> grid */
            {
                from = src + (size_t)r * FONT_US_UNITS * 2
                     + (size_t)(row * 64 + col * FONT_CELL_UNITS) * 2;
                to   = s_AtlasFit + (size_t)(row * 16 + r) * FONT_EUR_UNITS * 2
                     + (size_t)col * FONT_CELL_UNITS * 2;
            }
            else /* grid -> strip */
            {
                from = src + (size_t)(row * 16 + r) * FONT_EUR_UNITS * 2
                     + (size_t)col * FONT_CELL_UNITS * 2;
                to   = s_AtlasFit + (size_t)r * FONT_US_UNITS * 2
                     + (size_t)(row * 64 + col * FONT_CELL_UNITS) * 2;
            }
            memcpy(to, from, FONT_CELL_BYTES);
        }
    }

    *pixels = s_AtlasFit;
    *w      = wantEur ? FONT_EUR_UNITS : FONT_US_UNITS;
    *h      = wantEur ? 64 : 16;
    SH_LOG("[FONT] font pack re-laid from the %s atlas shape to the %s one",
           isUs ? "US" : "PAL", wantEur ? "PAL" : "US");
    return 1;
}

/* The same re-layout for a hi-res font pack, which is an RGBA image rather
 * than a 4bpp atlas.
 *
 * A pack ships load/1ST/FONT16.png at some whole multiple of its region's
 * atlas: the EU one is 2560x960, exactly 10x the PAL atlas's 256x96. The
 * override maps that image onto the VRAM rect the descriptor names, so on a US
 * disc it was being stretched across the 1024x16 strip -- garbled, as reported.
 *
 * The shape is unambiguous because only one of the two divides evenly: 2560/256
 * and 960/96 are both 10, while 2560/1024 is 2.5. So the scale identifies the
 * pack's region, and the cells can be moved at that scale.
 *
 * Returns the scale on success and fills outW/outH plus a malloc'd image the
 * caller frees; 0 when the pack already matches the layout, or its shape is not
 * a whole multiple of either atlas. */
#define FONT_CELL_PX_W 12
#define FONT_CELL_PX_H 16
#define FONT_US_PX_W   1024
#define FONT_US_PX_H   16
#define FONT_EUR_PX_W  256
#define FONT_EUR_PX_H  96

static int AtlasScale(int w, int h, int baseW, int baseH)
{
    int s = w / baseW;

    if (s < 1 || w % baseW != 0 || h % baseH != 0 || h / baseH != s)
        return 0;
    return s;
}

/* Which disc's atlas a hi-res pack was cut for, from its pixel size alone.
 * Deliberately independent of g_FontLayout, unlike Font_HiresAtlasScale: this
 * answers "what IS this pack", not "does it fit what is loaded".
 *
 * The two shapes cannot both match. A pack satisfies one only if its width and
 * height are the same whole multiple of that atlas, and 1024x16 against 256x96
 * would need w/1024 == h/16 and w/256 == h/96 at once, i.e. 6w == w. So the
 * known EU pack 2560x960 is PAL (scale 10; 2560/1024 is not even an integer)
 * and nothing can be mistaken for both. */
int Font_HiresPackShape(int w, int h)
{
    int us  = AtlasScale(w, h, FONT_US_PX_W, FONT_US_PX_H);
    int eur = AtlasScale(w, h, FONT_EUR_PX_W, FONT_EUR_PX_H);

    if ((us != 0) == (eur != 0))
        return FONT_PACK_SHAPE_UNKNOWN;
    return us ? FONT_PACK_SHAPE_US : FONT_PACK_SHAPE_PAL;
}

/* The US hi-res pack is for US English on a USA disc and nothing else.
 *
 * It carries 84 cells and no accents, so under any other language it would
 * supply the unaccented letters while the disc's own font supplied the rest --
 * two different fonts inside one sentence. The PAL pack has all 126 and is
 * re-laid to whichever shape the disc wants, so it is the one that travels.
 *
 * A pack of neither shape is left alone, exactly as before: that path already
 * registers it unchanged and nothing here should start second-guessing it. */
int Font_HiresPackUsable(int shape)
{
    if (shape != FONT_PACK_SHAPE_US)
        return 1;

    return g_GameRegion == Region_USA && g_PcConfig.language == 0;
}

int Font_FitHiresAtlasToLayout(const unsigned char* rgba, int w, int h,
                               unsigned char** out, int* outW, int* outH,
                               int* outUnits, int* outRows)
{
    /* The disc's shape, as for Font_FitAtlasToLayout: this entry is keyed to
     * the descriptor's rect, which never leaves the disc's own home. */
    int wantEur = (g_GameRegion == Region_EUR);
    int usScale = AtlasScale(w, h, FONT_US_PX_W, FONT_US_PX_H);
    int eurScale = AtlasScale(w, h, FONT_EUR_PX_W, FONT_EUR_PX_H);
    int scale, dstW, dstH, c;
    unsigned char* dst;

    if (rgba == NULL || (usScale != 0) == (eurScale != 0))
        return 0; /* neither shape, or ambiguous: leave it alone */
    if ((usScale != 0) == !wantEur)
        return 0; /* already the shape this disc's home wants */

    scale = usScale ? usScale : eurScale;
    dstW  = wantEur ? FONT_EUR_PX_W * scale : FONT_US_PX_W * scale;
    /* Only the 84 cells a US strip holds are carried, so converting TO the PAL
     * grid covers its first four rows and leaves the accent rows to VRAM. */
    dstH  = wantEur ? (FONT_CELL_PX_H * 4 * scale) : FONT_US_PX_H * scale;

    dst = (unsigned char*)calloc((size_t)dstW * dstH, 4);
    if (dst == NULL)
        return 0;

    for (c = 0; c < FONT_COLS * 4; c++)
    {
        int col = c % FONT_COLS;
        int row = c / FONT_COLS;
        int y;

        for (y = 0; y < FONT_CELL_PX_H * scale; y++)
        {
            size_t from, to;

            if (usScale) /* strip -> grid */
            {
                from = ((size_t)y * w
                        + (size_t)(row * FONT_EUR_PX_W + col * FONT_CELL_PX_W) * scale) * 4;
                to   = ((size_t)(row * FONT_CELL_PX_H * scale + y) * dstW
                        + (size_t)col * FONT_CELL_PX_W * scale) * 4;
            }
            else /* grid -> strip */
            {
                from = ((size_t)(row * FONT_CELL_PX_H * scale + y) * w
                        + (size_t)col * FONT_CELL_PX_W * scale) * 4;
                to   = ((size_t)y * dstW
                        + (size_t)(row * FONT_EUR_PX_W + col * FONT_CELL_PX_W) * scale) * 4;
            }
            memcpy(dst + to, rgba + from, (size_t)FONT_CELL_PX_W * scale * 4);
        }
    }

    *out  = dst;
    *outW = dstW;
    *outH = dstH;
    /* The NATIVE VRAM rect the image maps onto, which is the atlas's own size
     * and has nothing to do with the hi-res pixel count: 256 units x 16 rows
     * for the US strip, or the PAL grid's first four rows, 64 x 64. Passing
     * the hi-res size here instead is what made a converted pack invisible. */
    *outUnits = wantEur ? 64 : 256;
    *outRows  = wantEur ? 64 : 16;
    SH_LOG("[FONT] hi-res font pack re-laid from the %s shape to the %s one (%dx) ",
           usScale ? "US" : "PAL", wantEur ? "PAL" : "US", scale);
    return scale;
}

/* ---- The PAL grid as a pinned override (see the statics above) ------------ */

int Font_HiresGridLive(void)
{
    return s_HiresGridLive;
}

/* g_PsyX_TextGlyphTest: the kanji/hanzi atlas, by its palette, which nothing
 * else uses. The Latin font is drawn from cells with anti-aliased edges and
 * smooths well, so it keeps the Menus filter like the rest of the menu; a
 * kanji cell is dense one-pixel strokes, and smoothing those at four or five
 * times their size runs them together into blots. The Cyrillic atlas is the
 * same case in the PAL grid: its letters fill the 12px cell edge to edge (some
 * advance 13-14), so the filter both thickens them and pulls in the next
 * cell's strokes. Its palette is the grid's (816,255), text-only too. */
int Font_IsTextGlyphPrim(int tpage, int clut)
{
    extern int Pc_KanjiClutId(void);
    extern int Pc_RuActive(void);
    const int  c = clut & 0xFFFF;

    (void)tpage;
    if (c == Pc_KanjiClutId())
        return 1;
    /* An HD Cyrillic font is drawn art with real edges, and smooths like the
     * Latin one. */
    return c == ((GRID_CLUT_Y << 6) | (GRID_CLUT_X >> 4)) &&
           (s_RussianLayoutActive || Pc_RuActive()) &&
           !(s_RussianLayoutActive && Font_RuHiresImage(NULL, NULL) != NULL);
}

/* TrueType faces drawn into the 21x6 grid a hi-res font pack uses, so everything
 * downstream treats the result as that image. The look is the atlas's own, laid
 * over the face's outlines: capitals twelve rows tall on the same baseline, the
 * same shading from the middle of a letter outward, the same small shadow, and
 * each Latin letter across the columns the atlas's own letter inks.
 *
 * gamedata/font/russian.ttf replaces the Cyrillic atlas and brings its own
 * letter spacing; two cells no text reaches (94 and 108) take the letters that
 * atlas never had. The face named by default_font replaces the Latin atlas
 * where no font pack is installed, and Cyrillic too when there is no
 * russian.ttf. Latin letters keep the game's advances, so no line of text
 * changes length. */
#define RU_TTF_PATH        "gamedata/font/russian.ttf"
#define FONT_TTF_SCALE     FontTtfScale()
#define FONT_TTF_CAP_ROWS  12 /* the atlas's capitals: rows 0-11, baseline under them */
#define FONT_TTF_INK_COLS  11 /* a cell less the column its shadow falls in */
#define FONT_TTF_DESC_ROWS 3.2f
#define FONT_TTF_SHADOW_PX ((FONT_TTF_SCALE * 3 + 2) / 4) /* three quarters of a native pixel, down and right */
#define FONT_TTF_STRETCH   1.15f /* the most a letter is widened toward the atlas's own */
#define FONT_TTF_MARK_COL  5.5f /* where the atlas centres its two combining marks */
#define RU_CELL_YO_UPPER   94
#define RU_CELL_YO_LOWER   108

static int            s_RuTtfLive;
static const char*    s_RuTtfSource = RU_TTF_PATH;
static char           s_FacePath[96];
static int            s_FaceProbed;
static int            s_FaceOn;
static unsigned char* s_LatinFace; /* pristine, PAL-shaped */
static int            s_LatinFaceW, s_LatinFaceH;
static int            s_LatinFaceProbed;
static unsigned char* s_LatinFacePl; /* the eight Polish cells, side by side */

/* Image pixels per native pixel, chosen once from the window: about one and a
 * half texels per screen pixel. The image is sampled unfiltered (its cells have
 * no gutters), so a much finer one would only be thinned out again, raggedly.
 * Twelve is where the US strip reaches the widest texture every card takes. */
static int FontTtfScale(void)
{
    extern int g_windowHeight;
    static int s_scale;

    if (s_scale == 0)
    {
        s_scale = (g_windowHeight * 3 + 479) / 480;
        s_scale = s_scale < 4 ? 4 : (s_scale > 12 ? 12 : s_scale);
    }
    return s_scale;
}

typedef struct
{
    unsigned char* data;
    stbtt_fontinfo info;
    float          scale; /* font units to image pixels */
    float          xTop;  /* image pixels from the baseline to the top of a lowercase x */
} s_TtfFace;

static int FontTtfOpen(s_TtfFace* f, const char* path, int capital, int lowerX)
{
    unsigned int size = 0;
    int          x0, y0, x1, y1;
    FILE*        probe = fopen(path, "rb");

    if (probe == NULL)
        return 0;
    fclose(probe);
    f->data = FontReadFile(path, &size, 32L << 20);
    if (f->data == NULL)
        return 0;
    if (!stbtt_InitFont(&f->info, f->data, stbtt_GetFontOffsetForIndex(f->data, 0)) ||
        stbtt_FindGlyphIndex(&f->info, capital) == 0 ||
        !stbtt_GetCodepointBox(&f->info, capital, &x0, &y0, &x1, &y1) || y1 <= 0)
    {
        SH_WARN("[FONT] %s is not a TrueType face with the letters needed - ignored", path);
        free(f->data);
        f->data = NULL;
        return 0;
    }
    f->scale = (float)(FONT_TTF_CAP_ROWS * FONT_TTF_SCALE) / (float)y1;
    f->xTop  = 0.0f;
    if (stbtt_FindGlyphIndex(&f->info, lowerX) != 0 &&
        stbtt_GetCodepointBox(&f->info, lowerX, &x0, &y0, &x1, &y1) && y1 > 0)
        f->xTop = (float)y1 * f->scale;
    if (f->xTop >= (float)((FONT_TTF_CAP_ROWS - 1) * FONT_TTF_SCALE))
        f->xTop = 0.0f;
    return 1;
}

#define FONT_TTF_LOWER 1 /* the body ends at the x-height */
#define FONT_TTF_SIT   2 /* stands on the baseline, as the atlas stands its inverted marks */

/* Letters whose body ends at the x-height: what rises above it is an accent or
 * an ascender, and only that part gives way when the letter is too tall. */
static int FontTtfFlags(unsigned int cp)
{
    if (cp == 0xA1 || cp == 0xBF)
        return FONT_TTF_SIT;
    return ((cp >= 'a' && cp <= 'z') || cp == 0xA8 || cp == 0xB4 || cp == 0x2D9 ||
            (cp >= 0xDF && cp <= 0xFF && cp != 0xF7) || cp == 0x153 ||
            cp == 0x105 || cp == 0x119 || cp == 0x142 || cp == 0x17C ||
            (cp >= 0x430 && cp <= 0x45F)) ? FONT_TTF_LOWER : 0;
}

/* The marks these bytes draw in the game's atlas (cells below the letters). 0 =
 * the cell keeps the atlas's own art. */
static unsigned int FontTtfSymbol(int cell, unsigned int* alt)
{
    switch (cell)
    {
        case 3:  return '=';
        case 6:  *alt = '-';  return 0x2013;
        case 22: *alt = '-';  return 0x2014;
        case 25: return 0;
        case 52: *alt = '"';  return 0x201C;
        case 53: return '!';
        case 54: *alt = '"';  return 0x201D;
        case 55: return '&';
        case 56: return 0;
        case 57: return 0x27;
        default: break;
    }
    return (unsigned int)(cell + GLYPH_TABLE_ASCII_OFFSET);
}

static unsigned int FontRuTtfCodepoint(int cell, unsigned int* alt)
{
    static const unsigned short lower[31] = {
        0x430, 0x431, 0x432, 0x433, 0x434, 0x436, 0x437, 0x438, 0x439, 0x43A, 0x43B,
        0x43C, 0x43D, 0x451, 0x43F, 0x440, 0,     0x442, 0x443, 0x444, 0x445, 0x446,
        0,     0x448, 0x449, 0x44A, 0x44B, 0,     0x44D, 0x44E, 0x44F
    };

    *alt = 0;
    if (cell >= 95)
        return lower[cell - 95];
    if (cell == RU_CELL_YO_UPPER)
        return 0x401;
    if (cell == 93)
        return 0x44C;
    if (cell == 92)
        return 0x447;
    if (cell == 91)
        return 0;
    if (cell == 90)
        return 0x42D;
    if (cell >= 84)
        return 0x42Au + (unsigned int)(cell - 84);
    if (cell >= 58)
        return (unsigned int)('a' + cell - 58);
    if (cell >= 26 && cell <= 51)
        return 0x410u + (unsigned int)(cell - 26);
    return FontTtfSymbol(cell, alt);
}

/* The PAL atlas, cell for cell. Cells 90, 91, 101 and 109 are blank there and
 * belong to the language packs; 88 and 106 are blank too but are where the
 * drawer looks for a-tilde and o-tilde. */
static unsigned int FontLatinCodepoint(int cell, unsigned int* alt)
{
    *alt = 0;
    if (cell < 84)
        return FontTtfSymbol(cell, alt);
    switch (cell)
    {
        case 90: case 91: case 101: case 109: return 0;
        case 108: return 0xD7;
        case 114: return 0xA8;
        case 115: return 0xBF;
        case 116: return 0xA1;
        case 117: return 0xC7;
        case 118: return 0x153;
        case 119: return 0xB4;
        default:  break;
    }
    return (cell < 114) ? (unsigned int)(cell + 0x8B) : 0;
}

/* The atlas's shading as the hi-res redraw of it has it: lightest across the
 * middle of a capital, darker toward its top and, less so, its foot. */
static int FontTtfShade(float row)
{
    float v = (row < 6.0f) ? 177.0f + 13.0f * row : 255.0f - 8.3f * (row - 6.0f);

    return v > 255.0f ? 255 : (v < 177.0f ? 177 : (int)v);
}

/* Coverage into the cell at (ox, oy): the shading, over the shadow. */
static void FontTtfInkCell(const unsigned char* cov, unsigned char* rgba, int W, int ox, int oy)
{
    const int S = FONT_TTF_SCALE;
    const int cw = CELL_W * S, ch = CELL_H * S;
    const int sh = FONT_TTF_SHADOW_PX;
    int       x, y;

    for (y = 0; y < ch; y++)
    {
        const int shade = FontTtfShade(((float)y + 0.5f) / (float)S - 0.5f);

        for (x = 0; x < cw; x++)
        {
            const int      fa = cov[y * cw + x];
            const int      sa = (x >= sh && y >= sh) ? cov[(y - sh) * cw + (x - sh)] : 0;
            const int      a  = fa + (sa * (255 - fa)) / 255;
            unsigned char* o  = &rgba[((size_t)(oy + y) * W + ox + x) * 4];

            if (a > 0)
            {
                o[0] = o[1] = o[2] = (unsigned char)((shade * fa + (a - fa)) / a);
                o[3] = (unsigned char)a;
            }
            else
            {
                o[0] = o[1] = o[2] = o[3] = 0;
            }
        }
    }
}

/* The star the atlas keeps at '@', which no text face carries. */
static void FontTtfStarCell(unsigned char* rgba, int W, int ox, int oy, unsigned char* cov)
{
    const int   S = FONT_TTF_SCALE;
    const int   cw = CELL_W * S, ch = CELL_H * S;
    const float cx = 5.9f * (float)S, cy = 7.2f * (float)S, R = 5.9f * (float)S, r = R * 0.40f;
    float       px[10], py[10];
    int         i, x, y, sub;

    for (i = 0; i < 10; i++)
    {
        const float a = (float)i * 0.6283185f;
        const float d = (i & 1) ? r : R;

        px[i] = cx + d * sinf(a);
        py[i] = cy - d * cosf(a);
    }
    memset(cov, 0, (size_t)cw * (size_t)ch);
    for (y = 0; y < ch; y++)
    {
        for (x = 0; x < cw; x++)
        {
            int hits = 0;

            for (sub = 0; sub < 4; sub++)
            {
                const float sxp = (float)x + 0.25f + 0.5f * (float)(sub & 1);
                const float syp = (float)y + 0.25f + 0.5f * (float)(sub >> 1);
                int         in = 0, j = 9;

                for (i = 0; i < 10; j = i++)
                    if (((py[i] > syp) != (py[j] > syp)) &&
                        (sxp < (px[j] - px[i]) * (syp - py[i]) / (py[j] - py[i]) + px[i]))
                        in = !in;
                hits += in;
            }
            cov[y * cw + x] = (unsigned char)(hits * 255 / 4);
        }
    }
    FontTtfInkCell(cov, rgba, W, ox, oy);
}

/* One letter into the cell at (ox, oy). fitAdv < 0: the face's own spacing, the
 * advance returned through outAdv. Otherwise the game's spacing stands and the
 * letter is fitted to it: across the columns boxL..boxR the atlas's own letter
 * inks when it has one (boxR > boxL), else from the left of its advance, or for
 * fitAdv == 0, a combining mark, centred where the atlas centres its own.
 * Returns 0 for a glyph with no outline. */
static int FontTtfDrawCell(const s_TtfFace* f, int glyph, int flags, int fitAdv, int boxL, int boxR,
                           unsigned char* rgba, int W, int ox, int oy,
                           unsigned char* cov, int* outAdv)
{
    const int      S = FONT_TTF_SCALE;
    const int      cw = CELL_W * S, ch = CELL_H * S;
    const float    base = (float)(FONT_TTF_CAP_ROWS * S);
    float          sx = f->scale, asc, desc, inkW, pivot, ka = 1.0f, dk = 1.0f, lift = 0.0f;
    int            adv = 0, lsb = 0, x0, y0, x1, y1, x, y, gw, gh, left;
    unsigned char* raw;

    stbtt_GetGlyphHMetrics(&f->info, glyph, &adv, &lsb);
    adv = (int)((float)adv * f->scale / (float)S + 0.5f);
    if (outAdv)
        *outAdv = adv < 1 ? 1 : (adv > 14 ? 14 : adv);
    if (!stbtt_GetGlyphBox(&f->info, glyph, &x0, &y0, &x1, &y1))
        return 0;

    /* A letter taller or deeper than its cell is pressed to fit, as the atlas
     * presses its own breve into the capital's height. Only the part that
     * overflows gives: pressing a whole lowercase letter would drop its top
     * below the letters beside it. */
    asc   = (float)y1 * f->scale;
    desc  = (float)(-y0) * f->scale;
    pivot = (flags & FONT_TTF_LOWER) ? f->xTop : 0.0f;
    if ((flags & FONT_TTF_SIT) && desc > 0.0f)
    {
        lift  = desc;
        asc  += desc;
        desc  = 0.0f;
    }
    if (asc > base && asc > pivot)
        ka = (base - pivot) / (asc - pivot);
    if (desc > FONT_TTF_DESC_ROWS * (float)S)
        dk = (FONT_TTF_DESC_ROWS * (float)S) / desc;

    inkW = (float)(x1 - x0) * f->scale;
    if (fitAdv < 0)
    {
        float lead = (x0 > 0) ? (float)x0 * f->scale : 0.0f;

        if (lead + inkW > (float)(FONT_TTF_INK_COLS * S))
        {
            float k = (float)(FONT_TTF_INK_COLS * S) / (lead + inkW);

            sx   *= k;
            lead *= k;
            if (outAdv)
                *outAdv = CELL_W;
        }
        left = (int)(lead + 0.5f);
    }
    else if (boxR > boxL)
    {
        /* The atlas's own letter can reach the cell's last column (its O
         * does); the face's letter must not, or its shadow and the soft edge
         * of its right side fall outside the cell and are cut flat. On a black
         * title that cannot be seen; over the US title's picture it can. */
        const int   boxE = (boxR > FONT_TTF_INK_COLS && FONT_TTF_INK_COLS > boxL) ? FONT_TTF_INK_COLS : boxR;
        const float want = (float)((boxE - boxL) * S);
        float       k    = want / inkW;

        if (k > FONT_TTF_STRETCH)
            k = FONT_TTF_STRETCH;
        sx   *= k;
        left  = (int)((float)(boxL * S) + (want - inkW * k) * 0.5f + 0.5f);
    }
    else if (fitAdv == 0)
    {
        left = (int)(FONT_TTF_MARK_COL * (float)S - inkW * 0.5f + 0.5f);
    }
    else
    {
        int   cols = (fitAdv - 1 < FONT_TTF_INK_COLS) ? fitAdv - 1 : FONT_TTF_INK_COLS;
        float lim  = (float)((cols < 1 ? 1 : cols) * S);

        if (inkW > lim)
            sx *= lim / inkW;
        left = 0;
    }
    if (left < 0)
        left = 0;

    stbtt_GetGlyphBitmapBox(&f->info, glyph, sx, f->scale, &x0, &y0, &x1, &y1);
    gw = x1 - x0;
    gh = y1 - y0;
    if (gw > cw - left)
        gw = cw - left;
    if (gw <= 0 || gh <= 0)
        return 0;
    raw = (unsigned char*)calloc((size_t)gw, (size_t)gh);
    if (raw == NULL)
        return 0;
    stbtt_MakeGlyphBitmap(&f->info, raw, gw, gh, gw, sx, f->scale, glyph);

    memset(cov, 0, (size_t)cw * (size_t)ch);
    for (y = 0; y < ch; y++)
    {
        const float h  = base - ((float)y + 0.5f);
        const float hs = (h > pivot) ? pivot + (h - pivot) / ka : ((h < 0.0f) ? h / dk : h);
        const float fr = (float)(-y0) - (hs - lift) - 0.5f;
        int         r0 = (int)fr, r1;
        float       t  = fr - (float)r0;

        if (fr < 0.0f || r0 >= gh)
            continue;
        r1 = (r0 + 1 < gh) ? r0 + 1 : r0;
        for (x = 0; x < gw; x++)
            cov[y * cw + left + x] =
                (unsigned char)((float)raw[r0 * gw + x] * (1.0f - t) + (float)raw[r1 * gw + x] * t + 0.5f);
    }
    free(raw);
    FontTtfInkCell(cov, rgba, W, ox, oy);
    return 1;
}

/* A cell of 4bpp atlas art, enlarged. The font's palette is a grey ramp. */
static void FontTtfNativeCell(unsigned char* rgba, int W, int cell, const unsigned char* pix,
                              int stride, int px, int py)
{
    const int S  = FONT_TTF_SCALE;
    const int ox = (cell % ATLAS_COLS) * CELL_W * S, oy = (cell / ATLAS_COLS) * CELL_H * S;
    int       x, y;

    for (y = 0; y < CELL_H * S; y++)
    {
        for (x = 0; x < CELL_W * S; x++)
        {
            const int      v = (int)PixGet(pix, stride, px + x / S, py + y / S);
            unsigned char* o = &rgba[((size_t)(oy + y) * W + ox + x) * 4];

            if (v != 0)
            {
                o[0] = o[1] = o[2] = (unsigned char)(v == 1 ? 16 : v * 16 + 8);
                o[3] = 255;
            }
        }
    }
}

/* Whether the built-in font may draw, leaving aside the HD Font switch: never
 * at the PSX's own resolution, where its detail cannot show, and under the
 * launcher's presets never on Original. */
int Font_DefaultFaceEligible(void)
{
    const char* name = g_PcConfig.defaultFont;

    if (name[0] == '\0' || strcmp(name, "none") == 0 || strpbrk(name, "/\\:") != NULL)
        return 0;
    if (g_PcConfig.nativeResolution)
        return 0;
    return !g_PcConfig.simpleMode || PcConfig_SimplePresetDetect() != PC_SIMPLE_ORIGINAL;
}

/* The presets switch it on by themselves; the HD Font row belongs to the
 * advanced settings. */
static int FontFaceWanted(void)
{
    return Font_DefaultFaceEligible() && (g_PcConfig.simpleMode || g_PcConfig.hdFont != 0);
}

static const char* FontFacePath(void)
{
    if (!s_FaceProbed)
    {
        s_FaceProbed = 1;
        s_FaceOn     = FontFaceWanted();
        if (s_FaceOn)
            snprintf(s_FacePath, sizeof(s_FacePath), "gamedata/font/%s", g_PcConfig.defaultFont);
        else
            SH_LOG("[FONT] built-in font off (default_font = %s, hd_font = %d, native resolution %d, simple mode %d)",
                   g_PcConfig.defaultFont, g_PcConfig.hdFont, g_PcConfig.nativeResolution, g_PcConfig.simpleMode);
    }
    return s_FaceOn ? s_FacePath : NULL;
}

static void FontRuWidthsSync(void)
{
    Font_RuHiresImage(NULL, NULL);
    memcpy(s_RuWidths, s_RuTtfLive ? s_RuTtfWidths : FONT_RU_WIDTHS, sizeof(s_RuWidths));
    if (!s_RuTtfLive && s_RuYoCells)
    {
        s_RuWidths[RU_CELL_YO_UPPER] = FONT_RU_WIDTHS[31];
        s_RuWidths[RU_CELL_YO_LOWER] = FONT_RU_WIDTHS[62];
    }
}

void Font_DefaultFaceRefresh(int force)
{
    if (!force && (!s_FaceProbed || FontFaceWanted() == s_FaceOn))
        return;

    free(s_LatinFace);
    free(s_LatinFacePl);
    free(s_HiresGridHd);
    free(s_HiresRuHd);
    s_LatinFace = s_LatinFacePl = s_HiresGridHd = s_HiresRuHd = NULL;
    s_LatinFaceProbed = s_HiresGridHdProbed = s_HiresRuHdProbed = 0;
    s_RuTtfLive       = 0;
    s_FaceProbed      = 0;
    s_FaceOn          = 0;

    if (s_RussianLayoutActive)
        FontRuWidthsSync();
    /* The read's post-load drops the override with the upload and registers
     * the one now wanted, exactly as after a language switch. */
    Fs_QueueStartReadTim(FILE_1ST_FONT16_TIM, FS_BUFFER_1, &g_Font16AtlasImg);
    Font_HiresGridSync();
    SH_LOG("[FONT] built-in font %s", FontFaceWanted() ? "switched on" : "switched off");
}

static unsigned char* FontRuBuildFromTtf(int* outW, int* outH)
{
    const int      S = FONT_TTF_SCALE;
    const int      W = FONT_PAGE_PX * S, H = CELL_H * 6 * S;
    unsigned char* rgba;
    unsigned char* cov;
    s_TtfFace      face;
    int            cell, drawn = 0;

    s_RuTtfSource = RU_TTF_PATH;
    if (!FontTtfOpen(&face, RU_TTF_PATH, 0x41D, 0x445))
    {
        s_RuTtfSource = FontFacePath();
        if (s_RuTtfSource == NULL || !FontTtfOpen(&face, s_RuTtfSource, 0x41D, 0x445))
            return NULL;
    }

    rgba = (unsigned char*)calloc((size_t)W * (size_t)H, 4);
    cov  = (unsigned char*)malloc((size_t)(CELL_W * S) * (size_t)(CELL_H * S));
    if (rgba == NULL || cov == NULL)
    {
        free(rgba);
        free(cov);
        free(face.data);
        return NULL;
    }

    for (cell = 0; cell < 126; cell++)
    {
        unsigned int alt = 0;
        unsigned int cp  = FontRuTtfCodepoint(cell, &alt);
        int          glyph = (cp != 0) ? stbtt_FindGlyphIndex(&face.info, (int)cp) : 0;
        int          adv = 0;

        if (glyph == 0 && alt != 0)
            glyph = stbtt_FindGlyphIndex(&face.info, (int)alt);
        s_RuTtfWidths[cell] = FONT_RU_WIDTHS[cell];

        if (cell == 25)
        {
            FontTtfStarCell(rgba, W, (cell % ATLAS_COLS) * CELL_W * S, (cell / ATLAS_COLS) * CELL_H * S, cov);
            continue;
        }
        if (glyph == 0)
        {
            FontTtfNativeCell(rgba, W, cell, FONT_RU_ATLAS[cell], CELL_W / 2, 0, 0);
            continue;
        }
        drawn += FontTtfDrawCell(&face, glyph, FontTtfFlags(cp), -1, 0, 0, rgba, W,
                                 (cell % ATLAS_COLS) * CELL_W * S, (cell / ATLAS_COLS) * CELL_H * S,
                                 cov, &adv);
        s_RuTtfWidths[cell] = (unsigned char)adv;
    }

    free(cov);
    free(face.data);
    s_RuTtfLive = 1;
    SH_LOG("[FONT] Cyrillic font drawn from %s: %d letters at %dx (%dx%d)", s_RuTtfSource, drawn, S, W, H);
    *outW = W;
    *outH = H;
    return rgba;
}

/* The Latin atlas from the default face, with the game's advances. A cell the
 * face has no letter for keeps the atlas's own art, enlarged. */
static void FontLatinFaceBuild(void)
{
    static const struct { unsigned char cell; unsigned short cp; } s_Pl[8] = {
        { PL_CELL_a_OGONEK, 0x105 }, { PL_CELL_e_OGONEK, 0x119 }, { PL_CELL_l_STROKE, 0x142 },
        { PL_CELL_z_DOT, 0x17C },    { PL_CELL_A_OGONEK, 0x104 }, { PL_CELL_E_OGONEK, 0x118 },
        { PL_CELL_L_STROKE, 0x141 }, { PL_CELL_DOT_MARK, 0x2D9 }
    };
    const int      S = FONT_TTF_SCALE;
    const int      W = FONT_PAGE_PX * S, H = CELL_H * 6 * S;
    const int      cw = CELL_W * S, ch = CELL_H * S;
    const char*    path = FontFacePath();
    unsigned int   size = 0;
    unsigned char* raw;
    unsigned char* rgba;
    unsigned char* cov;
    unsigned char* pl;
    FILE*          pack;
    TIM_IMAGE      tim;
    s_TtfFace      face;
    int            cell, i, drawn = 0, plOk = 1;

    s_LatinFaceProbed = 1;
    if (path == NULL)
        return;
    /* A font pack the player installed wins, whatever its shape. */
    pack = Pc_LooseFOpen(HD_FONT_PATH, "rb");
    if (pack != NULL)
    {
        fclose(pack);
        return;
    }
    if (!FontTtfOpen(&face, path, 'H', 'x'))
        return;

    raw  = FontReadFile(EUR_ATLAS_PATH, &size, 1L << 20);
    rgba = (unsigned char*)calloc((size_t)W * (size_t)H, 4);
    pl   = (unsigned char*)calloc((size_t)cw * 8 * (size_t)ch, 4);
    cov  = (unsigned char*)malloc((size_t)cw * (size_t)ch);
    if (raw != NULL)
    {
        OpenTIM((u_long*)raw);
        if (ReadTIM(&tim) == NULL || tim.prect == NULL || tim.prect->w != GRID_VRAM_W ||
            tim.prect->h != GRID_VRAM_H)
        {
            free(raw);
            raw = NULL;
        }
    }
    if (raw == NULL || rgba == NULL || pl == NULL || cov == NULL)
    {
        free(raw);
        free(rgba);
        free(pl);
        free(cov);
        free(face.data);
        return;
    }

    for (cell = 0; cell < 126; cell++)
    {
        unsigned int alt = 0;
        unsigned int cp  = FontLatinCodepoint(cell, &alt);
        int          glyph = (cp != 0) ? stbtt_FindGlyphIndex(&face.info, (int)cp) : 0;
        int          adv = s_GlyphWidths_EUR_PL[cell];
        const int    px = (cell % ATLAS_COLS) * CELL_W, py = (cell / ATLAS_COLS) * CELL_H;
        int          boxL = CELL_W, boxR = 0, x, y;

        if (glyph == 0 && alt != 0)
            glyph = stbtt_FindGlyphIndex(&face.info, (int)alt);
        if (cell == 25)
        {
            FontTtfStarCell(rgba, W, px * S, py * S, cov);
            continue;
        }
        if (glyph == 0 || (adv == 0 && cell != 114 && cell != 119))
        {
            FontTtfNativeCell(rgba, W, cell, (const unsigned char*)tim.paddr, GRID_VRAM_W * 2, px, py);
            continue;
        }
        /* Palette entry 1 is the atlas's shadow; the letter is what is lighter. */
        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++)
                if (PixGet((const unsigned char*)tim.paddr, GRID_VRAM_W * 2, px + x, py + y) > 1)
                {
                    if (x < boxL) boxL = x;
                    if (x + 1 > boxR) boxR = x + 1;
                }
        drawn += FontTtfDrawCell(&face, glyph, FontTtfFlags(cp), adv, boxL, boxR, rgba, W,
                                 px * S, py * S, cov, NULL);
    }
    for (i = 0; i < 8; i++)
    {
        int glyph = stbtt_FindGlyphIndex(&face.info, s_Pl[i].cp);

        if (glyph == 0 ||
            !FontTtfDrawCell(&face, glyph, FontTtfFlags(s_Pl[i].cp), s_GlyphWidths_EUR_PL[s_Pl[i].cell],
                             0, 0, pl, cw * 8, i * cw, 0, cov, NULL))
            plOk = 0;
    }

    free(cov);
    free(raw);
    free(face.data);
    if (!plOk)
    {
        free(pl);
        pl = NULL;
    }
    s_LatinFace   = rgba;
    s_LatinFaceW  = W;
    s_LatinFaceH  = H;
    s_LatinFacePl = pl;
    SH_LOG("[FONT] Latin font drawn from %s: %d letters at %dx (%dx%d)", path, drawn, S, W, H);
}

unsigned char* Font_DefaultFaceImage(int* outW, int* outH)
{
    static const unsigned char s_PlCells[8] = {
        PL_CELL_a_OGONEK, PL_CELL_e_OGONEK, PL_CELL_l_STROKE, PL_CELL_z_DOT,
        PL_CELL_A_OGONEK, PL_CELL_E_OGONEK, PL_CELL_L_STROKE, PL_CELL_DOT_MARK
    };
    const int      cw = CELL_W * FONT_TTF_SCALE, ch = CELL_H * FONT_TTF_SCALE;
    unsigned char* copy;
    size_t         bytes;
    int            i, y;

    if (!s_LatinFaceProbed)
        FontLatinFaceBuild();
    /* Polish letters with no face glyph exist only as 4bpp patches, which an
     * image laid over the atlas would hide. */
    if (s_LatinFace == NULL || (s_PolishLayoutActive && s_LatinFacePl == NULL))
        return NULL;

    bytes = (size_t)s_LatinFaceW * (size_t)s_LatinFaceH * 4;
    copy  = (unsigned char*)malloc(bytes);
    if (copy == NULL)
        return NULL;
    memcpy(copy, s_LatinFace, bytes);
    if (s_PolishLayoutActive)
    {
        for (i = 0; i < 8; i++)
        {
            const int ox = (s_PlCells[i] % ATLAS_COLS) * cw, oy = (s_PlCells[i] / ATLAS_COLS) * ch;

            for (y = 0; y < ch; y++)
                memcpy(&copy[((size_t)(oy + y) * s_LatinFaceW + ox) * 4],
                       &s_LatinFacePl[((size_t)y * cw * 8 + (size_t)i * cw) * 4], (size_t)cw * 4);
        }
    }
    *outW = s_LatinFaceW;
    *outH = s_LatinFaceH;
    return copy;
}

/* The face's letters are Latin; a fan disc's repainted atlas is not. Only an
 * atlas whose 84 base cells are the retail ones may be covered. A US strip
 * keeps the grid's rows side by side, a page apart. */
int Font_AtlasIsRetailLatin(const void* pixels, int widthWords, int height)
{
    static unsigned char* s_Ref; /* eur16.tim, kept */
    static const void*    s_RefPix;
    const int             strip = (height < CELL_H * 4);
    int                   cell, x, y;

    if (pixels == NULL || widthWords * 4 < (strip ? FONT_PAGE_PX * 4 : ATLAS_COLS * CELL_W) || height < CELL_H)
        return 0;
    if (s_Ref == NULL)
    {
        unsigned int size = 0;
        TIM_IMAGE    tim;

        s_Ref = FontReadFile(EUR_ATLAS_PATH, &size, 1L << 20);
        if (s_Ref == NULL)
            return 0;
        OpenTIM((u_long*)s_Ref);
        if (ReadTIM(&tim) != NULL && tim.prect != NULL && tim.prect->w == GRID_VRAM_W &&
            tim.prect->h == GRID_VRAM_H)
            s_RefPix = tim.paddr;
    }
    if (s_RefPix == NULL)
        return 0;

    for (cell = 0; cell < 84; cell++)
    {
        const int rx = (cell % ATLAS_COLS) * CELL_W, ry = (cell / ATLAS_COLS) * CELL_H;
        const int px = strip ? (cell / ATLAS_COLS) * FONT_PAGE_PX + rx : rx, py = strip ? 0 : ry;

        for (y = 0; y < CELL_H; y++)
            for (x = 0; x < CELL_W; x++)
                if (PixGet((const unsigned char*)pixels, widthWords * 2, px + x, py + y) !=
                    PixGet((const unsigned char*)s_RefPix, GRID_VRAM_W * 2, rx + x, ry + y))
                {
                    SH_LOG("[FONT] this disc's letters are not the retail ones (cell %d differs); "
                           "the default font leaves them alone", cell);
                    return 0;
                }
    }
    return 1;
}

int Font_RuTtfLive(void)
{
    /* What the text now on screen was encoded for, not what draws it. */
    if (s_RussianLayoutActive)
        return s_RuYoCells;
    Font_RuHiresImage(NULL, NULL);
    return s_RuTtfLive;
}

const unsigned char* Font_RuHiresImage(int* outW, int* outH)
{
    if (!s_HiresRuHdProbed)
    {
        FILE*          f;
        long           n    = 0;
        unsigned char* buf  = NULL;
        unsigned char* rgba = NULL;
        int            w = 0, h = 0;

        s_HiresRuHdProbed = 1;
        f = Pc_LooseFOpen(HD_FONT_RU_PATH, "rb");
        if (f != NULL)
        {
            fseek(f, 0, SEEK_END);
            n = ftell(f);
            fseek(f, 0, SEEK_SET);
            buf = (n > 0 && n < (64L << 20)) ? (unsigned char*)malloc((size_t)n) : NULL;
            if (buf != NULL && fread(buf, 1, (size_t)n, f) != (size_t)n)
            {
                free(buf);
                buf = NULL;
            }
            fclose(f);
        }
        if (buf != NULL && HiresOverride_DecodeToRGBA(buf, (unsigned int)n, &rgba, &w, &h) == 0)
        {
            if (Font_HiresPackShape(w, h) == FONT_PACK_SHAPE_PAL)
            {
                s_HiresRuHd  = rgba;
                s_HiresRuHdW = w;
                s_HiresRuHdH = h;
                SH_LOG("[FONT] Cyrillic HD font %s: %dx%d (%dx)", HD_FONT_RU_PATH, w, h,
                       w / FONT_EUR_PX_W);
            }
            else
            {
                SH_WARN("[FONT] %s is %dx%d, not a whole multiple of the 256x96 PAL "
                        "grid - ignored", HD_FONT_RU_PATH, w, h);
                free(rgba);
            }
        }
        free(buf);
        /* A drawn font installed by the user wins over the face. */
        if (s_HiresRuHd == NULL)
            s_HiresRuHd = FontRuBuildFromTtf(&s_HiresRuHdW, &s_HiresRuHdH);
    }
    if (outW) *outW = s_HiresRuHdW;
    if (outH) *outH = s_HiresRuHdH;
    return s_HiresRuHd;
}

static void FontHiresGridProbeHd(void)
{
    FILE*          f;
    long           n = 0;
    unsigned char* buf;
    unsigned char* rgba = NULL;
    int            w = 0, h = 0;

    s_HiresGridHdProbed = 1;

    f = Pc_LooseFOpen(HD_FONT_PATH, "rb");
    if (f == NULL)
        return;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (n > 0 && n < (64L << 20)) ? (unsigned char*)malloc((size_t)n) : NULL;
    if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n)
    {
        free(buf);
        fclose(f);
        return;
    }
    fclose(f);

    if (HiresOverride_DecodeToRGBA(buf, (unsigned int)n, &rgba, &w, &h) == 0)
    {
        /* A US-cut pack has no accent rows to give; the grid takes the TIM
         * then, and the pack keeps applying to US English the way it did. */
        if (Font_HiresPackShape(w, h) == FONT_PACK_SHAPE_PAL)
        {
            s_HiresGridHd  = rgba;
            s_HiresGridHdW = w;
            s_HiresGridHdH = h;
        }
        else
        {
            SH_LOG("[FONT] %s is cut for the US atlas; the PAL grid on this disc "
                   "uses %s at native size", HD_FONT_PATH, EUR_ATLAS_PATH);
            free(rgba);
        }
    }
    free(buf);
}

/* eur16.tim with the active pack's letters built in, as RGBA at 1:1. The 4bpp
 * patchers work on the TIM's pixels in place, so the decode that follows
 * carries their cells. */
static unsigned char* FontHiresGridFromTim(int* outW, int* outH)
{
    unsigned int   size = 0;
    unsigned char* raw  = FontReadFile(EUR_ATLAS_PATH, &size, 1L << 20);
    unsigned char* rgba = NULL;
    TIM_IMAGE      tim;

    if (raw == NULL)
        return NULL;

    OpenTIM((u_long*)raw);
    if (ReadTIM(&tim) != NULL && tim.prect != NULL)
    {
        Font_PatchPackGlyphs(tim.paddr, tim.prect->w, tim.prect->h);
        if (HiresOverride_DecodeToRGBA(raw, size, &rgba, outW, outH) != 0)
            rgba = NULL;
    }
    free(raw);

    if (rgba != NULL && (*outW != FONT_EUR_PX_W || *outH != FONT_EUR_PX_H))
    {
        SH_WARN("[FONT] %s decoded to %dx%d, not the %dx%d grid", EUR_ATLAS_PATH,
                *outW, *outH, FONT_EUR_PX_W, FONT_EUR_PX_H);
        free(rgba);
        rgba = NULL;
    }
    return rgba;
}

/* Bring the pinned override in line with the layout now in force. Called once
 * at the end of every Pc_LangInit, when the layout and the pack flags are
 * final: the grid is wanted exactly when the draw points at it on a disc that
 * has nothing there, and then the override must carry THIS language's cells.
 * Re-registering what is already there is a hash no-op, so a map load costs
 * nothing; a language step rebuilds it once. */
void Font_HiresGridSync(void)
{
    unsigned char*     rgba = NULL;
    unsigned char*     face = NULL;
    int                w = 0, h = 0;
    int                fromHd;
    int                flags;
    unsigned long long hash;

    if (g_GameRegion == Region_EUR || g_FontLayout->rowsPerPage == 1)
    {
        if (s_HiresGridLive)
        {
            s_HiresGridLive = 0;
            SH_LOG("[FONT] PAL grid override idle: this language draws this disc's own atlas");
        }
        return;
    }

    if (!s_HiresGridHdProbed)
        FontHiresGridProbeHd();

    if (!s_RussianLayoutActive && s_HiresGridHd == NULL)
        face = Font_DefaultFaceImage(&w, &h);
    fromHd = s_RussianLayoutActive ? (Font_RuHiresImage(NULL, NULL) != NULL)
                                   : (s_HiresGridHd != NULL || face != NULL);
    flags  = (s_PolishLayoutActive ? 1 : 0) | (s_PtLayoutActive ? 2 : 0) |
             (s_RussianLayoutActive ? 4 : 0) | (Pc_RuDiscNeedsEFix() ? 8 : 0);
    hash   = 0x464F4E5447524944ull ^ ((unsigned long long)(face ? 3 : fromHd ? 1 : 2) << 8) ^
             (unsigned long long)flags;
    if (s_HiresGridRegistered && hash == s_HiresGridHash)
    {
        s_HiresGridLive = 1;
        free(face);
        return;
    }

    if (fromHd && s_RussianLayoutActive)
    {
        const unsigned char* ru = Font_RuHiresImage(&w, &h);
        size_t               bytes = (size_t)w * (size_t)h * 4;

        rgba = (unsigned char*)malloc(bytes);
        if (rgba != NULL)
            memcpy(rgba, ru, bytes);
    }
    else if (face != NULL)
    {
        rgba = face;
        Font_PatchPackGlyphsHires(rgba, w, h, Font_HiresAtlasScale(w, h));
    }
    else if (fromHd)
    {
        size_t bytes = (size_t)s_HiresGridHdW * (size_t)s_HiresGridHdH * 4;

        rgba = (unsigned char*)malloc(bytes);
        if (rgba != NULL)
        {
            memcpy(rgba, s_HiresGridHd, bytes);
            w = s_HiresGridHdW;
            h = s_HiresGridHdH;
            Font_PatchPackGlyphsHires(rgba, w, h, Font_HiresAtlasScale(w, h));
        }
    }
    else
    {
        rgba = FontHiresGridFromTim(&w, &h);
    }

    if (rgba != NULL)
    {
        int ok;

        /* Gutterless glyph cells bleed under bilinear sampling, same as the
         * font pack path in fsqueue_3.c. */
        HiresOverride_SetForceNearestUpload(1);
        ok = HiresOverride_RegisterRGBAKeyed("PAL grid", rgba, w, h,
                                             GRID_VRAM_X, GRID_VRAM_Y, GRID_VRAM_W, GRID_VRAM_H,
                                             GRID_CLUT_X, GRID_CLUT_Y, 4, hash) == 0 &&
             HiresOverride_PinVramRect(GRID_VRAM_X, GRID_VRAM_Y, GRID_VRAM_W, GRID_VRAM_H,
                                       GRID_CLUT_X, GRID_CLUT_Y, 4, 1) == 0;
        HiresOverride_SetForceNearestUpload(0);
        free(rgba);

        if (ok)
        {
            s_HiresGridLive       = 1;
            s_HiresGridRegistered = 1;
            s_HiresGridHash       = hash;
            SH_LOG("[FONT] PAL grid backed by a pinned %dx%d override from %s",
                   w, h, !fromHd ? EUR_ATLAS_PATH : face != NULL ? s_FacePath :
                   !s_RussianLayoutActive ? HD_FONT_PATH : s_RuTtfLive ? s_RuTtfSource : HD_FONT_RU_PATH);
            return;
        }
    }

    /* Nothing may read the grid without a backing (Font_EurGridBacked): a draw
     * there would show tree texels, so the draw goes back to this disc's own
     * atlas and base letters instead. */
    SH_WARN("[FONT] could not back the PAL grid - this language draws base letters "
            "from this disc's own atlas");
    if (s_HiresGridRegistered)
    {
        HiresOverride_DropVramRect(GRID_VRAM_X, GRID_VRAM_Y, GRID_VRAM_W, GRID_VRAM_H,
                                   GRID_CLUT_X, GRID_CLUT_Y, 4);
        s_HiresGridRegistered = 0;
        s_HiresGridHash       = 0;
    }
    s_HiresGridLive = 0;
    g_FontLayout    = &s_FontLayout_USA;
}

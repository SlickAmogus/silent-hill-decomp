/* Texture tool (it began as the location marker): fly the free camera with a
 * mouse pointer and click a surface to select the texture it is drawn from.
 * With one selected, keys save it, log it, copy and paste it, and show the
 * disc art in place of a replacement. */

#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif

#include <SDL.h>

#include "bodyprog/bodyprog.h"
#include "bodyprog/map/terrain.h"

#include <PsyX/PsyX_public.h>

#include "hires_override.h"
#include "map_registry.h"
#include "miniz.h"
#include "texpack_lazy.h"
#include "pc_rt.h"
#include "sh_log.h"
#include "stb_image.h"

extern int   g_DebugCamEnabled;
extern e_MapIdx g_CurrentMapIdx;
extern float g_PcWorldOrthoRect[4];
extern void  Pc_FreeCam_Set(int on);
extern void  Pc_MouseCursor_Show(void);
extern int   Pc_MouseCursor_ViewportPos(float* outX, float* outY);
extern int   Pc_MouseCursor_LeftClicked(void);
extern void  PsyX_GetDrawEnvOffset(float* x, float* y);
extern void  Pc_Console_Print(const char* text);

int g_PcLocationMarker = 0;

static int s_markCount = 0;

/* The selected surface, and the picture copied with I. */
static PsyXPickResult s_sel;
static int            s_selValid = 0;
static char           s_selName[9];
static int            s_selNamed, s_selRow;
static char           s_selExact[48];
static int            s_selSlot = -1, s_selSlotRow = 0; /* its pool row; -1 = not a pool texture */
/* The object's piece of the page (texels, inclusive): what is shown and saved. */
static int            s_selPiece[4];
static unsigned char* s_clip = NULL;
static int            s_clipW = 0, s_clipH = 0;
static char           s_clipName[32];

/* The last mark, for the panel in the corner of the screen (pc_freecam_hud.c):
 * the texture as the game holds it and the lines the log got, so one
 * screenshot carries the surface and what it is. */
#define LOCMARK_HUD_ROWS 16
static char           s_hudName[48];
static char           s_hudRows[LOCMARK_HUD_ROWS][160];
static int            s_hudRowCount = 0;
static unsigned char* s_hudImage    = NULL;
static int            s_hudW = 0, s_hudH = 0;
static int            s_hudSerial = 0; /* 0 = nothing to show */
/* A pool texture has no texels in VRAM: the panel draws the GL texture it is
 * drawn from, the part of it the surface's UVs span. */
static unsigned       s_hudGlTex = 0;
static float          s_hudGlUv[4];

unsigned Pc_LocMarker_HudGlTexture(float uv[4])
{
    memcpy(uv, s_hudGlUv, sizeof(s_hudGlUv));
    return s_hudGlTex;
}

int Pc_LocMarker_Hud(const char** name, const char** rows, int maxRows, const unsigned char** rgba, int* w, int* h)
{
    int i;

    if (!g_PcLocationMarker || s_hudSerial == 0)
    {
        return 0;
    }
    *name = s_hudName;
    for (i = 0; i < s_hudRowCount && i < maxRows; i++)
    {
        rows[i] = s_hudRows[i];
    }
    *rgba = s_hudImage;
    *w    = s_hudW;
    *h    = s_hudH;
    return (s_hudSerial << 5) | i;
}

/* The picked texture out of VRAM, through its palette, as the PS1 decodes it. */
static void LocMarker_HudImage(const PsyXPickResult* r)
{
    extern unsigned short PsyX_VramRead(int x, int y);
    const int pageX = (r->page & 0xF) * 64, pageY = ((r->page >> 4) & 1) * 256;
    const int fmt   = (r->page >> 5) & 3;
    const int clutX = (r->clut & 0x3F) * 16, clutY = (r->clut >> 6) & 0x3FF;
    int       u, v;

    free(s_hudImage);
    s_hudImage = NULL;
    s_hudW = s_hudH = 0;
    s_hudGlTex = 0;
    if (r->uvHi[0] < r->uvLo[0] || r->uvHi[1] < r->uvLo[1])
    {
        return;
    }
    s_hudW = r->uvHi[0] - r->uvLo[0] + 1;
    s_hudH = r->uvHi[1] - r->uvLo[1] + 1;
    if (r->pool || (r->clut & 0x8000))
    {
        const int* pc = (r == &s_sel && s_selSlot >= 0) ? s_selPiece : NULL;
        const int  lo[2] = { pc ? pc[0] : r->uvLo[0], pc ? pc[1] : r->uvLo[1] };
        const int  hi[2] = { pc ? pc[2] : r->uvHi[0], pc ? pc[3] : r->uvHi[1] };

        extern int HiresOverride_PoolSlotPeek(int clutWord, unsigned* outGlTexture, int* outNativeW, int* outNativeH,
                                              unsigned* outStamp);
        unsigned   stamp = 0;
        int        nW = 0, nH = 0;

        if (HiresOverride_PoolSlotPeek(r->clut, &s_hudGlTex, &nW, &nH, &stamp) && nW > 0 && nH > 0)
        {
            s_hudW       = hi[0] - lo[0] + 1;
            s_hudH       = hi[1] - lo[1] + 1;
            s_hudGlUv[0] = (float)lo[0] / (float)nW;
            s_hudGlUv[1] = (float)lo[1] / (float)nH;
            s_hudGlUv[2] = (float)(hi[0] + 1) / (float)nW;
            s_hudGlUv[3] = (float)(hi[1] + 1) / (float)nH;
            if (s_hudGlUv[2] > 1.0f || s_hudGlUv[3] > 1.0f)
            {
                s_hudGlUv[0] = s_hudGlUv[1] = 0.0f;
                s_hudGlUv[2] = s_hudGlUv[3] = 1.0f;
                s_hudW = nW;
                s_hudH = nH;
            }
            return;
        }
        s_hudGlTex = 0;
        s_hudW = s_hudH = 0;
        return;
    }
    if (r->page & 0x80)
    {
        s_hudW = s_hudH = 0;
        return;
    }
    s_hudImage = (unsigned char*)malloc((size_t)s_hudW * s_hudH * 4);
    if (s_hudImage == NULL)
    {
        s_hudW = s_hudH = 0;
        return;
    }
    for (v = 0; v < s_hudH; v++)
    {
        for (u = 0; u < s_hudW; u++)
        {
            const int      tu = r->uvLo[0] + u, tv = r->uvLo[1] + v;
            unsigned short word;
            unsigned char* px = &s_hudImage[(v * s_hudW + u) * 4];

            if (fmt == 0)
            {
                word = PsyX_VramRead(clutX + ((PsyX_VramRead(pageX + (tu >> 2), pageY + tv) >> ((tu & 3) * 4)) & 0xF), clutY);
            }
            else if (fmt == 1)
            {
                word = PsyX_VramRead(clutX + ((PsyX_VramRead(pageX + (tu >> 1), pageY + tv) >> ((tu & 1) * 8)) & 0xFF), clutY);
            }
            else
            {
                word = PsyX_VramRead(pageX + tu, pageY + tv);
            }
            if (word == 0)
            {
                /* A hole: a dark checker, so cut-outs read as cut-outs. */
                px[0] = px[1] = px[2] = (((u >> 2) ^ (v >> 2)) & 1) ? 40 : 24;
            }
            else
            {
                px[0] = (unsigned char)((word & 31) * 255 / 31);
                px[1] = (unsigned char)(((word >> 5) & 31) * 255 / 31);
                px[2] = (unsigned char)(((word >> 10) & 31) * 255 / 31);
            }
            px[3] = 255;
        }
    }
}

int Pc_LocMarker_WantsCursor(void)
{
    return g_PcLocationMarker && !(SDL_GetMouseState(NULL, NULL) & SDL_BUTTON(SDL_BUTTON_RIGHT));
}

void Pc_LocMarker_Set(int on)
{
    on = on ? 1 : 0;
    if (on == g_PcLocationMarker)
    {
        return;
    }
    g_PcLocationMarker = on;
    if (on)
    {
        /* A mark that is not in the log file is no use to anyone. */
        Sh_LogSetEnabled(1);
        extern int g_PcTextureToolUsed;

        g_PcTextureToolUsed = 1;
        Pc_FreeCam_Set(1);
        s_hudSerial = 0;
        s_selValid  = 0;
        SH_DBG_ECHO("[TEXTOOL] texture tool ON: left click a surface to select its texture, hold right mouse to look, WASD to fly");
    }
    else
    {
        Pc_FreeCam_Set(0);
        SH_DBG_ECHO("[TEXTOOL] texture tool OFF");
    }
}

/* View space back to world: the inverse of view = R * world + T. R carries the
 * game's screen matrix, so it is inverted as a general 3x3 rather than
 * transposed. */
static int LocMarker_ViewToWorld(const float* view, double* world)
{
    double r[3][3], inv[3][3], d[3], det;
    int    i, j;

    for (i = 0; i < 3; i++)
    {
        for (j = 0; j < 3; j++)
        {
            r[i][j] = (double)GsWSMATRIX.m[i][j] / 4096.0;
        }
        d[i] = (double)view[i] - (double)GsWSMATRIX.t[i];
    }
    det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
          r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
          r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (fabs(det) < 1e-9)
    {
        return 0;
    }
    inv[0][0] = (r[1][1] * r[2][2] - r[1][2] * r[2][1]) / det;
    inv[0][1] = (r[0][2] * r[2][1] - r[0][1] * r[2][2]) / det;
    inv[0][2] = (r[0][1] * r[1][2] - r[0][2] * r[1][1]) / det;
    inv[1][0] = (r[1][2] * r[2][0] - r[1][0] * r[2][2]) / det;
    inv[1][1] = (r[0][0] * r[2][2] - r[0][2] * r[2][0]) / det;
    inv[1][2] = (r[0][2] * r[1][0] - r[0][0] * r[1][2]) / det;
    inv[2][0] = (r[1][0] * r[2][1] - r[1][1] * r[2][0]) / det;
    inv[2][1] = (r[0][1] * r[2][0] - r[0][0] * r[2][1]) / det;
    inv[2][2] = (r[0][0] * r[1][1] - r[0][1] * r[1][0]) / det;
    for (i = 0; i < 3; i++)
    {
        world[i] = inv[i][0] * d[0] + inv[i][1] * d[1] + inv[i][2] * d[2];
    }
    return 1;
}

static const char* const s_blendNames[]  = { "opaque", "average (50/50)", "additive", "subtractive", "additive quarter" };
static const char* const s_formatNames[] = { "4-bit", "8-bit", "15-bit", "15-bit" };

static void TexTool_Toast(const char* fmt, ...)
{
    char    text[160];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    Pc_Console_Print(text);
}

/* L: the block the log gets, for a surface whose details are wanted in a file. */
static void TexTool_Log(void)
{
    const PsyXPickResult* r = &s_sel;
    const char*           name = s_selName;
    double                world[3];

    s_markCount++;
    SH_DBG_ECHO("[TEXTOOL] ==================== MARK #%d ====================", s_markCount);
    SH_DBG_ECHO("[TEXTOOL] #%d map      : %s (index %d), room %d", s_markCount,
                MapRegistry_GetName(g_CurrentMapIdx), (int)g_SavegamePtr->mapIdx, (int)g_SavegamePtr->mapRoomIdx);
    if (!r->pool && (r->page & 0x80))
    {
        SH_DBG_ECHO("[TEXTOOL] #%d texture  : none (untextured polygon)", s_markCount);
    }
    else if (s_selNamed)
    {
        SH_DBG_ECHO("[TEXTOOL] #%d texture  : %s   <-- the name rt_materials.txt takes", s_markCount, name);
        if (s_selExact[0] != '\0')
            SH_DBG_ECHO("[TEXTOOL] #%d             palette row %d of it; this picture alone:  %s 0.6", s_markCount, s_selRow, s_selExact);
    }
    else
    {
        SH_DBG_ECHO("[TEXTOOL] #%d texture  : not a map texture (a character, item or object with its own)", s_markCount);
        if (((r->page >> 5) & 3) < 2)
        {
            SH_DBG_ECHO("[TEXTOOL] #%d             rt_materials.txt line for it:  clut %s 0x%04X 0.6", s_markCount,
                        MapRegistry_GetName(g_CurrentMapIdx), r->clut);
        }
    }
    if (r->pool)
    {
        SH_DBG_ECHO("[TEXTOOL] #%d page     : texture pool (not in VRAM), clut word 0x%04X, uv (%d,%d)-(%d,%d)", s_markCount,
                    r->clut, r->uvLo[0], r->uvLo[1], r->uvHi[0], r->uvHi[1]);
    }
    else if (!(r->page & 0x80))
    {
        SH_DBG_ECHO("[TEXTOOL] #%d page     : x=%d y=%d %s, clut word 0x%04X (x=%d y=%d), uv (%d,%d)-(%d,%d)%s", s_markCount,
                    (r->page & 0xF) * 64, ((r->page >> 4) & 1) * 256, s_formatNames[(r->page >> 5) & 3],
                    r->clut, (r->clut & 0x3F) * 16, (r->clut >> 6) & 0x3FF,
                    r->uvLo[0], r->uvLo[1], r->uvHi[0], r->uvHi[1],
                    r->replaced ? ", drawn from a replacement texture" : "");
    }
    SH_DBG_ECHO("[TEXTOOL] #%d surface  : %s, vertex colour (%d,%d,%d), reflective now: %s", s_markCount,
                s_blendNames[(r->blend >= 0 && r->blend < 5) ? r->blend : 0], r->rgb[0], r->rgb[1], r->rgb[2],
                (r->reflect > 0.0f) ? "yes" : "no");
    if (r->hasView && LocMarker_ViewToWorld(r->view, world))
    {
        /* Q8 world units as the renderer uses them, and the game's own Q12. */
        SH_DBG_ECHO("[TEXTOOL] #%d position : world (%.0f, %.0f, %.0f) = %.2f, %.2f, %.2f m; q12 (%ld, %ld, %ld); %.2f m from the camera",
                    s_markCount, world[0], world[1], world[2], world[0] / 256.0, world[1] / 256.0, world[2] / 256.0,
                    (long)(world[0] * 16.0), (long)(world[1] * 16.0), (long)(world[2] * 16.0),
                    sqrt((double)(r->view[0] * r->view[0] + r->view[1] * r->view[1] + r->view[2] * r->view[2])) / 256.0);
    }
    else
    {
        SH_DBG_ECHO("[TEXTOOL] #%d position : unknown (this polygon carries no 3D position)", s_markCount);
    }
    SH_DBG_ECHO("[TEXTOOL] ================== END MARK #%d ==================", s_markCount);
    TexTool_Toast("logged as mark #%d", s_markCount);
}

/* Textures the loader put straight into VRAM (everything outside the texture
 * pool: HUD, items, effects, menus): the disc file each rectangle came from,
 * so the tool can save one under the name its replacement takes. */
typedef struct
{
    short px, py, pw, ph; /* pixel rectangle, VRAM cells */
    short cx, cy, cw, ch; /* palette rectangle; cw 0 = none */
    char  bpp;
    char  folder[16];
    char  name[24];
} s_VramTim;

#define VRAM_TIM_MAX 256
static s_VramTim s_vramTims[VRAM_TIM_MAX];
static int       s_vramTimCount = 0;

void Pc_TexTool_NoteVramTim(const char* folder, const char* name, int px, int py, int pw, int ph, int cx, int cy, int cw,
                            int ch, int bpp)
{
    s_VramTim* e;
    int        i, n = 0;

    /* What this upload overwrote is no longer that file's picture. */
    for (i = 0; i < s_vramTimCount; i++)
    {
        const s_VramTim* o = &s_vramTims[i];

        if (px < o->px + o->pw && o->px < px + pw && py < o->py + o->ph && o->py < py + ph)
            continue;
        s_vramTims[n++] = *o;
    }
    if (n == VRAM_TIM_MAX)
    {
        memmove(&s_vramTims[0], &s_vramTims[1], sizeof(s_vramTims[0]) * (VRAM_TIM_MAX - 1));
        n--;
    }
    e = &s_vramTims[n++];
    e->px = (short)px; e->py = (short)py; e->pw = (short)pw; e->ph = (short)ph;
    e->cx = (short)cx; e->cy = (short)cy; e->cw = (short)cw; e->ch = (short)ch;
    e->bpp = (char)bpp;
    snprintf(e->folder, sizeof(e->folder), "%s", folder);
    snprintf(e->name, sizeof(e->name), "%s", name);
    s_vramTimCount = n;
}

/* The disc file a picked VRAM surface is drawn from, or NULL: a picture the
 * game made itself has none. */
static const s_VramTim* TexTool_VramTimFind(const PsyXPickResult* r)
{
    const int fmt   = (r->page >> 5) & 3;
    const int x     = (r->page & 0xF) * 64 + ((fmt == 0) ? (r->uvLo[0] >> 2) : (fmt == 1) ? (r->uvLo[0] >> 1) : r->uvLo[0]);
    const int y     = ((r->page >> 4) & 1) * 256 + r->uvLo[1];
    const int clutX = (r->clut & 0x3F) * 16, clutY = (r->clut >> 6) & 0x3FF;
    int       i;

    if (r->pool || (r->clut & 0x8000) || (r->page & 0x80))
        return NULL;
    for (i = s_vramTimCount - 1; i >= 0; i--)
    {
        const s_VramTim* e = &s_vramTims[i];

        if (e->bpp != ((fmt == 0) ? 4 : (fmt == 1) ? 8 : 16))
            continue;
        if (x < e->px || x >= e->px + e->pw || y < e->py || y >= e->py + e->ph)
            continue;
        if (fmt < 2 && (e->cw <= 0 || clutX < e->cx || clutX >= e->cx + e->cw || clutY < e->cy || clutY >= e->cy + e->ch))
            continue;
        return e;
    }
    return NULL;
}

static void TexTool_VramTexel(const s_VramTim* e, int tx, int ty, int clutX, int clutY, unsigned char* px)
{
    extern unsigned short PsyX_VramRead(int x, int y);
    unsigned short        word;

    if (e->bpp == 4)
        word = PsyX_VramRead(clutX + ((PsyX_VramRead(e->px + (tx >> 2), e->py + ty) >> ((tx & 3) * 4)) & 0xF), clutY);
    else if (e->bpp == 8)
        word = PsyX_VramRead(clutX + ((PsyX_VramRead(e->px + (tx >> 1), e->py + ty) >> ((tx & 1) * 8)) & 0xFF), clutY);
    else
        word = PsyX_VramRead(e->px + tx, e->py + ty);
    px[0] = (unsigned char)(((word & 31) << 3) | ((word & 31) >> 2));
    px[1] = (unsigned char)((((word >> 5) & 31) << 3) | (((word >> 5) & 31) >> 2));
    px[2] = (unsigned char)((((word >> 10) & 31) << 3) | (((word >> 10) & 31) >> 2));
    px[3] = (word == 0) ? 0 : 255;
}

/* The composite of such a file, for the caller to free: every texel in the
 * palette the models in memory draw it with (rooms, characters, the item in
 * hand), what was clicked in the palette it is drawn with, and the rest in the
 * first palette. A composite saved before (path) is kept and painted onto, so
 * parts no model draws (sprites, effects) build up click by click. */
static unsigned char* TexTool_VramTimComposite(const s_VramTim* e, const PsyXPickResult* r, const char* path, int* outW,
                                               int* outH)
{
    const int      ppc = (e->bpp == 4) ? 4 : (e->bpp == 8) ? 2 : 1;
    const int      w = e->pw * ppc, h = e->ph;
    const int      clutX = (r->clut & 0x3F) * 16, clutY = (r->clut >> 6) & 0x3FF;
    const int      ox = ((r->page & 0xF) * 64 - e->px) * ppc, oy = ((r->page >> 4) & 1) * 256 - e->py;
    unsigned char* out = (unsigned char*)malloc((size_t)w * (size_t)h * 4);
    int            x, y, kw = 0, kh = 0, kn = 0;
    unsigned char* kept;

    if (out == NULL)
        return NULL;
    kept = NULL;
    {
        FILE* kf = fopen(path, "rb");

        if (kf != NULL)
        {
            long           ksz;
            unsigned char* kbuf;

            fseek(kf, 0, SEEK_END);
            ksz = ftell(kf);
            fseek(kf, 0, SEEK_SET);
            kbuf = (ksz > 0) ? (unsigned char*)malloc((size_t)ksz) : NULL;
            if (kbuf != NULL && fread(kbuf, 1, (size_t)ksz, kf) == (size_t)ksz)
                kept = stbi_load_from_memory(kbuf, (int)ksz, &kw, &kh, &kn, 4);
            free(kbuf);
            fclose(kf);
        }
    }
    if (kept != NULL && kw == w && kh == h)
    {
        memcpy(out, kept, (size_t)w * (size_t)h * 4);
    }
    else
    {
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
                TexTool_VramTexel(e, x, y, e->cx, e->cy, &out[((size_t)y * w + x) * 4]);
    }
    if (kept != NULL)
        stbi_image_free(kept);
    if (e->bpp <= 8 && e->cw > 0)
    {
        unsigned char* map = (unsigned char*)calloc((size_t)w * (size_t)h, 1);

        if (map != NULL && Pc_Rt_VramRowMap(e->px, e->py, e->cx, e->cy, e->cw, e->ch, e->bpp, map, w, h) > 0)
        {
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++)
                    if (map[y * w + x] != 0)
                        TexTool_VramTexel(e, x, y, e->cx, e->cy + map[y * w + x] - 1, &out[((size_t)y * w + x) * 4]);
        }
        free(map);
    }
    if (e->bpp <= 8)
    {
        for (y = r->uvLo[1] + oy; y <= r->uvHi[1] + oy; y++)
            for (x = r->uvLo[0] + ox; x <= r->uvHi[0] + ox; x++)
                if (x >= 0 && y >= 0 && x < w && y < h)
                    TexTool_VramTexel(e, x, y, clutX, clutY, &out[((size_t)y * w + x) * 4]);
    }
    *outW = w;
    *outH = h;
    return out;
}

/* The panel: what the selected surface is, then the keys that act on it. */
static void TexTool_HudBuild(void)
{
    const PsyXPickResult* r = &s_sel;
    const int             textured = r->pool || !(r->page & 0x80);
    const int             swaps = HiresOverride_ToolSwapCount();
    double                world[3];
    int                   n = 0;

    if (s_selNamed && s_selRow >= 0)
        snprintf(s_hudName, sizeof(s_hudName), "%s  row %d", s_selName, s_selRow);
    else
        snprintf(s_hudName, sizeof(s_hudName), "%s", !textured ? "untextured" : (s_selNamed ? s_selName : "not a map texture"));
    snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "map\t%s room %d", MapRegistry_GetName(g_CurrentMapIdx),
             (int)g_SavegamePtr->mapRoomIdx);
    if (r->pool)
    {
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "page\ttexture pool (not in VRAM)");
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "palette\t0x%04X", r->clut);
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "uv\t(%d,%d)-(%d,%d)", r->uvLo[0], r->uvLo[1], r->uvHi[0], r->uvHi[1]);
        if (s_selSlot >= 0)
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "piece\t%d_%d_%d_%d", s_selPiece[0], s_selPiece[1], s_selPiece[2],
                     s_selPiece[3]);
    }
    else if (textured)
    {
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "page\tx=%d y=%d %s%s", (r->page & 0xF) * 64,
                 ((r->page >> 4) & 1) * 256, s_formatNames[(r->page >> 5) & 3], r->replaced ? ", replaced" : "");
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "palette\t0x%04X (x=%d y=%d)", r->clut, (r->clut & 0x3F) * 16,
                 (r->clut >> 6) & 0x3FF);
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "uv\t(%d,%d)-(%d,%d)", r->uvLo[0], r->uvLo[1], r->uvHi[0], r->uvHi[1]);
        {
            const s_VramTim* e = TexTool_VramTimFind(r);

            if (e != NULL)
                snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "file\t%s/%s", e->folder, e->name);
            else
                snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "file\tnone: the game draws this picture itself");
        }
    }
    snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "surface\t%s, colour (%d,%d,%d), reflective: %s",
             s_blendNames[(r->blend >= 0 && r->blend < 5) ? r->blend : 0], r->rgb[0], r->rgb[1], r->rgb[2],
             (r->reflect > 0.0f) ? "yes" : "no");
    if (r->hasView && LocMarker_ViewToWorld(r->view, world))
    {
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "position\t%.2f, %.2f, %.2f m", world[0] / 256.0, world[1] / 256.0,
                 world[2] / 256.0);
    }
    if (textured && s_selNamed)
    {
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "rt_materials\t%s 0.6", s_selExact[0] ? s_selExact : s_selName);
        if (s_selExact[0])
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "whole file\t%s 0.6", s_selName);
    }
    else if (textured && ((r->page >> 5) & 3) < 2)
    {
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "rt_materials\tclut %s 0x%04X 0.6", MapRegistry_GetName(g_CurrentMapIdx),
                 r->clut);
    }

    snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), " \t ");
    if (textured)
    {
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "U\tsave it to gamedata/texturetool");
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "I\tcopy this picture");
        if (s_selSlot >= 0)
        {
            if (s_clip != NULL)
                snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "P\tpaste %s over it", s_clipName);
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "O\t%s",
                     HiresOverride_ToolSwapActive(s_selSlot, s_selSlotRow) ? "put it back as it was" : "show the original");
        }
    }
    snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "L\twrite it to the log");
    if (swaps > 0)
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "Backspace\tundo all swaps (%d)", swaps);
    s_hudRowCount = n;
    LocMarker_HudImage(r);
    s_hudSerial++;
}

static void TexTool_Select(const PsyXPickResult* r)
{
    if (!r->hit)
    {
        TexTool_Toast("nothing under the pointer (sky, fog, or a 2D layer)");
        return;
    }
    s_sel      = *r;
    s_selValid = 1;
    s_selNamed = Pc_Rt_TextureName(r->page, r->clut, r->u[0], r->v[0], s_selName, &s_selRow);
    /* The file is a page of several pictures: the line for this one alone is
     * its palette row and the texel rectangle this polygon draws from. */
    s_selExact[0] = '\0';
    if (s_selNamed && s_selRow >= 0)
        snprintf(s_selExact, sizeof(s_selExact), "%s/%d@%d,%d,%d,%d", s_selName, s_selRow, r->uvLo[0], r->uvLo[1], r->uvHi[0],
                 r->uvHi[1]);
    s_selSlot = -1;
    if (!HiresOverride_PoolSlotFromClut(r->clut, &s_selSlot, &s_selSlotRow))
        s_selSlot = -1;
    s_selPiece[0] = r->uvLo[0];
    s_selPiece[1] = r->uvLo[1];
    s_selPiece[2] = r->uvHi[0];
    s_selPiece[3] = r->uvHi[1];
    if (s_selSlot >= 0)
        Pc_Rt_TexturePieceRect(s_selSlot, s_selPiece);
    TexTool_HudBuild();
}

static void TexTool_MkDirs(const char* path)
{
    char  tmp[320];
    char* p;

    snprintf(tmp, sizeof(tmp), "%s", path);
    for (p = tmp + 1; *p != '\0'; p++)
    {
        if (*p == '/')
        {
            *p = '\0';
#ifdef _WIN32
            _mkdir(tmp);
#else
            mkdir(tmp, 0755);
#endif
            *p = '/';
        }
    }
}

static int TexTool_WritePng(const char* path, const unsigned char* rgba, int w, int h)
{
    size_t len = 0;
    void*  png = tdefl_write_image_to_png_file_in_memory_ex(rgba, w, h, 4, &len, 6, MZ_FALSE);
    FILE*  f;
    int    ok;

    if (png == NULL)
        return 0;
    TexTool_MkDirs(path);
    f  = fopen(path, "wb");
    ok = (f != NULL) && fwrite(png, 1, len, f) == len;
    if (f != NULL)
        fclose(f);
    mz_free(png);
    return ok;
}

/* The selected picture as it is drawn now, for the caller to free: the part of
 * its pool row the polygon's UVs span, or its texels out of VRAM. */
static unsigned char* TexTool_SelectedPicture(int* outW, int* outH)
{
    unsigned char* out;

    if (s_selSlot >= 0)
    {
        int            w = 0, h = 0, nW = 0, nH = 0, x0, y0, x1, y1, y;
        unsigned char* page = HiresOverride_PoolRowReadRGBA(s_selSlot, s_selSlotRow, &w, &h, &nW, &nH);

        if (page == NULL || nW <= 0 || nH <= 0)
        {
            free(page);
            return NULL;
        }
        x0 = s_sel.uvLo[0] * w / nW;
        y0 = s_sel.uvLo[1] * h / nH;
        x1 = (s_sel.uvHi[0] + 1) * w / nW;
        y1 = (s_sel.uvHi[1] + 1) * h / nH;
        if (x1 > w) x1 = w;
        if (y1 > h) y1 = h;
        if (x1 <= x0 || y1 <= y0)
        {
            free(page);
            return NULL;
        }
        out = (unsigned char*)malloc((size_t)(x1 - x0) * (size_t)(y1 - y0) * 4);
        if (out != NULL)
        {
            for (y = y0; y < y1; y++)
                memcpy(&out[(size_t)(y - y0) * (size_t)(x1 - x0) * 4], &page[((size_t)y * w + x0) * 4], (size_t)(x1 - x0) * 4);
            *outW = x1 - x0;
            *outH = y1 - y0;
        }
        free(page);
        return out;
    }
    if (s_hudImage == NULL || s_hudW <= 0 || s_hudH <= 0)
        return NULL;
    out = (unsigned char*)malloc((size_t)s_hudW * s_hudH * 4);
    if (out != NULL)
    {
        memcpy(out, s_hudImage, (size_t)s_hudW * s_hudH * 4);
        *outW = s_hudW;
        *outH = s_hudH;
    }
    return out;
}

/* U. A pool texture is saved whole, as the file a loose replacement takes
 * (gamedata/load/<folder>/<NAME.TIM>.pNN.png): its disc art, and beside it the
 * replacement when one is drawn. The note file names the picture clicked,
 * since the file is a page of several. */
static void TexTool_Save(void)
{
    extern int Pc_LooseFolderForName(const char* timName, char* outFolder, size_t outFolderSize);
    char path[320];

    if (s_selSlot >= 0)
    {
        char           tim[24], folder[16], base[256];
        char           composite[256] = "";
        char           piece[256] = "";
        const char*    kept = TexPackLazy_SlotName(s_selSlot);
        int            w = 0, h = 0, dw = 0, dh = 0, nW = 0, nH = 0, wrote = 0;
        unsigned char* native;
        unsigned char* drawn;
        FILE*          f;

        if (kept[0] != '\0')
            snprintf(tim, sizeof(tim), "%s", kept);
        else if (s_selNamed)
            snprintf(tim, sizeof(tim), "%s.TIM", s_selName);
        else
            snprintf(tim, sizeof(tim), "slot%03d", s_selSlot);
        if (!Pc_LooseFolderForName(tim, folder, sizeof(folder)))
            snprintf(folder, sizeof(folder), "UNKNOWN");
        snprintf(base, sizeof(base), "gamedata/texturetool/%s/%s.p%02d", folder, tim, s_selSlotRow);

        native = TexPackLazy_NativeRowRGBA(s_selSlot, s_selSlotRow, &w, &h);
        drawn  = HiresOverride_PoolRowReadRGBA(s_selSlot, s_selSlotRow, &dw, &dh, &nW, &nH);
        if (native != NULL)
        {
            snprintf(path, sizeof(path), "%s.png", base);
            wrote += TexTool_WritePng(path, native, w, h);
            if (drawn != NULL && (dw != w || dh != h || HiresOverride_ToolSwapActive(s_selSlot, s_selSlotRow)))
            {
                snprintf(path, sizeof(path), "%s.replacement.png", base);
                wrote += TexTool_WritePng(path, drawn, dw, dh);
            }
        }
        else if (drawn != NULL)
        {
            snprintf(path, sizeof(path), "%s.png", base);
            wrote += TexTool_WritePng(path, drawn, dw, dh);
        }
        /* The composite: every texel in the palette the game draws it with,
         * which is the one file a texture pack or a loose replacement wants
         * (NAME_reference.png). Texels no loaded polygon draws take row 0. */
        if (native != NULL)
        {
            unsigned char* map = (unsigned char*)calloc((size_t)w * (size_t)h, 1);
            int            row, used = 0, i;

            if (map != NULL && Pc_Rt_TextureRowMap(s_selSlot, map, w, h) > 0)
            {
                unsigned char* comp = TexPackLazy_NativeRowRGBA(s_selSlot, 0, &dw, &dh);

                for (row = 1; comp != NULL && row < HIRES_POOL_MAX_ROWS; row++)
                {
                    int            rw = 0, rh = 0, any = 0;
                    unsigned char* rowPx;

                    for (i = 0; i < w * h && !any; i++)
                        any = (map[i] == row + 1);
                    if (!any)
                        continue;
                    rowPx = TexPackLazy_NativeRowRGBA(s_selSlot, row, &rw, &rh);
                    if (rowPx != NULL && rw == w && rh == h && dw == w && dh == h)
                    {
                        for (i = 0; i < w * h; i++)
                        {
                            if (map[i] == row + 1)
                                memcpy(&comp[i * 4], &rowPx[i * 4], 4);
                        }
                        used++;
                    }
                    free(rowPx);
                }
                if (comp != NULL)
                {
                    char stem[24];
                    char* dot;

                    snprintf(stem, sizeof(stem), "%s", tim);
                    dot = strrchr(stem, '.');
                    if (dot != NULL)
                        *dot = '\0';
                    snprintf(composite, sizeof(composite), "gamedata/texturetool/%s/%s_reference.png", folder, stem);
                    if (!TexTool_WritePng(composite, comp, w, h))
                        composite[0] = '\0';

                    /* The picture alone, cut out of the composite: the whole of
                     * it, however many polygons draw it. In a folder named
                     * after the texture, it is the file that replaces just this
                     * picture (gamedata/load/<folder>/<NAME>/). */
                    {
                        int            rect[4] = { s_selPiece[0], s_selPiece[1], s_selPiece[2], s_selPiece[3] };
                        int            pw, ph, y;
                        unsigned char* cut;

                        if (rect[2] >= w) rect[2] = w - 1;
                        if (rect[3] >= h) rect[3] = h - 1;
                        pw  = rect[2] - rect[0] + 1;
                        ph  = rect[3] - rect[1] + 1;
                        cut = (pw > 0 && ph > 0) ? (unsigned char*)malloc((size_t)pw * (size_t)ph * 4) : NULL;
                        if (cut != NULL)
                        {
                            for (y = 0; y < ph; y++)
                                memcpy(&cut[(size_t)y * pw * 4], &comp[((size_t)(rect[1] + y) * w + rect[0]) * 4], (size_t)pw * 4);
                            snprintf(piece, sizeof(piece), "gamedata/texturetool/%s/%s/%d_%d_%d_%d.png", folder, stem, rect[0],
                                     rect[1], rect[2], rect[3]);
                            if (!TexTool_WritePng(piece, cut, pw, ph))
                                piece[0] = '\0';
                            free(cut);
                        }
                    }
                    free(comp);
                }
                (void)used;
            }
            free(map);
        }
        /* A texture loaded before the tool was first opened has no disc art
         * held, and so no composite: its piece is cut from the row as it is
         * drawn, in the palette that was clicked. */
        if (piece[0] == '\0' && drawn != NULL && nW > 0 && nH > 0)
        {
            const int      x0 = s_selPiece[0] * dw / nW, y0 = s_selPiece[1] * dh / nH;
            int            x1 = (s_selPiece[2] + 1) * dw / nW, y1 = (s_selPiece[3] + 1) * dh / nH, y;
            unsigned char* cut;
            char           stem[24];
            char*          dot;

            if (x1 > dw) x1 = dw;
            if (y1 > dh) y1 = dh;
            cut = (x1 > x0 && y1 > y0) ? (unsigned char*)malloc((size_t)(x1 - x0) * (size_t)(y1 - y0) * 4) : NULL;
            if (cut != NULL)
            {
                for (y = y0; y < y1; y++)
                    memcpy(&cut[(size_t)(y - y0) * (size_t)(x1 - x0) * 4], &drawn[((size_t)y * dw + x0) * 4], (size_t)(x1 - x0) * 4);
                snprintf(stem, sizeof(stem), "%s", tim);
                dot = strrchr(stem, '.');
                if (dot != NULL)
                    *dot = '\0';
                snprintf(piece, sizeof(piece), "gamedata/texturetool/%s/%s/%d_%d_%d_%d.png", folder, stem, s_selPiece[0],
                         s_selPiece[1], s_selPiece[2], s_selPiece[3]);
                if (TexTool_WritePng(piece, cut, x1 - x0, y1 - y0))
                    wrote++;
                else
                    piece[0] = '\0';
                free(cut);
            }
        }
        free(native);
        free(drawn);
        if (wrote == 0)
        {
            TexTool_Toast("could not save %s", tim);
            return;
        }

        snprintf(path, sizeof(path), "%s.txt", base);
        f = fopen(path, "rb");
        if (f != NULL)
        {
            fclose(f);
            f = fopen(path, "a");
        }
        else
        {
            f = fopen(path, "w");
            if (f != NULL)
            {
                fprintf(f, "%s, palette row %d, %dx%d texels.\n", tim, s_selSlotRow, nW, nH);
                fprintf(f, "The file is a page that can hold several pictures; each line below is one that was\n");
                fprintf(f, "clicked, as its texel rectangle (left,top,right,bottom) at the size above.\n");
                fprintf(f, "The folder beside this note holds each picture you saved, alone, named by its rectangle.\n");
                fprintf(f, "To replace one picture, put its edited .png (any size) in a folder of the same name under\n");
                fprintf(f, "gamedata/load/%s/, with its maps beside it as <rectangle>_n.png and <rectangle>_orm.png.\n", folder);
                fprintf(f, "The _reference.png beside this note is the composite: the whole page with every picture\n");
                fprintf(f, "in the palette the game draws it with. Edit that one and put it in gamedata/load/%s/\n", folder);
                fprintf(f, "under the same name; it may be any size, the rectangles scale with it. Its maps go beside\n");
                fprintf(f, "it as ..._reference_n.png (normal) and ..._reference_orm.png (occlusion, roughness, metal).\n");
                fprintf(f, "The .pNN.png files are single palette rows, for replacing one palette alone.\n\n");
            }
        }
        if (f != NULL)
        {
            fprintf(f, "picture %d,%d,%d,%d   %s room %d", s_sel.uvLo[0], s_sel.uvLo[1], s_sel.uvHi[0], s_sel.uvHi[1],
                    MapRegistry_GetName(g_CurrentMapIdx), (int)g_SavegamePtr->mapRoomIdx);
            if (s_selExact[0] != '\0')
                fprintf(f, "   rt_materials: %s 0.6", s_selExact);
            fprintf(f, "\n");
            fclose(f);
        }
        SH_DBG_ECHO("[TEXTOOL] saved %s.png%s", base, native == NULL ? " (as drawn: the disc art of this texture is not kept)" : "");
        if (composite[0] != '\0')
            SH_DBG_ECHO("[TEXTOOL] saved the composite %s", composite);
        if (piece[0] != '\0')
        {
            SH_DBG_ECHO("[TEXTOOL] saved the picture %s", piece);
            TexTool_Toast("saved %s", piece);
        }
        else
        {
            if (composite[0] == '\0')
                snprintf(composite, sizeof(composite), "%s.png", base);
            TexTool_Toast("saved %s", composite);
        }
        return;
    }

    /* A texture loaded straight into VRAM, from a disc file: its composite,
     * under the name a loose replacement of that file takes. */
    {
        const s_VramTim* e = TexTool_VramTimFind(&s_sel);

        if (e != NULL)
        {
            char           stem[24], note[320];
            char*          dot;
            int            w = 0, h = 0;
            unsigned char* comp;
            FILE*          f;

            snprintf(stem, sizeof(stem), "%s", e->name);
            dot = strrchr(stem, '.');
            if (dot != NULL)
                *dot = '\0';
            snprintf(path, sizeof(path), "gamedata/texturetool/%s/%s_reference.png", e->folder, stem);
            comp = TexTool_VramTimComposite(e, &s_sel, path, &w, &h);
            if (comp == NULL || !TexTool_WritePng(path, comp, w, h))
            {
                free(comp);
                TexTool_Toast("could not save %s", path);
                return;
            }
            free(comp);
            snprintf(note, sizeof(note), "gamedata/texturetool/%s/%s.txt", e->folder, stem);
            f = fopen(note, "rb");
            if (f != NULL)
            {
                fclose(f);
                f = fopen(note, "a");
            }
            else
            {
                f = fopen(note, "w");
                if (f != NULL)
                {
                    fprintf(f, "%s_reference.png is the composite of %s, %dx%d texels: the whole picture, every part\n", stem,
                            e->name, w, h);
                    fprintf(f, "in the palette the game draws it with. A part that only a sprite or an effect draws is\n");
                    fprintf(f, "in the file's first palette until it is clicked: click it and save again to add it.\n");
                    fprintf(f, "To replace it, put the edited file (any size) in gamedata/load/%s/ under the same name.\n", e->folder);
                    fprintf(f, "Each line below is a part that was clicked (left,top,right,bottom).\n\n");
                }
            }
            if (f != NULL)
            {
                const int ppc = (e->bpp == 4) ? 4 : (e->bpp == 8) ? 2 : 1;
                const int ox  = ((s_sel.page & 0xF) * 64 - e->px) * ppc, oy = ((s_sel.page >> 4) & 1) * 256 - e->py;

                fprintf(f, "part %d,%d,%d,%d   palette row %d   %s room %d\n", s_sel.uvLo[0] + ox, s_sel.uvLo[1] + oy,
                        s_sel.uvHi[0] + ox, s_sel.uvHi[1] + oy, ((s_sel.clut >> 6) & 0x3FF) - e->cy,
                        MapRegistry_GetName(g_CurrentMapIdx), (int)g_SavegamePtr->mapRoomIdx);
                fclose(f);
            }
            SH_DBG_ECHO("[TEXTOOL] saved the composite %s (%dx%d)", path, w, h);
            TexTool_Toast("saved %s", path);
            return;
        }
    }

    {
        int            w = 0, h = 0;
        unsigned char* pic = TexTool_SelectedPicture(&w, &h);

        if (pic == NULL)
        {
            TexTool_Toast("nothing to save: this surface has no texture");
            return;
        }
        snprintf(path, sizeof(path), "gamedata/texturetool/VRAM/%s_x%d_y%d_clut%04X_%d_%d.png", MapRegistry_GetName(g_CurrentMapIdx),
                 (s_sel.page & 0xF) * 64, ((s_sel.page >> 4) & 1) * 256, s_sel.clut & 0xFFFF, s_sel.uvLo[0], s_sel.uvLo[1]);
        if (TexTool_WritePng(path, pic, w, h))
        {
            SH_DBG_ECHO("[TEXTOOL] saved %s", path);
            TexTool_Toast("saved %s", path);
        }
        else
        {
            TexTool_Toast("could not save %s", path);
        }
        free(pic);
    }
}

static void TexTool_Copy(void)
{
    int            w = 0, h = 0;
    unsigned char* pic = TexTool_SelectedPicture(&w, &h);

    if (pic == NULL)
    {
        TexTool_Toast("nothing to copy: this surface's texture cannot be read");
        return;
    }
    free(s_clip);
    s_clip  = pic;
    s_clipW = w;
    s_clipH = h;
    snprintf(s_clipName, sizeof(s_clipName), "%s", s_selNamed ? s_selName : "the copied picture");
    TexTool_Toast("copied %s (%dx%d)", s_clipName, w, h);
}

/* P: the copied picture over the selected one, in a copy of the row it is
 * drawn from. The row is scaled up first when the copy holds more detail than
 * it could take. */
static void TexTool_Paste(void)
{
    int            w = 0, h = 0, nW = 0, nH = 0, k = 1, x0, y0, x1, y1, x, y;
    unsigned char* page;

    if (s_clip == NULL)
    {
        TexTool_Toast("nothing copied yet: select a texture and press I");
        return;
    }
    if (s_selSlot < 0)
    {
        TexTool_Toast("this texture cannot be pasted over (it is not in the texture pool)");
        return;
    }
    page = HiresOverride_PoolRowReadRGBA(s_selSlot, s_selSlotRow, &w, &h, &nW, &nH);
    if (page == NULL || nW <= 0 || nH <= 0)
    {
        free(page);
        TexTool_Toast("this texture cannot be read back");
        return;
    }
    {
        const int rectW = s_sel.uvHi[0] - s_sel.uvLo[0] + 1;

        while (rectW * w * k / nW < s_clipW && w * k * 2 <= 4096 && h * k * 2 <= 4096)
            k *= 2;
    }
    if (k > 1)
    {
        unsigned char* big = (unsigned char*)malloc((size_t)w * k * (size_t)h * k * 4);

        if (big == NULL)
        {
            free(page);
            return;
        }
        for (y = 0; y < h * k; y++)
            for (x = 0; x < w * k; x++)
                memcpy(&big[((size_t)y * (w * k) + x) * 4], &page[((size_t)(y / k) * w + (x / k)) * 4], 4);
        free(page);
        page = big;
        w *= k;
        h *= k;
    }
    x0 = s_sel.uvLo[0] * w / nW;
    y0 = s_sel.uvLo[1] * h / nH;
    x1 = (s_sel.uvHi[0] + 1) * w / nW;
    y1 = (s_sel.uvHi[1] + 1) * h / nH;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    for (y = y0; y < y1; y++)
    {
        const float fy = ((float)(y - y0) + 0.5f) * (float)s_clipH / (float)(y1 - y0) - 0.5f;
        int         sy0 = (int)floorf(fy), sy1;
        const float ty = fy - (float)sy0;

        sy1 = sy0 + 1;
        if (sy0 < 0) sy0 = 0;
        if (sy1 > s_clipH - 1) sy1 = s_clipH - 1;
        if (sy0 > sy1) sy0 = sy1;
        for (x = x0; x < x1; x++)
        {
            const float fx = ((float)(x - x0) + 0.5f) * (float)s_clipW / (float)(x1 - x0) - 0.5f;
            int         sx0 = (int)floorf(fx), sx1, c;
            const float tx = fx - (float)sx0;

            sx1 = sx0 + 1;
            if (sx0 < 0) sx0 = 0;
            if (sx1 > s_clipW - 1) sx1 = s_clipW - 1;
            if (sx0 > sx1) sx0 = sx1;
            for (c = 0; c < 4; c++)
            {
                const float a = (float)s_clip[(sy0 * s_clipW + sx0) * 4 + c] * (1.0f - tx) + (float)s_clip[(sy0 * s_clipW + sx1) * 4 + c] * tx;
                const float b = (float)s_clip[(sy1 * s_clipW + sx0) * 4 + c] * (1.0f - tx) + (float)s_clip[(sy1 * s_clipW + sx1) * 4 + c] * tx;

                page[((size_t)y * w + x) * 4 + c] = (unsigned char)(a * (1.0f - ty) + b * ty + 0.5f);
            }
        }
    }
    if (HiresOverride_ToolSwapSet(s_selSlot, s_selSlotRow, page, w, h) == 0)
        TexTool_Toast("pasted %s over %s", s_clipName, s_selNamed ? s_selName : "the selected texture");
    else
        TexTool_Toast("could not paste: too many swapped textures");
    free(page);
}

/* O: the disc art in place of what the row is drawn from, or back again. */
static void TexTool_Original(void)
{
    int            w = 0, h = 0;
    unsigned char* native;

    if (s_selSlot < 0)
    {
        TexTool_Toast("no original to show: this texture is not in the texture pool");
        return;
    }
    if (HiresOverride_ToolSwapActive(s_selSlot, s_selSlotRow))
    {
        HiresOverride_ToolSwapClear(s_selSlot, s_selSlotRow);
        TexTool_Toast("%s is back as it was", s_selNamed ? s_selName : "the texture");
        return;
    }
    native = TexPackLazy_NativeRowRGBA(s_selSlot, s_selSlotRow, &w, &h);
    if (native == NULL)
    {
        TexTool_Toast("the original of this texture is not kept: leave the room and come back, then try again");
        return;
    }
    if (HiresOverride_ToolSwapSet(s_selSlot, s_selSlotRow, native, w, h) == 0)
        TexTool_Toast("showing the original of %s", s_selNamed ? s_selName : "the texture");
    free(native);
}

static const int s_toolKeys[] = { SDL_SCANCODE_U, SDL_SCANCODE_I, SDL_SCANCODE_O, SDL_SCANCODE_P, SDL_SCANCODE_L, SDL_SCANCODE_BACKSPACE };
#define TOOL_KEY_COUNT ((int)(sizeof(s_toolKeys) / sizeof(s_toolKeys[0])))

int Pc_TextureTool_OwnsKey(int scancode)
{
    int i;

    if (!g_PcLocationMarker)
        return 0;
    for (i = 0; i < TOOL_KEY_COUNT; i++)
    {
        if (s_toolKeys[i] == scancode)
            return 1;
    }
    return 0;
}

static void TexTool_Keys(void)
{
    extern int           Pc_ConsoleIsOpen(void);
    extern int           g_PcQuickOptionsActive;
    static unsigned char s_prev[TOOL_KEY_COUNT];
    const unsigned char* ks = SDL_GetKeyboardState(NULL);
    int                  i, pressed = -1;

    for (i = 0; i < TOOL_KEY_COUNT; i++)
    {
        const unsigned char now = ks[s_toolKeys[i]];

        if (now && !s_prev[i] && pressed < 0)
            pressed = i;
        s_prev[i] = now;
    }
    if (pressed < 0 || Pc_ConsoleIsOpen() || g_PcQuickOptionsActive)
        return;
    if (s_toolKeys[pressed] == SDL_SCANCODE_BACKSPACE)
    {
        const int n = HiresOverride_ToolSwapCount();

        HiresOverride_ToolSwapClear(-1, -1);
        TexTool_Toast(n > 0 ? "undid %d swapped texture(s)" : "no swapped textures to undo", n);
    }
    else if (!s_selValid)
    {
        TexTool_Toast("select a texture first: left click a surface");
        return;
    }
    else
    {
        switch (s_toolKeys[pressed])
        {
            case SDL_SCANCODE_U: TexTool_Save(); break;
            case SDL_SCANCODE_I: TexTool_Copy(); break;
            case SDL_SCANCODE_O: TexTool_Original(); break;
            case SDL_SCANCODE_P: TexTool_Paste(); break;
            case SDL_SCANCODE_L: TexTool_Log(); break;
            default: break;
        }
    }
    if (s_selValid)
        TexTool_HudBuild();
}

void Pc_LocMarker_Frame(void)
{
    PsyXPickResult result;
    float          fx, fy;

    /* Swapped textures outlive the tool: they follow their TIM from slot to slot. */
    if (HiresOverride_ToolSwapCount() > 0)
        HiresOverride_ToolSwapRebind();

    if (!g_PcLocationMarker)
    {
        return;
    }
    /* The free camera ends itself on a load or when the game leaves play. */
    if (!g_DebugCamEnabled)
    {
        g_PcLocationMarker = 0;
        SH_DBG_ECHO("[TEXTOOL] texture tool OFF (the free camera ended)");
        return;
    }

    if (PsyX_PickTake(&result))
    {
        TexTool_Select(&result);
    }
    TexTool_Keys();

    if (!Pc_LocMarker_WantsCursor())
    {
        return;
    }
    Pc_MouseCursor_Show();
    if (Pc_MouseCursor_LeftClicked() && Pc_MouseCursor_ViewportPos(&fx, &fy))
    {
        float ox = 0.0f, oy = 0.0f;

        PsyX_GetDrawEnvOffset(&ox, &oy);
        PsyX_PickRequest(g_PcWorldOrthoRect[0] + fx * (g_PcWorldOrthoRect[1] - g_PcWorldOrthoRect[0]) + ox,
                         g_PcWorldOrthoRect[2] + fy * (g_PcWorldOrthoRect[3] - g_PcWorldOrthoRect[2]) + oy);
    }
}

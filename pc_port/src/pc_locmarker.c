/* Location marker: fly the free camera with a mouse pointer and click a
 * surface to log what it is. Written to find the texture names of surfaces
 * that should reflect (gamedata/rt_materials.txt), but the block it logs
 * describes any world polygon. */

#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "bodyprog/bodyprog.h"
#include "bodyprog/map/terrain.h"

#include <PsyX/PsyX_public.h>

#include "map_registry.h"
#include "pc_rt.h"
#include "sh_log.h"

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

/* The last mark, for the panel in the corner of the screen (pc_freecam_hud.c):
 * the texture as the game holds it and the lines the log got, so one
 * screenshot carries the surface and what it is. */
#define LOCMARK_HUD_ROWS 8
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
    return (s_hudSerial << 4) | i;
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
        extern int HiresOverride_PoolSlotPeek(int clutWord, unsigned* outGlTexture, int* outNativeW, int* outNativeH,
                                              unsigned* outStamp);
        unsigned   stamp = 0;
        int        nW = 0, nH = 0;

        if (HiresOverride_PoolSlotPeek(r->clut, &s_hudGlTex, &nW, &nH, &stamp) && nW > 0 && nH > 0)
        {
            s_hudGlUv[0] = (float)r->uvLo[0] / (float)nW;
            s_hudGlUv[1] = (float)r->uvLo[1] / (float)nH;
            s_hudGlUv[2] = (float)(r->uvHi[0] + 1) / (float)nW;
            s_hudGlUv[3] = (float)(r->uvHi[1] + 1) / (float)nH;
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
        Pc_FreeCam_Set(1);
        s_hudSerial = 0;
        SH_DBG_ECHO("[LOCMARK] location marker ON: left click a surface to log it, hold right mouse to look, WASD to fly");
    }
    else
    {
        Pc_FreeCam_Set(0);
        SH_DBG_ECHO("[LOCMARK] location marker OFF (%d marks this session)", s_markCount);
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

static void LocMarker_Report(const PsyXPickResult* r)
{
    static const char* const blendNames[] = { "opaque", "average (50/50)", "additive", "subtractive", "additive quarter" };
    static const char* const formatNames[] = { "4-bit", "8-bit", "15-bit", "15-bit" };
    char   name[9];
    char   toast[96];
    double world[3];
    int    named;
    int    row;
    char   exact[48];

    if (!r->hit)
    {
        SH_DBG_ECHO("[LOCMARK] nothing under the pointer (sky, fog, or a 2D layer)");
        return;
    }

    s_markCount++;
    named = Pc_Rt_TextureName(r->page, r->clut, r->u[0], r->v[0], name, &row);
    /* The file is a page of several pictures: the line for this one alone is
     * its palette row and the texel rectangle this polygon draws from. */
    exact[0] = '\0';
    if (named && row >= 0)
        snprintf(exact, sizeof(exact), "%s/%d@%d,%d,%d,%d", name, row, r->uvLo[0], r->uvLo[1], r->uvHi[0], r->uvHi[1]);

    SH_DBG_ECHO("[LOCMARK] ==================== MARK #%d ====================", s_markCount);
    SH_DBG_ECHO("[LOCMARK] #%d map      : %s (index %d), room %d", s_markCount,
                MapRegistry_GetName(g_CurrentMapIdx), (int)g_SavegamePtr->mapIdx, (int)g_SavegamePtr->mapRoomIdx);
    if (!r->pool && (r->page & 0x80))
    {
        SH_DBG_ECHO("[LOCMARK] #%d texture  : none (untextured polygon)", s_markCount);
    }
    else if (named)
    {
        SH_DBG_ECHO("[LOCMARK] #%d texture  : %s   <-- the name rt_materials.txt takes", s_markCount, name);
        if (exact[0] != '\0')
            SH_DBG_ECHO("[LOCMARK] #%d             palette row %d of it; this picture alone:  %s 0.6", s_markCount, row, exact);
    }
    else
    {
        SH_DBG_ECHO("[LOCMARK] #%d texture  : not a map texture (a character, item or object with its own)", s_markCount);
        if (((r->page >> 5) & 3) < 2)
        {
            SH_DBG_ECHO("[LOCMARK] #%d             rt_materials.txt line for it:  clut %s 0x%04X 0.6", s_markCount,
                        MapRegistry_GetName(g_CurrentMapIdx), r->clut);
        }
    }
    if (r->pool)
    {
        SH_DBG_ECHO("[LOCMARK] #%d page     : texture pool (not in VRAM), clut word 0x%04X, uv (%d,%d)-(%d,%d)", s_markCount,
                    r->clut, r->uvLo[0], r->uvLo[1], r->uvHi[0], r->uvHi[1]);
    }
    else if (!(r->page & 0x80))
    {
        SH_DBG_ECHO("[LOCMARK] #%d page     : x=%d y=%d %s, clut word 0x%04X (x=%d y=%d), uv (%d,%d)-(%d,%d)%s", s_markCount,
                    (r->page & 0xF) * 64, ((r->page >> 4) & 1) * 256, formatNames[(r->page >> 5) & 3],
                    r->clut, (r->clut & 0x3F) * 16, (r->clut >> 6) & 0x3FF,
                    r->uvLo[0], r->uvLo[1], r->uvHi[0], r->uvHi[1],
                    r->replaced ? ", drawn from a replacement texture" : "");
    }
    SH_DBG_ECHO("[LOCMARK] #%d surface  : %s, vertex colour (%d,%d,%d), reflective now: %s", s_markCount,
                blendNames[(r->blend >= 0 && r->blend < 5) ? r->blend : 0], r->rgb[0], r->rgb[1], r->rgb[2],
                (r->reflect > 0.0f) ? "yes" : "no");
    if (r->hasView && LocMarker_ViewToWorld(r->view, world))
    {
        /* Q8 world units as the renderer uses them, and the game's own Q12. */
        SH_DBG_ECHO("[LOCMARK] #%d position : world (%.0f, %.0f, %.0f) = %.2f, %.2f, %.2f m; q12 (%ld, %ld, %ld); %.2f m from the camera",
                    s_markCount, world[0], world[1], world[2], world[0] / 256.0, world[1] / 256.0, world[2] / 256.0,
                    (long)(world[0] * 16.0), (long)(world[1] * 16.0), (long)(world[2] * 16.0),
                    sqrt((double)(r->view[0] * r->view[0] + r->view[1] * r->view[1] + r->view[2] * r->view[2])) / 256.0);
    }
    else
    {
        SH_DBG_ECHO("[LOCMARK] #%d position : unknown (this polygon carries no 3D position)", s_markCount);
    }
    SH_DBG_ECHO("[LOCMARK] ================== END MARK #%d ==================", s_markCount);

    {
        const int textured = r->pool || !(r->page & 0x80);
        int       n = 0;

        if (named && row >= 0)
            snprintf(s_hudName, sizeof(s_hudName), "%s  row %d", name, row);
        else
            snprintf(s_hudName, sizeof(s_hudName), "%s", !textured ? "untextured" : (named ? name : "not a map texture"));
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "mark\t#%d, %s room %d", s_markCount,
                 MapRegistry_GetName(g_CurrentMapIdx), (int)g_SavegamePtr->mapRoomIdx);
        if (r->pool)
        {
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "page\ttexture pool (not in VRAM)");
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "palette\t0x%04X", r->clut);
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "uv\t(%d,%d)-(%d,%d)", r->uvLo[0], r->uvLo[1], r->uvHi[0],
                     r->uvHi[1]);
        }
        else if (textured)
        {
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "page\tx=%d y=%d %s%s", (r->page & 0xF) * 64,
                     ((r->page >> 4) & 1) * 256, formatNames[(r->page >> 5) & 3], r->replaced ? ", replaced" : "");
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "palette\t0x%04X (x=%d y=%d)", r->clut, (r->clut & 0x3F) * 16,
                     (r->clut >> 6) & 0x3FF);
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "uv\t(%d,%d)-(%d,%d)", r->uvLo[0], r->uvLo[1], r->uvHi[0],
                     r->uvHi[1]);
        }
        snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "surface\t%s, colour (%d,%d,%d), reflective: %s",
                 blendNames[(r->blend >= 0 && r->blend < 5) ? r->blend : 0], r->rgb[0], r->rgb[1], r->rgb[2],
                 (r->reflect > 0.0f) ? "yes" : "no");
        if (r->hasView && LocMarker_ViewToWorld(r->view, world))
        {
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "position\t%.2f, %.2f, %.2f m", world[0] / 256.0,
                     world[1] / 256.0, world[2] / 256.0);
        }
        if (textured && named)
        {
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "rt_materials\t%s 0.6", exact[0] ? exact : name);
            if (exact[0])
                snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "whole file\t%s 0.6", name);
        }
        else if (textured && ((r->page >> 5) & 3) < 2)
        {
            snprintf(s_hudRows[n++], sizeof(s_hudRows[0]), "rt_materials\tclut %s 0x%04X 0.6",
                     MapRegistry_GetName(g_CurrentMapIdx), r->clut);
        }
        s_hudRowCount = n;
        LocMarker_HudImage(r);
        s_hudSerial++;
    }

    snprintf(toast, sizeof(toast), "mark #%d: %s", s_markCount,
             (!r->pool && (r->page & 0x80)) ? "untextured" : (named ? name : "not a map texture"));
    Pc_Console_Print(toast);
}

void Pc_LocMarker_Frame(void)
{
    PsyXPickResult result;
    float          fx, fy;

    if (!g_PcLocationMarker)
    {
        return;
    }
    /* The free camera ends itself on a load or when the game leaves play. */
    if (!g_DebugCamEnabled)
    {
        g_PcLocationMarker = 0;
        SH_DBG_ECHO("[LOCMARK] location marker OFF (the free camera ended)");
        return;
    }

    if (PsyX_PickTake(&result))
    {
        LocMarker_Report(&result);
    }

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

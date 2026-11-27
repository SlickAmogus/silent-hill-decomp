/* Location marker: fly the free camera with a mouse pointer and click a
 * surface to log what it is. Written to find the texture names of surfaces
 * that should reflect (gamedata/rt_materials.txt), but the block it logs
 * describes any world polygon. */

#include "game.h"

#include <math.h>
#include <stdio.h>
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

    if (!r->hit)
    {
        SH_DBG_ECHO("[LOCMARK] nothing under the pointer (sky, fog, or a 2D layer)");
        return;
    }

    s_markCount++;
    named = Pc_Rt_TextureName(r->page, r->clut, r->u[0], r->v[0], name);

    SH_DBG_ECHO("[LOCMARK] ==================== MARK #%d ====================", s_markCount);
    SH_DBG_ECHO("[LOCMARK] #%d map      : %s (index %d), room %d", s_markCount,
                MapRegistry_GetName(g_CurrentMapIdx), (int)g_SavegamePtr->mapIdx, (int)g_SavegamePtr->mapRoomIdx);
    if (r->page & 0x80)
    {
        SH_DBG_ECHO("[LOCMARK] #%d texture  : none (untextured polygon)", s_markCount);
    }
    else if (named)
    {
        SH_DBG_ECHO("[LOCMARK] #%d texture  : %s   <-- the name rt_materials.txt takes", s_markCount, name);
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
    if (!(r->page & 0x80))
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

    snprintf(toast, sizeof(toast), "mark #%d: %s", s_markCount,
             (r->page & 0x80) ? "untextured" : (named ? name : "not a map texture"));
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

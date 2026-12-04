/* Game side of the ray tracer: reflective materials and the static world.
 *
 * The renderer only ever sees the triangles a frame draws. A reflection needs
 * what is beside and behind the camera too, so the loaded map cells are walked
 * here, camera or no camera, and handed over in world space. That set changes
 * when a cell streams in or out, not per frame. */

#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bodyprog/bodyprog.h"
#include "bodyprog/map/terrain.h"
#include "bodyprog/gfx/world.h"
#include "bodyprog/view/vw_calc.h"
#include "bodyprog/view/vw_system.h"

#include <PsyX/PsyX_public.h>
#include <PsyX/PsyX_rt.h>

#include "hires_override.h"
#include "map_registry.h"
#include "pc_config.h"
#include "pc_decals.h"
#include "pc_rt.h"
#include "pc_wide_lm.h"
#include "sh_log.h"

extern s_MapTerrain g_Map;
extern e_MapIdx     g_CurrentMapIdx;

#define RT_MATERIAL_MAX 64
#define RT_WORLD_MAX    (1 << 18)

typedef struct
{
    char  name[9];      /* map texture name; empty for a clut entry */
    /* A map texture file is a whole page that can hold several pictures, each
     * with its own palette row (DRU05F: the sewer's floor symbol on row 0, the
     * grating round it on row 1). "NAME/row" keeps an entry to one row, and
     * "NAME/row@u0,v0,u1,v1" to one texel rectangle of it as well. */
    int   row;          /* -1: every row */
    int   uv[4];        /* u0 v0 u1 v1 when hasUv */
    int   hasUv;
    char  map[16];      /* clut entry: the map it applies to */
    int   clutWord;     /* clut entry: the prim clut word, as the location marker prints it */
    float strength;
    float roughness;
} s_RtMaterial;

static s_RtMaterial s_materials[RT_MATERIAL_MAX];
static int          s_materialCount = 0;

static float Rt_Clamp01(float v)
{
    return (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
}

/* roughness < 0 = not given: a mirror is sharp, anything weaker slightly soft. */
static s_RtMaterial* Rt_MaterialAdd(const char* name, float strength, float roughness)
{
    s_RtMaterial* m;
    int           i;

    if (s_materialCount >= RT_MATERIAL_MAX)
    {
        return NULL;
    }
    m = &s_materials[s_materialCount++];
    memset(m, 0, sizeof(*m));
    for (i = 0; i < 8 && name[i] != '\0'; i++)
    {
        m->name[i] = (name[i] >= 'a' && name[i] <= 'z') ? (char)(name[i] - 32) : name[i];
    }
    m->row       = -1;
    m->strength  = Rt_Clamp01(strength);
    m->roughness = (roughness < 0.0f) ? ((m->strength >= 0.95f) ? 0.0f : 0.35f) : Rt_Clamp01(roughness);
    return m;
}

void Pc_Rt_MaterialsLoad(void)
{
    FILE* f = fopen("gamedata/rt_materials.txt", "r");
    char  line[160];

    s_materialCount = 0;
    if (!PC_RT_BUILT)
    {
        if (f != NULL)
            fclose(f);
        return;
    }
    if (f == NULL)
    {
        /* The sewer water: the one surface the game itself treats as water. */
        Rt_MaterialAdd("DWAVE", 0.9f, 0.34f);
        SH_DBG("[RT] gamedata/rt_materials.txt not found, using the built-in list (%d)", s_materialCount);
        return;
    }
    while (fgets(line, sizeof(line), f) != NULL)
    {
        char  name[32], map[32];
        float strength = 0.5f, roughness = -1.0f;
        unsigned word = 0;

        if (line[0] == '#')
        {
            continue;
        }
        /* "clut <map> <word> <strength> [roughness]": a texture that is not one
         * of the map's own, by the clut word of the prims that use it. */
        if (sscanf(line, "clut %31s %x %f %f", map, &word, &strength, &roughness) >= 3)
        {
            s_RtMaterial* m = Rt_MaterialAdd("", strength, roughness);

            if (m != NULL)
            {
                strncpy(m->map, map, sizeof(m->map) - 1);
                m->clutWord = (int)(word & 0xFFFFu);
            }
            continue;
        }
        if (sscanf(line, "%31s %f %f", name, &strength, &roughness) < 1 || name[0] == '#')
        {
            continue;
        }
        {
            char*         at  = strchr(name, '@');
            char*         sl  = strchr(name, '/');
            int           row = -1, uv[4];
            int           hasUv = 0;
            s_RtMaterial* m;

            if (at != NULL)
            {
                *at   = '\0';
                hasUv = sscanf(at + 1, "%d,%d,%d,%d", &uv[0], &uv[1], &uv[2], &uv[3]) == 4;
            }
            if (sl != NULL)
            {
                *sl = '\0';
                row = atoi(sl + 1);
            }
            m = Rt_MaterialAdd(name, strength, roughness);
            if (m != NULL)
            {
                m->row   = (row >= 0 && row < 16) ? row : -1;
                m->hasUv = hasUv;
                if (hasUv)
                    memcpy(m->uv, uv, sizeof(uv));
            }
        }
    }
    fclose(f);
    SH_DBG("[RT] %d reflective materials from gamedata/rt_materials.txt", s_materialCount);
}

int Pc_Rt_MaterialCount(void)
{
    return s_materialCount;
}

static const s_RtMaterial* Rt_MaterialFind(const u_Filename* name)
{
    int i;

    for (i = 0; i < s_materialCount; i++)
    {
        if (s_materials[i].name[0] != '\0' && strncmp(s_materials[i].name, name->str, 8) == 0)
        {
            return &s_materials[i];
        }
    }
    return NULL;
}

/* A prim's clut word is (clutY << 6) | (clutX >> 4), plus 64 per palette row
 * of a multi-row TIM (Material_FsImageApply; the virtual pool slots follow the
 * same shape, hires_override.h). So a slot is its X bits and a run of 16 rows. */
static int Rt_ClutMatches(const s_Texture* tex, int clutWord)
{
    const unsigned word = (unsigned)clutWord & 0xFFFFu;
    const unsigned row  = (word >> 6) - (unsigned)tex->imageDesc.clutY;

    return (word & 0x3Fu) == (((unsigned)tex->imageDesc.clutX >> 4) & 0x3Fu) && row < 16u;
}

typedef int (*Rt_TextureFn)(const s_Texture* tex, void* user);

static void Rt_ForEachMapTexture(Rt_TextureFn fn, void* user)
{
    const int fullCount = (int)(sizeof(g_Map.chunkTextures.fullPageTextures) / sizeof(g_Map.chunkTextures.fullPageTextures[0]));
    const int halfCount = (int)(sizeof(g_Map.chunkTextures.halfPageTextures) / sizeof(g_Map.chunkTextures.halfPageTextures[0]));
    int       i;

    for (i = 0; i < fullCount + halfCount; i++)
    {
        const s_Texture* tex = (i < fullCount) ? &g_Map.chunkTextures.fullPageTextures[i]
                                               : &g_Map.chunkTextures.halfPageTextures[i - fullCount];

        if (tex->refCount > 0 && tex->name.str[0] != '\0' && fn(tex, user))
        {
            return;
        }
    }
}

typedef struct
{
    int   clutWord;
    char* out;
    int   found;
    int   row;
} s_RtNameQuery;

static int Rt_NameVisit(const s_Texture* tex, void* user)
{
    s_RtNameQuery* q = (s_RtNameQuery*)user;

    if (!Rt_ClutMatches(tex, q->clutWord))
    {
        return 0;
    }
    memcpy(q->out, tex->name.str, 8);
    q->out[8] = '\0';
    q->found  = 1;
    q->row    = (int)(((unsigned)q->clutWord & 0xFFFFu) >> 6) - tex->imageDesc.clutY;
    return 1;
}

static int Rt_IsWater(int page5, int u, int v);

int Pc_Rt_TextureName(int pageWord, int clutWord, int u, int v, char out[9], int* outRow)
{
    s_RtNameQuery q;

    out[0] = '\0';
    *outRow = -1;
    if (Rt_IsWater(pageWord & 0x1F, u, v))
    {
        strcpy(out, "DWAVE");
        return 1;
    }
    /* A direct-colour prim has no palette; its clut word names nothing. */
    if (((pageWord >> 5) & 3) >= 2)
    {
        return 0;
    }
    q.clutWord = clutWord;
    q.out      = out;
    q.found    = 0;
    q.row      = -1;
    Rt_ForEachMapTexture(Rt_NameVisit, &q);
    /* A map texture loaded into the pool is listed with its pool palette
     * (DRU05F at 0,512) and matches as it stands; one whose slot records the
     * disc palette it came from is matched by that. */
    if (!q.found && (clutWord & 0x8000))
    {
        q.clutWord = HiresOverride_PoolClutToNative(clutWord);
        if (q.clutWord >= 0)
            Rt_ForEachMapTexture(Rt_NameVisit, &q);
    }
    *outRow = q.row;
    return q.found;
}

static int Rt_LogVisit(const s_Texture* tex, void* user)
{
    const s_RtMaterial* mat = Rt_MaterialFind(&tex->name);

    (*(int*)user)++;
    if (mat != NULL)
    {
        SH_DBG_ECHO("[RT] map texture %-8.8s  reflective %.2f", tex->name.str, mat->strength);
    }
    else
    {
        SH_DBG_ECHO("[RT] map texture %-8.8s", tex->name.str);
    }
    return 0;
}

void Pc_Rt_LogTextures(void)
{
    int count = 0;

    Rt_ForEachMapTexture(Rt_LogVisit, &count);
    SH_DBG_ECHO("[RT] %d map textures in memory, %d materials listed in rt_materials.txt", count, s_materialCount);
}

typedef struct
{
    PsyXReflectiveTexture list[RT_MATERIAL_MAX];
    int                   count;
} s_RtReflectiveSet;

static int Rt_ReflectiveVisit(const s_Texture* tex, void* user)
{
    s_RtReflectiveSet* set = (s_RtReflectiveSet*)user;
    int                mi;

    for (mi = 0; mi < s_materialCount; mi++)
    {
        const s_RtMaterial* mat = &s_materials[mi];

        if (mat->name[0] == '\0' || strncmp(mat->name, tex->name.str, 8) != 0 || mat->strength <= 0.0f ||
            set->count >= RT_MATERIAL_MAX)
        {
            continue;
        }
        memset(&set->list[set->count], 0, sizeof(set->list[0]));
        set->list[set->count].rows      = (mat->row >= 0) ? 1 : 16;
        set->list[set->count].roughness = mat->roughness;
        set->list[set->count].clutX6   = (unsigned short)(((unsigned)tex->imageDesc.clutX >> 4) & 0x3Fu);
        set->list[set->count].clutRow0 = (unsigned short)(tex->imageDesc.clutY + ((mat->row >= 0) ? mat->row : 0));
        set->list[set->count].strength = mat->strength;
        if (mat->hasUv)
        {
            set->list[set->count].uvBound  = 1;
            set->list[set->count].uvLo[0] = (unsigned char)mat->uv[0];
            set->list[set->count].uvLo[1] = (unsigned char)mat->uv[1];
            set->list[set->count].uvHi[0] = (unsigned char)mat->uv[2];
            set->list[set->count].uvHi[1] = (unsigned char)mat->uv[3];
        }
        set->count++;

        /* Drawn from the texture pool, its triangles carry the slot's clut
         * word instead: a rule for each slot that holds it. */
        {
            int slot, cx, cy;

            for (slot = 0; slot < HIRES_POOL_SLOT_MAX && set->count < RT_MATERIAL_MAX; slot++)
            {
                if (!HiresOverride_PoolSlotNativeClut(slot, &cx, &cy) || cx != tex->imageDesc.clutX ||
                    cy < tex->imageDesc.clutY || cy >= tex->imageDesc.clutY + 16)
                {
                    continue;
                }
                set->list[set->count]          = set->list[set->count - 1];
                set->list[set->count].clutX6   = (unsigned short)(slot % 64);
                set->list[set->count].clutRow0 = (unsigned short)(HIRES_POOL_CLUT_ROW_BASE + (slot / 64) * HIRES_POOL_MAX_ROWS +
                                                                  ((mat->row >= 0) ? mat->row : 0));
                set->count++;
            }
        }
    }
    return 0;
}

/* The sewer water is not a map texture: its surface samples the 32x32 tile
 * func_8008E5B4 (water.c) animates at VRAM (832,224), as 4-bit texels. The
 * material file names it DWAVE, after the game's own name for it. */
#define RT_WATER_PAGE 13 /* 832 / 64 */
#define RT_WATER_V0   224
#define RT_WATER_U1   127

static int Rt_MapHasWater(void)
{
    return g_SavegamePtr->mapIdx == MapIdx_MAP5_S00 || g_SavegamePtr->mapIdx == MapIdx_MAP6_S03;
}

static int Rt_IsWater(int page5, int u, int v)
{
    return Rt_MapHasWater() && page5 == RT_WATER_PAGE && v >= RT_WATER_V0 && u <= RT_WATER_U1;
}

static void Rt_WaterAdd(s_RtReflectiveSet* set)
{
    static const u_Filename waterName = { "DWAVE" };
    const s_RtMaterial*     mat       = Rt_MaterialFind(&waterName);
    PsyXReflectiveTexture*  out;

    if (mat == NULL || mat->strength <= 0.0f || set->count >= RT_MATERIAL_MAX || !Rt_MapHasWater())
    {
        return;
    }
    out = &set->list[set->count++];
    memset(out, 0, sizeof(*out));
    out->strength  = mat->strength;
    out->roughness = mat->roughness;
    out->byPage    = 1;
    out->wave      = 1;
    out->page5    = RT_WATER_PAGE;
    out->uvLo[0]  = 0;
    out->uvLo[1]  = RT_WATER_V0;
    out->uvHi[0]  = RT_WATER_U1;
    out->uvHi[1]  = 255;
}

static int Rt_SameName(const char* a, const char* b)
{
    for (; *a != '\0' && *b != '\0'; a++, b++)
    {
        const char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        const char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;

        if (ca != cb)
        {
            return 0;
        }
    }
    return *a == *b;
}

/* The "clut" entries for the map in memory: exactly the palette row named. */
static void Rt_ClutEntriesAdd(s_RtReflectiveSet* set)
{
    const char* mapName = MapRegistry_GetName(g_CurrentMapIdx);
    int         i;

    for (i = 0; i < s_materialCount && set->count < RT_MATERIAL_MAX; i++)
    {
        const s_RtMaterial*    mat = &s_materials[i];
        PsyXReflectiveTexture* out;

        if (mat->name[0] != '\0' || mat->strength <= 0.0f || mapName == NULL || !Rt_SameName(mat->map, mapName))
        {
            continue;
        }
        out = &set->list[set->count++];
        memset(out, 0, sizeof(*out));
        out->clutX6    = (unsigned short)(mat->clutWord & 0x3F);
        out->clutRow0  = (unsigned short)((mat->clutWord >> 6) & 0x3FF);
        out->rows      = 1;
        out->strength  = mat->strength;
        out->roughness = mat->roughness;
    }
}

/* ---- static world ------------------------------------------------------ */

static float*           s_worldPos    = NULL; /* 9 floats per triangle, relative to s_worldOrigin */
static PsyXRtWorldPrim* s_worldPrims  = NULL;
static int              s_worldCount  = 0;
static unsigned         s_worldHash   = 0;
static int              s_worldSent   = 0;
static double           s_worldOrigin[3];

static unsigned Rt_Hash(unsigned h, unsigned v)
{
    h ^= v;
    return h * 16777619u;
}

/* Everything the built set depends on, cheap enough to ask every frame: which
 * cells and objects, where, and the texture words baked into their prims (a
 * re-claimed texture slot rebakes those without moving anything). */
static unsigned Rt_ModelHash(unsigned h, const s_ModelHeader* modelHdr, const MATRIX* mat)
{
    const s_MeshHeader* mesh;

    if (modelHdr == NULL || Pc_WideLm_IsWide(modelHdr) || modelHdr->meshHdrs == NULL)
    {
        return h;
    }
    h = Rt_Hash(h, (unsigned)(size_t)modelHdr);
    h = Rt_Hash(h, (unsigned)mat->t[0]);
    h = Rt_Hash(h, (unsigned)mat->t[1]);
    h = Rt_Hash(h, (unsigned)mat->t[2]);
    h = Rt_Hash(h, (unsigned)(unsigned short)mat->m[0][0] | ((unsigned)(unsigned short)mat->m[2][2] << 16));
    for (mesh = modelHdr->meshHdrs; mesh < &modelHdr->meshHdrs[modelHdr->meshCount]; mesh++)
    {
        if (mesh->primitives != NULL && mesh->primitiveCount > 0)
        {
            const s_Primitive* first = mesh->primitives;
            const s_Primitive* last  = &mesh->primitives[mesh->primitiveCount - 1];

            h = Rt_Hash(h, (unsigned)first->field_2 | ((unsigned)first->field_6.flags << 16));
            /* A pool texture that finishes loading, or changes, after the
             * build has to reach the atlas too. */
            if (first->field_2 & 0x8000)
            {
                unsigned tex = 0, stamp = 0;
                int      nativeW = 0, nativeH = 0;

                HiresOverride_PoolSlotPeek(first->field_2, &tex, &nativeW, &nativeH, &stamp);
                h = Rt_Hash(h, tex);
                h = Rt_Hash(h, stamp);
            }
            h = Rt_Hash(h, (unsigned)last->field_2 | ((unsigned)last->field_6.flags << 16));
            h = Rt_Hash(h, (unsigned)mesh->primitiveCount);
        }
    }
    return h;
}

static void Rt_ModelAppend(const s_ModelHeader* modelHdr, const MATRIX* mat)
{
    static double wv[256][3];
    s_MeshHeader* mesh;

    if (modelHdr == NULL || Pc_WideLm_IsWide(modelHdr) || modelHdr->meshHdrs == NULL || modelHdr->meshCount == 0)
    {
        return;
    }
    for (mesh = modelHdr->meshHdrs; mesh < &modelHdr->meshHdrs[modelHdr->meshCount]; mesh++)
    {
        const s_Primitive* prim;
        int                base = modelHdr->vertexOffset;
        int                i;

        if (mesh->primitives == NULL || mesh->verticesXy == NULL || mesh->verticesZ == NULL)
        {
            continue;
        }
        for (i = 0; i < mesh->vertexCount && base + i < 256; i++)
        {
            const double lx = (double)mesh->verticesXy[i].vx;
            const double ly = (double)mesh->verticesXy[i].vy;
            const double lz = (double)mesh->verticesZ[i];
            int          k;

            for (k = 0; k < 3; k++)
            {
                wv[base + i][k] = (mat->m[k][0] * lx + mat->m[k][1] * ly + mat->m[k][2] * lz) / 4096.0 +
                                  (double)mat->t[k] - s_worldOrigin[k];
            }
        }
        for (prim = mesh->primitives; prim < &mesh->primitives[mesh->primitiveCount]; prim++)
        {
            /* The prim's texture words as the renderer carries them: tpage X/Y
             * in bits 0-4, colour mode moved down to bits 5-6. */
            const unsigned tpage  = prim->field_6.bits.field_6_0;
            const unsigned page   = (tpage & 0x1Fu) | (((tpage >> 7) & 0x3u) << 5);
            const unsigned blend  = (tpage >> 5) & 0x3u;
            const unsigned short* uvw[4] = { &prim->field_0, &prim->field_4, &prim->field_8, &prim->field_A };
            int            vi[4];
            int            k, t, ok = 1;

            /* Additive and subtractive layers (glows, and the water itself,
             * whose prims do not carry the transparency bit) are light on a
             * surface, not a surface a mirror would show. */
            if ((prim->field_6.bits.isTransparent && blend != 0u) ||
                Rt_IsWater((int)(tpage & 0x1Fu), prim->field_0 & 0xFF, prim->field_0 >> 8))
            {
                continue;
            }
            for (k = 0; k < 4; k++)
            {
                vi[k] = prim->field_C[k];
                if (vi[k] == 0xFF)
                {
                    vi[k] = prim->field_C[2];
                }
                if (vi[k] < base || vi[k] >= base + mesh->vertexCount)
                {
                    ok = 0;
                }
            }
            if (!ok)
            {
                continue;
            }
            for (t = 0; t < ((vi[3] != vi[2]) ? 2 : 1) && s_worldCount < RT_WORLD_MAX; t++)
            {
                float*           pos = &s_worldPos[s_worldCount * 9];
                PsyXRtWorldPrim* out = &s_worldPrims[s_worldCount];

                for (k = 0; k < 3; k++)
                {
                    const int corner = t + k;

                    pos[k * 3 + 0]     = (float)wv[vi[corner]][0];
                    pos[k * 3 + 1]     = (float)wv[vi[corner]][1];
                    pos[k * 3 + 2]     = (float)wv[vi[corner]][2];
                    out->uv[k * 2 + 0] = (float)(*uvw[corner] & 0xFF);
                    out->uv[k * 2 + 1] = (float)(*uvw[corner] >> 8);
                    /* Lit by the tracer from the frame's own light level. */
                    out->rgbFog[k] = 0x00808080u;
                }
                out->pageClut = page | ((unsigned)prim->field_2 << 16);
                out->flags    = prim->field_6.bits.isTransparent ? PSYX_RT_PRIM_SEMI : 0u;
                /* A pool texture (clut bit 15) has no texels in VRAM for the
                 * tracer to read: its UVs are moved onto the atlas cell the
                 * renderer copies it into, or it is shown untextured when it
                 * is not loaded or the atlas is full. */
                if (prim->field_2 & 0x8000)
                {
                    unsigned tex = 0, stamp = 0;
                    int      nativeW = 0, nativeH = 0;

                    const int pieceSet = HiresOverride_PoolSlotPieceSet(prim->field_2);
                    int       done     = 0;

                    /* A replaced picture of the page is its own texture: the
                     * same lookup the renderer makes, by the polygon's box. */
                    if (pieceSet >= 0)
                    {
                        int      box[4] = { 255, 255, 0, 0 };
                        int      pw = 0, ph = 0, offX = 0, offY = 0, hiW = 0, hiH = 0;
                        unsigned piece;

                        for (k = 0; k < ((vi[3] != vi[2]) ? 4 : 3); k++)
                        {
                            const int u = *uvw[k] & 0xFF;
                            const int v = *uvw[k] >> 8;

                            box[0] = u < box[0] ? u : box[0];
                            box[1] = v < box[1] ? v : box[1];
                            box[2] = u > box[2] ? u : box[2];
                            box[3] = v > box[3] ? v : box[3];
                        }
                        piece = HiresOverride_PieceLookup(pieceSet, box[0], box[1], box[2], box[3], &pw, &ph, &offX,
                                                          &offY, &hiW, &hiH);
                        if (piece != 0)
                        {
                            float uvp[6];

                            for (k = 0; k < 3; k++)
                            {
                                uvp[k * 2 + 0] = out->uv[k * 2 + 0] + (float)offX;
                                uvp[k * 2 + 1] = out->uv[k * 2 + 1] + (float)offY;
                            }
                            if (PsyX_RtAtlasMapUV(piece, ((unsigned)hiW << 16) ^ ((unsigned)(-offX) << 8) ^ (unsigned)(-offY), pw, ph, 1, uvp,
                                                  out->uv))
                            {
                                out->flags |= PSYX_RT_PRIM_ATLAS;
                                done = 1;
                            }
                        }
                    }
                    if (!done && HiresOverride_PoolSlotPeek(prim->field_2, &tex, &nativeW, &nativeH, &stamp) &&
                        PsyX_RtAtlasMapUV(tex, stamp, nativeW, nativeH, 1, out->uv, out->uv))
                    {
                        out->flags |= PSYX_RT_PRIM_ATLAS;
                    }
                    else if (!done)
                    {
                        out->flags |= PSYX_RT_PRIM_UNTEXTURED;
                    }
                }
                s_worldCount++;
            }
        }
    }
}

typedef void (*Rt_ModelFn)(const s_ModelHeader* modelHdr, const MATRIX* mat, void* user);

static void Rt_HashVisit(const s_ModelHeader* modelHdr, const MATRIX* mat, void* user)
{
    *(unsigned*)user = Rt_ModelHash(*(unsigned*)user, modelHdr, mat);
}

static void Rt_AppendVisit(const s_ModelHeader* modelHdr, const MATRIX* mat, void* user)
{
    (void)user;
    Rt_ModelAppend(modelHdr, mat);
}

/* The cells the game would draw a room from, and the world objects of the
 * last frame drawn whole (doors, props): the same set a bullet is traced
 * against in pc_decals.c. */
static void Rt_ForEachWorldModel(Rt_ModelFn fn, void* user)
{
    const s_Chunk*       chunk;
    const s_ModelHeader* objHdr;
    const MATRIX*        objMat;
    int                  i;

    for (chunk = g_Map.activeChunks; chunk < &g_Map.activeChunks[g_Map.activeChunkCount]; chunk++)
    {
        const s_IpdHeader* ipd = chunk->ipdHdr;
        int                b;

        if (ipd == NULL || IpdHeader_LoadStateGet((s_Chunk*)chunk) < StaticModelLoadState_Loaded ||
            !Ipd_CellPositionMatchCheck((s_Chunk*)chunk, &g_Map))
        {
            continue;
        }
        for (b = 0; b < ipd->modelBufferCount; b++)
        {
            const s_IpdModelBuffer*   buf = &ipd->modelBuffers[b];
            const s_IpdModelInstance* inst;

            for (inst = buf->modelInstances; inst < &buf->modelInstances[buf->modelInstanceCount]; inst++)
            {
                MATRIX mat = inst->mat;

                mat.t[0] += ipd->cellX * Q12_TO_Q8(CHUNK_CELL_SIZE);
                mat.t[2] += ipd->cellZ * Q12_TO_Q8(CHUNK_CELL_SIZE);
                fn(inst->modelHdr, &mat, user);
            }
        }
    }
    for (i = 0; Pc_DecalsWorldObject(i, &objHdr, &objMat); i++)
    {
        fn(objHdr, objMat, user);
    }
}

/* ---- Texture tool: which palette row draws which texel ------------------- */

typedef struct
{
    int            slot, w, h;
    unsigned char* map; /* row + 1 per texel, 0 = no polygon draws it */
    int            hits;
} s_RtRowMap;

static void Rt_RowMapTri(s_RtRowMap* rm, const int* u, const int* v, int row)
{
    int minU = u[0], maxU = u[0], minV = v[0], maxV = v[0], x, y, k;
    const long area = (long)(u[1] - u[0]) * (v[2] - v[0]) - (long)(u[2] - u[0]) * (v[1] - v[0]);

    for (k = 1; k < 3; k++)
    {
        if (u[k] < minU) minU = u[k];
        if (u[k] > maxU) maxU = u[k];
        if (v[k] < minV) minV = v[k];
        if (v[k] > maxV) maxV = v[k];
    }
    if (maxU >= rm->w) maxU = rm->w - 1;
    if (maxV >= rm->h) maxV = rm->h - 1;
    if (minU < 0) minU = 0;
    if (minV < 0) minV = 0;
    for (y = minV; y <= maxV; y++)
    {
        for (x = minU; x <= maxU; x++)
        {
            /* Texel centres at twice the scale, with a texel of slack: the
             * last texel a polygon reaches sits on its edge. */
            const long px = 2L * x + 1, py = 2L * y + 1;
            long       e[3];
            int        in = 1;

            for (k = 0; k < 3 && area != 0; k++)
            {
                const int a = k, b = (k + 1) % 3;

                e[k] = (2L * u[b] - 2L * u[a]) * (py - 2L * v[a]) - (2L * v[b] - 2L * v[a]) * (px - 2L * u[a]);
                if (area < 0) e[k] = -e[k];
                if (e[k] < -2L * (labs((long)u[b] - u[a]) + labs((long)v[b] - v[a]) + 1))
                    in = 0;
            }
            if (in)
                rm->map[y * rm->w + x] = (unsigned char)(row + 1);
        }
    }
}

static void Rt_RowMapVisit(const s_ModelHeader* modelHdr, const MATRIX* mat, void* user)
{
    s_RtRowMap*   rm = (s_RtRowMap*)user;
    s_MeshHeader* mesh;

    (void)mat;
    if (modelHdr == NULL || modelHdr->meshHdrs == NULL)
    {
        return;
    }
    for (mesh = modelHdr->meshHdrs; mesh < &modelHdr->meshHdrs[modelHdr->meshCount]; mesh++)
    {
        const s_Primitive* prim;

        if (mesh->primitives == NULL)
        {
            continue;
        }
        for (prim = mesh->primitives; prim < &mesh->primitives[mesh->primitiveCount]; prim++)
        {
            const unsigned short* uvw[4] = { &prim->field_0, &prim->field_4, &prim->field_8, &prim->field_A };
            const int             q = (((int)prim->field_2 >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
            int                   u[4], v[4], k;

            if (!(prim->field_2 & 0x8000) || q < 0 ||
                (q / HIRES_POOL_MAX_ROWS) * 64 + ((int)prim->field_2 & 0x3F) != rm->slot)
            {
                continue;
            }
            for (k = 0; k < 4; k++)
            {
                u[k] = *uvw[k] & 0xFF;
                v[k] = *uvw[k] >> 8;
            }
            Rt_RowMapTri(rm, u, v, q % HIRES_POOL_MAX_ROWS);
            if (prim->field_C[3] != 0xFF)
            {
                Rt_RowMapTri(rm, u + 1, v + 1, q % HIRES_POOL_MAX_ROWS);
            }
            rm->hits++;
        }
    }
}

/* For the texture tool's composite: fills map (w*h, zeroed by the caller) with
 * row + 1 for each texel a loaded world polygon draws from pool slot `slot`.
 * Returns how many polygons it found. */
int Pc_Rt_TextureRowMap(int slot, unsigned char* map, int w, int h)
{
    s_RtRowMap rm;

    rm.slot = slot;
    rm.w    = w;
    rm.h    = h;
    rm.map  = map;
    rm.hits = 0;
    Rt_ForEachWorldModel(Rt_RowMapVisit, &rm);
    return rm.hits;
}

/* The same for a texture the loader put straight into VRAM: its pixel and
 * palette rectangles there say which polygons draw it. */
typedef struct
{
    s_RtRowMap rm;
    int        px, py, cx, cy, cw, ch, ppc;
    int        rowZero; /* this pass takes row 0 alone, or every other row */
} s_RtVramRowMap;

static void Rt_VramRowMapVisit(const s_ModelHeader* modelHdr, const MATRIX* mat, void* user)
{
    s_RtVramRowMap* q = (s_RtVramRowMap*)user;
    s_MeshHeader*   mesh;

    (void)mat;
    if (modelHdr == NULL || modelHdr->meshHdrs == NULL)
    {
        return;
    }
    for (mesh = modelHdr->meshHdrs; mesh < &modelHdr->meshHdrs[modelHdr->meshCount]; mesh++)
    {
        const s_Primitive* prim;

        if (mesh->primitives == NULL)
        {
            continue;
        }
        for (prim = mesh->primitives; prim < &mesh->primitives[mesh->primitiveCount]; prim++)
        {
            const unsigned short* uvw[4] = { &prim->field_0, &prim->field_4, &prim->field_8, &prim->field_A };
            const int             clutX = ((int)prim->field_2 & 0x3F) * 16, clutY = ((int)prim->field_2 >> 6) & 0x3FF;
            const unsigned        tpage = prim->field_6.bits.field_6_0;
            const int             ox = ((int)(tpage & 0xFu) * 64 - q->px) * q->ppc;
            const int             oy = (int)((tpage >> 4) & 1u) * 256 - q->py;
            int                   u[4], v[4], k, row, inside = 0;

            if ((prim->field_2 & 0x8000) || clutX < q->cx || clutX >= q->cx + q->cw || clutY < q->cy ||
                clutY >= q->cy + q->ch)
            {
                continue;
            }
            row = clutY - q->cy;
            if ((row == 0) != (q->rowZero != 0))
            {
                continue;
            }
            for (k = 0; k < 4; k++)
            {
                u[k] = (*uvw[k] & 0xFF) + ox;
                v[k] = (*uvw[k] >> 8) + oy;
                if (k < 3 && u[k] >= 0 && v[k] >= 0 && u[k] <= q->rm.w && v[k] <= q->rm.h)
                    inside = 1;
            }
            if (!inside)
            {
                continue;
            }
            Rt_RowMapTri(&q->rm, u, v, row);
            if (prim->field_C[3] != 0xFF)
            {
                Rt_RowMapTri(&q->rm, u + 1, v + 1, row);
            }
            q->rm.hits++;
        }
    }
}

static void Rt_VramRowMapLm(const s_LmHeader* lm, s_RtVramRowMap* q)
{
    int m;

    if (lm == NULL || lm->magic != LM_HEADER_MAGIC || !lm->isLoaded || lm->modelHdrs == NULL)
    {
        return;
    }
    for (m = 0; m < lm->modelCount; m++)
    {
        Rt_VramRowMapVisit(&lm->modelHdrs[m], NULL, q);
    }
}

/* Every model in memory is asked: the rooms, the characters, the item in
 * hand. Row 0 goes last, as in the launcher's composite, so a texel two
 * palettes share shows the first. Runs only when the tool saves. */
int Pc_Rt_VramRowMap(int px, int py, int cx, int cy, int cw, int ch, int bpp, unsigned char* map, int w, int h)
{
    s_RtVramRowMap q;
    int            i;

    q.rm.slot = -1;
    q.rm.w    = w;
    q.rm.h    = h;
    q.rm.map  = map;
    q.rm.hits = 0;
    q.px = px; q.py = py; q.cx = cx; q.cy = cy; q.cw = cw; q.ch = ch;
    q.ppc = (bpp == 4) ? 4 : (bpp == 8) ? 2 : 1;
    for (q.rowZero = 0; q.rowZero < 2; q.rowZero++)
    {
        Rt_ForEachWorldModel(Rt_VramRowMapVisit, &q);
        Rt_VramRowMapLm(g_Map.globalLm.lmHdr, &q);
        Rt_VramRowMapLm(g_WorldGfxWork.harryModel.lmHdr, &q);
        for (i = 0; i < (int)(sizeof(g_WorldGfxWork.charaModels) / sizeof(g_WorldGfxWork.charaModels[0])); i++)
        {
            Rt_VramRowMapLm(g_WorldGfxWork.charaModels[i].lmHdr, &q);
        }
        Rt_VramRowMapLm(&g_WorldGfxWork.itemLmHdr, &q);
    }
    return q.rm.hits;
}

typedef struct
{
    int slot;
    int rect[4];
    int grew;
} s_RtPieceQuery;

static void Rt_PieceVisit(const s_ModelHeader* modelHdr, const MATRIX* mat, void* user)
{
    s_RtPieceQuery* pq = (s_RtPieceQuery*)user;
    s_MeshHeader*   mesh;

    (void)mat;
    if (modelHdr == NULL || modelHdr->meshHdrs == NULL)
    {
        return;
    }
    for (mesh = modelHdr->meshHdrs; mesh < &modelHdr->meshHdrs[modelHdr->meshCount]; mesh++)
    {
        const s_Primitive* prim;

        if (mesh->primitives == NULL)
        {
            continue;
        }
        for (prim = mesh->primitives; prim < &mesh->primitives[mesh->primitiveCount]; prim++)
        {
            const unsigned short* uvw[4] = { &prim->field_0, &prim->field_4, &prim->field_8, &prim->field_A };
            const int             q = (((int)prim->field_2 >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
            const int             n = (prim->field_C[3] != 0xFF) ? 4 : 3;
            int                   b[4] = { 255, 255, 0, 0 }, k;

            if (!(prim->field_2 & 0x8000) || q < 0 ||
                (q / HIRES_POOL_MAX_ROWS) * 64 + ((int)prim->field_2 & 0x3F) != pq->slot)
            {
                continue;
            }
            for (k = 0; k < n; k++)
            {
                const int u = *uvw[k] & 0xFF, v = *uvw[k] >> 8;

                if (u < b[0]) b[0] = u;
                if (v < b[1]) b[1] = v;
                if (u > b[2]) b[2] = u;
                if (v > b[3]) b[3] = v;
            }
            /* Overlapping, or meeting along an edge both name: one picture
             * drawn by several polygons has them meet on the same texel row
             * or column. Tiles laid side by side (0-31, 32-63) share none and
             * stay apart, and so do boxes that meet at a corner alone. */
            {
                const int ox = ((b[2] < pq->rect[2]) ? b[2] : pq->rect[2]) - ((b[0] > pq->rect[0]) ? b[0] : pq->rect[0]);
                const int oy = ((b[3] < pq->rect[3]) ? b[3] : pq->rect[3]) - ((b[1] > pq->rect[1]) ? b[1] : pq->rect[1]);

                if (ox < 0 || oy < 0 || (ox == 0 && oy == 0) ||
                    (b[0] >= pq->rect[0] && b[1] >= pq->rect[1] && b[2] <= pq->rect[2] && b[3] <= pq->rect[3]))
                {
                    continue;
                }
            }
            {
                if (b[0] < pq->rect[0]) pq->rect[0] = b[0];
                if (b[1] < pq->rect[1]) pq->rect[1] = b[1];
                if (b[2] > pq->rect[2]) pq->rect[2] = b[2];
                if (b[3] > pq->rect[3]) pq->rect[3] = b[3];
                pq->grew = 1;
            }
        }
    }
}

/* ---- Texture tool: the object a polygon belongs to -------------------------
 * The game's own unit is the mesh: a room model keeps each door, cabinet or
 * sign as a mesh of its own, beside one or two meshes that hold the walls and
 * floors. A mesh that draws from a few places of a texture is one object, and
 * its piece is everything it draws; a mesh that draws from many unrelated
 * places is the walls-and-floors kind, and there the piece is the run of
 * touching boxes the polygon is in. The launcher cuts the disc the same way
 * (ClutComposer.CutPieces): keep the two alike. */
#define RT_OBJ_BOXES      512
#define RT_OBJ_MAX_GROUPS 4

typedef struct
{
    int slot;
    int click[4];
    int best[4];
    int bestArea, bestWhole, found;
} s_RtObjectQuery;

static int Rt_BoxesTouch(const short* a, const short* b)
{
    const int ox = ((a[2] < b[2]) ? a[2] : b[2]) - ((a[0] > b[0]) ? a[0] : b[0]);
    const int oy = ((a[3] < b[3]) ? a[3] : b[3]) - ((a[1] > b[1]) ? a[1] : b[1]);

    /* Overlapping, or meeting along an edge both name; a shared corner alone
     * is two tiles laid diagonally. */
    return ox >= 0 && oy >= 0 && !(ox == 0 && oy == 0);
}

static void Rt_ObjectVisit(const s_ModelHeader* modelHdr, const MATRIX* mat, void* user)
{
    s_RtObjectQuery* oq = (s_RtObjectQuery*)user;
    s_MeshHeader*    mesh;

    (void)mat;
    if (modelHdr == NULL || modelHdr->meshHdrs == NULL)
    {
        return;
    }
    for (mesh = modelHdr->meshHdrs; mesh < &modelHdr->meshHdrs[modelHdr->meshCount]; mesh++)
    {
        static short       box[RT_OBJ_BOXES][4];
        static short       group[RT_OBJ_BOXES];
        const s_Primitive* prim;
        int                n = 0, hit = -1, groups = 0, i, j, k, changed;
        int                out[4] = { 255, 255, 0, 0 }, area, whole;

        if (mesh->primitives == NULL)
        {
            continue;
        }
        for (prim = mesh->primitives; prim < &mesh->primitives[mesh->primitiveCount] && n < RT_OBJ_BOXES; prim++)
        {
            const unsigned short* uvw[4] = { &prim->field_0, &prim->field_4, &prim->field_8, &prim->field_A };
            const int             q  = (((int)prim->field_2 >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
            const int             nv = (prim->field_C[3] != 0xFF) ? 4 : 3;
            short*                b  = box[n];

            if (!(prim->field_2 & 0x8000) || q < 0 ||
                (q / HIRES_POOL_MAX_ROWS) * 64 + ((int)prim->field_2 & 0x3F) != oq->slot)
            {
                continue;
            }
            b[0] = b[1] = 255;
            b[2] = b[3] = 0;
            for (k = 0; k < nv; k++)
            {
                const short u = (short)(*uvw[k] & 0xFF), v = (short)(*uvw[k] >> 8);

                if (u < b[0]) b[0] = u;
                if (v < b[1]) b[1] = v;
                if (u > b[2]) b[2] = u;
                if (v > b[3]) b[3] = v;
            }
            if (hit < 0 && b[0] <= oq->click[0] && b[1] <= oq->click[1] && b[2] >= oq->click[2] && b[3] >= oq->click[3])
            {
                hit = n;
            }
            group[n] = (short)n;
            n++;
        }
        if (hit < 0)
        {
            continue;
        }
        do
        {
            changed = 0;
            for (i = 0; i < n; i++)
            {
                for (j = i + 1; j < n; j++)
                {
                    if (group[i] != group[j] && Rt_BoxesTouch(box[i], box[j]))
                    {
                        const short from = group[j], to = group[i];

                        for (k = 0; k < n; k++)
                        {
                            if (group[k] == from)
                                group[k] = to;
                        }
                        changed = 1;
                    }
                }
            }
        } while (changed);
        for (i = 0; i < n; i++)
        {
            groups += (group[i] == i);
        }
        whole = (groups <= RT_OBJ_MAX_GROUPS);
        for (i = 0; i < n; i++)
        {
            if (whole || group[i] == group[hit])
            {
                if (box[i][0] < out[0]) out[0] = box[i][0];
                if (box[i][1] < out[1]) out[1] = box[i][1];
                if (box[i][2] > out[2]) out[2] = box[i][2];
                if (box[i][3] > out[3]) out[3] = box[i][3];
            }
        }
        area = (out[2] - out[0] + 1) * (out[3] - out[1] + 1);
        /* The same picture can be in several meshes (a room's near and far
         * versions): a mesh that is one object wins, then the larger piece. */
        if (!oq->found || whole > oq->bestWhole || (whole == oq->bestWhole && area > oq->bestArea))
        {
            memcpy(oq->best, out, sizeof(out));
            oq->bestArea  = area;
            oq->bestWhole = whole;
            oq->found     = 1;
        }
    }
}

/* For the texture tool: grows rect (texels, inclusive) from the clicked
 * polygon's box to its object's piece. Where no loaded model holds the
 * polygon, the piece is every loaded polygon's box that touches it. */
void Pc_Rt_TexturePieceRect(int slot, int rect[4])
{
    s_RtPieceQuery  pq;
    s_RtObjectQuery oq;
    int             pass;

    memset(&oq, 0, sizeof(oq));
    oq.slot = slot;
    memcpy(oq.click, rect, sizeof(oq.click));
    Rt_ForEachWorldModel(Rt_ObjectVisit, &oq);
    if (oq.found)
    {
        memcpy(rect, oq.best, sizeof(oq.best));
        return;
    }
    pq.slot = slot;
    memcpy(pq.rect, rect, sizeof(pq.rect));
    for (pass = 0; pass < 16; pass++)
    {
        pq.grew = 0;
        Rt_ForEachWorldModel(Rt_PieceVisit, &pq);
        if (!pq.grew)
        {
            break;
        }
    }
    memcpy(rect, pq.rect, sizeof(pq.rect));
}

static void Rt_WorldDrop(void)
{
    if (s_worldSent)
    {
        PsyX_RT_SetWorld(NULL, NULL, 0);
        s_worldSent = 0;
        s_worldHash = 0;
    }
}

static void Rt_WorldUpdate(void)
{
    unsigned hash = 2166136261u;
    float    m[12];
    int      r, c;

    Rt_ForEachWorldModel(Rt_HashVisit, &hash);
    if (hash == 0)
    {
        hash = 1;
    }

    if (hash != s_worldHash || !s_worldSent)
    {
        if (s_worldPos == NULL)
        {
            s_worldPos   = (float*)malloc(sizeof(float) * 9 * RT_WORLD_MAX);
            s_worldPrims = (PsyXRtWorldPrim*)malloc(sizeof(PsyXRtWorldPrim) * RT_WORLD_MAX);
            if (s_worldPos == NULL || s_worldPrims == NULL)
            {
                return;
            }
        }
        /* Positions are kept relative to the camera's place at build time and
         * the offset folded into the transform in doubles: a town cell sits
         * tens of thousands of units out, where a float has lost the fraction
         * of a unit a mirror ray needs. */
        s_worldOrigin[0] = (double)(D_800C3868.t[0] & ~0xFFF);
        s_worldOrigin[1] = 0.0;
        s_worldOrigin[2] = (double)(D_800C3868.t[2] & ~0xFFF);
        s_worldCount     = 0;
        PsyX_RtAtlasUnpinAll();
        Rt_ForEachWorldModel(Rt_AppendVisit, NULL);

        /* Fails until the tracer has started (its first frame with a
         * reflective surface in view); asked again next frame. */
        if (!PsyX_RT_SetWorld(s_worldPos, s_worldPrims, s_worldCount))
        {
            return;
        }
        s_worldHash = hash;
        s_worldSent = 1;
        SH_DBG("[RT] static world: %d triangles", s_worldCount);
    }

    /* view = R * world + T, and world = stored + origin. */
    for (r = 0; r < 3; r++)
    {
        double t = (double)GsWSMATRIX.t[r];

        for (c = 0; c < 3; c++)
        {
            const double rc = (double)GsWSMATRIX.m[r][c] / 4096.0;

            m[r * 4 + c] = (float)rc;
            t           += rc * s_worldOrigin[c];
        }
        m[r * 4 + 3] = (float)t;
    }
    PsyX_RT_SetWorldToView(m);
}

/* The ray tracing settings as the renderer reads them, from the config: at
 * start-up, and whenever a preset or a console command changes them. */
void Pc_Rt_ApplyConfig(void)
{
    /* A config.cfg carried over from a Windows install can have these on. */
    if (!PC_RT_BUILT)
    {
        g_PcConfig.rtShadows     = 0;
        g_PcConfig.rtReflections = 0;
        g_PcConfig.rtAo          = 0;
        g_PcConfig.rtGi          = 0;
    }
    g_PsyX_UseRtShadows     = g_PcConfig.rtShadows;
    g_PsyX_UseRtReflections = g_PcConfig.rtReflections;
    g_PsyX_UseRtAo          = g_PcConfig.rtAo;
    g_PsyX_RtAoSamples      = g_PcConfig.rtAoSamples;
    g_PsyX_RtDenoise        = g_PcConfig.rtDenoise;
    g_PsyX_UseRtGi          = g_PcConfig.rtGi;
    g_PsyX_RtGiSamples      = g_PcConfig.rtGiSamples;
    g_PsyX_RtGiStrength     = g_PcConfig.rtGiStrength;
    g_PsyX_RtAoStrength     = g_PcConfig.rtAoStrength;
    g_PsyX_RtAoRadius       = g_PcConfig.rtAoRadius;
    g_PsyX_RtScaleDiv       = g_PcConfig.rtHalfRes ? 2 : 1;
    g_PsyX_RtShadowSamples  = g_PcConfig.rtShadowSamples;
    g_PsyX_RtShadowSoftness = g_PcConfig.rtShadowSoftness;
}

extern int GR_RtWarmUp(void);
int g_PcRtCullOff = 0;

void Pc_Rt_FrameUpdate(void)
{
    s_RtReflectiveSet set;

    if (!PC_RT_BUILT)
        return;

    /* A mirror shows what is off screen, and so do a shadow and bounced
     * light: with the game's view culling on, the world ended at the edge
     * of the screen in a reflection. Only with a ray-traced effect running. */
    g_PcRtCullOff = (g_PcConfig.rtShadows || g_PcConfig.rtReflections || g_PcConfig.rtAo || g_PcConfig.rtGi) &&
                    GR_RtWarmUp();

    /* Asked only by a ray-traced frame. */
    g_PsyX_RtPoolTexture = HiresOverride_PoolSlotPeek;
    {
        extern int Pc_SkinChara_RtMesh(unsigned handle, const void** verts, int* vertCount, const unsigned** indices,
                                       int* indexCount, unsigned* glTexture);
        g_PsyX_RtSkinMesh = Pc_SkinChara_RtMesh;
    }

    if (!g_PsyX_UseRtReflections)
    {
        PsyX_SetReflectiveTextures(NULL, 0);
        Rt_WorldDrop();
        return;
    }

    set.count = 0;
    Rt_ForEachMapTexture(Rt_ReflectiveVisit, &set);
    Rt_WaterAdd(&set);
    Rt_ClutEntriesAdd(&set);
    PsyX_SetReflectiveTextures(set.list, set.count);

    /* A map with nothing reflective in memory needs no world to reflect. */
    if (set.count == 0)
    {
        Rt_WorldDrop();
        return;
    }
    Rt_WorldUpdate();
}

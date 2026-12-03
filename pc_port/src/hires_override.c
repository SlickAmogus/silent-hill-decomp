/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hires_override.h"
#include "dds_load.h"
#include "texpack_lazy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"

/* PNG overrides carry a true 8-bit alpha channel (TIM transparency is
 * 1-bit: raw value 0 = transparent). stb_image is vendored, PNG-only,
 * memory-only; its default allocator is malloc so the shared free() below
 * is valid for both decode paths.
 *
 * The IDAT inflate is hooked out to miniz (already vendored for .zip packs):
 * on the 200-file pack sample it cuts a whole stbi_load_from_memory from
 * 2.519 to 1.973 ms/file (-21.7%), no new dependency. Output matched stb's
 * on all 400 real pack PNGs; the hook also deliberately tolerates a bad
 * trailing adler32 (see Png_Inflate) so it cannot reject an image stb would
 * have accepted. Only the inflate is swapped — stb still does filters,
 * palette expansion, tRNS and 16-bit reduction, which is what makes its
 * output the reference. */
static char* Png_Inflate(const char* buf, int len, int initialSize, int* outLen, int parseHeader);
#define STBI_PNG_ZLIB_DECODE Png_Inflate

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

/* stb's raw_len guess is the exact decoded size for a non-interlaced PNG, so
 * the common case decodes straight into a right-sized buffer and never grows.
 * Interlaced PNGs (whose Adam7 filter bytes overrun that guess) fall back to
 * the growing heap decode. stb frees the result with STBI_FREE == free, which
 * is what miniz's MZ_MALLOC/MZ_REALLOC use here.
 *
 * ADLER32: stb's own inflate never checks the zlib trailer, so it happily
 * decodes a stream whose adler32 is wrong or truncated. miniz's mem_to_mem /
 * mem_to_heap wrappers DO check it and fail the whole call, which would make
 * this drop-in stricter than what it replaces and silently vanish a texture
 * that used to load. Drive tinfl_decompress directly instead and accept
 * ADLER32_MISMATCH alongside DONE. The heap fallback below still goes through
 * miniz's wrapper, so a bad adler32 can only bite an INTERLACED PNG (the one
 * shape that overruns stb's size guess) — no such file exists in any known
 * pack, and the non-interlaced path above covers everything else. */
static char* Png_Inflate(const char* buf, int len, int initialSize, int* outLen, int parseHeader)
{
    int flags = parseHeader ? TINFL_FLAG_PARSE_ZLIB_HEADER : 0;

    if (initialSize > 0)
    {
        char* out = (char*)malloc((size_t)initialSize);
        if (out != NULL)
        {
            /* ~11KB; malloc'd rather than stacked so this stays safe on the
             * queue/post-load call depth. */
            tinfl_decompressor* decomp =
                (tinfl_decompressor*)malloc(sizeof(tinfl_decompressor));
            if (decomp != NULL)
            {
                size_t       inN  = (size_t)len;
                size_t       outN = (size_t)initialSize;
                tinfl_status st;

                tinfl_init(decomp);
                st = tinfl_decompress(decomp, (const mz_uint8*)buf, &inN,
                                      (mz_uint8*)out, (mz_uint8*)out, &outN,
                                      flags | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
                free(decomp);

                if (st == TINFL_STATUS_DONE || st == TINFL_STATUS_ADLER32_MISMATCH)
                {
                    *outLen = (int)outN;
                    return out;
                }
            }
            free(out);
        }
    }

    {
        size_t outN = 0;
        void*  p    = tinfl_decompress_mem_to_heap(buf, (size_t)len, &outN, flags);
        if (p == NULL)
        {
            /* stb's contract: a failing zlib decode must leave an error string,
             * or stbi_failure_reason() reports whatever failed last instead. */
            stbi__err("PNG inflate failed", "Corrupt PNG");
            return NULL;
        }
        *outLen = (int)outN;
        return (char*)p;
    }
}

#include "sh_log.h"
#include "pc_config.h"
#include "pc_builtin_hires.h"

#include <PsyX/common/glad.h>
#include <PsyX/PsyX_backend.h>

#define MAX_HIRES_OVERRIDES 256

typedef struct {
    int      vramX, vramY;       /* 16-bit cells in PSX VRAM (match key) */
    int      vramW, vramH;
    int      clutX, clutY;       /* CLUT cell coords, -1 if no CLUT (16bpp) */
    int      originalBitDepth;   /* 4, 8, 16 */
    GLuint   glTexture;
    int      hiresW, hiresH;     /* actual pixel dimensions of decoded RGBA */
    int      sourceBitDepth;     /* TIM mode of the loose file itself */
    unsigned packBytes;          /* GL bytes charged to the pack budget (0 = uncounted) */
    unsigned tick;               /* pump tick this entry was last SAMPLED (LRU key) */
    unsigned long long contentHash; /* TexPack_LastComposeHash of the resident texture; 0 = unknown/always re-upload */
    /* Survives VRAM rewrites of its rect and the evictor. For an entry whose
     * VRAM home is deliberately NOT uploaded: the PAL font grid on a USA or
     * Japanese disc, where (768,128) belongs to other art (font_region.c). The
     * prim keyed to it never samples VRAM, so what the game writes there is
     * no reason to drop it. Only the owner's explicit drop removes it. */
    int      pinned;
} HiresEntry;

static HiresEntry g_entries[MAX_HIRES_OVERRIDES];
static int        g_numEntries = 0;
/* Bumped on every change to the set or placement of g_entries; invalidates the
 * (tpage, clut) lookup memo in HiresOverride_LookupByTpageClut. */
static unsigned   g_hiresEntriesGen = 1;
static int        g_initialized = 0;

static int upload_rgba(GLuint* tex, const unsigned char* rgba, int w, int h, int nearest);
static void hires_delete_tex(GLuint* tex);
/* Piece replacements: the set (index + 1) of each pool slot, 0 = none. */
/* What HiresOverride_PoolSlotPieceSet hands the renderer: the set, with the
 * slot and palette row it was asked through, which the pack test needs. */
#define PIECE_REF(set, slot, row) ((set) | ((slot) << 8) | ((row) << 20))
#define PIECE_REF_SET(ref)        ((ref) & 0xFF)
#define PIECE_REF_SLOT(ref)       (((ref) >> 8) & 0xFFF)
#define PIECE_REF_ROW(ref)        (((ref) >> 20) & 0xF)
static unsigned char g_slotPieceSet[HIRES_POOL_SLOT_MAX];
/* The slot draws a loose replacement of the player's (whole or by palette
 * row): the port's own pieces stand aside for it, as they do for a piece. */
static unsigned char g_slotLoose[HIRES_POOL_SLOT_MAX];
extern int           g_PsxPoolPieceSetOut;
static void bgr555_to_rgba(unsigned short cx, unsigned char* out);

/* Force GL_NEAREST (point) sampling on the next upload(s), set by the font TIM
 * loader. HD font packs paint gutterless glyph cells edge-to-edge, so bilinear
 * MAG/mipmap sampling bleeds a neighbour glyph's ink across the cell boundary
 * ("ghost text" beside A/O). Point-sampling the font atlas removes the bleed
 * while every other override keeps bilinear. Persistent (not one-shot): a font
 * registers one upload per CLUT row, so the loader sets it around the whole
 * PostLoadTim registration and clears it after. */
static int s_forceNearestUpload = 0;
void HiresOverride_SetForceNearestUpload(int on) { s_forceNearestUpload = on ? 1 : 0; }

/* ---- Texture-pack GL byte budget ------------------------------------------
 * A DuckStation pack composes + uploads a pack-resolution RGBA texture (with
 * mipmaps) for EVERY CLUT row of EVERY claimed page. The whole-town render
 * mode claims most of a street map's pages, which multiplied out to gigabytes
 * and hard-hung the machine (2026-07-12 Levin-house load). Every pack-composed
 * upload is charged here (mip chain ~= 4/3x) and credited when its texture is
 * replaced or deleted; fsqueue_3.c stops composing further rows once the
 * budget is spent, so those rows keep the native disc art. Claims are made
 * nearest-first (Ipd_ChunkMaterialsApply), so the budget favors what is close.
 *
 * The cap is a safety valve against a single multi-GB whole-map load, NOT a
 * memory diet: on a 64-bit build with real VRAM it is meant to be large, so it
 * is config-driven (texpack_budget_mb, default 6 GB, 0 = unlimited). */
static long long g_packBytesLive = 0;

static unsigned pack_bytes_for(int w, int h)
{
    return (unsigned)(((long long)w * h * 4 * 4) / 3);
}

static void pack_credit(unsigned* slot)
{
    g_packBytesLive -= (long long)*slot;
    if (g_packBytesLive < 0) g_packBytesLive = 0;
    *slot = 0;
}

static void pack_charge(unsigned* slot, int w, int h)
{
    pack_credit(slot);
    *slot = pack_bytes_for(w, h);
    g_packBytesLive += (long long)*slot;
}

/* Size the pack budget to what this GPU can actually hold.
 *
 * The shipped `texpack_budget_mb` is a CONSTANT (6144 MB). While this routine
 * only ever LOWERED it, that constant was the effective budget on every card
 * bigger than ~13.6 GB: a 16 GB card computes a 7372 MB ceiling, 6144 is
 * already under it, nothing changes, and the run pins at exactly 6 GB with 8 GB
 * of VRAM still free — the reported "stops loading textures after some point".
 * A constant cannot be right for both a 4 GB laptop and a 24 GB desktop, so
 * when the user has not named a value the budget is DERIVED from the GPU
 * instead and may be raised as well as lowered.
 *
 * An explicit config value still only ever gets lowered, so a user who wrote a
 * small number is respected and 0 ("unlimited") stays unlimited by their own
 * choice. texpackBudgetCeilingMb caps the derivation on shared-memory APUs,
 * where main_pc.c has already limited pack memory against physical RAM — the
 * GPU may report plenty of "VRAM" that is really the same RAM the game runs in.
 *
 * Needs a live GL context, so it runs after PsyX_Initialise. 45% leaves room
 * for the native rows, the PsyCross framebuffers and the driver's working set;
 * with LRU eviction in the pump the budget is now a steady-state working-set
 * target rather than a one-way ratchet, so overshooting it is self-correcting. */
/* Video memory as the driver reports it (NVIDIA only; 0 elsewhere) and what
 * the texture packs hold, in MB. Any pointer may be NULL. GL thread. */
void HiresOverride_VramReport(int* totalMb, int* freeMb, int* packMb)
{
    GLint total = 0, avail = 0;

    while (glGetError() != GL_NO_ERROR) { }
    glGetIntegerv(0x9047 /* GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX */, &total);
    glGetIntegerv(0x9049 /* GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX */, &avail);
    if (glGetError() != GL_NO_ERROR)
        total = avail = 0;
    while (glGetError() != GL_NO_ERROR) { }

    if (totalMb != NULL) *totalMb = total / 1024;
    if (freeMb != NULL)  *freeMb  = avail / 1024;
    if (packMb != NULL)  *packMb  = (int)(g_packBytesLive >> 20);
}

void HiresOverride_ClampBudgetToVram(void)
{
    int dedicatedMb = 0;

    while (glGetError() != GL_NO_ERROR) { }

    {
        /* GL_NVX_gpu_memory_info: total dedicated video memory, in KB. */
        GLint kb = 0;
        glGetIntegerv(0x9047 /* GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX */, &kb);
        if (glGetError() == GL_NO_ERROR && kb > 0)
        {
            dedicatedMb = kb / 1024;
        }
    }

    if (dedicatedMb <= 0)
    {
        /* GL_ATI_meminfo: [0] = total free texture memory, in KB. Free rather
         * than total, so it reads low — acceptable for a clamp that only
         * lowers, and it is the only figure this extension offers. */
        GLint info[4] = { 0, 0, 0, 0 };
        glGetIntegerv(0x87FC /* TEXTURE_FREE_MEMORY_ATI */, info);
        if (glGetError() == GL_NO_ERROR && info[0] > 0)
        {
            dedicatedMb = info[0] / 1024;
        }
    }

    while (glGetError() != GL_NO_ERROR) { }

    if (dedicatedMb <= 0)
    {
        SH_DBG("[TEXPACK] GPU VRAM not reported by this driver — budget left at %d MB",
               g_PcConfig.texpackBudgetMb);
        return;
    }

    {
        int cap    = dedicatedMb * 45 / 100;
        int freeMb = 0;

        /* The card's size says nothing about what is left of it. A desktop
         * with a browser, a wallpaper engine and an overlay open held 3.2 GB
         * of an 8 GB card before the game started; 45% of the whole card on
         * top of that, plus the multisampled targets and the shadow map, went
         * past the end, and a driver out of video memory moves textures to
         * system memory: frame times of 100 ms and more that came and went
         * with nothing in the scene to explain them. So the budget is also
         * held to a share of what is free now, at startup, before this game
         * has taken anything to speak of. */
        HiresOverride_VramReport(NULL, &freeMb, NULL);
        if (freeMb > 0 && cap > freeMb * 55 / 100)
            cap = freeMb * 55 / 100;
        if (cap < 256) cap = 256;

        SH_DBG("[TEXPACK] GPU reports %d MB VRAM, %d MB free; pack budget ceiling %d MB", dedicatedMb, freeMb, cap);

        if (g_PcConfig.texpackBudgetUserSet)
        {
            if (g_PcConfig.texpackBudgetMb > cap)
            {
                SH_DBG("[TEXPACK] GL texture budget capped %d -> %d MB (of %d MB VRAM)",
                       g_PcConfig.texpackBudgetMb, cap, dedicatedMb);
                g_PcConfig.texpackBudgetMb = cap;
            }
            return;
        }

        /* No user value: the GPU decides, up or down. */
        {
            int want = cap;
            if (g_PcConfig.texpackBudgetCeilingMb > 0 &&
                want > g_PcConfig.texpackBudgetCeilingMb)
            {
                want = g_PcConfig.texpackBudgetCeilingMb;
                SH_DBG("[TEXPACK] VRAM-derived budget held at the %d MB system-RAM ceiling",
                       want);
            }
            if (want != g_PcConfig.texpackBudgetMb)
            {
                SH_DBG("[TEXPACK] GL texture budget %d -> %d MB (of %d MB VRAM, auto)",
                       g_PcConfig.texpackBudgetMb, want, dedicatedMb);
                g_PcConfig.texpackBudgetMb = want;
            }
        }
    }
}

int HiresOverride_PackBudgetExceeded(void)
{
    long long cap = (long long)g_PcConfig.texpackBudgetMb << 20;
    if (cap <= 0)
        return 0; /* 0 = unlimited: use whatever VRAM the system has */
    return g_packBytesLive >= cap;
}

/* Eviction target: 7/8 of the cap, NOT the cap itself.
 *
 * Evicting only until `PackBudgetExceeded` clears settles the run at exactly
 * the cap, which has two costs. It leaves ZERO headroom for the OTHER consumer
 * of this budget — the VRAM-entry path (charas, items, HUD, 2D backgrounds)
 * composes eagerly at PostLoadTim and simply gives up when the budget is spent,
 * so a pool path parked on the line starves it permanently. And it recycles one
 * row per pump forever: free 5 MB, compose 5 MB, exceed, repeat (measured: 69
 * consecutive "evicted 1 cold row(s)" hovering at 510/512 MB). Freeing a slab
 * at a time gives both a working margin. */
int HiresOverride_PackBudgetOverTarget(void)
{
    long long cap = (long long)g_PcConfig.texpackBudgetMb << 20;
    if (cap <= 0)
        return 0;
    return g_packBytesLive > cap - (cap >> 3);
}

long long HiresOverride_PackBytesLive(void) { return g_packBytesLive; }

/* ---- Chunk-pool virtual slots (resident_textures) -------------------------
 * See hires_override.h for the canonical key encoding. Slot texture content
 * is REPLACED in place when the engine reuses a slot for another TIM. */
typedef struct {
    GLuint glTexture[HIRES_POOL_MAX_ROWS]; /* per CLUT row; [0] = base, 0 = empty */
    int    nativeW, nativeH; /* disc TIM pixel dims — texelSize denominator so
                              * prim UVs map 0..1 over any replacement size */
    unsigned rowPackBytes[HIRES_POOL_MAX_ROWS]; /* pack-budget charge per row */
    unsigned short rowW[HIRES_POOL_MAX_ROWS];   /* GL texture pixel dims per row — */
    unsigned short rowH[HIRES_POOL_MAX_ROWS];   /* the shader's footprint clamp */
    unsigned long long rowHash[HIRES_POOL_MAX_ROWS]; /* TexPack_LastComposeHash of each resident row; 0 = unknown */
    unsigned rowTick[HIRES_POOL_MAX_ROWS];      /* pump tick this row was last SAMPLED (LRU key) */
    unsigned rowGen[HIRES_POOL_MAX_ROWS];       /* bumped on every upload of this row: the ray tracer's
                                                 * copy of the texture is stale when it differs (pc_rt.c) */
    short  nativeClutX, nativeClutY; /* disc TIM's real CLUT rect origin; -1 = unknown.
                                      * Needed to map ABSOLUTE prim cluts onto slot rows
                                      * (see HiresOverride_RestampValidate). */
    unsigned short layer[HIRES_POOL_MAX_ROWS]; /* texture pool array layer + 1; 0 = none */
} PoolSlotEntry;

static PoolSlotEntry g_poolSlots[HIRES_POOL_SLOT_MAX];

/* ---- Texture pool array (g_PsxPoolArray) ----------------------------------
 * A native-resolution pool row is also kept as the 16-bit words VRAM would
 * hold, in one 256x256 layer of a GL_TEXTURE_2D_ARRAY. Its prims then draw
 * through the all-format program with VRAM textures and with each other
 * (ApplyHiresOverride in PsyX_GPU.cpp), where a texture of its own per row
 * ended the draw call at every change of row: about 500 of the 760 draw calls
 * an Xbox One submitted per frame outdoors. A layer lives exactly as long as
 * its row's texture holds that native art; every other upload or delete of the
 * row drops it. */
extern int          g_PsxPoolArray;
extern unsigned int g_PsxPoolArrayTex;
extern int          g_PsxPoolLayerOut;
extern int          Pc_WholeMapEnabled(void);

#define POOL_LAYER_DIM 256
static int            s_poolLayerCount  = 0;
static unsigned char* s_poolLayerUsed   = NULL;
static int            s_poolLayersLive  = 0;
static int            s_poolArrayFailed = 0;

static int pool_array_ready(void)
{
#if defined(GL_TEXTURE_2D_ARRAY)
    GLint  maxLayers = 0;
    GLuint tex       = 0;

    if (!g_PsxPoolArray || s_poolArrayFailed)
        return 0;
    if (g_PsxPoolArrayTex != 0)
        return 1;

    glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &maxLayers);
    s_poolLayerCount = (maxLayers > 1024) ? 1024 : (int)maxLayers;
    s_poolLayerUsed  = (unsigned char*)calloc((size_t)(s_poolLayerCount > 0 ? s_poolLayerCount : 1), 1);
    if (s_poolLayerCount < 64 || s_poolLayerUsed == NULL)
    {
        SH_DBG("[POOLARRAY] off: %d layers available", s_poolLayerCount);
        s_poolArrayFailed = 1;
        return 0;
    }

    while (glGetError() != GL_NO_ERROR) { }
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, tex);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RG8, POOL_LAYER_DIM, POOL_LAYER_DIM, s_poolLayerCount,
                 0, GL_RG, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    if (tex == 0 || glGetError() != GL_NO_ERROR)
    {
        if (tex != 0)
            hires_delete_tex(&tex);
        SH_DBG("[POOLARRAY] off: the %d-layer array could not be created", s_poolLayerCount);
        s_poolArrayFailed = 1;
        return 0;
    }
    g_PsxPoolArrayTex = tex;
    SH_DBG("[POOLARRAY] on: %d layers of %dx%d (%d MB)", s_poolLayerCount, POOL_LAYER_DIM, POOL_LAYER_DIM,
           (s_poolLayerCount * POOL_LAYER_DIM * POOL_LAYER_DIM * 2) >> 20);
    return 1;
#else
    return 0;
#endif
}

static void pool_layer_drop(PoolSlotEntry* s, int row)
{
    if (s->layer[row] == 0)
        return;
    s_poolLayerUsed[s->layer[row] - 1] = 0;
    s_poolLayersLive--;
    s->layer[row] = 0;
}

/* words: w*h 16-bit VRAM words of the row's native art; NULL just drops it. */
static void pool_layer_store(PoolSlotEntry* s, int row, const unsigned short* words, int w, int h)
{
#if defined(GL_TEXTURE_2D_ARRAY)
    static unsigned short s_layerBuf[POOL_LAYER_DIM * POOL_LAYER_DIM];
    int l, x, y;

    pool_layer_drop(s, row);
    if (words == NULL || w <= 0 || h <= 0 || w > POOL_LAYER_DIM || h > POOL_LAYER_DIM || !pool_array_ready())
        return;
    for (l = 0; l < s_poolLayerCount && s_poolLayerUsed[l]; l++) { }
    if (l == s_poolLayerCount)
    {
        static int s_fullLogs = 0;
        if (s_fullLogs++ < 4)
            SH_DBG("[POOLARRAY] all %d layers in use: the row keeps its own texture", s_poolLayerCount);
        return;
    }

    /* Past the art the edge texels repeat, which is what the row texture's
     * CLAMP_TO_EDGE returns for a UV beyond it. */
    for (y = 0; y < POOL_LAYER_DIM; y++)
    {
        const unsigned short* src = words + (size_t)((y < h) ? y : h - 1) * (size_t)w;
        unsigned short*       dst = s_layerBuf + (size_t)y * POOL_LAYER_DIM;
        memcpy(dst, src, (size_t)w * 2);
        for (x = w; x < POOL_LAYER_DIM; x++)
            dst[x] = src[w - 1];
    }

    while (glGetError() != GL_NO_ERROR) { }
    glBindTexture(GL_TEXTURE_2D_ARRAY, g_PsxPoolArrayTex);
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, l, POOL_LAYER_DIM, POOL_LAYER_DIM, 1,
                    GL_RG, GL_UNSIGNED_BYTE, s_layerBuf);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    if (glGetError() != GL_NO_ERROR)
        return;
    s_poolLayerUsed[l] = 1;
    s_poolLayersLive++;
    s->layer[row] = (unsigned short)(l + 1);
#else
    (void)words; (void)w; (void)h;
    pool_layer_drop(s, row);
#endif
}

/* The VRAM words a 4/8bpp pixel block shows through one CLUT row. Caller frees. */
static unsigned short* pool_words_from_indices(const unsigned char* pixels, int rowBytes, int pixW, int h,
                                               const unsigned char* clutBytes, int clutW, int bpp)
{
    unsigned short* words = (unsigned short*)malloc((size_t)pixW * (size_t)h * 2);
    int             x, y;

    if (words == NULL)
        return NULL;
    for (y = 0; y < h; y++)
    {
        const unsigned char* src = pixels + (size_t)y * (size_t)rowBytes;
        for (x = 0; x < pixW; x++)
        {
            unsigned int idx;
            if (bpp == 4)
                idx = ((x >> 1) < rowBytes) ? ((x & 1) ? ((src[x >> 1] >> 4) & 0xF) : (src[x >> 1] & 0xF)) : 0;
            else
                idx = (x < rowBytes) ? src[x] : 0;
            if ((int)idx >= clutW)
                idx = 0;
            words[(size_t)y * (size_t)pixW + (size_t)x] =
                (unsigned short)(clutBytes[idx * 2] | (clutBytes[idx * 2 + 1] << 8));
        }
    }
    return words;
}

/* pool_words_from_indices for CLUT row clutRow of a 4/8bpp TIM file, with the
 * same row clamp parse_tim_to_rgba applies. NULL for anything else. */
static unsigned short* pool_words_from_tim(const unsigned char* data, unsigned int size, int clutRow, int* outW, int* outH)
{
    const unsigned char* p;
    const unsigned char* end = data + size;
    unsigned int         flags, blockLen;
    int                  bpp, clutW, clutH, cellW, pixW, pixH;

    if (size < 20 || data[0] != 0x10 || data[1] != 0 || data[2] != 0 || data[3] != 0)
        return NULL;
    flags = (unsigned int)data[4] | ((unsigned int)data[5] << 8);
    if ((flags & 0x7) > 1 || !((flags >> 3) & 1))
        return NULL;
    bpp = ((flags & 0x7) == 0) ? 4 : 8;

    p        = data + 8;
    blockLen = (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
    clutW    = (int)(p[8] | (p[9] << 8));
    clutH    = (int)(p[10] | (p[11] << 8));
    if (blockLen < 12 || p + blockLen > end || clutW <= 0)
        return NULL;
    if (clutRow >= clutH)
        clutRow = 0;
    {
        const unsigned char* clut = p + 12 + (size_t)clutRow * (size_t)clutW * 2;

        p += blockLen;
        if (p + 12 > end || clut + (size_t)clutW * 2 > p)
            return NULL;
        cellW = (int)(p[8] | (p[9] << 8));
        pixH  = (int)(p[10] | (p[11] << 8));
        pixW  = (bpp == 4) ? cellW * 4 : cellW * 2;
        if (pixW <= 0 || pixH <= 0 || p + 12 + (size_t)cellW * 2 * (size_t)pixH > end)
            return NULL;
        *outW = pixW;
        *outH = pixH;
        return pool_words_from_indices(p + 12, cellW * 2, pixW, pixH, clut, clutW, bpp);
    }
}

/* Advanced once per pumped frame. Only the ordering matters, so wrap is
 * harmless: comparisons below are on age (now - tick) in unsigned arithmetic. */
static unsigned g_hiresTick = 0;

void HiresOverride_Tick(void) { g_hiresTick++; }

/* Free the least-recently-SAMPLED pack-composed row and credit its bytes back.
 *
 * Without this the budget is a one-way ratchet: `PackBudgetExceeded` latches on
 * and every later row keeps native art for the rest of the session, however far
 * the player walks from whatever filled it. That is the reported "stops loading
 * textures after some point", and it is why no single budget number can be
 * right — too small and textures stop, too large and the driver thrashes. The
 * CPU-side compose cache has had LRU eviction all along (tp_cache_evict_lru);
 * this is the missing GPU-side half.
 *
 * `minAgeTicks` keeps rows sampled in the last few frames off the table. The
 * pump runs after PsyX_EndScene, so a texture wanted this frame has already
 * been submitted, but the margin costs nothing and removes any argument about
 * GL names baked into prims still being in flight.
 *
 * The caller MUST restore native art for the returned row (see
 * HiresOverride_PoolSlotRestoreNativeRow): a row left at glTexture==0 falls
 * back to row 0's palette in the lookup, which is visibly wrong on the
 * multi-CLUT slots eviction targets most. Returns 0 when nothing is evictable
 * (everything is hot), which is the caller's signal to stop trying. */
int HiresOverride_EvictColdestPackRow(unsigned minAgeTicks,
                                      HiresRestorablePredicate canRestore,
                                      int* outSlot, int* outRow)
{
    int      bestSlot = -1, bestRow = -1;
    unsigned bestAge  = 0;
    int      i, r;

    for (i = 0; i < HIRES_POOL_SLOT_MAX; i++)
    {
        PoolSlotEntry* s = &g_poolSlots[i];
        for (r = 0; r < HIRES_POOL_MAX_ROWS; r++)
        {
            unsigned age;
            /* Only pack-composed rows are worth evicting: a native row costs
             * the budget nothing, so dropping one frees no bytes and would
             * just churn the upload. */
            if (s->rowPackBytes[r] == 0 || s->glTexture[r] == 0) continue;
            age = g_hiresTick - s->rowTick[r];
            if (age < minAgeTicks) continue;
            /* Never free art that cannot be put back. Slots whose retained TIM
             * blocks are gone (or were never kept - the chara pool registers no
             * lazy source) have no way back to their own palette, and the
             * lookup would serve ROW 0's instead: a monster in another
             * monster's colours. Those rows simply stay resident. */
            if (canRestore != NULL && !canRestore(i, r)) continue;
            if (bestSlot < 0 || age > bestAge)
            {
                bestAge  = age;
                bestSlot = i;
                bestRow  = r;
            }
        }
    }

    if (bestSlot >= 0)
    {
        PoolSlotEntry* s = &g_poolSlots[bestSlot];
        hires_delete_tex(&s->glTexture[bestRow]);
        s->glTexture[bestRow] = 0;
        pool_layer_drop(s, bestRow);
        s->rowHash[bestRow]   = 0;
        pack_credit(&s->rowPackBytes[bestRow]);

        if (outSlot) *outSlot = bestSlot;
        if (outRow)  *outRow  = bestRow;
        return 1;
    }

    /* LAST RESORT: a cold VRAM-entry override (chara / item / HUD / 2D
     * background pack row).
     *
     * These are charged to the same budget but were never eviction candidates,
     * so they were a permanent floor under it. Measured on a 512 MB budget: 104
     * VRAM-entry pack registrations, 78 of them 1024x1024 (5.6 MB each with
     * mips) — enough that no pool row could be freed to make room, the pump
     * logged "the hot set fills it", and world pack textures stopped for the
     * rest of the map ("they all suddenly unloaded").
     *
     * Ranked BELOW pool rows deliberately, and only reached once no pool row is
     * evictable, because the two recover differently: a pool row is recomposed
     * on demand by the very next TexPackLazy pump that sees a prim want it,
     * whereas the VRAM path only composes inside PostLoadTim, so an evicted
     * VRAM entry keeps native art until its TIM is uploaded again. Dropping one
     * is nonetheless SAFE — with no entry the prim samples real VRAM, which
     * still holds the native art. That is exactly what HiresOverride_-
     * InvalidateVramRect already does when the game rewrites a rect. */
    {
        int      bestEntry = -1;
        unsigned bestEntryAge = 0;

        for (i = 0; i < g_numEntries; i++)
        {
            HiresEntry* e = &g_entries[i];
            unsigned    age;

            if (e->packBytes == 0 || e->glTexture == 0 || e->pinned) continue;
            age = g_hiresTick - e->tick;
            if (age < minAgeTicks) continue;
            if (bestEntry < 0 || age > bestEntryAge)
            {
                bestEntryAge = age;
                bestEntry    = i;
            }
        }

        if (bestEntry < 0) return 0;

        {
            HiresEntry* e = &g_entries[bestEntry];
            hires_delete_tex(&e->glTexture);
            pack_credit(&e->packBytes);
            g_entries[bestEntry] = g_entries[--g_numEntries];
            g_hiresEntriesGen++;
        }
    }

    /* Slot -1 tells the caller there is no pool row to restore: the entry is
     * gone and native VRAM is already the fallback. */
    if (outSlot) *outSlot = -1;
    if (outRow)  *outRow  = -1;
    return 1;
}

/* Record the disc TIM's real CLUT origin for a slot (PostLoadTim knows it;
 * nothing else does). Lets the restamp path relate a prim's ABSOLUTE native
 * clut to this slot's rows. */
void HiresOverride_PoolSlotSetNativeClut(int slotId, int clutX, int clutY)
{
    if (!g_initialized) HiresOverride_Init();
    if (slotId < 0 || slotId >= HIRES_POOL_SLOT_MAX) return;
    g_poolSlots[slotId].nativeClutX = (short)clutX;
    g_poolSlots[slotId].nativeClutY = (short)clutY;
}

/* The palette a pool slot's texture had on the disc, and that of one of its
 * rows: what names the texture (the map's texture list knows it by that). */
int HiresOverride_PoolSlotNativeClut(int slotId, int* clutX, int* clutY)
{
    if (!g_initialized || slotId < 0 || slotId >= HIRES_POOL_SLOT_MAX || g_poolSlots[slotId].nativeClutX < 0)
        return 0;
    *clutX = g_poolSlots[slotId].nativeClutX;
    *clutY = g_poolSlots[slotId].nativeClutY;
    return 1;
}

int HiresOverride_PoolClutToNative(int clutWord)
{
    const int q = ((clutWord >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
    int       slotId, cx, cy;

    if (!(clutWord & 0x8000) || q < 0)
        return -1;
    slotId = (q / HIRES_POOL_MAX_ROWS) * 64 + (clutWord & 0x3F);
    if (!HiresOverride_PoolSlotNativeClut(slotId, &cx, &cy))
        return -1;
    return (((cy + q % HIRES_POOL_MAX_ROWS) & 0x1FF) << 6) | ((cx >> 4) & 0x3F);
}

/* A restamped prim clut must encode a BACKED pool slot. The rebase in
 * Model_MaterialFlagsApply is pure arithmetic -- field_10 + (prim - field_12)
 * -- and whenever a prim's carried base disagrees with field_12 (reload /
 * completion-order desyncs seen only on low-spec machines; deltas of 46, 58
 * and 505 palette rows in the 2026-08-21 Nowhere logs) the sum encodes a slot
 * nothing owns. Such a prim is either dropped by the CLUT sanitizer (the
 * invisible Nowhere elevator) or, where the guard cannot apply, drawn as
 * palette garbage (the rainbow triangle). Clamping to the material's own base
 * keeps the object drawn with its row-0 palette, and the log line names the
 * material so the upstream desync stays visible in user logs. */
unsigned short HiresOverride_RestampValidate(unsigned short newClut,
                                             unsigned short baseClut,
                                             unsigned short oldClut,
                                             unsigned short oldBase,
                                             const char* matName)
{
    int q, slotId, row, r, backed;

    if ((newClut & 0x8000) == 0)
        return newClut; /* native clut: real VRAM semantics, nothing to check */

    q      = ((newClut >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
    slotId = (q / HIRES_POOL_MAX_ROWS) * 64 + (newClut & 0x3F);
    row    = q % HIRES_POOL_MAX_ROWS;
    backed = 0;
    if (q >= 0 && slotId >= 0 && slotId < HIRES_POOL_SLOT_MAX)
    {
        PoolSlotEntry* ps = &g_poolSlots[slotId];
        for (r = 0; r < HIRES_POOL_MAX_ROWS; r++)
        {
            if (ps->glTexture[r] != 0) { backed = 1; break; }
        }
    }
    if (backed)
        return newClut;

    /* A result decoding PAST the pool entirely (slot beyond the table) can
     * only be crossed-generation arithmetic -- the poison birth itself. Rare,
     * so it gets its own budget: the per-material cap below starves exactly
     * these (the door material burns its lines on benign load stamps). */
    if (slotId >= HIRES_POOL_SLOT_MAX || q < 0)
    {
        static int s_wildLog = 0;
        if (s_wildLog < 16)
        {
            s_wildLog++;
            SH_DBG("[RESTAMP-WILD] mat '%.8s': %04X = new base %04X + (prim %04X - old base %04X) -> slot %d row %d PAST-POOL",
                   (matName != NULL) ? matName : "?", newClut, baseClut, oldClut, oldBase, slotId, row);
        }
    }

    {
        /* Per-MATERIAL cap: a global cap burned entirely on one chatty
         * material's load-time noise (SC2FC2H x24) and the door material --
         * the one under investigation -- never got a line. */
        static struct { char name[8]; int n; } s_seen[24];
        static int s_seenCount = 0;
        int _k = 0, _log = 0;

        if (matName != NULL)
        {
            for (_k = 0; _k < s_seenCount; _k++)
                if (memcmp(s_seen[_k].name, matName, 8) == 0) break;
            if (_k == s_seenCount && s_seenCount < 24)
            {
                memcpy(s_seen[s_seenCount].name, matName, 8);
                s_seen[s_seenCount].n = 0;
                s_seenCount++;
            }
            if (_k < s_seenCount && s_seen[_k].n < 2)
            {
                s_seen[_k].n++;
                _log = 1;
            }
        }
        if (_log)
        {
            /* oldClut/oldBase expose WHICH state generations crossed: a native
             * oldClut against a virtual oldBase (or two different virtual
             * generations) is the reload/bookkeeping desync in one line. */
            {
                int nx = -1, ny = -1;
                int bq = ((baseClut >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
                int bslot = (bq >= 0) ? (bq / HIRES_POOL_MAX_ROWS) * 64 + (baseClut & 0x3F) : -1;
                if (bslot >= 0 && bslot < HIRES_POOL_SLOT_MAX)
                {
                    nx = g_poolSlots[bslot].nativeClutX;
                    ny = g_poolSlots[bslot].nativeClutY;
                }
                SH_DBG("[RESTAMP] mat '%.8s': %04X = new base %04X + (prim %04X - old base %04X) -> slot %d row %d unbacked-at-stamp (base slot %d native clut=(%d,%d))",
                       (matName != NULL) ? matName : "?", newClut, baseClut, oldClut, oldBase, slotId, row, bslot, nx, ny);
            }
        }
    }
    /* DIAGNOSTIC ONLY -- the value passes through. Clamping here was tried and
     * destroyed LEGITIMATE early stamps: at load the stamp routinely lands
     * before the slot's [POOLTEX] registration (THR4001F: slot 0 rows 3/4
     * stamped moments before slot 0 registered), and clamping erased the row
     * deltas, wrecking multi-row palettes. Unbacked-at-stamp is not an error;
     * unbacked-at-DRAW is, and the parse-side CLUT sanitizer already handles
     * that (drop, never rainbow). */
    return newClut;
}

/* Expand one CLUT row of a raw TIM pixel+palette block to RGBA8 at native
 * resolution and install it as this slot row's texture, UNCHARGED against the
 * pack budget (native rows never were). Restores an evicted row to correct art
 * rather than leaving the hole described above. */
int HiresOverride_PoolSlotRestoreNativeRow(int slotId, int row,
                                           const unsigned char* pixels, int w16, int h,
                                           const unsigned short* clutRow, int clutW,
                                           int bpp, int nativePixelW, int nativePixelH)
{
    PoolSlotEntry* s;
    unsigned char* rgba;
    int            pixW, x, y, rowBytes, rc;

    if (!g_initialized) HiresOverride_Init();
    if (slotId < 0 || slotId >= HIRES_POOL_SLOT_MAX) return -1;
    if (row < 0 || row >= HIRES_POOL_MAX_ROWS) return -1;
    if (pixels == NULL || clutRow == NULL || clutW <= 0) return -1;
    if (bpp != 4 && bpp != 8) return -1;
    if (w16 <= 0 || h <= 0) return -1;

    pixW     = (bpp == 4) ? w16 * 4 : w16 * 2;
    rowBytes = w16 * 2;

    rgba = (unsigned char*)malloc((size_t)pixW * (size_t)h * 4);
    if (rgba == NULL) return -1;

    for (y = 0; y < h; y++)
    {
        const unsigned char* src = pixels + (size_t)y * (size_t)rowBytes;
        for (x = 0; x < pixW; x++)
        {
            unsigned int idx;
            if (bpp == 4)
            {
                unsigned char b = src[x >> 1];
                idx = (x & 1) ? (unsigned int)((b >> 4) & 0xF) : (unsigned int)(b & 0xF);
            }
            else
            {
                idx = src[x];
            }
            if ((int)idx >= clutW) idx = 0;
            bgr555_to_rgba(clutRow[idx], &rgba[((size_t)y * (size_t)pixW + (size_t)x) * 4]);
        }
    }

    s  = &g_poolSlots[slotId];
    rc = upload_rgba(&s->glTexture[row], rgba, pixW, h,
                     (pixW == nativePixelW && h == nativePixelH));
    free(rgba);
    if (rc != 0)
    {
        pool_layer_drop(s, row);
        return -1;
    }
    {
        unsigned short* words = NULL;
        if (pixW == nativePixelW && h == nativePixelH)
            words = pool_words_from_indices(pixels, rowBytes, pixW, h, (const unsigned char*)clutRow, clutW, bpp);
        pool_layer_store(s, row, words, pixW, h);
        free(words);
    }

    s->rowW[row]    = (unsigned short)pixW;
    s->rowH[row]    = (unsigned short)h;
    s->rowHash[row] = 0;
    s->rowGen[row]++;
    s->rowTick[row] = g_hiresTick;
    pack_credit(&s->rowPackBytes[row]); /* native art is not pack-budgeted */
    if (nativePixelW > 0) s->nativeW = nativePixelW;
    if (nativePixelH > 0) s->nativeH = nativePixelH;
    return 0;
}

void HiresOverride_Init(void)
{
    int i;

    if (g_initialized) return;
    g_numEntries = 0;
    g_hiresEntriesGen++;
    for (i = 0; i < HIRES_POOL_SLOT_MAX; i++)
    {
        g_poolSlots[i].nativeClutX = -1;
        g_poolSlots[i].nativeClutY = -1;
    }
    g_initialized = 1;
    SH_DBG("[HIRES] override system initialized (capacity=%d)",
           MAX_HIRES_OVERRIDES);
}

/* TIM PSX-565 -> RGBA8 expansion (BGR555 with STP bit). */
static void bgr555_to_rgba(unsigned short cx, unsigned char* out)
{
    int r5 = cx & 0x1F;
    int g5 = (cx >> 5) & 0x1F;
    int b5 = (cx >> 10) & 0x1F;
    int stp = (cx >> 15) & 1;
    /* Standard 5-to-8 bit expansion: replicate top 3 bits into low bits. */
    out[0] = (unsigned char)((r5 << 3) | (r5 >> 2));
    out[1] = (unsigned char)((g5 << 3) | (g5 >> 2));
    out[2] = (unsigned char)((b5 << 3) | (b5 >> 2));
    /* PSX semi-transparency: cx==0 means transparent, otherwise opaque
     * (STP affects blending, not whether the pixel is drawn). */
    out[3] = (cx == 0) ? 0 : 255;
    (void)stp;
}

/* Parse a TIM file. On success: sets *outRGBA to a malloc'd RGBA8 buffer,
 * fills *outW, *outH with pixel dimensions, and *outBpp with the source
 * TIM's bit depth (4, 8, 16, or 24). Paletted TIMs decode with CLUT row
 * `clutRow` (clamped; chunk TIMs carry 6-12 palette-variant rows) and
 * report the row count via *outClutRows (1 for 16/24bpp). Caller must
 * free *outRGBA. Returns 0 on success, -1 on parse failure. */
static int parse_tim_to_rgba(const unsigned char* data, unsigned int size,
                             unsigned char** outRGBA, int* outW, int* outH,
                             int* outBpp, int clutRow, int* outClutRows)
{
    if (size < 12) return -1;
    /* TIM header: 4-byte magic (0x00000010) + 4-byte mode flags. */
    if (data[0] != 0x10 || data[1] != 0x00 || data[2] != 0x00 || data[3] != 0x00)
        return -1;

    unsigned int flags = (unsigned int)data[4]
                       | ((unsigned int)data[5] << 8)
                       | ((unsigned int)data[6] << 16)
                       | ((unsigned int)data[7] << 24);
    int bppCode  = (int)(flags & 0x7);   /* 0=4, 1=8, 2=16, 3=24 */
    int hasClut  = (int)((flags >> 3) & 1);
    int srcBpp;
    switch (bppCode) {
        case 0: srcBpp = 4;  break;
        case 1: srcBpp = 8;  break;
        case 2: srcBpp = 16; break;
        case 3: srcBpp = 24; break;
        default: return -1;
    }
    *outBpp = srcBpp;

    const unsigned char* p = data + 8;
    const unsigned char* end = data + size;

    /* Optional CLUT block (always 16bpp BGR555 entries). */
    const unsigned char* clutEntries = NULL;
    int                  clutW = 0, clutH = 0;
    if (hasClut)
    {
        if (p + 12 > end) return -1;
        unsigned int blockLen = (unsigned int)p[0]
                              | ((unsigned int)p[1] << 8)
                              | ((unsigned int)p[2] << 16)
                              | ((unsigned int)p[3] << 24);
        clutW = (int)((unsigned int)p[8] | ((unsigned int)p[9] << 8));
        clutH = (int)((unsigned int)p[10] | ((unsigned int)p[11] << 8));
        clutEntries = p + 12;
        if (p + blockLen > end || blockLen < 12) return -1;
        p += blockLen;
    }
    if (outClutRows) *outClutRows = (clutH > 0) ? clutH : 1;

    /* Pixel block. */
    if (p + 12 > end) return -1;
    /* unsigned int pixBlockLen = (unsigned int)p[0] | ... ; (unused) */
    int pixCellW = (int)((unsigned int)p[8] | ((unsigned int)p[9] << 8));
    int pixH     = (int)((unsigned int)p[10] | ((unsigned int)p[11] << 8));
    const unsigned char* pix = p + 12;

    /* Cell width is in 16-bit units. Convert to pixel width per bit depth. */
    int pixW;
    switch (srcBpp) {
        case 4:  pixW = pixCellW * 4;            break;
        case 8:  pixW = pixCellW * 2;            break;
        case 16: pixW = pixCellW;                break;
        case 24: pixW = (pixCellW * 2) / 3;      break;
        default: return -1;
    }
    if (pixW <= 0 || pixH <= 0 || pixW > 8192 || pixH > 8192) return -1;

    *outW = pixW;
    *outH = pixH;

    unsigned char* rgba = (unsigned char*)malloc((size_t)pixW * (size_t)pixH * 4);
    if (!rgba) return -1;

    if (srcBpp == 4 || srcBpp == 8)
    {
        if (!clutEntries) { free(rgba); return -1; }
        int rowCells = pixCellW;
        int rowBytes = rowCells * 2;
        if (clutRow >= clutH) clutRow = 0;
        if (clutRow > 0) clutEntries += (size_t)clutRow * (size_t)clutW * 2;
        int totalIndices = clutW;
        for (int y = 0; y < pixH; y++)
        {
            const unsigned char* row = pix + (size_t)y * (size_t)rowBytes;
            for (int x = 0; x < pixW; x++)
            {
                unsigned int idx;
                if (srcBpp == 4)
                {
                    int byteIdx = x >> 1;
                    if (byteIdx >= rowBytes) { idx = 0; }
                    else
                    {
                        unsigned char b = row[byteIdx];
                        idx = (x & 1) ? (unsigned int)((b >> 4) & 0xF)
                                       : (unsigned int)(b & 0xF);
                    }
                }
                else /* 8bpp */
                {
                    if (x >= rowBytes) { idx = 0; }
                    else { idx = row[x]; }
                }
                if ((int)idx >= totalIndices) idx = 0;
                unsigned short cx = (unsigned short)clutEntries[idx * 2]
                                  | ((unsigned short)clutEntries[idx * 2 + 1] << 8);
                bgr555_to_rgba(cx, &rgba[(size_t)(y * pixW + x) * 4]);
            }
        }
    }
    else if (srcBpp == 16)
    {
        for (int y = 0; y < pixH; y++)
        {
            const unsigned char* row = pix + (size_t)y * (size_t)pixCellW * 2;
            for (int x = 0; x < pixW; x++)
            {
                unsigned short cx = (unsigned short)row[x * 2]
                                  | ((unsigned short)row[x * 2 + 1] << 8);
                bgr555_to_rgba(cx, &rgba[(size_t)(y * pixW + x) * 4]);
            }
        }
    }
    else /* 24bpp */
    {
        /* 24-bit: 3 bytes/pixel, packed BGR. Width-cell math means
         * pixel data is 3 bytes per pixel, row stride = pixCellW * 2. */
        for (int y = 0; y < pixH; y++)
        {
            const unsigned char* row = pix + (size_t)y * (size_t)pixCellW * 2;
            for (int x = 0; x < pixW; x++)
            {
                unsigned char* o = &rgba[(size_t)(y * pixW + x) * 4];
                /* Most TIM 24bpp tools store as B,G,R; treat as that. */
                o[0] = row[x * 3 + 0];
                o[1] = row[x * 3 + 1];
                o[2] = row[x * 3 + 2];
                o[3] = 255;
            }
        }
    }

    *outRGBA = rgba;
    return 0;
}

/* Decode a texture blob — PNG (real 8-bit alpha) or TIM (1-bit colour-0) —
 * to a malloc'd RGBA8 buffer. `tag` is for log messages only. On success
 * caller owns *outRGBA (stb's allocator is malloc, so free() fits both
 * paths). *outBpp: source depth, 32 for PNG. Returns 0 on success. */
static int decode_to_rgba(const char* tag,
                          const unsigned char* data, unsigned int size,
                          unsigned char** outRGBA, int* outW, int* outH,
                          int* outBpp, int clutRow, int* outClutRows)
{
    if (outClutRows) *outClutRows = 1;
    if (size >= 8 && data[0] == 0x89 && data[1] == 'P' &&
        data[2] == 'N' && data[3] == 'G')
    {
        int comp = 0;
        *outRGBA = stbi_load_from_memory(data, (int)size, outW, outH, &comp, 4);
        if (*outRGBA == NULL)
        {
            SH_DBG("[HIRES] %s: PNG decode failed (size=%u): %s",
                   tag, size, stbi_failure_reason());
            return -1;
        }
        *outBpp = 32;
    }
    else if (size >= 4 && data[0] == 'D' && data[1] == 'D' &&
             data[2] == 'S' && data[3] == ' ')
    {
        /* A BC7 .dds that is not going up compressed: the GPU has no BPTC
         * (every iOS device, much of mobile GLES). Expanded here with the same
         * decoder the texture-pack compositor uses, so it takes the ordinary
         * RGBA upload like a PNG. Dds_DecodeRgba logs an unsupported format
         * itself. */
        *outRGBA = Dds_DecodeRgba(data, (int)size, outW, outH);
        if (*outRGBA == NULL)
        {
            SH_DBG("[HIRES] %s: DDS decode failed (size=%u)", tag, size);
            return -1;
        }
        *outBpp = 32;
    }
    else if (parse_tim_to_rgba(data, size, outRGBA, outW, outH, outBpp,
                               clutRow, outClutRows) != 0)
    {
        SH_DBG("[HIRES] %s: TIM parse failed (size=%u)", tag, size);
        return -1;
    }

    if (*outW <= 0 || *outH <= 0 || *outW > 8192 || *outH > 8192)
    {
        SH_DBG("[HIRES] %s: unusable dimensions %dx%d", tag, *outW, *outH);
        free(*outRGBA);
        *outRGBA = NULL;
        return -1;
    }
    return 0;
}

/* PC minimap: decode a raw TIM (or PNG) blob to RGBA8 without touching PSX VRAM
 * or the override tables. Caller frees *outRGBA. Returns 0 on success. */
int HiresOverride_DecodeToRGBA(const unsigned char* data, unsigned int size,
                               unsigned char** outRGBA, int* outW, int* outH)
{
    int bpp = 0;
    return decode_to_rgba("minimap", data, size, outRGBA, outW, outH, &bpp, 0, NULL);
}

int HiresOverride_RegisterFromTim(const char* timPath,
                                   const unsigned char* timData,
                                   unsigned int timSize,
                                   int targetVramX, int targetVramY,
                                   int targetVramW, int targetVramH,
                                   int targetClutX, int targetClutY,
                                   int originalBitDepth)
{
    if (!g_initialized) HiresOverride_Init();
    if (g_numEntries >= MAX_HIRES_OVERRIDES)
    {
        SH_DBG("[HIRES] table full, ignoring %s", timPath);
        return -1;
    }

    unsigned char* rgba = NULL;
    int hiW = 0, hiH = 0, srcBpp = 0;
    if (decode_to_rgba(timPath, timData, timSize, &rgba, &hiW, &hiH, &srcBpp, 0, NULL) != 0)
    {
        return -1;
    }

    GLuint tex = 0;
    if (upload_rgba(&tex, rgba, hiW, hiH, 0) != 0)
    {
        free(rgba);
        return -1;
    }
    free(rgba);

    HiresEntry* e = &g_entries[g_numEntries++];
    g_hiresEntriesGen++;
    e->vramX = targetVramX;
    e->vramY = targetVramY;
    e->vramW = targetVramW;
    e->vramH = targetVramH;
    e->clutX = targetClutX;
    e->clutY = targetClutY;
    e->originalBitDepth = originalBitDepth;
    e->glTexture = tex;
    e->hiresW = hiW;
    e->hiresH = hiH;
    e->sourceBitDepth = srcBpp;
    e->packBytes = 0; /* loose user file, not pack-budgeted (recycled slot may hold a stale charge) */
    e->pinned = 0;

    SH_DBG("[HIRES] registered %s: vram=(%d,%d %dx%d cells, %dbpp) "
           "clut=(%d,%d) hires=%dx%d (src %dbpp) tex=%u",
           timPath, targetVramX, targetVramY, targetVramW, targetVramH,
           originalBitDepth, targetClutX, targetClutY,
           hiW, hiH, srcBpp, (unsigned)tex);
    return 0;
}

/* ---- An object's other colours, from one composite ------------------------
 * A composite (NAME_reference.png) shows every texel through one palette row,
 * but the game draws some objects through a second row too: the same wall in
 * another colour in the next room. Nobody has to paint that twice. For a
 * polygon of row R the shader adds, per texel, (the disc's colour through R)
 * minus (the disc's colour the composite was made from), so the replacement
 * keeps its detail and takes the other palette's colour. Where the composite
 * already shows row R the difference is zero. Which disc colour a texel was
 * made from is read off the composite itself: the palette row whose colour
 * for that texel's index lies nearest. */
#define AUTOROW_NEAR  72 /* a texel further than this from every row's colour was repainted: left alone */
#define AUTOROW_SAME  18 /* row R within this of the nearest row: the composite already shows R */

typedef struct
{
    unsigned char*  tim;      /* the disc TIM (indices and palettes) */
    unsigned int    timSize;
    unsigned char*  seen;     /* the composite at the page's own size, RGBA */
    unsigned short* nearWord; /* the palette colour each texel was made from; built on first use */
    unsigned short* nearDist;
    int             w, h, rows;
    GLuint          tex[HIRES_POOL_MAX_ROWS];
    unsigned char   state[HIRES_POOL_MAX_ROWS]; /* 0 not asked yet, 1 nothing to add, 2 tex */
} AutoRows;

static AutoRows*            g_autoRows[HIRES_POOL_SLOT_MAX];
static const unsigned char* g_autoRowsTim     = NULL;
static unsigned int         g_autoRowsTimSize = 0;
extern unsigned int         g_PsxPoolRowDeltaOut;

static void autorows_free(int slotId)
{
    AutoRows* a = g_autoRows[slotId];
    int       r;

    if (a == NULL)
        return;
    for (r = 0; r < HIRES_POOL_MAX_ROWS; r++)
    {
        if (a->tex[r] != 0)
            glDeleteTextures(1, &a->tex[r]);
    }
    free(a->tim);
    free(a->seen);
    free(a->nearWord);
    free(a->nearDist);
    free(a);
    g_autoRows[slotId] = NULL;
}

void HiresOverride_PoolSlotAutoRowsSource(const unsigned char* tim, unsigned int size)
{
    g_autoRowsTim     = tim;
    g_autoRowsTimSize = size;
}

static int autorows_tim_rows(const unsigned char* data, unsigned int size)
{
    unsigned int flags;

    if (size < 20 || data[0] != 0x10 || data[1] != 0 || data[2] != 0 || data[3] != 0)
        return 0;
    flags = (unsigned int)data[4] | ((unsigned int)data[5] << 8);
    if ((flags & 0x7) > 1 || !((flags >> 3) & 1))
        return 0;
    return (int)(data[18] | (data[19] << 8));
}

static void autorows_build(int slotId, const unsigned char* tim, unsigned int timSize, const unsigned char* rgba,
                           int hiW, int hiH, int nativeW, int nativeH)
{
    AutoRows* a;
    int       rows = autorows_tim_rows(tim, timSize);
    int       x, y;

    if (rows < 2 || nativeW <= 0 || nativeH <= 0 || hiW <= 0 || hiH <= 0)
        return;
    a = (AutoRows*)calloc(1, sizeof(AutoRows));
    if (a == NULL)
        return;
    a->tim  = (unsigned char*)malloc(timSize);
    a->seen = (unsigned char*)malloc((size_t)nativeW * (size_t)nativeH * 4);
    if (a->tim == NULL || a->seen == NULL)
    {
        free(a->tim);
        free(a->seen);
        free(a);
        return;
    }
    memcpy(a->tim, tim, timSize);
    a->timSize = timSize;
    a->w       = nativeW;
    a->h       = nativeH;
    a->rows    = (rows > HIRES_POOL_MAX_ROWS) ? HIRES_POOL_MAX_ROWS : rows;
    for (y = 0; y < nativeH; y++)
    {
        const int y0 = y * hiH / nativeH;
        int       y1 = (y + 1) * hiH / nativeH;

        if (y1 <= y0) y1 = y0 + 1;
        if (y1 > hiH) y1 = hiH;
        for (x = 0; x < nativeW; x++)
        {
            const int    x0 = x * hiW / nativeW;
            int          x1 = (x + 1) * hiW / nativeW, sx, sy;
            unsigned int sum[4] = { 0, 0, 0, 0 }, n = 0;

            if (x1 <= x0) x1 = x0 + 1;
            if (x1 > hiW) x1 = hiW;
            for (sy = y0; sy < y1; sy++)
            {
                const unsigned char* px = rgba + ((size_t)sy * (size_t)hiW + (size_t)x0) * 4;

                for (sx = x0; sx < x1; sx++, px += 4, n++)
                {
                    sum[0] += px[0]; sum[1] += px[1]; sum[2] += px[2]; sum[3] += px[3];
                }
            }
            if (n == 0) n = 1;
            a->seen[((size_t)y * nativeW + x) * 4 + 0] = (unsigned char)(sum[0] / n);
            a->seen[((size_t)y * nativeW + x) * 4 + 1] = (unsigned char)(sum[1] / n);
            a->seen[((size_t)y * nativeW + x) * 4 + 2] = (unsigned char)(sum[2] / n);
            a->seen[((size_t)y * nativeW + x) * 4 + 3] = (unsigned char)(sum[3] / n);
        }
    }
    g_autoRows[slotId] = a;
}

static int autorows_dist(const unsigned char* seen, unsigned short word)
{
    unsigned char c[4];
    int           d0, d1, d2;

    bgr555_to_rgba(word, c);
    d0 = (int)seen[0] - c[0];
    d1 = (int)seen[1] - c[1];
    d2 = (int)seen[2] - c[2];
    return (d0 < 0 ? -d0 : d0) + (d1 < 0 ? -d1 : d1) + (d2 < 0 ? -d2 : d2);
}

/* The texture a polygon of this row adds to the composite, or 0. */
static unsigned int autorows_tex(int slotId, int row)
{
    AutoRows*       a = g_autoRows[slotId];
    unsigned short* words;
    unsigned char*  out;
    int             n, i, ww = 0, wh = 0, changed = 0;

    if (a == NULL || row < 0 || row >= a->rows)
        return 0;
    if (a->state[row] != 0)
        return (unsigned int)a->tex[row];
    a->state[row] = 1;
    n = a->w * a->h;
    if (a->nearWord == NULL)
    {
        int r, known = 0, opaque = 0;

        a->nearWord = (unsigned short*)calloc((size_t)n, 2);
        a->nearDist = (unsigned short*)malloc((size_t)n * 2);
        if (a->nearWord == NULL || a->nearDist == NULL)
            return 0;
        for (i = 0; i < n; i++)
            a->nearDist[i] = 0xFFFF;
        for (r = 0; r < a->rows; r++)
        {
            words = pool_words_from_tim(a->tim, a->timSize, r, &ww, &wh);
            if (words == NULL || ww != a->w || wh != a->h)
            {
                free(words);
                continue;
            }
            for (i = 0; i < n; i++)
            {
                int d;

                if (words[i] == 0)
                    continue;
                d = autorows_dist(&a->seen[(size_t)i * 4], words[i]);
                if (d < a->nearDist[i])
                {
                    a->nearDist[i] = (unsigned short)d;
                    a->nearWord[i] = words[i];
                }
            }
            free(words);
        }
        for (i = 0; i < n; i++)
        {
            if (a->seen[(size_t)i * 4 + 3] < 128)
                continue;
            opaque++;
            if (a->nearDist[i] <= AUTOROW_NEAR)
                known++;
        }
        /* A repainted page matches the disc's palettes only here and there,
         * and adding a palette's difference to those texels alone would
         * speckle it. Such a page keeps one colour for every row. */
        if (opaque > 0 && known * 10 < opaque * 6)
        {
            SH_DBG("[AUTOROW] slot %d: repainted (%d of %d texels match the disc), one colour for every palette",
                   slotId, known, opaque);
            for (r = 0; r < HIRES_POOL_MAX_ROWS; r++)
                a->state[r] = 1;
            return 0;
        }
    }
    words = pool_words_from_tim(a->tim, a->timSize, row, &ww, &wh);
    out   = (unsigned char*)malloc((size_t)n * 4);
    if (words == NULL || out == NULL || ww != a->w || wh != a->h)
    {
        free(words);
        free(out);
        return 0;
    }
    for (i = 0; i < n; i++)
    {
        unsigned char* o = &out[(size_t)i * 4];

        o[0] = o[1] = o[2] = 128;
        o[3] = 255;
        if (words[i] != 0 && a->seen[(size_t)i * 4 + 3] >= 128 && a->nearDist[i] <= AUTOROW_NEAR &&
            words[i] != a->nearWord[i] &&
            autorows_dist(&a->seen[(size_t)i * 4], words[i]) > (int)a->nearDist[i] + AUTOROW_SAME)
        {
            unsigned char mine[4], base[4];
            int           k;

            bgr555_to_rgba(words[i], mine);
            bgr555_to_rgba(a->nearWord[i], base);
            for (k = 0; k < 3; k++)
            {
                int v = 128 + ((int)mine[k] - (int)base[k]) / 2;

                o[k] = (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v));
            }
            changed++;
        }
    }
    free(words);
    if (changed > 0)
    {
        glGenTextures(1, &a->tex[row]);
        if (a->tex[row] != 0)
        {
            glBindTexture(GL_TEXTURE_2D, a->tex[row]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, a->w, a->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
            glBindTexture(GL_TEXTURE_2D, 0);
            a->state[row] = 2;
            SH_DBG("[AUTOROW] slot %d palette %d: %d texels take that palette's colour", slotId, row, changed);
        }
    }
    free(out);
    return (unsigned int)a->tex[row];
}


int HiresOverride_PoolSlotRegister(int slotId,
                                   const unsigned char* data, unsigned int size,
                                   int nativePixelW, int nativePixelH)
{
    char                 tag[24];
    /* Taken and cleared here: it names the caller's buffer for this call alone. */
    const unsigned char* autoTim     = g_autoRowsTim;
    const unsigned int   autoTimSize = g_autoRowsTimSize;

    g_autoRowsTim = NULL;
    if (!g_initialized) HiresOverride_Init();
    if (slotId < 0 || slotId >= HIRES_POOL_SLOT_MAX)
    {
        SH_DBG("[POOLTEX] slot %d out of range", slotId);
        return -1;
    }

    /* Engine slot reuse: this call rewrites every row of the slot with a
     * different TIM, so the previous occupant's retained pack-compose inputs
     * must not outlive it - a stale source would compose the OLD sheet into the
     * NEW slot's rows. Covers the disc-TIM base registration, the whole-image
     * loose replacement (which bypasses the pack path entirely and so installs
     * no new source) and the minimap slot. The pool path re-installs the new
     * source right after this returns. */
    TexPackLazy_DropSlot(slotId);
    autorows_free(slotId);

    snprintf(tag, sizeof(tag), "pool slot %d", slotId);

    /* BC7 .dds replacement: upload the compressed blocks straight through rather
     * than expanding to RGBA8. Same 4x VRAM saving the format exists for, and it
     * keeps a real 8-bit alpha for the override shader's cutout. A whole-image
     * .dds covers the slot, so it lands on row 0 like any whole-image PNG.
     *
     * Only where the GPU has BPTC. Without it the upload can only fail, and
     * this used to return there, so a loose .dds never showed on iOS; now it
     * falls through to the RGBA loop, which decode_to_rgba feeds by expanding
     * the blocks on the CPU. */
    if (Dds_BptcSupported())
    {
        s_DdsBptc probe;
        if (Dds_ParseBptc(data, (int)size, &probe))
        {
            PoolSlotEntry* ds = &g_poolSlots[slotId];
            int r2;
            for (r2 = 0; r2 < HIRES_POOL_MAX_ROWS; r2++)
            {
                if (ds->glTexture[r2] != 0)
                {
                    hires_delete_tex(&ds->glTexture[r2]);
                    ds->glTexture[r2] = 0;
                }
                pool_layer_drop(ds, r2);
                pack_credit(&ds->rowPackBytes[r2]);
            }
            if (Dds_UploadBptc(&ds->glTexture[0], data, (int)size,
                               s_forceNearestUpload ||
                               (probe.width == nativePixelW && probe.height == nativePixelH)) != 0)
            {
                SH_DBG("[POOLTEX] slot %d: BC7 upload failed — falling back", slotId);
                return -1;
            }
            /* BC7 is 1 byte/texel vs RGBA8's 4; charge the budget accordingly by
             * quartering the width it accounts for. */
            pack_charge(&ds->rowPackBytes[0], (probe.width + 3) / 4, probe.height);
            ds->rowW[0] = (unsigned short)probe.width;
            ds->rowH[0] = (unsigned short)probe.height;
            ds->nativeW = nativePixelW;
            ds->nativeH = nativePixelH;
            ds->rowHash[0] = 0;
            SH_DBG("[POOLTEX] slot %d <- BC7 %dx%d (%d mip%s, native %dx%d)",
                   slotId, probe.width, probe.height, probe.mipCount,
                   probe.mipCount == 1 ? "" : "s", nativePixelW, nativePixelH);
            return 0;
        }
    }

    /* One texture per CLUT row: prims select palette rows with baked +64*row
     * clut deltas (see hires_override.h), so every row a TIM ships must be
     * decodable at draw. PNG replacements have one palette: row 0 only. */
    PoolSlotEntry* s = &g_poolSlots[slotId];
    int rows = 1, r, hiW = 0, hiH = 0;
    /* A mid-loop failure used to `return` straight out, skipping the stale-row
     * drop below. On a RECYCLED slot that left rows r+1..15 holding the PREVIOUS
     * TIM's textures — so the slot rendered a mix of two sheets depending on
     * which palette row a prim selected — and left the previous occupant's pack
     * charges on the books. Break into the shared epilogue instead, and drop
     * from the number of rows actually written rather than the declared count. */
    int status = 0;
    int doneRows = 0;

    for (r = 0; r < rows; r++)
    {
        unsigned char* rgba = NULL;
        int w = 0, h = 0, srcBpp = 0, timRows = 1;
        if (decode_to_rgba(tag, data, size, &rgba, &w, &h, &srcBpp, r, &timRows) != 0)
        {
            status = (r == 0) ? -1 : 0;
            break;
        }
        if (r == 0)
        {
            rows = (srcBpp == 32) ? 1 : timRows;
            if (rows > HIRES_POOL_MAX_ROWS)
            {
                /* Chara-pool slots spill rows 16+ into slot+64*k — the clut
                 * encoding walks Y groups on +64*row deltas, so a prim
                 * addressing row 20 decodes to (slot+64, row 4) and the
                 * spill registration below matches it. Chunk-pool ids keep
                 * the old cap: their neighbors are other live slots. */
                if (slotId < HIRES_POOL_CHARA_SLOT_BASE)
                {
                    SH_DBG("[POOLTEX] slot %d: %d CLUT rows, capping at %d",
                           slotId, rows, HIRES_POOL_MAX_ROWS);
                    rows = HIRES_POOL_MAX_ROWS;
                }
            }
            hiW = w;
            hiH = h;
            if (srcBpp == 32 && autoTim != NULL)
                autorows_build(slotId, autoTim, autoTimSize, rgba, w, h, nativePixelW, nativePixelH);
        }
        /* Native-res decodes sample NEAREST (PSX-exact texel look); an
         * upscaled loose replacement gets LINEAR+mips like hi-res overrides. */
        {
            PoolSlotEntry* rowSlot = s;
            int            rowIdx  = r;
            if (r >= HIRES_POOL_MAX_ROWS)
            {
                int spillId = slotId + 64 * (r / HIRES_POOL_MAX_ROWS);
                if (spillId >= HIRES_POOL_SLOT_MAX)
                {
                    free(rgba);
                    continue;
                }
                rowSlot = &g_poolSlots[spillId];
                rowIdx  = r % HIRES_POOL_MAX_ROWS;
                rowSlot->nativeW = nativePixelW;
                rowSlot->nativeH = nativePixelH;
            }
            if (upload_rgba(&rowSlot->glTexture[rowIdx], rgba,
                            w, h, (w == nativePixelW && h == nativePixelH)) != 0)
            {
                free(rgba);
                pool_layer_drop(rowSlot, rowIdx);
                status = (r == 0) ? -1 : 0;
                break;
            }
            free(rgba);
            {
                unsigned short* words = NULL;
                int             ww = 0, wh = 0;
                if ((srcBpp == 4 || srcBpp == 8) && w == nativePixelW && h == nativePixelH)
                {
                    words = pool_words_from_tim(data, size, r, &ww, &wh);
                    if (words != NULL && (ww != w || wh != h))
                    {
                        free(words);
                        words = NULL;
                    }
                }
                pool_layer_store(rowSlot, rowIdx, words, w, h);
                free(words);
            }
            if (r < HIRES_POOL_MAX_ROWS)
            {
                doneRows = r + 1;
            }
            rowSlot->rowW[rowIdx] = (unsigned short)w;
            rowSlot->rowH[rowIdx] = (unsigned short)h;
            /* This row now holds base/loose content, not a keyed pack composite —
             * invalidate the compose-hash so the redundant-upload skip can never
             * mistake a later pack upload for this row's current content. */
            rowSlot->rowHash[rowIdx] = 0;
            /* This row now holds base/loose content — release any pack charge a
             * previous occupant of the slot left on it. */
            pack_credit(&rowSlot->rowPackBytes[rowIdx]);
        }
    }

    /* Slot reuse with fewer rows, and any tail a mid-loop failure left behind:
     * drop stale row textures past what this TIM actually wrote. On a clean run
     * doneRows == min(rows, HIRES_POOL_MAX_ROWS), so this is the old bound. */
    for (r = doneRows; r < HIRES_POOL_MAX_ROWS; r++)
    {
        if (s->glTexture[r] != 0)
        {
            hires_delete_tex(&s->glTexture[r]);
            s->glTexture[r] = 0;
        }
        pool_layer_drop(s, r);
        pack_credit(&s->rowPackBytes[r]);
    }

    s->nativeW = nativePixelW;
    s->nativeH = nativePixelH;

    static int s_regLog = 0;
    if (s_regLog < 256)
    {
        SH_DBG("[POOLTEX] slot %d <- %dx%d x%d rows (native %dx%d) tex=%u",
               slotId, hiW, hiH, rows, nativePixelW, nativePixelH,
               (unsigned)s->glTexture[0]);
        s_regLog++;
    }
    return status;
}

/* Upload straight RGBA into a slot/entry texture, creating it on demand.
 * Upscaled replacements (non-nearest) get mipmaps so they don't shimmer at
 * distance the way a raw LINEAR-sampled 4x texture does; native-res decodes
 * stay NEAREST with no mips (PSX-exact). Returns 0 on success. */
static int upload_rgba_raw(GLuint* tex, const unsigned char* rgba, int w, int h, int nearest)
{
    if (s_forceNearestUpload) nearest = 1; /* font atlas: point-sample, kill gutterless-cell bleed */
    if (rgba == NULL || w <= 0 || h <= 0) return -1;
    if (*tex == 0)
    {
        glGenTextures(1, tex);
        if (*tex == 0) return -1;
    }
    glBindTexture(GL_TEXTURE_2D, *tex);
    while (glGetError() != GL_NO_ERROR) { } /* drain stale errors */

    /* When this texture object ALREADY has these exact dimensions and format,
     * no storage is (re)allocated, so the AMD undefined-storage case the
     * prefill below exists for cannot arise: glTexSubImage2D alone is correct,
     * ~3x faster, and skips the per-upload VRAM realloc churn that fragments
     * the driver heap over a long session. The prefill path stays verbatim for
     * genuine (re)allocations — the only case that workaround was ever about.
     * The driver is asked rather than a side table kept: GL names are deleted
     * and recycled throughout this file, and a slot row that last took a BC7
     * upload reports a COMPRESSED internal format here (a sub-image into it
     * would fail), so only GL's own answer is trustworthy. */
    int reuseStorage;
    if (g_grCaps.texLevelParam)
    {
        GLint curW = 0, curH = 0, curFmt = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &curW);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &curH);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &curFmt);
        reuseStorage = (curW == w && curH == h &&
                        (curFmt == GL_RGBA || curFmt == GL_RGBA8));
    }
    else
    {
        /* ES 3.0 (the ANGLE-backed backends) has no glGetTexLevelParameteriv —
         * it arrived in 3.1. With no trustworthy answer available, always take
         * the full re-specification path: a glTexImage2D is valid whatever the
         * slot previously held, whereas a sub-image into a mismatched or
         * compressed level is the exact failure this check exists to avoid. */
        reuseStorage = 0;
    }

    if (reuseStorage)
    {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h,
                        GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }
    else
    {
        /* Define the storage as fully TRANSPARENT first, then overlay the real
         * pixels via glTexSubImage2D. On some AMD drivers, under the large
         * resident_textures working set, glTexImage2D can leave the texture's
         * storage silently undefined (NO GL error raised — so the error check
         * below can't catch it): the override shader then samples garbage that
         * shows as blue/black spike/wedge fills on AMD while NVIDIA reads benign
         * zeros. This is the residual the school-rainbow fix anticipated
         * ("silent undefined pool tex needs pre-zero"), now confirmed by the
         * reporter's resident_textures=0 bisect making it vanish. A zeroed base
         * means any silent/partial upload failure leaves TRANSPARENT texels
         * (discarded by the override shader), matching the discrete-GPU result.
         * On a conformant driver the SubImage overwrite makes the final texels
         * byte-identical, so working setups are unaffected. Reuses one
         * grown-as-needed zeroed staging buffer. */
        static unsigned char* s_zeroFill = NULL;
        static int            s_zeroBytes = 0;
        /* NVIDIA reads new storage as zeros (the comment above), so there the
         * prefill only doubles the transfer: a 1024x1024 pack row took ~30 ms
         * on a GTX 1650, half of it this. Decided once from GL_VENDOR. */
        static int            s_prefill = -1;
        int                   need = w * h * 4;
        if (s_prefill < 0)
        {
            const char* vendor = (const char*)glGetString(GL_VENDOR);
            s_prefill = !(vendor != NULL && strstr(vendor, "NVIDIA") != NULL);
        }
        if (s_prefill && need > s_zeroBytes)
        {
            unsigned char* nz = (unsigned char*)realloc(s_zeroFill, (size_t)need);
            if (nz) { s_zeroFill = nz; memset(s_zeroFill, 0, (size_t)need); s_zeroBytes = need; }
        }
        if (s_prefill && s_zeroFill != NULL && s_zeroBytes >= need)
        {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, s_zeroFill);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h,
                            GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        }
        else
        {
            /* No prefill wanted, or the zero buffer could not be had. */
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        }
    }
    /* ANY upload error must degrade to a clean miss, never a live-but-undefined
     * texture. Only GL_OUT_OF_MEMORY was handled; but on the Intel HD 4600
     * driver a large resident-texture working set can make glTexImage2D fail
     * with other errors while leaving the GL name live over undefined storage.
     * HiresOverride_LookupByTpageClut then returns that name as a HIT, and the
     * 32-bit override shader's `discard alpha<0.5` renders the undefined texels:
     * stale VRAM = vertical rainbow on Intel (modern drivers zero the storage =
     * transparent = invisible). Deleting the texture on any error makes the
     * lookup miss cleanly so the prim samples the zeroed VRAM texture instead —
     * invisible, matching the discrete-GPU result. On a conformant driver a
     * valid upload raises no error, so working setups are unaffected. */
    {
        GLenum uploadErr = glGetError();
        if (uploadErr != GL_NO_ERROR)
        {
            /* Shrink and retry before giving up.
             *
             * Losing the texture here does NOT degrade to native art, which is
             * what the old comment assumed. The material's prim clut has
             * already been rebased onto this virtual slot, and a virtual slot
             * with no GL texture is an UNBACKED bit-15 clut — exactly what
             * PsyX_GPU.cpp's ClutHasNoPalette drops on sight, because drawing
             * it folds a negative V onto an arbitrary VRAM palette (permanent
             * rainbow). So the prim is discarded outright and the object is
             * simply absent: the missing Nowhere elevator door, reported only
             * ever from low-VRAM machines, where a big resident-texture working
             * set is what makes these uploads fail in the first place.
             *
             * Halving until it fits keeps the slot BACKED, so nothing is
             * dropped and nothing can rainbow — the object is drawn, at worst
             * softer than the pack intended. That is a real graceful degrade,
             * and it is strictly better than invisible on the machines that hit
             * it. Downscale is a box filter done in place (dst index never
             * passes src index at 2:1), so it needs one scratch buffer. */
            static unsigned char* s_shrink = NULL;
            static int            s_shrinkBytes = 0;
            const unsigned char*  src = rgba;
            int                   sw = w, sh = h;
            int                   recovered = 0;

            while (sw >= 2 && sh >= 2 && (sw > 32 || sh > 32))
            {
                int dw = sw >> 1, dh = sh >> 1;
                int need = dw * dh * 4, x, y, c;

                if (need > s_shrinkBytes)
                {
                    unsigned char* nb = (unsigned char*)realloc(s_shrink, (size_t)need);
                    if (nb == NULL)
                        break;
                    s_shrink = nb;
                    s_shrinkBytes = need;
                }

                for (y = 0; y < dh; y++)
                {
                    for (x = 0; x < dw; x++)
                    {
                        const unsigned char* a = src + (((y * 2) * sw) + x * 2) * 4;
                        const unsigned char* b = a + 4;
                        const unsigned char* d = a + sw * 4;
                        const unsigned char* e = d + 4;

                        for (c = 0; c < 4; c++)
                            s_shrink[((y * dw) + x) * 4 + c] =
                                (unsigned char)(((int)a[c] + b[c] + d[c] + e[c]) >> 2);
                    }
                }

                src = s_shrink;
                sw  = dw;
                sh  = dh;

                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, sw, sh, 0,
                             GL_RGBA, GL_UNSIGNED_BYTE, s_shrink);
                if (glGetError() == GL_NO_ERROR)
                {
                    recovered = 1;
                    break;
                }
            }

            {
                static int s_oomLog = 0;
                if (s_oomLog < 8)
                {
                    if (recovered)
                        SH_WARN("[POOLTEX] GL error 0x%X on %dx%d upload — recovered at %dx%d",
                                (unsigned)uploadErr, w, h, sw, sh);
                    else
                        SH_WARN("[POOLTEX] GL error 0x%X on %dx%d upload and every shrink — "
                                "slot left unbacked, its prims will be dropped",
                                (unsigned)uploadErr, w, h);
                    s_oomLog++;
                }
            }

            if (!recovered)
            {
                glBindTexture(GL_TEXTURE_2D, 0);
                hires_delete_tex(tex);
                *tex = 0;
                return -1;
            }
            w = sw;
            h = sh;
        }
    }
    if (!nearest && glGenerateMipmap != NULL)
    {
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    }
    else
    {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
/* Compiled out for the phones and the browser: their GL headers have no such
 * query at all, and their renderer never asked this of a texture either. */
#if !defined(__ANDROID__) && !defined(SH_IOS) && !defined(__EMSCRIPTEN__)
    if (g_grCaps.texLevelParam)
    {
        /* Asked once here, where the storage changes, and handed to the
         * renderer: its per-frame filter asked the same of every texture on
         * every frame, a round trip to the driver each time. The driver's
         * answer rather than what was requested above, so a chain that could
         * not be built still falls back to plain linear there. */
        extern void GR_NoteTextureMips(unsigned int tex, int hasMips);
        GLint       mipW = 0;

        glGetTexLevelParameteriv(GL_TEXTURE_2D, 1, GL_TEXTURE_WIDTH, &mipW);
        GR_NoteTextureMips(*tex, mipW > 0);
    }
#endif

    /* Tell the renderer this one is off-limits to the global filtering setting.
     * Filtering is applied per BIND now, so without this the mode chosen above
     * would be overwritten every frame and the gutterless font cells would bleed
     * into each other again. */
    if (nearest)
    {
        extern void GR_MarkTextureNearest(unsigned int tex);
        GR_MarkTextureNearest(*tex);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return 0;
}

void HiresOverride_DeleteTexture(unsigned int texture)
{
    GLuint t = (GLuint)texture;

    if (t != 0)
        hires_delete_tex(&t);
}

unsigned int HiresOverride_CreateTextureRGBA(const unsigned char* rgba, int w, int h)
{
    GLuint texture = 0;

    if (!g_initialized) HiresOverride_Init();
    if (upload_rgba(&texture, rgba, w, h, 0) != 0)
        return 0;
    return (unsigned int)texture;
}

int HiresOverride_PoolSlotRegisterRGBAKeyed(int slotId, int row,
                                            const unsigned char* rgba, int w, int h,
                                            int nativePixelW, int nativePixelH,
                                            unsigned long long contentHash)
{
    if (!g_initialized) HiresOverride_Init();
    if (slotId < 0 || slotId >= HIRES_POOL_SLOT_MAX ||
        row < 0 || row >= HIRES_POOL_MAX_ROWS)
    {
        SH_DBG("[POOLTEX] slot %d row %d out of range (RGBA)", slotId, row);
        return -1;
    }

    PoolSlotEntry* s = &g_poolSlots[slotId];

    /* Redundant re-upload skip: the engine re-uploads the same TIM to VRAM
     * constantly (room churn, animated CLUTs resolving to the same palette),
     * and glTexImage2D reallocates VRAM each time — thousands of needless
     * re-uploads per session stutter and fragment VRAM (the ~30-min crash). A
     * matching content hash + same dims + a live texture means this row's GL
     * texture is ALREADY correct; keep it and its budget charge untouched. The
     * glTexture!=0 test makes a stale hash after a slot reset (glTexture zeroed)
     * force a genuine re-upload. */
    if (contentHash != 0 && s->rowHash[row] == contentHash && s->glTexture[row] != 0 &&
        s->rowW[row] == (unsigned short)w && s->rowH[row] == (unsigned short)h)
    {
        s->nativeW = nativePixelW;
        s->nativeH = nativePixelH;
        return 0;
    }

    pool_layer_drop(s, row);
    if (upload_rgba(&s->glTexture[row], rgba, w, h,
                    (w == nativePixelW && h == nativePixelH)) != 0)
    {
        s->rowHash[row] = 0;
        /* The uploader zeroes the name when it drops a half-made texture; that
         * row's charge is then dead weight on the budget, which is consulted
         * most often precisely when uploads are failing. Credit it back. (An
         * argument-validation reject leaves the name intact, so it stays
         * charged - correctly, the texture is still live.) */
        if (s->glTexture[row] == 0)
        {
            pack_credit(&s->rowPackBytes[row]);
        }
        return -1;
    }
    pack_charge(&s->rowPackBytes[row], w, h);
    s->rowHash[row] = contentHash;
    s->rowW[row] = (unsigned short)w;
    s->rowH[row] = (unsigned short)h;
    s->nativeW = nativePixelW;
    s->nativeH = nativePixelH;
    /* Stamp the row live NOW, or it is born cold and the next eviction pass
     * frees it before a prim ever samples it — a compose/evict loop, because
     * the want that triggered this compose fires again immediately. The
     * lookup's sample stamp lands on `useRow`, which is row 0 while this row is
     * still empty, so it never reaches the row actually being built. */
    s->rowGen[row]++;
    s->rowTick[row] = g_hiresTick;
    return 0;
}

/* ---- Texture tool swaps (pc_locmarker.c) ----------------------------------
 * A pool row the texture tool draws from a texture of its own: the disc art
 * in place of a replacement, or a picture pasted over it. Named by the TIM it
 * was made for, since a slot is handed to another TIM when the map changes:
 * HiresOverride_ToolSwapRebind follows the name. Nothing here runs while the
 * table is empty. */
#define TOOL_SWAP_MAX 64
typedef struct {
    int      slot, row; /* slot -1: its TIM is not loaded now */
    GLuint   tex;
    int      w, h;
    unsigned serial;
    unsigned gen;       /* the row's upload count when swapped: all that tells a nameless row is still the same art */
    char     name[16];
} ToolSwap;
static ToolSwap g_toolSwaps[TOOL_SWAP_MAX];
static int      g_toolSwapCount = 0;
static unsigned g_toolSwapSerial = 0;

static const ToolSwap* tool_swap_find(int slotId, int row)
{
    int i;

    for (i = 0; i < g_toolSwapCount; i++)
    {
        if (g_toolSwaps[i].slot == slotId && g_toolSwaps[i].row == row)
            return &g_toolSwaps[i];
    }
    return NULL;
}

int HiresOverride_ToolSwapCount(void) { return g_toolSwapCount; }

int HiresOverride_ToolSwapActive(int slotId, int row)
{
    return tool_swap_find(slotId, row) != NULL;
}

/* row -1 with slotId -1: every swap. */
void HiresOverride_ToolSwapClear(int slotId, int row)
{
    int i;

    for (i = g_toolSwapCount - 1; i >= 0; i--)
    {
        if ((slotId < 0 && row < 0) || (g_toolSwaps[i].slot == slotId && g_toolSwaps[i].row == row))
        {
            hires_delete_tex(&g_toolSwaps[i].tex);
            g_toolSwaps[i] = g_toolSwaps[--g_toolSwapCount];
        }
    }
}

int HiresOverride_ToolSwapSet(int slotId, int row, const unsigned char* rgba, int w, int h)
{
    ToolSwap* e = (ToolSwap*)tool_swap_find(slotId, row);
    GLuint    tex = 0;

    if (slotId < 0 || slotId >= HIRES_POOL_SLOT_MAX || row < 0 || row >= HIRES_POOL_MAX_ROWS)
        return -1;
    if (e == NULL && g_toolSwapCount >= TOOL_SWAP_MAX)
        return -1;
    if (upload_rgba_raw(&tex, rgba, w, h, (w == g_poolSlots[slotId].nativeW && h == g_poolSlots[slotId].nativeH)) != 0)
        return -1;
    if (e == NULL)
    {
        e = &g_toolSwaps[g_toolSwapCount++];
        memset(e, 0, sizeof(*e));
    }
    else
    {
        hires_delete_tex(&e->tex);
    }
    e->slot   = slotId;
    e->row    = row;
    e->tex    = tex;
    e->w      = w;
    e->h      = h;
    e->serial = ++g_toolSwapSerial;
    e->gen    = g_poolSlots[slotId].rowGen[row];
    strncpy(e->name, TexPackLazy_SlotName(slotId), sizeof(e->name) - 1);
    return 0;
}

void HiresOverride_ToolSwapRebind(void)
{
    int i, slot;

    for (i = g_toolSwapCount - 1; i >= 0; i--)
    {
        ToolSwap* e = &g_toolSwaps[i];

        if (e->name[0] == '\0')
        {
            if (g_poolSlots[e->slot].rowGen[e->row] != e->gen)
            {
                hires_delete_tex(&e->tex);
                g_toolSwaps[i] = g_toolSwaps[--g_toolSwapCount];
            }
            continue;
        }
        if (e->slot >= 0 && strcmp(TexPackLazy_SlotName(e->slot), e->name) == 0)
            continue;
        e->slot = -1;
        for (slot = 0; slot < HIRES_POOL_SLOT_MAX; slot++)
        {
            if (strcmp(TexPackLazy_SlotName(slot), e->name) == 0)
            {
                e->slot = slot;
                break;
            }
        }
    }
}

/* The slot and the row a pool clut word is served from, as the lookup picks it. */
int HiresOverride_PoolSlotFromClut(int clutWord, int* outSlot, int* outRow)
{
    const int q = ((clutWord >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
    int       slotId, row;

    if (!(clutWord & 0x8000) || q < 0)
        return 0;
    slotId = (q / HIRES_POOL_MAX_ROWS) * 64 + (clutWord & 0x3F);
    row    = q % HIRES_POOL_MAX_ROWS;
    if (slotId >= HIRES_POOL_SLOT_MAX)
        return 0;
    if (g_poolSlots[slotId].glTexture[row] == 0)
        row = 0;
    if (g_poolSlots[slotId].glTexture[row] == 0)
        return 0;
    *outSlot = slotId;
    *outRow  = row;
    return 1;
}

/* What a pool row is drawn from right now, read back as RGBA for the caller
 * to free. NULL where the driver cannot read a texture back (GLES). */
unsigned char* HiresOverride_PoolRowReadRGBA(int slotId, int row, int* outW, int* outH, int* outNativeW, int* outNativeH)
{
    const ToolSwap* sw;
    PoolSlotEntry*  s;
    unsigned char*  rgba;
    GLuint          tex;
    GLint           prev = 0, prevPack = 4, w = 0, h = 0;

    if (slotId < 0 || slotId >= HIRES_POOL_SLOT_MAX || row < 0 || row >= HIRES_POOL_MAX_ROWS)
        return NULL;
    s   = &g_poolSlots[slotId];
    sw  = tool_swap_find(slotId, row);
    tex = sw ? sw->tex : s->glTexture[row];
    if (tex == 0 || glad_glGetTexImage == NULL)
        return NULL;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prevPack);
    glBindTexture(GL_TEXTURE_2D, tex);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
    rgba = (w > 0 && h > 0) ? (unsigned char*)malloc((size_t)w * (size_t)h * 4) : NULL;
    if (rgba != NULL)
    {
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glPixelStorei(GL_PACK_ALIGNMENT, prevPack);
    }
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev);
    *outW       = w;
    *outH       = h;
    *outNativeW = s->nativeW;
    *outNativeH = s->nativeH;
    return rgba;
}

int HiresOverride_PoolSlotPeek(int clutWord, unsigned* outGlTexture, int* outNativeW, int* outNativeH,
                               unsigned* outStamp)
{
    const int q = ((clutWord >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
    const PoolSlotEntry* s;
    int       slotId, row;

    if (!(clutWord & 0x8000) || q < 0)
    {
        return 0;
    }
    slotId = (q / HIRES_POOL_MAX_ROWS) * 64 + (clutWord & 0x3F);
    row    = q % HIRES_POOL_MAX_ROWS;
    if (slotId >= HIRES_POOL_SLOT_MAX)
    {
        return 0;
    }
    s = &g_poolSlots[slotId];
    if (s->glTexture[row] == 0)
    {
        row = 0;
    }
    if (s->glTexture[row] == 0 || s->nativeW <= 0 || s->nativeH <= 0)
    {
        return 0;
    }
    *outGlTexture = (unsigned)s->glTexture[row];
    *outNativeW   = s->nativeW;
    *outNativeH   = s->nativeH;
    *outStamp     = s->rowGen[row];
    if (g_toolSwapCount > 0)
    {
        const ToolSwap* sw = tool_swap_find(slotId, row);

        if (sw != NULL)
        {
            *outGlTexture = (unsigned)sw->tex;
            *outStamp     = 0x80000000u | sw->serial;
        }
    }
    return 1;
}

/* The piece set the renderer would consult for this texture word, or -1. */
int HiresOverride_PoolSlotPieceSet(int clutWord)
{
    const int q = ((clutWord >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
    int       slotId;

    if (!(clutWord & 0x8000) || q < 0)
    {
        return -1;
    }
    slotId = (q / HIRES_POOL_MAX_ROWS) * 64 + (clutWord & 0x3F);
    if (slotId >= HIRES_POOL_SLOT_MAX || g_slotPieceSet[slotId] == 0)
    {
        return -1;
    }
    if (g_toolSwapCount > 0)
    {
        int row = q % HIRES_POOL_MAX_ROWS;

        if (g_poolSlots[slotId].glTexture[row] == 0)
        {
            row = 0;
        }
        if (tool_swap_find(slotId, row) != NULL)
        {
            return -1;
        }
    }
    return PIECE_REF((int)g_slotPieceSet[slotId] - 1, slotId, q % HIRES_POOL_MAX_ROWS);
}

int HiresOverride_PoolSlotRegisterRGBA(int slotId, int row,
                                       const unsigned char* rgba, int w, int h,
                                       int nativePixelW, int nativePixelH)
{
    return HiresOverride_PoolSlotRegisterRGBAKeyed(slotId, row, rgba, w, h,
                                                   nativePixelW, nativePixelH, 0);
}

/* Pack .dds twin of PoolSlotRegisterRGBAKeyed: upload the BC7 blocks straight to
 * this slot row (no RGBA expansion, 4x cheaper VRAM). Same redundant-upload skip
 * and budget bookkeeping; the budget is charged at BC7's 1 byte/texel (quarter
 * width) like the loose-.dds path in PoolSlotRegister. */
int HiresOverride_PoolSlotRegisterDdsKeyed(int slotId, int row,
                                           const unsigned char* ddsBytes, size_t ddsSize,
                                           int nativePixelW, int nativePixelH,
                                           unsigned long long contentHash)
{
    s_DdsBptc      probe;
    int            w, h;
    PoolSlotEntry* s;

    if (!g_initialized) HiresOverride_Init();
    if (slotId < 0 || slotId >= HIRES_POOL_SLOT_MAX ||
        row < 0 || row >= HIRES_POOL_MAX_ROWS)
    {
        SH_DBG("[POOLTEX] slot %d row %d out of range (DDS)", slotId, row);
        return -1;
    }
    if (!Dds_ParseBptc(ddsBytes, (int)ddsSize, &probe)) return -1;
    w = probe.width;
    h = probe.height;

    s = &g_poolSlots[slotId];
    if (contentHash != 0 && s->rowHash[row] == contentHash && s->glTexture[row] != 0 &&
        s->rowW[row] == (unsigned short)w && s->rowH[row] == (unsigned short)h)
    {
        s->nativeW = nativePixelW;
        s->nativeH = nativePixelH;
        return 0;
    }

    /* No BPTC on this GPU: expand on the CPU and register through the RGBA
     * twin, which charges the budget at the RGBA rate the texture really
     * costs. After the skip above, so a redundant re-register never decodes.
     * The decoded size is mip 0's, the same w/h the skip compares next time. */
    if (!Dds_BptcSupported())
    {
        int            dw = 0, dh = 0, rc;
        unsigned char* rgba = Dds_DecodeRgba(ddsBytes, (int)ddsSize, &dw, &dh);

        if (rgba == NULL) return -1;
        rc = HiresOverride_PoolSlotRegisterRGBAKeyed(slotId, row, rgba, dw, dh,
                                                     nativePixelW, nativePixelH,
                                                     contentHash);
        free(rgba);
        return rc;
    }

    /* Sampling must not depend on the pack's FORMAT: upload_rgba derives
     * `nearest` from native-vs-upscaled and additionally honours the font
     * atlas's force-nearest, so the .dds twin has to do both or the same
     * texture renders differently once converted (a font TIM shipped as .dds
     * came back bilinear+mipmapped, re-opening the gutterless-cell ghost text
     * a3e7973cf fixed for .png). */
    pool_layer_drop(s, row);
    if (Dds_UploadBptc(&s->glTexture[row], ddsBytes, (int)ddsSize,
                       s_forceNearestUpload ||
                       (w == nativePixelW && h == nativePixelH)) != 0)
    {
        s->rowHash[row] = 0;
        /* The uploader zeroes the name when it drops a half-made texture; that
         * row's charge is then dead weight on the budget, which is consulted
         * most often precisely when uploads are failing. Credit it back. (An
         * argument-validation reject leaves the name intact, so it stays
         * charged - correctly, the texture is still live.) */
        if (s->glTexture[row] == 0)
        {
            pack_credit(&s->rowPackBytes[row]);
        }
        return -1;
    }
    pack_charge(&s->rowPackBytes[row], (w + 3) / 4, h);
    s->rowHash[row] = contentHash;
    s->rowW[row] = (unsigned short)w;
    s->rowH[row] = (unsigned short)h;
    s->nativeW = nativePixelW;
    s->nativeH = nativePixelH;
    s->rowGen[row]++;
    s->rowTick[row] = g_hiresTick; /* see the RGBA twin */
    return 0;
}

static HiresEntry* find_keyed(int vramX, int vramY, int vramW, int vramH,
                              int clutX, int clutY, int bitDepth)
{
    int i;

    for (i = 0; i < g_numEntries; i++)
    {
        HiresEntry* c = &g_entries[i];
        if (c->vramX == vramX && c->vramY == vramY &&
            c->vramW == vramW && c->vramH == vramH &&
            c->clutX == clutX && c->clutY == clutY &&
            c->originalBitDepth == bitDepth)
        {
            return c;
        }
    }
    return NULL;
}

int HiresOverride_PinVramRect(int vramX, int vramY, int vramW, int vramH,
                              int clutX, int clutY, int bitDepth, int pin)
{
    HiresEntry* e = find_keyed(vramX, vramY, vramW, vramH, clutX, clutY, bitDepth);

    if (e == NULL)
        return -1;
    e->pinned = pin ? 1 : 0;
    return 0;
}

int HiresOverride_DropVramRect(int vramX, int vramY, int vramW, int vramH,
                               int clutX, int clutY, int bitDepth)
{
    HiresEntry* e = find_keyed(vramX, vramY, vramW, vramH, clutX, clutY, bitDepth);

    if (e == NULL)
        return -1;
    if (e->glTexture != 0)
    {
        hires_delete_tex(&e->glTexture);
    }
    pack_credit(&e->packBytes);
    *e = g_entries[--g_numEntries];
    g_hiresEntriesGen++;
    return 0;
}

int HiresOverride_RegisterRGBAKeyed(const char* label,
                                    const unsigned char* rgba, int w, int h,
                                    int targetVramX, int targetVramY,
                                    int targetVramW, int targetVramH,
                                    int targetClutX, int targetClutY,
                                    int originalBitDepth,
                                    unsigned long long contentHash)
{
    HiresEntry* e;

    if (!g_initialized) HiresOverride_Init();

    /* Replace-in-place on an identical key: the same VRAM rect gets
     * re-uploaded whenever the game reloads that TIM (room transitions),
     * and content-hashed pack composites can change with it. */
    e = find_keyed(targetVramX, targetVramY, targetVramW, targetVramH,
                   targetClutX, targetClutY, originalBitDepth);

    /* Redundant re-upload skip (see the pool-slot registrar): a found entry
     * whose content is byte-identical (same hash + dims + a live texture) is
     * already correct. The same VRAM rect re-uploads every room reload; skip
     * the glTexImage2D churn that stutters and fragments VRAM. */
    if (e != NULL && contentHash != 0 && e->contentHash == contentHash &&
        e->glTexture != 0 && e->hiresW == w && e->hiresH == h)
    {
        return 0;
    }

    if (e == NULL)
    {
        if (g_numEntries >= MAX_HIRES_OVERRIDES)
        {
            SH_DBG("[HIRES] table full, ignoring %s", label);
            return -1;
        }
        e = &g_entries[g_numEntries];
        e->glTexture = 0;
        e->contentHash = 0;
        /* A recycled table index can still carry the previous entry's charge;
         * zero it before any failure path below credits it. */
        e->packBytes = 0;
        e->pinned = 0;
    }

    if (upload_rgba(&e->glTexture, rgba, w, h, 0) != 0)
    {
        e->contentHash = 0;
        if (e->glTexture == 0)
        {
            pack_credit(&e->packBytes);
        }
        return -1;
    }
    if (e == &g_entries[g_numEntries])
    {
        e->packBytes = 0;
        g_numEntries++;
    }
    pack_charge(&e->packBytes, w, h);
    e->contentHash = contentHash;
    /* Stamp it live NOW. Leaving tick at 0 makes a just-registered entry look
     * maximally cold to the evictor, which would free it before a single prim
     * ever sampled it. */
    e->tick = g_hiresTick;
    g_hiresEntriesGen++;

    e->vramX = targetVramX;
    e->vramY = targetVramY;
    e->vramW = targetVramW;
    e->vramH = targetVramH;
    e->clutX = targetClutX;
    e->clutY = targetClutY;
    e->originalBitDepth = originalBitDepth;
    e->hiresW = w;
    e->hiresH = h;
    e->sourceBitDepth = 32;

    static int s_rgbaLog = 0;
    if (s_rgbaLog < 256)
    {
        SH_DBG("[HIRES] registered %s (RGBA %dx%d): vram=(%d,%d %dx%d cells, %dbpp) clut=(%d,%d) tex=%u",
               label, w, h, targetVramX, targetVramY, targetVramW, targetVramH,
               originalBitDepth, targetClutX, targetClutY, (unsigned)e->glTexture);
        s_rgbaLog++;
    }
    return 0;
}

/* Pack .dds twin of RegisterRGBAKeyed: a whole-upload BC7 pack entry uploaded to
 * a VRAM-rect override without RGBA expansion. Same find-in-place + redundant
 * skip; dims come from the DDS header, budget charged at BC7's 1 byte/texel. */
int HiresOverride_RegisterDdsKeyed(const char* label,
                                   const unsigned char* ddsBytes, size_t ddsSize,
                                   int targetVramX, int targetVramY,
                                   int targetVramW, int targetVramH,
                                   int targetClutX, int targetClutY,
                                   int originalBitDepth,
                                   unsigned long long contentHash)
{
    s_DdsBptc   probe;
    int         w, h, i;
    HiresEntry* e = NULL;

    if (!g_initialized) HiresOverride_Init();
    if (!Dds_ParseBptc(ddsBytes, (int)ddsSize, &probe)) return -1;
    w = probe.width;
    h = probe.height;

    for (i = 0; i < g_numEntries; i++)
    {
        HiresEntry* c = &g_entries[i];
        if (c->vramX == targetVramX && c->vramY == targetVramY &&
            c->vramW == targetVramW && c->vramH == targetVramH &&
            c->clutX == targetClutX && c->clutY == targetClutY &&
            c->originalBitDepth == originalBitDepth)
        {
            e = c;
            break;
        }
    }

    if (e != NULL && contentHash != 0 && e->contentHash == contentHash &&
        e->glTexture != 0 && e->hiresW == w && e->hiresH == h)
    {
        return 0;
    }

    /* No BPTC: the same CPU fallback as the pool twin. Before an entry is
     * claimed here, because the RGBA twin finds or claims its own. */
    if (!Dds_BptcSupported())
    {
        int            dw = 0, dh = 0, rc;
        unsigned char* rgba = Dds_DecodeRgba(ddsBytes, (int)ddsSize, &dw, &dh);

        if (rgba == NULL) return -1;
        rc = HiresOverride_RegisterRGBAKeyed(label, rgba, dw, dh,
                                             targetVramX, targetVramY,
                                             targetVramW, targetVramH,
                                             targetClutX, targetClutY,
                                             originalBitDepth, contentHash);
        free(rgba);
        return rc;
    }

    if (e == NULL)
    {
        if (g_numEntries >= MAX_HIRES_OVERRIDES)
        {
            SH_DBG("[HIRES] table full, ignoring %s", label);
            return -1;
        }
        e = &g_entries[g_numEntries];
        e->glTexture = 0;
        e->contentHash = 0;
        /* A recycled table index can still carry the previous entry's charge;
         * zero it before any failure path below credits it. */
        e->packBytes = 0;
        e->pinned = 0;
    }

    /* RGBA twin passes 0 here and upload_rgba ORs the font force-nearest in
     * itself; replicate that so format never changes sampling. */
    if (Dds_UploadBptc(&e->glTexture, ddsBytes, (int)ddsSize, s_forceNearestUpload) != 0)
    {
        e->contentHash = 0;
        if (e->glTexture == 0)
        {
            pack_credit(&e->packBytes);
        }
        return -1;
    }
    if (e == &g_entries[g_numEntries])
    {
        e->packBytes = 0;
        g_numEntries++;
    }
    pack_charge(&e->packBytes, (w + 3) / 4, h);
    e->contentHash = contentHash;
    e->tick = g_hiresTick; /* see the RGBA twin */
    g_hiresEntriesGen++;

    e->vramX = targetVramX;
    e->vramY = targetVramY;
    e->vramW = targetVramW;
    e->vramH = targetVramH;
    e->clutX = targetClutX;
    e->clutY = targetClutY;
    e->originalBitDepth = originalBitDepth;
    e->hiresW = w;
    e->hiresH = h;
    e->sourceBitDepth = 32; /* the override shader samples BC7 as RGBA */
    return 0;
}

int HiresOverride_RegisterRGBA(const char* label,
                               const unsigned char* rgba, int w, int h,
                               int targetVramX, int targetVramY,
                               int targetVramW, int targetVramH,
                               int targetClutX, int targetClutY,
                               int originalBitDepth)
{
    return HiresOverride_RegisterRGBAKeyed(label, rgba, w, h, targetVramX, targetVramY,
                                           targetVramW, targetVramH, targetClutX, targetClutY,
                                           originalBitDepth, 0);
}

/* Content hash of a loose file's bytes, so a re-registration of the same file
 * at the same key can keep the texture it already made: the paper map's
 * 3200x4800 PNG was decoded again on every open (220-330 ms each). */
static unsigned long long loose_hash(const unsigned char* data, unsigned int size)
{
    unsigned long long h = 1469598103934665603ULL ^ (unsigned long long)size;
    unsigned int       i = 0;

    for (; i + 8 <= size; i += 8)
    {
        unsigned long long v;
        memcpy(&v, data + i, 8);
        h = (h ^ v) * 1099511628211ULL;
    }
    for (; i < size; i++)
        h = (h ^ data[i]) * 1099511628211ULL;
    return h ? h : 1;
}

static int loose_cached(int vx, int vy, int vw, int vh, int cx, int cy, int bpp, unsigned long long hash)
{
    const HiresEntry* e = find_keyed(vx, vy, vw, vh, cx, cy, bpp);

    return e != NULL && e->glTexture != 0 && e->contentHash == hash;
}

/* A loose per-row PNG/TIM overlays ONE palette row on top of the disc-decoded
 * base slot: decode row 0 of the replacement and hand it to the existing
 * per-row uploader. The replacement carries one palette, so its own row 0 is
 * the image; `row` is which slot row it lands on. */
int HiresOverride_PoolSlotLoosePngRow(int slotId, int row,
                                      const unsigned char* data, unsigned int size,
                                      int nativePixelW, int nativePixelH)
{
    unsigned char* rgba = NULL;
    int w = 0, h = 0, bpp = 0, rc;

    if (decode_to_rgba("loose pool row", data, size, &rgba, &w, &h, &bpp, 0, NULL) != 0)
    {
        return -1;
    }
    rc = HiresOverride_PoolSlotRegisterRGBA(slotId, row, rgba, w, h, nativePixelW, nativePixelH);
    free(rgba);
    return rc;
}

int HiresOverride_RegisterLoosePngRow(const char* label,
                                      const unsigned char* data, unsigned int size,
                                      int targetVramX, int targetVramY,
                                      int targetVramW, int targetVramH,
                                      int targetClutX, int targetClutY,
                                      int originalBitDepth)
{
    unsigned char*     rgba = NULL;
    int                w = 0, h = 0, bpp = 0, rc;
    unsigned long long hash = loose_hash(data, size);

    if (loose_cached(targetVramX, targetVramY, targetVramW, targetVramH, targetClutX, targetClutY,
                     originalBitDepth, hash))
        return 0;
    if (decode_to_rgba(label, data, size, &rgba, &w, &h, &bpp, 0, NULL) != 0)
    {
        return -1;
    }
    rc = HiresOverride_RegisterRGBAKeyed(label, rgba, w, h,
                                         targetVramX, targetVramY, targetVramW, targetVramH,
                                         targetClutX, targetClutY, originalBitDepth, hash);
    free(rgba);
    return rc;
}

int HiresOverride_RegisterLoosePngAllRows(const char* label,
                                          const unsigned char* data, unsigned int size,
                                          int targetVramX, int targetVramY,
                                          int targetVramW, int targetVramH,
                                          int targetClutX, int targetClutY,
                                          int rows, int originalBitDepth)
{
    unsigned char* rgba = NULL;
    int w = 0, h = 0, bpp = 0, r, ok = 0;

    /* BC7 .dds whole-image replacement on the VRAM-rect path (regular/map/HUD
     * textures — the pool/chara path already detects .dds in PoolSlotRegister).
     * Upload the compressed file at each palette row's clut cell, like the RGBA
     * loop below, so any palette a prim selects samples it.
     *
     * Only where the GPU has BPTC; otherwise decode_to_rgba below expands the
     * file once and every row takes the RGBA registration. (The keyed twin
     * would also fall back, but per row, decoding the same file each time.) */
    if (Dds_BptcSupported())
    {
        s_DdsBptc probe;
        if (Dds_ParseBptc(data, (int)size, &probe))
        {
            if (rows < 1) rows = 1;
            for (r = 0; r < rows; r++)
            {
                if (HiresOverride_RegisterDdsKeyed(label, data, (size_t)size,
                        targetVramX, targetVramY, targetVramW, targetVramH,
                        targetClutX, targetClutY + r, originalBitDepth, 0) == 0)
                    ok++;
                if (targetClutX < 0 || targetClutY < 0) break;
            }
            return (ok > 0) ? 0 : -1;
        }
    }

    {
        unsigned long long hash   = loose_hash(data, size);
        int                cached = 1;

        if (rows < 1) rows = 1;
        for (r = 0; r < rows && cached; r++)
        {
            cached = loose_cached(targetVramX, targetVramY, targetVramW, targetVramH, targetClutX,
                                  targetClutY + r, originalBitDepth, hash);
            if (targetClutX < 0 || targetClutY < 0) break;
        }
        if (cached)
            return 0;

        if (decode_to_rgba(label, data, size, &rgba, &w, &h, &bpp, 0, NULL) != 0)
        {
            return -1;
        }
    for (r = 0; r < rows; r++)
    {
        /* Register the same image at each palette row's clut cell so every
         * palette a prim selects maps to it. No CLUT (16bpp / clut < 0) means
         * one palette-less entry — register once. */
        if (HiresOverride_RegisterRGBAKeyed(label, rgba, w, h,
                                            targetVramX, targetVramY, targetVramW, targetVramH,
                                            targetClutX, targetClutY + r, originalBitDepth, hash) == 0)
        {
            ok++;
        }
        if (targetClutX < 0 || targetClutY < 0) break;
    }
    }
    free(rgba);
    return (ok > 0) ? 0 : -1;
}

void HiresOverride_PoolSlotsReset(void)
{
    int i, r, live = 0;
    /* Same range as the loop below, and the map-init signal that arms the lazy
     * composer's post-load burst budget: a retained source outliving its slot
     * would compose the OLD map's art into the new occupant. */
    TexPackLazy_MapReset();
    /* Chara-pool slots (>= HIRES_POOL_CHARA_SLOT_BASE, incl. their row-spill
     * aliases) persist across map loads — pc_chara_pool.c loads each chara
     * TIM exactly once and re-registers only on a region file-idx change. */
    for (i = 0; i < HIRES_POOL_CHARA_SLOT_BASE; i++)
    {
        for (r = 0; r < HIRES_POOL_MAX_ROWS; r++)
        {
            if (g_poolSlots[i].glTexture[r] != 0)
            {
                hires_delete_tex(&g_poolSlots[i].glTexture[r]);
                g_poolSlots[i].glTexture[r] = 0;
                if (r == 0) live++;
            }
            pool_layer_drop(&g_poolSlots[i], r);
            pack_credit(&g_poolSlots[i].rowPackBytes[r]);
        }
        autorows_free(i);
        g_poolSlots[i].nativeW = 0;
        g_poolSlots[i].nativeH = 0;
    }
    if (live > 0)
    {
        SH_DBG("[POOLTEX] reset (%d slots freed)", live);
    }
}

/* Free one chara-pool slot AND its row-spill aliases (slot+64, slot+128, ...)
 * so a region-swapped chara TIM (JPN GreyChild<->Mumbler) can re-register. */
void HiresOverride_CharaPoolSlotReset(int slotId)
{
    int a, r;
    if (slotId < HIRES_POOL_CHARA_SLOT_BASE || slotId >= HIRES_POOL_SLOT_MAX)
    {
        return;
    }
    for (a = slotId; a < HIRES_POOL_SLOT_MAX; a += 64)
    {
        /* Row-spill aliases never carry a source of their own (only base slots
         * do, and the pool pack path caps at HIRES_POOL_MAX_ROWS), but dropping
         * the whole chain keeps this symmetric with the reset above. */
        TexPackLazy_DropSlot(a);
        for (r = 0; r < HIRES_POOL_MAX_ROWS; r++)
        {
            if (g_poolSlots[a].glTexture[r] != 0)
            {
                hires_delete_tex(&g_poolSlots[a].glTexture[r]);
                g_poolSlots[a].glTexture[r] = 0;
            }
            pool_layer_drop(&g_poolSlots[a], r);
            pack_credit(&g_poolSlots[a].rowPackBytes[r]);
        }
        autorows_free(a);
        g_poolSlots[a].nativeW = 0;
        g_poolSlots[a].nativeH = 0;
    }
}

void HiresOverride_InvalidateVramRect(int x, int y, int w, int h)
{
    int i = 0;
    while (i < g_numEntries)
    {
        HiresEntry* e = &g_entries[i];
        int clutW;

        /* Its VRAM home was never its content (see HiresEntry.pinned). */
        if (e->pinned)
        {
            i++;
            continue;
        }
        /* Pixel-rect overlap, or the upload stomping the entry's CLUT
         * cells (16 entries at 4bpp, 256 at 8bpp). Either way the entry no
         * longer reflects what a prim keyed to it samples. */
        clutW = (e->originalBitDepth == 8) ? 256 : 16;
        int hitPixels = e->vramX < x + w && e->vramX + e->vramW > x &&
                        e->vramY < y + h && e->vramY + e->vramH > y;
        int hitClut = e->clutX >= 0 &&
                      e->clutX < x + w && e->clutX + clutW > x &&
                      e->clutY < y + h && e->clutY + 1 > y;
        if (hitPixels || hitClut)
        {
            static int s_invalLog = 0;
            if (s_invalLog < 64)
            {
                SH_DBG("[HIRES] invalidated stale entry vram=(%d,%d %dx%d) clut=(%d,%d) — VRAM rewritten at (%d,%d %dx%d)",
                       e->vramX, e->vramY, e->vramW, e->vramH, e->clutX, e->clutY, x, y, w, h);
                s_invalLog++;
            }
            if (e->glTexture != 0)
            {
                hires_delete_tex(&e->glTexture);
            }
            pack_credit(&e->packBytes);
            g_entries[i] = g_entries[--g_numEntries];
            g_hiresEntriesGen++;
            continue;
        }
        i++;
    }
}

unsigned int HiresOverride_LookupByTpageClut(int tpage, int clut,
                                              int* outNativePixelW,
                                              int* outNativePixelH,
                                              int* outOffsetX,
                                              int* outOffsetY,
                                              int* outHiresW,
                                              int* outHiresH)
{
    /* Virtual pool slot: clut bit 15 set; slot id split across the clut X
     * bits + 16-row-spaced Y groups, row = the prim's baked +64*row palette
     * delta (see hires_override.h). Rows the TIM didn't ship fall back to
     * row 0. */
    if (clut & 0x8000)
    {
        /* Virtual pool slots only ever key 4/8bpp CLUT TIMs. A 16bpp (tp>=2)
         * tpage cannot legitimately address one: PSX hardware ignores `clut`
         * in 16bpp mode, so framebuffer-sampling prims (cutscene ghosting
         * overlays) ship uninitialized clut bytes. Honoring such a garbage key
         * hijacked a live pool texture = rainbow bar in cutscenes. */
        if (((tpage >> 7) & 0x3) >= 2)
        {
            static int s_fbClutLogged = 0;
            if (s_fbClutLogged < 8)
            {
                SH_DBG("[HIRES] ignored virtual clut 0x%04X on 16bpp tpage 0x%X (framebuffer prim)",
                       clut, tpage);
                s_fbClutLogged++;
            }
            return 0;
        }

        int q = ((clut >> 6) & 0x3FF) - HIRES_POOL_CLUT_ROW_BASE;
        if (q >= 0)
        {
            int slotId = (q / HIRES_POOL_MAX_ROWS) * 64 + (clut & 0x3F);
            int row    = q % HIRES_POOL_MAX_ROWS;
            if (slotId < HIRES_POOL_SLOT_MAX)
            {
                PoolSlotEntry* s      = &g_poolSlots[slotId];
                int            useRow = (s->glTexture[row] != 0) ? row : 0;
                GLuint         tex    = s->glTexture[useRow];
                /* Demand signal for the on-demand pack composer: this exact
                 * (slot, row) is being drawn, so it is worth the compose the
                 * loader no longer pays up front. Keyed on `row`, NOT `useRow` -
                 * the row a prim ASKED for is what should get the HD art even
                 * while it falls back to row 0, and keying on useRow would pin
                 * such a row to the fallback forever. Placed before the spill
                 * loop below, which rewrites slotId. */
                TexPackLazy_NoteWanted(slotId, row);
                g_PsxPoolRowDeltaOut = (g_autoRows[slotId] != NULL && tex != 0) ? autorows_tex(slotId, row) : 0;
                /* Chara-range row spill (base+64k): when the alias slot is
                 * empty — a single-palette loose/PNG replacement registered
                 * only rows 0..15 of a >16-row TIM — fall back to the chara
                 * BASE slot's row 0 so those prims keep the documented row-0
                 * behavior instead of being dropped. */
                while (tex == 0 && slotId >= HIRES_POOL_CHARA_SLOT_BASE + 64)
                {
                    slotId -= 64;
                    s      = &g_poolSlots[slotId];
                    useRow = 0;
                    tex    = s->glTexture[0];
                }
                if (tex != 0)
                {
                    /* LRU key: this row is being SAMPLED right now. Stamped on
                     * the row actually served (useRow), which is the one whose
                     * texture eviction would delete. */
                    s->rowTick[useRow] = g_hiresTick;
                    /* Not with full town rendering: with rows in the array,
                     * distant signs and props drew dark and unfogged at the
                     * edge of the fog. There a row draws from its own texture,
                     * as it did before the array. */
                    g_PsxPoolLayerOut = (s->layer[useRow] != 0 && !Pc_WholeMapEnabled()) ? (int)s->layer[useRow] - 1 : -1;
                    if (outNativePixelW) *outNativePixelW = s->nativeW;
                    if (outNativePixelH) *outNativePixelH = s->nativeH;
                    if (outOffsetX)      *outOffsetX      = 0;
                    if (outOffsetY)      *outOffsetY      = 0;
                    if (outHiresW)       *outHiresW       = s->rowW[useRow];
                    if (outHiresH)       *outHiresH       = s->rowH[useRow];
                    g_PsxPoolPieceSetOut = (g_slotPieceSet[slotId] != 0)
                                               ? PIECE_REF((int)g_slotPieceSet[slotId] - 1, slotId, row)
                                               : -1;
                    if (g_toolSwapCount > 0)
                    {
                        const ToolSwap* sw = tool_swap_find(slotId, useRow);

                        if (sw != NULL)
                        {
                            g_PsxPoolLayerOut    = -1;
                            g_PsxPoolPieceSetOut = -1;
                            g_PsxPoolRowDeltaOut = 0;
                            if (outHiresW) *outHiresW = sw->w;
                            if (outHiresH) *outHiresH = sw->h;
                            return (unsigned int)sw->tex;
                        }
                    }
                    return (unsigned int)tex;
                }
            }
        }
        return 0;
    }

    /* Same 16bpp reasoning as the virtual-pool guard above, for the REGULAR
     * entry path: PSX ignores `clut` in 16bpp mode, so the framebuffer-sampling
     * cutscene overlays (map4_s01 Lisa et al) ship uninitialized clut bytes and
     * address the display buffers, which live in the left 320 VRAM columns.
     * The entry loop keys on the tpage window + bit depth, so a 16bpp override
     * registered anywhere in that band could be hijacked by those prims and
     * drawn as a big textured rect -- the rainbow block users still saw after
     * the pool path was guarded. Real 16bpp game textures sit far right in VRAM
     * (x>=512 in every session log), so this cannot cost a legitimate override. */
    if (((tpage >> 7) & 0x3) >= 2 && ((tpage & 0xF) * 64) < 320)
    {
        static int s_fbTpageLogged = 0;
        if (s_fbTpageLogged < 8)
        {
            SH_DBG("[HIRES] ignored 16bpp tpage 0x%X clut 0x%04X in the framebuffer band (feedback prim)",
                   tpage, clut);
            s_fbTpageLogged++;
        }
        return 0;
    }

    if (g_numEntries == 0) return 0;

    int tpx = (tpage & 0xF) * 64;
    int tpy = ((tpage >> 4) & 1) * 256;
    int tpFmt = (tpage >> 7) & 0x3;
    int bd = (tpFmt == 0) ? 4 : (tpFmt == 1) ? 8 : (tpFmt == 2) ? 16 : 0;
    int cx = (clut & 0x3F) * 16;
    int cy = (clut >> 6) & 0x1FF;

    /* A tpage samples pageCellW cells right / 256 rows down from its origin;
     * an entry matches when that window INTERSECTS its rect (origin-inside
     * is not enough: the second half-page pool slot starts 32 cells past its
     * page origin, and non-page-aligned TIMs hang left of the page a prim
     * addresses them through). The clut requirement disambiguates entries
     * sharing a page; offsets may come out negative — prim UVs inside the
     * TIM keep the final coordinate non-negative. */
    int pageCellW = (bd == 4) ? 64 : (bd == 8) ? 128 : 256;

    /* The scan below depends only on (tpage, clut) and the entry table, and a
     * pack-heavy frame repeats the same few keys for thousands of prims while
     * each miss walks every entry. */
    int hit;
    {
        static struct { unsigned key; unsigned gen; int idx; } s_memo[256];
        const unsigned key = ((unsigned)(tpage & 0xFFFF) << 16) | (unsigned)(clut & 0xFFFF);
        const unsigned m   = (key * 2654435761u) >> 24;

        if (s_memo[m].gen == g_hiresEntriesGen && s_memo[m].key == key)
            hit = s_memo[m].idx;
        else
        {
            hit = -1;
            for (int i = 0; i < g_numEntries; i++)
            {
                HiresEntry* e = &g_entries[i];
                if (e->originalBitDepth != bd) continue;
                if (tpx >= e->vramX + e->vramW || tpx + pageCellW <= e->vramX) continue;
                if (tpy >= e->vramY + e->vramH || tpy + 256 <= e->vramY) continue;
                if (e->clutX >= 0)
                {
                    if (cx != e->clutX || cy != e->clutY) continue;
                }
                hit = i;
                break;
            }
            s_memo[m].key = key;
            s_memo[m].gen = g_hiresEntriesGen;
            s_memo[m].idx = hit;
        }
    }

    if (hit >= 0)
    {
        HiresEntry* e = &g_entries[hit];
        {
            /* vramX/W are in 16-bit VRAM cells; texels per cell depends on
             * the bit depth. The offset is where this prim's tpage origin
             * sits relative to the replaced TIM, in native texels — prim UVs
             * restart at each tpage, so chunks past the first need it. */
            int pixelsPerCell;
            switch (bd) {
                case 4:  pixelsPerCell = 4; break;
                case 8:  pixelsPerCell = 2; break;
                default: pixelsPerCell = 1; break;
            }
            if (outNativePixelW) *outNativePixelW = e->vramW * pixelsPerCell;
            if (outNativePixelH) *outNativePixelH = e->vramH;
            if (outOffsetX)      *outOffsetX      = (tpx - e->vramX) * pixelsPerCell;
            if (outOffsetY)      *outOffsetY      = tpy - e->vramY;
            if (outHiresW)       *outHiresW       = e->hiresW;
            if (outHiresH)       *outHiresH       = e->hiresH;
        }
        e->tick = g_hiresTick; /* LRU key: sampled now */
        return (unsigned int)e->glTexture;
    }
    return 0;
}

void HiresOverride_LogStats(void)
{
    SH_DBG("[HIRES] %d active overrides", g_numEntries);
    for (int i = 0; i < g_numEntries; i++)
    {
        HiresEntry* e = &g_entries[i];
        SH_DBG("  [%d] vram=(%d,%d %dx%d %dbpp) clut=(%d,%d) hires=%dx%d tex=%u",
               i, e->vramX, e->vramY, e->vramW, e->vramH,
               e->originalBitDepth, e->clutX, e->clutY,
               e->hiresW, e->hiresH, (unsigned)e->glTexture);
    }
}

/* ---- PBR companions of loose replacements ---------------------------------
 * A loose replacement "X.png" may ship "X_n.png" (tangent-space normal map,
 * OpenGL convention: green up) and "X_orm.png" (R occlusion, G roughness,
 * B metal). They are read while the colour image registers (between
 * HiresOverride_PbrBegin and HiresOverride_PbrEnd) and follow every GL texture
 * that registration uploads; the renderer asks for them by that texture.
 * With no companion anywhere the table stays empty and the lookup returns at
 * once, so nothing changes for anyone without them. */
#define PBR_TABLE 1024
typedef struct { GLuint color, nrm, orm; int height; } PbrLink;
static PbrLink s_pbr[PBR_TABLE];
static int     s_pbrCount = 0;

static struct
{
    int            active;
    unsigned char* rgba[2];
    int            w[2], h[2];
    GLuint         tex[2];
    int            height; /* the normal map's alpha carries a height map */
} s_pbrPending;

extern FILE* Pc_LooseFOpen(const char* path, const char* mode);

/* A path under this prefix names a file of the port's own set (hires.dat)
 * instead of one on disk; the rest is its name there. */
#define BUILTIN_PREFIX "builtin:"

static unsigned char* pbr_read(const char* path, int* w, int* h)
{
    FILE*          f;
    long           sz;
    unsigned char* buf;
    unsigned char* rgba = NULL;
    int            comp = 0;

    if (strncmp(path, BUILTIN_PREFIX, sizeof(BUILTIN_PREFIX) - 1) == 0)
    {
        sz  = 0;
        buf = PcBuiltinHires_Read(path + sizeof(BUILTIN_PREFIX) - 1, &sz);
        if (buf != NULL)
            rgba = stbi_load_from_memory(buf, (int)sz, w, h, &comp, 4);
        free(buf);
        return rgba;
    }
    f = Pc_LooseFOpen(path, "rb");
    if (f == NULL)
        return NULL;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (sz > 0 && sz < 64 * 1024 * 1024) ? (unsigned char*)malloc((size_t)sz) : NULL;
    if (buf != NULL && fread(buf, 1, (size_t)sz, f) == (size_t)sz)
        rgba = stbi_load_from_memory(buf, (int)sz, w, h, &comp, 4);
    free(buf);
    fclose(f);
    if (rgba == NULL)
        SH_DBG("[PBR] %s: unreadable", path);
    return rgba;
}

static int pbr_slot(GLuint color)
{
    int i = (int)((color * 2654435761u) % PBR_TABLE), n;
    for (n = 0; n < PBR_TABLE; n++, i = (i + 1) % PBR_TABLE)
        if (s_pbr[i].color == color || s_pbr[i].color == 0)
            return i;
    return -1;
}

static int pbr_shared(GLuint t)
{
    int i;
    for (i = 0; i < PBR_TABLE; i++)
        if (s_pbr[i].color != 0 && (s_pbr[i].nrm == t || s_pbr[i].orm == t))
            return 1;
    return 0;
}

/* Removes color's link, re-seating the probe run after it, and frees a map
 * nothing else uses (one image's maps are shared by all its palette rows). */
static void pbr_drop(GLuint color)
{
    int    i, j;
    GLuint t[2];

    if (s_pbrCount == 0 || color == 0)
        return;
    i = pbr_slot(color);
    if (i < 0 || s_pbr[i].color != color)
        return;
    t[0] = s_pbr[i].nrm;
    t[1] = s_pbr[i].orm;
    s_pbr[i].color = 0;
    s_pbrCount--;
    for (j = (i + 1) % PBR_TABLE; s_pbr[j].color != 0; j = (j + 1) % PBR_TABLE)
    {
        PbrLink e = s_pbr[j];
        int     k;
        s_pbr[j].color = 0;
        k = pbr_slot(e.color);
        s_pbr[k] = e;
    }
    for (j = 0; j < 2; j++)
        if (t[j] != 0 && !(s_pbrPending.active && (t[j] == s_pbrPending.tex[0] || t[j] == s_pbrPending.tex[1])) &&
            !pbr_shared(t[j]))
            glDeleteTextures(1, &t[j]);
}

static void hires_delete_tex(GLuint* tex)
{
    pbr_drop(*tex);
    glDeleteTextures(1, tex);
}

static void pbr_attach(GLuint color)
{
    int i, k;

    for (k = 0; k < 2; k++)
        if (s_pbrPending.rgba[k] != NULL && s_pbrPending.tex[k] == 0 &&
            upload_rgba_raw(&s_pbrPending.tex[k], s_pbrPending.rgba[k], s_pbrPending.w[k], s_pbrPending.h[k], 0) != 0)
            s_pbrPending.tex[k] = 0;
    if (s_pbrPending.tex[0] == 0 && s_pbrPending.tex[1] == 0)
        return;
    if (s_pbrCount >= PBR_TABLE - 1)
    {
        SH_DBG("[PBR] table full, %u keeps no maps", (unsigned)color);
        return;
    }
    i = pbr_slot(color);
    if (s_pbr[i].color == 0)
        s_pbrCount++;
    s_pbr[i].color = color;
    s_pbr[i].nrm    = s_pbrPending.tex[0];
    s_pbr[i].orm    = s_pbrPending.tex[1];
    s_pbr[i].height = (s_pbrPending.tex[0] != 0) ? s_pbrPending.height : 0;
}

static int upload_rgba(GLuint* tex, const unsigned char* rgba, int w, int h, int nearest)
{
    int rc = upload_rgba_raw(tex, rgba, w, h, nearest);
    if (rc == 0)
    {
        /* New content under a name that had maps: they belonged to the old. */
        pbr_drop(*tex);
        if (s_pbrPending.active)
            pbr_attach(*tex);
    }
    return rc;
}

void HiresOverride_PbrBegin(const char* colorPath)
{
    static const char* suffix[2] = { "_n.png", "_orm.png" };
    char               stem[256], path[280];
    const char*        dot;
    const char*        slash;
    int                k;

    HiresOverride_PbrEnd();
    if (colorPath == NULL)
        return;
    snprintf(stem, sizeof(stem), "%s", colorPath);
    dot   = strrchr(stem, '.');
    slash = strrchr(stem, '/');
    if (dot != NULL && (slash == NULL || dot > slash))
        stem[dot - stem] = '\0';
    for (k = 0; k < 2; k++)
    {
        snprintf(path, sizeof(path), "%s%s", stem, suffix[k]);
        s_pbrPending.rgba[k] = pbr_read(path, &s_pbrPending.w[k], &s_pbrPending.h[k]);
        if (s_pbrPending.rgba[k] != NULL)
            SH_DBG("[PBR] %s (%dx%d)", path, s_pbrPending.w[k], s_pbrPending.h[k]);
    }
    /* Plain grey maps in place of the packed one: "_r.png" roughness (white =
     * rough) and "_m.png" metal (white = metal). Occlusion is then none, a
     * missing roughness is fully rough and a missing metal is none. */
    if (s_pbrPending.rgba[1] == NULL)
    {
        int            rw = 0, rh = 0, mw = 0, mh = 0, x, y;
        unsigned char* rough;
        unsigned char* metal;

        snprintf(path, sizeof(path), "%s_r.png", stem);
        rough = pbr_read(path, &rw, &rh);
        if (rough != NULL)
            SH_DBG("[PBR] %s (%dx%d)", path, rw, rh);
        snprintf(path, sizeof(path), "%s_m.png", stem);
        metal = pbr_read(path, &mw, &mh);
        if (metal != NULL)
            SH_DBG("[PBR] %s (%dx%d)", path, mw, mh);
        if (rough != NULL || metal != NULL)
        {
            const int      ow  = (rough != NULL) ? rw : mw;
            const int      oh  = (rough != NULL) ? rh : mh;
            unsigned char* orm = (unsigned char*)malloc((size_t)ow * (size_t)oh * 4);

            for (y = 0; orm != NULL && y < oh; y++)
            {
                for (x = 0; x < ow; x++)
                {
                    unsigned char* o = &orm[(y * ow + x) * 4];

                    o[0] = 255;
                    o[1] = (rough != NULL) ? rough[(y * ow + x) * 4] : 255;
                    o[2] = (metal != NULL) ? metal[(((y * mh) / oh) * mw + (x * mw) / ow) * 4] : 0;
                    o[3] = 255;
                }
            }
            s_pbrPending.rgba[1] = orm;
            s_pbrPending.w[1]    = ow;
            s_pbrPending.h[1]    = oh;
        }
        if (rough != NULL)
            stbi_image_free(rough);
        if (metal != NULL)
            stbi_image_free(metal);
    }
    /* A height map (_h.png, white = raised) rides in the alpha of the normal
     * map, so parallax costs no texture unit of its own: resampled to the
     * normal map's size, or under a flat normal map where there is none. A
     * normal map without one is opaque, which the shader reads as no relief. */
    s_pbrPending.height = 0;
    {
        int            hw = 0, hh = 0, x, y;
        unsigned char* hgt;

        snprintf(path, sizeof(path), "%s_h.png", stem);
        hgt = pbr_read(path, &hw, &hh);
        if (hgt != NULL && s_pbrPending.rgba[0] == NULL)
        {
            s_pbrPending.rgba[0] = (unsigned char*)malloc((size_t)hw * (size_t)hh * 4);
            s_pbrPending.w[0]    = hw;
            s_pbrPending.h[0]    = hh;
            for (x = 0; s_pbrPending.rgba[0] != NULL && x < hw * hh; x++)
            {
                s_pbrPending.rgba[0][x * 4 + 0] = 128;
                s_pbrPending.rgba[0][x * 4 + 1] = 128;
                s_pbrPending.rgba[0][x * 4 + 2] = 255;
            }
        }
        if (s_pbrPending.rgba[0] != NULL)
        {
            const int nw = s_pbrPending.w[0], nh = s_pbrPending.h[0];

            for (y = 0; y < nh; y++)
            {
                for (x = 0; x < nw; x++)
                {
                    s_pbrPending.rgba[0][(y * nw + x) * 4 + 3] =
                        (hgt != NULL) ? hgt[(((y * hh) / nh) * hw + (x * hw) / nw) * 4] : 255;
                }
            }
            if (hgt != NULL)
            {
                s_pbrPending.height = 1;
                SH_DBG("[PBR] %s (%dx%d)", path, hw, hh);
            }
        }
        if (hgt != NULL)
            stbi_image_free(hgt);
    }
    s_pbrPending.active = (s_pbrPending.rgba[0] != NULL || s_pbrPending.rgba[1] != NULL);
}

void HiresOverride_PbrEnd(void)
{
    int k;
    for (k = 0; k < 2; k++)
    {
        free(s_pbrPending.rgba[k]);
        s_pbrPending.rgba[k] = NULL;
        /* Uploaded but attached to nothing (the colour image failed). */
        if (s_pbrPending.tex[k] != 0 && !pbr_shared(s_pbrPending.tex[k]))
            glDeleteTextures(1, &s_pbrPending.tex[k]);
        s_pbrPending.tex[k] = 0;
    }
    s_pbrPending.active = 0;
}

int HiresOverride_PbrLookup(unsigned int color, unsigned int* nrm, unsigned int* orm)
{
    int i;
    if (s_pbrCount == 0 || color == 0)
        return 0;
    i = pbr_slot(color);
    if (i < 0 || s_pbr[i].color != color)
        return 0;
    *nrm = s_pbr[i].nrm;
    *orm = s_pbr[i].orm;
    return 1;
}

/* 1 when this normal map carries a height map in its alpha. Asked once per
 * draw call that has maps at all. */
int HiresOverride_PbrHasHeight(unsigned int nrm)
{
    int i;

    if (s_pbrCount == 0 || nrm == 0)
        return 0;
    for (i = 0; i < PBR_TABLE; i++)
    {
        if (s_pbr[i].color != 0 && s_pbr[i].nrm == nrm)
            return s_pbr[i].height;
    }
    return 0;
}

/* ---- Piece replacements ----------------------------------------------------
 * A disc texture is a page of unrelated pictures (a door, floor tiles, a
 * poster). A folder named after the TIM, beside it in gamedata/load, replaces
 * them one at a time: <x0>_<y0>_<x1>_<y1>.png is the picture in that texel
 * rectangle of the page, at any size, with its own _n / _orm maps. Each is a
 * texture of its own, loaded the first time a polygon inside its rectangle is
 * drawn, so a page nobody made pieces for costs nothing. */
#include <dirent.h>

#define PIECE_SET_MAX 48
#define PIECE_MAX     192
typedef struct {
    short          x0, y0, x1, y1;
    GLuint         tex;
    unsigned short w, h;
    char           state; /* 0 not loaded yet, 1 loaded, 2 unreadable */
    char           builtin; /* from the port's own set, not gamedata/load */
    signed char    row;     /* "x0_y0_x1_y1.pNN.png": for polygons of palette row NN only; -1 any row */
    unsigned short packKnown, packCovers; /* per palette row: asked / a pack replaces it */
} Piece;
typedef struct {
    char  dir[112];
    char  rel[64]; /* dir below gamedata/load: the folder's name in the port's own set */
    int   count;
    Piece p[PIECE_MAX];
} PieceSet;

/* The game draws some objects in more than one colour, the same picture through
 * another palette row, and a full-colour replacement holds one. ".pNN" before
 * the extension names the row a file is for; without it a piece serves every
 * row that has no file of its own. */
static int piece_parse(const char* name, int* x0, int* y0, int* x1, int* y1, int* row)
{
    char rest[16];
    int  k;

    *row = -1;
    if (sscanf(name, "%d_%d_%d_%d%15s", x0, y0, x1, y1, rest) != 5)
        return 0;
    for (k = 0; rest[k] != '\0'; k++)
    {
        if (rest[k] >= 'A' && rest[k] <= 'Z')
            rest[k] += 32;
    }
    if (rest[0] == '.' && rest[1] == 'p' && rest[2] >= '0' && rest[2] <= '9' && rest[3] >= '0' &&
        rest[3] <= '9' && strcmp(rest + 4, ".png") == 0)
    {
        *row = (rest[2] - '0') * 10 + (rest[3] - '0');
        if (*row >= HIRES_POOL_MAX_ROWS)
            return 0;
    }
    else if (strcmp(rest, ".png") != 0)
    {
        return 0;
    }
    return *x0 >= 0 && *y0 >= 0 && *x1 >= *x0 && *y1 >= *y0 && *x1 < 1024 && *y1 < 1024;
}
static PieceSet* g_pieceSets[PIECE_SET_MAX];

static void piece_set_free(int idx)
{
    PieceSet* ps = g_pieceSets[idx];
    int       i;

    if (ps == NULL)
        return;
    for (i = 0; i < ps->count; i++)
    {
        if (ps->p[i].tex != 0)
            hires_delete_tex(&ps->p[i].tex);
    }
    free(ps);
    g_pieceSets[idx] = NULL;
}

/* Called after HiresOverride_PoolSlotSetPieces, which clears it, once the slot
 * has taken a loose replacement. */
void HiresOverride_PoolSlotSetLoose(int slotId)
{
    if (slotId >= 0 && slotId < HIRES_POOL_SLOT_MAX)
        g_slotLoose[slotId] = 1;
}

/* dir: "gamedata/load/BG/HP1F012" (the TIM's path without its extension), or
 * NULL for a slot that takes no pieces. Called at every registration of the
 * slot, so a slot handed to another TIM drops the old set. */
void HiresOverride_PoolSlotSetPieces(int slotId, const char* dir)
{
    DIR*           d;
    struct dirent* e;
    PieceSet*      ps;
    const char*    rel;
    size_t         rlen;
    int            i, idx = -1, old, nBuiltin;

    if (slotId < 0 || slotId >= HIRES_POOL_SLOT_MAX)
        return;
    old = (int)g_slotPieceSet[slotId] - 1;
    g_slotPieceSet[slotId] = 0;
    g_slotLoose[slotId]    = 0;
    if (dir != NULL)
    {
        for (i = 0; i < PIECE_SET_MAX; i++)
        {
            if (g_pieceSets[i] != NULL && strcmp(g_pieceSets[i]->dir, dir) == 0)
                idx = i;
        }
    }
    if (old >= 0 && old != idx)
    {
        for (i = 0; i < HIRES_POOL_SLOT_MAX; i++)
        {
            if ((int)g_slotPieceSet[i] - 1 == old)
                break;
        }
        if (i == HIRES_POOL_SLOT_MAX)
            piece_set_free(old);
    }
    if (dir == NULL)
        return;
    if (idx >= 0)
    {
        g_slotPieceSet[slotId] = (unsigned char)(idx + 1);
        return;
    }
    rel  = (strncmp(dir, "gamedata/load/", 14) == 0) ? dir + 14 : dir;
    rlen = strlen(rel);
    nBuiltin = PcBuiltinHires_Count();
    d    = g_PcConfig.allowLooseFiles ? opendir(dir) : NULL;
    if (d == NULL && nBuiltin == 0)
        return;
    ps = (PieceSet*)calloc(1, sizeof(PieceSet));
    while (ps != NULL && d != NULL && (e = readdir(d)) != NULL && ps->count < PIECE_MAX)
    {
        int x0, y0, x1, y1, row;

        if (piece_parse(e->d_name, &x0, &y0, &x1, &y1, &row))
        {
            Piece* pc = &ps->p[ps->count++];

            pc->x0  = (short)x0;
            pc->y0  = (short)y0;
            pc->x1  = (short)x1;
            pc->y1  = (short)y1;
            pc->row = (signed char)row;
        }
    }
    if (d != NULL)
        closedir(d);
    /* The port's own pieces go after the player's: the first piece that holds
     * a polygon wins, so a loose file over the same picture comes first. They
     * are listed whatever the setting says, which is read at draw time. */
    for (i = 0; ps != NULL && i < nBuiltin && ps->count < PIECE_MAX; i++)
    {
        const char* name = PcBuiltinHires_Name(i);
        int         x0, y0, x1, y1, row;
        size_t      k;

        for (k = 0; k < rlen && name[k] != '\0'; k++)
        {
            const int a = (name[k] >= 'a' && name[k] <= 'z') ? name[k] - 32 : name[k];
            const int b = (rel[k] >= 'a' && rel[k] <= 'z') ? rel[k] - 32 : rel[k];

            if (a != b)
                break;
        }
        if (k == rlen && name[k] == '/' && strchr(name + k + 1, '/') == NULL &&
            piece_parse(name + k + 1, &x0, &y0, &x1, &y1, &row))
        {
            Piece* pc = &ps->p[ps->count++];

            pc->x0      = (short)x0;
            pc->y0      = (short)y0;
            pc->x1      = (short)x1;
            pc->y1      = (short)y1;
            pc->row     = (signed char)row;
            pc->builtin = 1;
        }
    }
    if (ps == NULL || ps->count == 0)
    {
        free(ps);
        return;
    }
    for (i = 0; i < PIECE_SET_MAX && g_pieceSets[i] != NULL; i++)
    {
    }
    if (i == PIECE_SET_MAX)
    {
        free(ps);
        SH_DBG("[PIECES] %s: too many textures with pieces loaded at once", dir);
        return;
    }
    snprintf(ps->dir, sizeof(ps->dir), "%s", dir);
    snprintf(ps->rel, sizeof(ps->rel), "%s", rel);
    g_pieceSets[i]         = ps;
    g_slotPieceSet[slotId] = (unsigned char)(i + 1);
    SH_DBG("[PIECES] %s: %d piece replacement(s)", dir, ps->count);
}

/* The piece a polygon is drawn from, by the texel box of its UVs, or 0. A
 * polygon's far edge may name the last texel or the one past it. */
unsigned int HiresOverride_PieceLookup(int setIdx, int u0, int v0, int u1, int v1,
                                       int* outNativeW, int* outNativeH, int* outOffsetX, int* outOffsetY,
                                       int* outHiresW, int* outHiresH)
{
    PieceSet* ps;
    Piece*    best = NULL;
    int       i, bestArea = 0;
    const int slotId = (setIdx >= 0) ? PIECE_REF_SLOT(setIdx) : 0;
    const int row    = (setIdx >= 0) ? PIECE_REF_ROW(setIdx) : 0;

    if (setIdx < 0)
        return 0;
    setIdx = PIECE_REF_SET(setIdx);
    if (setIdx >= PIECE_SET_MAX || (ps = g_pieceSets[setIdx]) == NULL)
        return 0;
    for (i = 0; i < ps->count; i++)
    {
        Piece* pc = &ps->p[i];
        int    area;

        if (u0 < pc->x0 || v0 < pc->y0 || u1 > pc->x1 + 1 || v1 > pc->y1 + 1 || pc->state == 2 ||
            (pc->row >= 0 && pc->row != row))
            continue;
        if (pc->builtin)
        {
            const int mode = PcBuiltinHires_Mode();

            if (mode == PC_BUILTIN_HIRES_OFF || g_slotLoose[slotId])
                continue;
            if (mode == PC_BUILTIN_HIRES_BEFORE_PACK)
            {
                /* Asked once per palette row: the answer hashes the texture. */
                if (!(pc->packKnown & (1u << row)))
                {
                    pc->packKnown |= (unsigned short)(1u << row);
                    if (TexPackLazy_PackCoversRect(slotId, row, pc->x0, pc->y0, pc->x1, pc->y1))
                        pc->packCovers |= (unsigned short)(1u << row);
                }
                if (pc->packCovers & (1u << row))
                    continue;
            }
        }
        if (pc->state == 0)
        {
            char           path[184];
            char           rowTag[8] = "";
            int            w = 0, h = 0;
            unsigned char* rgba;

            if (pc->row >= 0)
                snprintf(rowTag, sizeof(rowTag), ".p%02d", pc->row);
            if (pc->builtin)
                snprintf(path, sizeof(path), BUILTIN_PREFIX "%s/%d_%d_%d_%d%s.png", ps->rel, pc->x0, pc->y0,
                         pc->x1, pc->y1, rowTag);
            else
                snprintf(path, sizeof(path), "%s/%d_%d_%d_%d%s.png", ps->dir, pc->x0, pc->y0, pc->x1, pc->y1,
                         rowTag);
            rgba      = pbr_read(path, &w, &h);
            pc->state = 2;
            if (rgba != NULL)
            {
                HiresOverride_PbrBegin(path);
                if (upload_rgba(&pc->tex, rgba, w, h, (w == pc->x1 - pc->x0 + 1 && h == pc->y1 - pc->y0 + 1)) == 0)
                {
                    pc->w     = (unsigned short)w;
                    pc->h     = (unsigned short)h;
                    pc->state = 1;
                    SH_DBG("[PIECES] loaded %s (%dx%d)", path, w, h);
                }
                HiresOverride_PbrEnd();
                stbi_image_free(rgba);
            }
            if (pc->state != 1)
                continue;
        }
        /* One object's piece can lie inside another's (a sign on a wall
         * section): the smallest that holds the polygon is its own. A file
         * of the player's comes before one of the port's, and of two files
         * for one rectangle the one made for this palette row. */
        area = (pc->x1 - pc->x0 + 1) * (pc->y1 - pc->y0 + 1);
        if (best == NULL || (best->builtin && !pc->builtin) ||
            (best->builtin == pc->builtin &&
             (area < bestArea || (area == bestArea && pc->row >= 0 && best->row < 0))))
        {
            best     = pc;
            bestArea = area;
        }
    }
    if (best != NULL)
    {
        Piece* pc = best;

        *outNativeW = pc->x1 - pc->x0 + 1;
        *outNativeH = pc->y1 - pc->y0 + 1;
        *outOffsetX = -pc->x0;
        *outOffsetY = -pc->y0;
        *outHiresW  = pc->w;
        *outHiresH  = pc->h;
        /* A file made for this palette row is that row's colour already. */
        if (pc->row >= 0)
            g_PsxPoolRowDeltaOut = 0;
        return (unsigned int)pc->tex;
    }
    return 0;
}

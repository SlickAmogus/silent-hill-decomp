
#include "main/fsqueue.h"
#include "main/fsmem.h"
#include "main/fileinfo.h"
#include "bodyprog/bodyprog.h"
#ifdef SH_PC_PORT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include "pc_config.h"
#include "hires_override.h"
#include "tex_pack.h"
#include "texpack_lazy.h"
#include "pc_big_lm.h"
#include "pc_big_tmd.h"   /* Pc_BigTmd_DestCapacity — oversized loose ITEM TMDs */
#include "pc_big_ipd.h"   /* Pc_BigIpd_DestCapacity — oversized loose map chunks */
#include "lang_pack.h"    /* Pc_LangPackActive — FONT16 Polish glyph patch */
#include "font_region.h"  /* Font_PatchPackGlyphs */
#include "lang_ru.h"      /* Pc_RuActive: a Russian disc needs one cell fixed too */
#include "sh_log.h"

#ifndef _WIN32
/* Loose-file paths are built from the disc file table's UPPERCASE folder/names
 * (gamedata/load/CHARA/DOB.TIM). Windows/macOS open those case-insensitively;
 * Linux (ext4) does not, so a mod authored on Windows or with a lowercased
 * folder silently fails to load. These enable a case-insensitive fallback. */
#include <dirent.h>
#include <sys/stat.h>
#include <strings.h>
#endif

/* Forensics for the FS-queue stomp family (SaveLoad.log / SewerCrash*.log):
 * dump the whole corrupted entry so the written byte pattern names the
 * writer (observed so far: 64-bit -1 over info, 16-bit 0x8002 at info+4). */
void FsQueue_DumpEntryHex(const char* tag, int idx, const s_FsQueueEntry* e)
{
    const u8* b = (const u8*)e;
    SH_DBG("[FSQ-CORRUPT] %s idx=%d entry=%p hex="
           "%02X%02X%02X%02X%02X%02X%02X%02X %02X%02X%02X%02X%02X%02X%02X%02X "
           "%02X%02X%02X%02X%02X%02X%02X%02X %02X%02X%02X%02X%02X%02X%02X%02X "
           "%02X%02X%02X%02X%02X%02X%02X%02X %02X%02X%02X%02X%02X%02X%02X%02X "
           "%02X%02X%02X%02X%02X%02X%02X%02X",
           tag, idx, (const void*)e,
           b[0],b[1],b[2],b[3],b[4],b[5],b[6],b[7],
           b[8],b[9],b[10],b[11],b[12],b[13],b[14],b[15],
           b[16],b[17],b[18],b[19],b[20],b[21],b[22],b[23],
           b[24],b[25],b[26],b[27],b[28],b[29],b[30],b[31],
           b[32],b[33],b[34],b[35],b[36],b[37],b[38],b[39],
           b[40],b[41],b[42],b[43],b[44],b[45],b[46],b[47],
           b[48],b[49],b[50],b[51],b[52],b[53],b[54],b[55]);
}

#define FSQ_INFO_VALID(p) ((p) >= &g_FileTable[0] && (p) < &g_FileTable[FS_FILE_COUNT])
#endif

#include <psyq/libapi.h>
#include <psyq/libcd.h>
#include <psyq/libgte.h>
#include <psyq/libgpu.h>
#include <psyq/string.h>
#include <psyq/sys/file.h>

bool Fs_QueueAllocEntryData(s_FsQueueEntry* entry)
{
    bool result = false;

    if (entry->allocate)
    {
        entry->data = Fs_AllocMem(ALIGN(entry->info->blockCount * FS_BLOCK_SIZE, FS_SECTOR_SIZE));
    }
    else
    {
        entry->data = entry->externalData;
    }

    if (entry->data != 0)
    {
        result = true;
    }
    return result;
}

bool Fs_QueueCanRead(s_FsQueueEntry* entry)
{
    s_FsQueueEntry* other;
    s32             queueLength;
    s32             overlap;
    s32             i;

    queueLength = g_FsQueue.read.idx - g_FsQueue.postLoad.idx;

    for (i = 0; i < queueLength; i++)
    {
        other   = &g_FsQueue.entries[(g_FsQueue.postLoad.idx + i) & (FS_QUEUE_LENGTH - 1)];
        overlap = false;
        if (other->postLoad || other->allocate)
        {
#ifdef SH_PC_PORT
            /* This scan walks EVERY live entry between the postLoad and read
             * cursors — the per-cursor guards in Fs_QueueUpdate never see the
             * ones in the middle, and a stomped info pointer here was the
             * SaveLoad.log crash (read at 0xFFFFFFFFFFFFFFFF). Treat a
             * corrupt entry as non-overlapping and keep going. */
            /* Self corrupt: report "can't read yet" — the read-cursor guard
             * in Fs_QueueUpdate drops it next tick. */
            if (!FSQ_INFO_VALID(entry->info))
            {
                FsQueue_DumpEntryHex("CanRead-self", g_FsQueue.read.idx, entry);
                return false;
            }
            if (!FSQ_INFO_VALID(other->info))
            {
                FsQueue_DumpEntryHex("CanRead-other", (g_FsQueue.postLoad.idx + i) & (FS_QUEUE_LENGTH - 1), other);
                continue;
            }
#endif
            overlap = Fs_QueueDoBuffersOverlap(entry->data,
                                               ALIGN(entry->info->blockCount * FS_BLOCK_SIZE, FS_SECTOR_SIZE),
                                               other->data,
                                               other->info->blockCount * FS_BLOCK_SIZE);
        }

        if (overlap == true)
        {
            return false;
        }
    }

    return true;
}

bool Fs_QueueDoBuffersOverlap(u8* data0, u32 size0, u8* data1, u32 size1)
{
#ifdef SH_PC_PORT
    /* On 64-bit, use full pointer comparison instead of PSX 24-bit masking */
    uintptr_t d0 = (uintptr_t)data0;
    uintptr_t d1 = (uintptr_t)data1;
    if ((d1 >= d0 + size0) || (d0 >= d1 + size1))
    {
        return false;
    }
    return true;
#else
    u32 data0Low = (u32)data0 & 0xFFFFFF;
    u32 data1Low = (u32)data1 & 0xFFFFFF;
    if ((data1Low >= data0Low + size0) || (data0Low >= data1Low + size1))
    {
        return false;
    }

    return true;
#endif
}

bool Fs_QueueTickSetLoc(s_FsQueueEntry* entry)
{
    CdlLOC cdloc;
    CdIntToPos(entry->info->startSector, &cdloc);
#ifdef SH_PC_PORT
    /* PsyCross CdControl returns 0 for CdlSetloc even on success.
     * Call it for the side effect (seeking the file), then return true. */
    {
        static int setlocLog = 0;
        if (setlocLog < 10) {
            printf("[SH] Fs_QueueTickSetLoc: startSector=%d cdloc=(%02x:%02x:%02x)\n",
                entry->info->startSector,
                cdloc.minute, cdloc.second, cdloc.sector);
            setlocLog++;
        }
    }
    CdControl(CdlSetloc, (u_char*)&cdloc, NULL);
    return true;
#else
    return CdControl(CdlSetloc, (u_char*)&cdloc, NULL);
#endif
}

#ifdef SH_PC_PORT
/* Hi-res override pending table.
 * When Fs_QueueTickRead detects a loose file LARGER than the disc-image
 * buffer slot, we cannot slurp it into entry->data without overflowing.
 * Instead, stash the loose file's path here keyed by entry pointer; the
 * disc CdRead happens normally so VRAM still receives the original native
 * TIM. Then Fs_QueuePostLoadTim — which has already parsed the disc TIM
 * and computed the engine's target VRAM rect — uses that path to register
 * a hi-res GL texture override. */
#define HIRES_PENDING_MAX 32
/* Keyed on the FILE (s_FileInfo* into the stable g_FileTable), NOT on the
 * s_FsQueueEntry* — the queue RECYCLES entry slots, so a pointer key let a stash
 * left by one file be popped by a completely different file that later reused the
 * slot. That is how a CHARA loose override (BFLU.png) ended up painted on a
 * building wall, and then on Harry's inventory portrait. The file pointer is
 * unique and stable per file, so an override can only ever be applied to the file
 * it was stashed for. PopPath additionally re-checks the name, so no caller can
 * skip validation (there are two pop sites and only one used to check). */
typedef struct {
    const s_FileInfo* info;
    char path[160];
} HiresPending;
static HiresPending s_hiresPending[HIRES_PENDING_MAX];

static void HiresPending_Stash(s_FsQueueEntry* entry, const char* path)
{
    const s_FileInfo* info = (entry != NULL) ? entry->info : NULL;
    int free = -1;

    if (info == NULL || !FSQ_INFO_VALID(info)) return;

    for (int i = 0; i < HIRES_PENDING_MAX; i++)
    {
        if (s_hiresPending[i].info == info) { free = i; break; }
        if (s_hiresPending[i].info == NULL && free < 0) free = i;
    }
    if (free < 0)
    {
        SH_DBG("[HIRES] pending table full, dropping %s", path);
        return;
    }
    s_hiresPending[free].info = info;
    strncpy(s_hiresPending[free].path, path,
            sizeof(s_hiresPending[free].path) - 1);
    s_hiresPending[free].path[sizeof(s_hiresPending[free].path) - 1] = '\0';
}

static const char* HiresPending_PopPath(s_FsQueueEntry* entry)
{
    static char buf[160];
    const s_FileInfo* info = (entry != NULL) ? entry->info : NULL;
    int i;

    if (info == NULL || !FSQ_INFO_VALID(info)) return NULL;

    for (i = 0; i < HIRES_PENDING_MAX; i++)
    {
        if (s_hiresPending[i].info != info) continue;

        strncpy(buf, s_hiresPending[i].path, sizeof(buf));
        buf[sizeof(buf) - 1] = '\0';
        s_hiresPending[i].info = NULL;
        s_hiresPending[i].path[0] = '\0';

        /* Belt-and-braces: the stashed path is "gamedata/load/{folder}/{discname}",
         * so its basename must equal the disc name of the file being loaded. */
        {
            char        curName[16] = {0};
            const char* base = strrchr(buf, '/');
            base = (base != NULL) ? base + 1 : buf;
            Fs_GetFileInfoName(curName, info);
            if (curName[0] != '\0' && strcmp(base, curName) != 0)
            {
                SH_DBG("[HIRES] refusing stale override '%s' for '%s'", buf, curName);
                return NULL;
            }
        }
        return buf;
    }
    return NULL;
}

#ifndef _WIN32
/* Resolve a relative path case-insensitively for case-sensitive filesystems.
 * Walks each component: a verbatim hit wins (stat), else the parent directory
 * is scanned for a strcasecmp match, so "gamedata/load/CHARA/DOB.TIM.png"
 * still finds an on-disk "gamedata/load/chara/dob.tim.png". Fills `out` with
 * the real path and returns 1 only if EVERY component resolved. Called only
 * after an exact open already missed. */
static int Loose_ResolveCase(const char* path, char* out, size_t outSize)
{
    const char* p      = path;
    size_t      outLen = 0;

    if (path == NULL || path[0] == '\0') return 0;
    out[0] = '\0';

    while (*p != '\0')
    {
        char        comp[128];
        char        cand[300];
        const char* slash   = strchr(p, '/');
        size_t      compLen = slash ? (size_t)(slash - p) : strlen(p);
        struct stat st;
        int         found = 0;

        if (compLen == 0) { p = slash + 1; continue; } /* skip // */
        if (compLen >= sizeof(comp)) return 0;
        memcpy(comp, p, compLen);
        comp[compLen] = '\0';

        if (outLen == 0) snprintf(cand, sizeof(cand), "%s", comp);
        else             snprintf(cand, sizeof(cand), "%s/%s", out, comp);

        if (stat(cand, &st) == 0)
        {
            found = 1; /* component exists verbatim */
        }
        else
        {
            DIR* d = opendir(outLen == 0 ? "." : out);
            if (d != NULL)
            {
                struct dirent* de;
                while ((de = readdir(d)) != NULL)
                {
                    if (strcasecmp(de->d_name, comp) == 0)
                    {
                        if (outLen == 0) snprintf(cand, sizeof(cand), "%s", de->d_name);
                        else             snprintf(cand, sizeof(cand), "%s/%s", out, de->d_name);
                        found = 1;
                        break;
                    }
                }
                closedir(d);
            }
        }

        if (!found) return 0;
        if ((size_t)snprintf(out, outSize, "%s", cand) >= outSize) return 0;
        outLen = strlen(out);

        if (!slash) break;
        p = slash + 1;
    }
    return out[0] != '\0';
}
#endif

/* fopen a loose file, retrying case-insensitively on a miss (Linux). On
 * Windows/macOS the first fopen already matches any case, so the fallback is
 * compiled out / never taken. */
static FILE* Loose_FOpen(const char* path, const char* mode)
{
    FILE* f = fopen(path, mode);
#ifndef _WIN32
    if (f == NULL)
    {
        char resolved[300];
        if (Loose_ResolveCase(path, resolved, sizeof(resolved)))
            f = fopen(resolved, mode);
    }
#endif
    return f;
}

/* pc_big_lm.c probes the same loose namespace; export the open so the Linux
 * case-insensitive fallback lives in one place. */
FILE* Pc_LooseFOpen(const char* path, const char* mode)
{
    return Loose_FOpen(path, mode);
}

/* Read a whole loose file. Returns malloc'd bytes (caller frees) or NULL
 * with the failing step logged. 64MB cap. */
static unsigned char* PcFile_Slurp(const char* path, long* outSize)
{
    unsigned char* buf = NULL;
    long           sz  = -1;
    FILE*          f   = Loose_FOpen(path, "rb");

    if (f == NULL)
    {
        SH_DBG("[LOOSE/WARN] %s: fopen failed (errno=%d %s)", path, errno, strerror(errno));
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) == 0)
    {
        sz = ftell(f);
        if (fseek(f, 0, SEEK_SET) != 0)
        {
            sz = -1;
        }
    }
    if (sz <= 0)
    {
        SH_DBG("[LOOSE/WARN] %s: invalid size %ld", path, sz);
    }
    else if (sz >= 64 * 1024 * 1024)
    {
        SH_DBG("[LOOSE/WARN] %s: too large (%ld bytes, cap 64MB)", path, sz);
    }
    else
    {
        buf = (unsigned char*)malloc((size_t)sz);
        if (buf == NULL)
        {
            SH_DBG("[LOOSE/WARN] %s: malloc(%ld) failed", path, sz);
        }
        else if (fread(buf, 1, (size_t)sz, f) != (size_t)sz)
        {
            SH_DBG("[LOOSE/WARN] %s: short read of %ld bytes", path, sz);
            free(buf);
            buf = NULL;
        }
    }
    fclose(f);
    if (buf != NULL && outSize != NULL)
    {
        *outSize = sz;
    }
    return buf;
}

/* True when a per-CLUT-row loose override set is present. A multi-CLUT chara/BG
 * TIM draws different body regions through different palette rows; a modder can
 * replace one region with "{base}.pNN.png" (NN zero-padded, from the launcher's
 * per-palette extraction). Row 0 always ships, so probing p00 is the cheap
 * gate that keeps the common no-mod path from doing 16 fopens per TIM. */
static int Loose_HasPerRow(const char* base)
{
    char  p[176];
    FILE* f;
    if (base == NULL || base[0] == '\0') return 0;
    snprintf(p, sizeof(p), "%s.p00.png", base);
    f = Loose_FOpen(p, "rb");
    if (f != NULL) { fclose(f); return 1; }
    /* A per-row set may ship BC7 .dds rows instead of / alongside .png. */
    snprintf(p, sizeof(p), "%s.p00.dds", base);
    f = Loose_FOpen(p, "rb");
    if (f != NULL) { fclose(f); return 1; }
    return 0;
}

/* Resolve a WHOLE-image loose replacement for a base disc path, in priority
 * order: "{base}.png" (e.g. CHARA/DOB.TIM.png), "{stem}.png" (DOB.png), then
 * the base file itself (an oversized loose .TIM handed straight to the
 * decoder). Returns 1 and fills `out` with the first that exists. */
static int Loose_ResolveWhole(const char* base, char* out, size_t outSize)
{
    FILE* f;

    /* BC7 .dds is probed BEFORE .png at every form: when a mod ships both for
     * the same texture, the .dds (4x cheaper in VRAM) must win. */
    snprintf(out, outSize, "%s.dds", base);
    f = Loose_FOpen(out, "rb");
    if (f != NULL) { fclose(f); return 1; }

    snprintf(out, outSize, "%s.png", base);
    f = Loose_FOpen(out, "rb");
    if (f != NULL) { fclose(f); return 1; }

    {
        const char* slash = strrchr(base, '/');
        const char* fname = slash ? slash + 1 : base;
        const char* dot   = strchr(fname, '.');
        if (dot != NULL && dot != fname)
        {
            size_t stemLen = (size_t)(dot - base);
            char   stem[160];
            if (stemLen >= sizeof(stem)) stemLen = sizeof(stem) - 1;
            memcpy(stem, base, stemLen);
            stem[stemLen] = '\0';
            snprintf(out, outSize, "%s.dds", stem);
            f = Loose_FOpen(out, "rb");
            if (f != NULL) { fclose(f); return 1; }

            snprintf(out, outSize, "%s.png", stem);
            f = Loose_FOpen(out, "rb");
            if (f != NULL) { fclose(f); return 1; }

            /* The launcher's composite (Reference / Extract BIN), installed under
             * the name it was written with. Each texel already holds the colour
             * of the palette row the game draws it through, so one image stands
             * for every row -- what any whole-image form here means. Last, so a
             * deliberate NAME.png still wins. */
            snprintf(out, outSize, "%s_reference.dds", stem);
            f = Loose_FOpen(out, "rb");
            if (f != NULL) { fclose(f); return 1; }

            snprintf(out, outSize, "%s_reference.png", stem);
            f = Loose_FOpen(out, "rb");
            if (f != NULL) { fclose(f); return 1; }
        }
    }

    {
        size_t n = strlen(base);
        if (n >= outSize) return 0;
        memcpy(out, base, n + 1);
        f = Loose_FOpen(out, "rb");
        if (f != NULL) { fclose(f); return 1; }
    }
    return 0;
}

/* A composite shows each texel in ONE palette's colours. Where the game draws
 * the same texels through another palette as well (a second colour of the same
 * wall), the launcher writes that palette's view beside it as
 * "NAME_reference.pNN.png". Row 0 has none: it is the composite itself, since
 * every row without a file of its own falls back to it. Fills `out` and
 * returns 1 for .png, 2 for .dds, 0 when the row has no file or `whole` is not
 * a composite. */
static int Loose_CompositeRow(const char* whole, int row, char* out, size_t outSize)
{
    static const char tail[] = "_reference.";
    const char*       dot    = strrchr(whole, '.');
    size_t            stemLen;
    FILE*             f;

    if (row < 1 || dot == NULL)
        return 0;
    stemLen = (size_t)(dot - whole);
    if (stemLen < sizeof(tail) - 1 ||
        memcmp(dot + 1 - (sizeof(tail) - 1), tail, sizeof(tail) - 1) != 0)
        return 0;
    snprintf(out, outSize, "%.*s.p%02d.dds", (int)stemLen, whole, row);
    f = Loose_FOpen(out, "rb");
    if (f != NULL) { fclose(f); return 2; }
    snprintf(out, outSize, "%.*s.p%02d.png", (int)stemLen, whole, row);
    f = Loose_FOpen(out, "rb");
    if (f != NULL) { fclose(f); return 1; }
    return 0;
}

/* True when ANY loose override form exists for a base disc path: the byte-
 * replace file itself, plus — for TIM reads only, mirroring the probe gate in
 * Fs_QueueTickRead — the whole-image {base}/{stem} .png/.dds and the {base}.p00
 * per-CLUT-row sentinel. This only picks WHICH of two candidate names for the
 * same read carries a mod (a PAL localized file's real disc name vs its
 * US-canonical table name); the exact form is resolved by the unchanged probe
 * chain afterwards. */
static int Loose_AnyForm(const char* base, int allowImageForms)
{
    static const char* const imageSfx[] = { ".png", ".dds", ".p00.png", ".p00.dds" };
    char   p[176];
    FILE*  f;
    size_t i;

    if (base == NULL || base[0] == '\0') return 0;

    f = Loose_FOpen(base, "rb");
    if (f != NULL) { fclose(f); return 1; }

    if (!allowImageForms) return 0;

    for (i = 0; i < sizeof(imageSfx) / sizeof(imageSfx[0]); i++)
    {
        snprintf(p, sizeof(p), "%s%s", base, imageSfx[i]);
        f = Loose_FOpen(p, "rb");
        if (f != NULL) { fclose(f); return 1; }
    }

    {
        const char* slash = strrchr(base, '/');
        const char* fname = slash ? slash + 1 : base;
        const char* dot   = strchr(fname, '.');
        if (dot != NULL && dot != fname)
        {
            size_t stemLen = (size_t)(dot - base);
            char   stem[160];
            if (stemLen >= sizeof(stem)) stemLen = sizeof(stem) - 1;
            memcpy(stem, base, stemLen);
            stem[stemLen] = '\0';
            snprintf(p, sizeof(p), "%s.dds", stem);
            f = Loose_FOpen(p, "rb");
            if (f != NULL) { fclose(f); return 1; }
            snprintf(p, sizeof(p), "%s.png", stem);
            f = Loose_FOpen(p, "rb");
            if (f != NULL) { fclose(f); return 1; }
            snprintf(p, sizeof(p), "%s_reference.dds", stem);
            f = Loose_FOpen(p, "rb");
            if (f != NULL) { fclose(f); return 1; }
            snprintf(p, sizeof(p), "%s_reference.png", stem);
            f = Loose_FOpen(p, "rb");
            if (f != NULL) { fclose(f); return 1; }
        }
    }
    return 0;
}

/* Build the loose-override BASE path for a disc file — "gamedata/load/{FOLDER}/{NAME}",
 * swapped to the region-renamed name when that one carries the mod. Extracted
 * from Fs_QueueTickRead so PC-side consumers that read a file OUTSIDE the queue
 * resolve mods through exactly these names instead of a second copy that drifts.
 * `allowImageForms` mirrors the TIM-only image-probe gate. */
static void Loose_BasePathForFile(const s_FileInfo* file, int allowImageForms,
                                  char* outPath, size_t outPathSize,
                                  char* outFolder, size_t outFolderSize,
                                  char* outName, size_t outNameSize)
{
    const char* folder = g_FilePaths[file->pathIdx]; /* e.g. "\\BG\\" */
    size_t      fi;
    size_t      fl;

    /* Strip leading/trailing backslashes from g_FilePaths entry. */
    if (folder[0] == '\\') folder++;
    fl = strlen(folder);
    while (fl > 0 && folder[fl - 1] == '\\') fl--;
    if (fl >= outFolderSize) fl = outFolderSize - 1;
    for (fi = 0; fi < fl; fi++) outFolder[fi] = folder[fi];
    outFolder[fl] = '\0';

    Fs_GetFileInfoName(outName, file);

    /* Use forward slashes — fopen on mingw accepts them. */
    snprintf(outPath, outPathSize, "gamedata/load/%s/%s", outFolder, outName);

    /* Region-renamed asset. g_FileTable is US-canonical, but PAL keeps the
     * localized map overlays in VIN2..VIN5 and stamps a language letter into
     * the death-hint TIMs, so on a non-English PAL disc the name above is a
     * DIFFERENT file — the English original. An extracted PAL tree dropped
     * into gamedata/load/ carries the real names, which were unreachable;
     * worse, serving the English file for a German read would silently
     * un-localize the game, so the real disc name wins when it carries an
     * override. Fs_GetRegionFilePath reports no difference on USA, on JPN
     * (its table is name-identical to USA at every index) and on English
     * PAL, so those paths issue no extra fopen at all. */
    if (FSQ_INFO_VALID(file))
    {
        const char* regionDir = NULL;
        char        regionName[32];

        if (Fs_GetRegionFilePath((s32)(file - &g_FileTable[0]), &regionDir, regionName))
        {
            char regionPath[160];

            snprintf(regionPath, sizeof(regionPath), "gamedata/load/%s/%s",
                     regionDir, regionName);
            if (Loose_AnyForm(regionPath, allowImageForms))
            {
                static int s_regionLogged = 0;
                if (s_regionLogged < 32)
                {
                    s_regionLogged++;
                    SH_DBG("[LOOSE/REGION] %s overrides canonical %s", regionPath, outPath);
                }
                snprintf(outPath, outPathSize, "%s", regionPath);
                snprintf(outFolder, outFolderSize, "%s", regionDir);
                snprintf(outName, outNameSize, "%s", regionName);
            }
        }
    }
}

/* A PC-side reader that consumes a disc file OUTSIDE the FS queue — pc_minimap.c
 * reads the paper-map TIM itself and owns its own texture — never reaches
 * Fs_QueuePostLoadTim, so none of the image-form overrides that pipeline applies
 * would ever show there: an HD paper map replaced the map SCREEN but not the
 * minimap. This resolves the same whole-image override the post-load would have
 * picked, in the same order (.dds before .png, disc-name form before stem form,
 * with a per-CLUT-row set's row 0 ahead of both), and fills `out` with its path.
 * Returns 1 when one exists. fopen probes only — it never touches the FS queue,
 * so it is safe from a caller's queue-idle window. A byte-replaced loose TIM
 * needs nothing here: Fs_QueueTickRead already served its bytes to the read. */
int Pc_LooseImageOverridePath(s32 fileIdx, char* out, size_t outSize)
{
    const s_FileInfo* file;
    char              base[160];
    char              folder[16];
    char              name[32];

    if (out == NULL || outSize == 0) return 0;
    out[0] = '\0';

    if (!g_PcConfig.allowLooseFiles) return 0;
    if (fileIdx < 0 || fileIdx >= FS_FILE_COUNT) return 0;

    file = &g_FileTable[fileIdx];
    Loose_BasePathForFile(file, 1, base, sizeof(base), folder, sizeof(folder),
                          name, sizeof(name));

    /* A per-CLUT-row set replaces one palette at a time, but a single-palette
     * TIM (every paper map is one) draws through row 0 — so p00 IS its whole
     * image, and it outranks the whole-image forms exactly as in PostLoadTim. */
    if (Loose_HasPerRow(base))
    {
        char  p[176];
        FILE* f;

        snprintf(p, sizeof(p), "%s.p00.dds", base);
        f = Loose_FOpen(p, "rb");
        if (f == NULL)
        {
            snprintf(p, sizeof(p), "%s.p00.png", base);
            f = Loose_FOpen(p, "rb");
        }
        if (f != NULL)
        {
            fclose(f);
            snprintf(out, outSize, "%s", p);
            return 1;
        }
    }

    return Loose_ResolveWhole(base, out, outSize);
}

int g_PcTextureToolUsed = 0;

/* The disc folder a TIM lives in ("BG"), by its name, for the texture tool's
 * saved files to mirror the disc. */
int Pc_LooseFolderForName(const char* timName, char* outFolder, size_t outFolderSize)
{
    s32 i;

    for (i = 0; i < FS_FILE_COUNT; i++)
    {
        char name[32];

        Fs_GetFileInfoName(name, &g_FileTable[i]);
        if (strcmp(name, timName) == 0)
        {
            char base[160];

            Loose_BasePathForFile(&g_FileTable[i], 0, base, sizeof(base), outFolder, outFolderSize, name, sizeof(name));
            return 1;
        }
    }
    return 0;
}

/* The queue's own whole-file read (64MB cap, failures logged), for the same
 * outside-the-queue consumers. Caller frees. */
unsigned char* Pc_LooseSlurp(const char* path, long* outSize)
{
    return PcFile_Slurp(path, outSize);
}
#endif

#ifdef SH_PC_PORT
/* Set to 1 by the byte-replace loose path below when it fully populates
 * entry->data from disk without issuing a CdRead. Fs_QueueUpdateRead reads
 * this to skip the Sync state — with no CD command enqueued, CdReadSync
 * would return NO_VALUE and drop the read into a Reset loop that never
 * completes (see fsqueue_2.c). Cleared on every entry so disc/hi-res reads
 * (which DO issue a CdRead and must Sync) are unaffected. */
int g_FsLooseReadComplete = 0;
#endif

bool Fs_QueueTickRead(s_FsQueueEntry* entry)
{
    s32 sectorCount;

#ifdef SH_PC_PORT
    g_FsLooseReadComplete = 0;
#endif

    // Round up to sector boundary. Masking not needed because of `>> 11` below.
    sectorCount = ((entry->info->blockCount * FS_BLOCK_SIZE) + FS_SECTOR_SIZE) - 1;

    // Overflow check?
    if (sectorCount < 0)
    {
        sectorCount += FS_SECTOR_SIZE - 1;
    }

#ifdef SH_PC_PORT
    /* Loose-file override: when allow_loose_files is enabled, probe
     * gamedata/load/{FOLDER}/{NAME}{EXT} on disk. If present, slurp it
     * directly into the queue entry's buffer and skip the CD read. This
     * is how the texture-mod pipeline replaces individual TIM/TMD/etc.
     * files without rebuilding the .bin image.
     *
     * One fopen("rb") per asset load. If the file isn't there the open
     * fails immediately and we fall through to the original CdRead path.
     * No stat / no caching — the OS handles directory caching for us.
     *
     * Logging:
     *   [LOOSE/INIT]  one-shot config status
     *   [LOOSE]       hit, byte-replace
     *   [LOOSE/HIRES] hit, deferred to PostLoadTim for hi-res override
     *   [LOOSE/MISS]  fopen failed (gated, capped at 32 entries)
     *   [LOOSE/WARN]  unexpected: short read, fseek failure, etc.
     *   [LOOSE/SUMMARY] periodic: hits/misses/hires/warnings counts
     * Set env var SH_LOOSE_VERBOSE=1 to log every miss (useful when
     * debugging which exact paths the engine is probing). */
    {
        static int s_looseInitLogged = 0;
        if (!s_looseInitLogged)
        {
            s_looseInitLogged = 1;
            const char* verb = getenv("SH_LOOSE_VERBOSE");
            SH_DBG("[LOOSE/INIT] allow_loose_files=%d  base=gamedata/load/  verbose=%s",
                g_PcConfig.allowLooseFiles,
                (verb && verb[0] && verb[0] != '0') ? "yes" : "no");
        }
    }
    if (g_PcConfig.allowLooseFiles && entry->info != NULL)
    {
        s_FileInfo* file = entry->info;
        char strippedFolder[16];
        char nameBuf[32];
        char loosePath[160];
        FILE* lf;

        Loose_BasePathForFile(file, entry->postLoad == FsQueuePostLoadType_Tim,
                              loosePath, sizeof(loosePath),
                              strippedFolder, sizeof(strippedFolder),
                              nameBuf, sizeof(nameBuf));

        static int s_hits = 0;
        static int s_misses = 0;
        static int s_hires = 0;
        static int s_warns = 0;

        /* Hi-res PNG override under gamedata/load/ — registers as a hi-res
         * override (PNG's true 8-bit alpha), never a byte-replace. The disc
         * file still loads so the engine picks the native VRAM rect; PostLoadTim
         * then registers the PNG against it. Takes precedence over a same-name
         * loose file. Two accepted names, in priority order:
         *   1. "<discname>.png"   e.g. DRU02F.TIM.png  (full disc name + .png)
         *   2. "<basename>.png"   e.g. DRU02F.png       (extension replaced —
         *      the intuitive name for replacing DRU02F.TIM with a PNG). */
        int pngOverride = 0;
        /* Only TIM reads run Fs_QueuePostLoadTim — the sole pop site for the
         * hi-res stash. Probing for a non-TIM entry both leaks a HiresPending
         * slot forever and lets a texture pack's stem PNG (CHARA/HERO.png)
         * suppress the loose byte-replace of a same-stem ILM. */
        if (entry->postLoad == FsQueuePostLoadType_Tim)
        {
            char pngPath[176];
            FILE* pf;

            /* Probe (cheapest first) any override form. A per-CLUT-row set
             * always ships row 0, so "{base}.p00.png" is the per-row gate;
             * then the two whole-image forms "{base}.png" and "{stem}.png".
             * If any exists, stash the BASE disc path — PostLoadTim resolves
             * the exact form (per-row overlay vs whole-image replace). */
            snprintf(pngPath, sizeof(pngPath), "%s.p00.png", loosePath);
            pf = Loose_FOpen(pngPath, "rb");

            if (pf == NULL)
            {
                snprintf(pngPath, sizeof(pngPath), "%s.p00.dds", loosePath);
                pf = Loose_FOpen(pngPath, "rb");
            }

            if (pf == NULL)
            {
                snprintf(pngPath, sizeof(pngPath), "%s.png", loosePath);
                pf = Loose_FOpen(pngPath, "rb");
            }

            if (pf == NULL)
            {
                snprintf(pngPath, sizeof(pngPath), "%s.dds", loosePath);
                pf = Loose_FOpen(pngPath, "rb");
            }

            if (pf == NULL)
            {
                char baseName[32];
                size_t bn = 0;
                while (bn < sizeof(baseName) - 1 && nameBuf[bn] != '\0' && nameBuf[bn] != '.')
                {
                    baseName[bn] = nameBuf[bn];
                    bn++;
                }
                baseName[bn] = '\0';
                snprintf(pngPath, sizeof(pngPath), "gamedata/load/%s/%s.png",
                         strippedFolder, baseName);
                pf = Loose_FOpen(pngPath, "rb");

                /* A stem-form mod may ship ONLY the .dds — without this probe
                 * it would never be detected/stashed at all. */
                if (pf == NULL)
                {
                    snprintf(pngPath, sizeof(pngPath), "gamedata/load/%s/%s.dds",
                             strippedFolder, baseName);
                    pf = Loose_FOpen(pngPath, "rb");
                }
                if (pf == NULL)
                {
                    snprintf(pngPath, sizeof(pngPath), "gamedata/load/%s/%s_reference.dds",
                             strippedFolder, baseName);
                    pf = Loose_FOpen(pngPath, "rb");
                }
                if (pf == NULL)
                {
                    snprintf(pngPath, sizeof(pngPath), "gamedata/load/%s/%s_reference.png",
                             strippedFolder, baseName);
                    pf = Loose_FOpen(pngPath, "rb");
                }
            }

            if (pf != NULL)
            {
                fclose(pf);
                HiresPending_Stash(entry, loosePath);
                pngOverride = 1;
                s_hires++;
                if (s_hires <= 64)
                {
                    SH_DBG("[LOOSE/HIRES] %s: override present; deferring to PostLoadTim",
                           loosePath);
                }
            }
        }

        lf = pngOverride ? NULL : Loose_FOpen(loosePath, "rb");
        if (lf != NULL)
        {
            size_t bufSize = (size_t)ALIGN(file->blockCount * FS_BLOCK_SIZE, FS_SECTOR_SIZE);
            /* A registered big-model destination raises the gate to its real
             * capacity; unregistered destinations keep the table-size gate. */
            {
                size_t bigCap = Pc_BigLm_DestCapacity(entry->data);
                if (bigCap > bufSize)
                {
                    bufSize = bigCap;
                }
                /* Same lift for oversized ITEM TMDs (pc_big_tmd.c). Returns 0
                 * for FS_BUFFER_5 and every other unregistered pointer, so the
                 * stock item path keeps the exact table-size gate. */
                bigCap = Pc_BigTmd_DestCapacity(entry->data);
                if (bigCap > bufSize)
                {
                    bufSize = bigCap;
                }
                /* Same lift for oversized map chunks (pc_big_ipd.c). The slot
                 * was already grown by Ipd_LoadStart, so this reports the real
                 * destination size; unregistered pointers return 0 and keep the
                 * table-size gate. */
                bigCap = Pc_BigIpd_DestCapacity(entry->data);
                if (bigCap > bufSize)
                {
                    bufSize = bigCap;
                }
            }
            /* Probe loose file size. If it overflows the disc-image buffer
             * slot, we cannot byte-replace; treat it as a hi-res TIM and
             * defer to PostLoadTim. */
            long fileSize = 0;
            int seekFailed = 0;
            if (fseek(lf, 0, SEEK_END) == 0)
            {
                fileSize = ftell(lf);
                if (fseek(lf, 0, SEEK_SET) != 0) seekFailed = 1;
            }
            else
            {
                seekFailed = 1;
            }
            if (seekFailed)
            {
                s_warns++;
                SH_DBG("[LOOSE/WARN] %s: fseek/ftell failed (errno=%d %s)",
                       loosePath, errno, strerror(errno));
            }

            if (fileSize > 0 && (size_t)fileSize > bufSize)
            {
                fclose(lf);
                /* Same postLoadType gate as the probe block above: a stash
                 * for a non-TIM entry is never popped. An oversized loose
                 * file for a non-TIM read that pc_big_lm did not accept is
                 * loudly ignored — the disc file loads instead. */
                if (entry->postLoad == FsQueuePostLoadType_Tim)
                {
                    HiresPending_Stash(entry, loosePath);
                    s_hires++;
                    if (s_hires <= 64)
                    {
                        SH_DBG("[LOOSE/HIRES] %s (%ld bytes) > buf %u; deferring to PostLoadTim for hi-res override",
                               loosePath, fileSize, (unsigned)bufSize);
                    }
                }
                else
                {
                    s_warns++;
                    SH_DBG("[LOOSE/WARN] %s (%ld bytes) > buf %u for non-TIM read; ignoring loose file",
                           loosePath, fileSize, (unsigned)bufSize);
                }
                /* Fall through to CdRead so the disc TIM populates entry->data
                 * for native VRAM upload (hi-res override is registered later
                 * with the engine's chosen target rect). */
            }
            else
            {
                size_t got = fread(entry->data, 1, bufSize, lf);
                fclose(lf);
                s_hits++;
                if (s_hits <= 64)
                {
                    SH_DBG("[LOOSE] hit: %s -> %u/%u bytes (file=%ld)",
                           loosePath, (unsigned)got, (unsigned)bufSize, fileSize);
                }
                if (got == 0)
                {
                    s_warns++;
                    SH_DBG("[LOOSE/WARN] %s: fread returned 0 (errno=%d %s) — falling back to disc",
                           loosePath, errno, strerror(errno));
                    /* zero-byte read means the loose file is empty/unreadable;
                     * don't return — fall through to CdRead so we don't render
                     * uninitialized buffer contents. */
                }
                else
                {
                    if (got < bufSize && fileSize > 0 && (long)got < fileSize)
                    {
                        s_warns++;
                        SH_DBG("[LOOSE/WARN] %s: short read %u of %ld bytes (errno=%d %s)",
                               loosePath, (unsigned)got, fileSize, errno, strerror(errno));
                    }
                    (void)got;
                    /* Log-only modded-LM diagnostic (lm_reformat.c). Big-lm
                     * destinations already passed the stricter skeletal
                     * validation before Redirect handed them out. */
                    {
                        extern void Lm_LooseValidateDiag(const void* raw, u32 fileSize, const char* name);
                        if (fileSize > 0 && Pc_BigLm_DestCapacity(entry->data) == 0)
                        {
                            Lm_LooseValidateDiag(entry->data, (u32)fileSize, loosePath);
                        }
                    }
                    g_FsLooseReadComplete = 1;
                    return true;
                }
            }
        }
        else if (!pngOverride)
        {
            s_misses++;
            const char* verb = getenv("SH_LOOSE_VERBOSE");
            int verbose = (verb && verb[0] && verb[0] != '0');
            if (verbose && s_misses <= 256)
            {
                SH_DBG("[LOOSE/MISS] %s (errno=%d %s)",
                       loosePath, errno, strerror(errno));
            }
        }

        /* Periodic summary every 64 probes — survives long sessions
         * without flooding the log. */
        {
            int total = s_hits + s_misses + s_hires + s_warns;
            if (total > 0 && (total % 64) == 0)
            {
                SH_DBG("[LOOSE/SUMMARY] %d hits, %d misses, %d hi-res, %d warnings (cumulative)",
                       s_hits, s_misses, s_hires, s_warns);
            }
        }
    }
#endif

#ifdef SH_PC_PORT
    /* A file the disc lists with no blocks (USA ANIM/HB_M1S04.ANM, so any boot
     * straight into map1_s04) has nothing to read. Asking the drive for zero
     * sectors left a read that never finished: every retry copied one more
     * sector past the buffer, on through the end of PSX RAM and over the
     * globals behind it, and the map boot died on whichever it used first. */
    if ((sectorCount >> FS_SECTOR_SHIFT) <= 0)
    {
        g_FsLooseReadComplete = 1;
        return true;
    }
#endif

    return CdRead(sectorCount >> FS_SECTOR_SHIFT, (u32*)entry->data, CdlModeSpeed);
}

bool Fs_QueueResetTick(s_FsQueueEntry* entry)
{
    bool result;

    result = false;

    g_FsQueue.resetTimer0++;

    if (g_FsQueue.resetTimer0 >= 8)
    {
        result                = true;
        g_FsQueue.resetTimer0 = 0;
        g_FsQueue.resetTimer1++;

        if (g_FsQueue.resetTimer1 >= 9)
        {
            if (CdReset(0) == 1)
            {
                g_FsQueue.resetTimer1 = 0;
            }
            else
            {
                result = false;
            }
        }
    }

    return result;
}

bool Fs_QueueTickReadPcDrv(s_FsQueueEntry* entry)
{
    s32         handle;
    s32         temp;
    s32         retry;
    bool        result;
    s_FileInfo* file = entry->info;
    char        pathBuf[64];
    char        nameBuf[32];

    result = false;

    strcpy(pathBuf, "sim:.\\DATA");
    strcat(pathBuf, g_FilePaths[file->pathIdx]);
    Fs_GetFileInfoName(nameBuf, file);
    strcat(pathBuf, nameBuf);

    for (retry = 0; retry <= 2; retry++)
    {
        handle = open(pathBuf, O_NOBUF | O_RDONLY);
        if (handle == NO_VALUE)
        {
            continue;
        }

        temp = read(handle,entry->data, ALIGN(file->blockCount * FS_BLOCK_SIZE, FS_SECTOR_SIZE));
        if (temp == NO_VALUE)
        {
            continue;
        }

        do
        {
            temp = close(handle);
        }
        while (temp == NO_VALUE);

        result = true;
        break;
    }

    return result;
}

#ifdef SH_PC_PORT
/* Per-tick texture-pack compose budget.
 *
 * One multi-palette TIM can trigger a canvas compose for EVERY CLUT row it
 * carries — up to 16 PNG-decode + upscale + GL-upload rounds inside a single
 * post-load, which is the 200-300ms hitch on room entry and exterior chunk
 * stream-in. Only this many composes run per queue tick; the rest resume on
 * later ticks (see the resume cursor in Fs_QueuePostLoadTim).
 *
 * A deferred row is never dropped: the post-load reports NOT done, so
 * Fs_QueueUpdate leaves postLoad.idx parked on the entry with postLoadState
 * still Exec and re-enters here next tick. Fs_QueueGetLength() therefore still
 * counts the entry, so every blocking waiter (Fs_QueueWaitForEmpty,
 * Fs_QueueChunksLoad, the queue-full wait in Fs_QueueEnqueue) keeps ticking
 * until the last row is composed. The budget is refilled below on every tick,
 * so each visit makes forward progress and the loop always terminates. */
/* SCOPE: the VRAM-rect branch below only. The pool-slot branch no longer
 * composes here at all (pc_port/src/texpack_lazy.c) - its rows compose from
 * the frame pump when a prim actually samples them. The VRAM branch cannot
 * take the same treatment: it composes under HiresOverride_SetForceNearestUpload,
 * set and cleared around this registration, and moving it out of that window
 * re-opens the gutterless-glyph ghost text on FONT16/FONT24. */
#define FSQ_TEXPACK_COMPOSE_BUDGET 2
static int s_texpackComposeBudget = 0;

/* Where the deferred post-load resumes. Keyed on BOTH the entry and the
 * post-load index it was parked at, and cleared on entry to every
 * Fs_QueuePostLoadTim call, so a recycled queue slot can never be mistaken for
 * the deferred one. */
static const s_FsQueueEntry* s_composeResumeEntry = NULL;
static s32                   s_composeResumeIdx   = 0;
static s32                   s_composeResumeRow   = 0;

/* A texture pack that replaces SOME palette rows of a sheet but not others is
 * indistinguishable in the log from one that replaces all of them: the rows it
 * covers are announced, the rows it misses are silent, and the missing ones only
 * show up as one body region of a monster staying at native resolution while the
 * rest is HD. Naming them costs one line per partially covered upload and turns
 * "which palette does this body part use, and does the pack ship it" from an
 * offline hash hunt into a grep. Only PARTIAL coverage is reported — a sheet the
 * pack does not touch at all is the normal case and would flood the log.
 *
 * A row set split across ticks by the compose budget reports in two halves; each
 * half is honest about the rows it visited. */
static void TexPack_ReportUncoveredRows(const s_FsQueueEntry* entry, s32 slotId,
                                        u32 missMask, s32 matched)
{
    static s32 s_uncoveredLog = 0;
    char       timName[16] = { 0 };
    char       rowList[80];
    s32        len = 0;
    s32        r;

    if (missMask == 0 || matched == 0 || s_uncoveredLog >= 64) return;
    s_uncoveredLog++;

    if (FSQ_INFO_VALID(entry->info))
    {
        Fs_GetFileInfoName(timName, entry->info);
    }

    rowList[0] = '\0';
    for (r = 0; r < 32; r++)
    {
        if (!(missMask & (1u << r))) continue;
        len += snprintf(&rowList[len], sizeof(rowList) - (size_t)len,
                        (len == 0) ? "%d" : ",%d", (int)r);
        if (len >= (s32)sizeof(rowList) - 8) break;
    }

    if (slotId >= 0)
    {
        SH_DBG("[TEXPACK] %.8s (pool slot %d): pack covers %d CLUT row(s), NO replacement for row(s) %s — those rows keep native art",
               timName, (int)slotId, (int)matched, rowList);
    }
    else
    {
        SH_DBG("[TEXPACK] %.8s (VRAM): pack covers %d CLUT row(s), NO replacement for row(s) %s — those rows keep native art",
               timName, (int)matched, rowList);
    }
}
#endif

bool Fs_QueueUpdatePostLoad(s_FsQueueEntry* entry)
{
    bool result;
    s32  state;
    u8   postLoad;

    result = false;
    state  = g_FsQueue.postLoadState;

#ifdef SH_PC_PORT
    s_texpackComposeBudget = FSQ_TEXPACK_COMPOSE_BUDGET;
#endif

    switch (state)
    {
        case FsQueuePostLoadState_Init:
            if (entry->allocate)
            {
                g_FsQueue.postLoadState = FsQueuePostLoadState_Skip;
            }
            else
            {
                g_FsQueue.postLoadState = FsQueuePostLoadState_Exec;
            }
            break;

        // Do nothing.
        case FsQueuePostLoadState_Skip:
            break;

        case FsQueuePostLoadState_Exec:
            postLoad = entry->postLoad;

            switch (postLoad)
            {
                case FsQueuePostLoadType_None:
                    result = true;
                    break;

                case FsQueuePostLoadType_Tim:
                    result = Fs_QueuePostLoadTim(entry);
                    break;

                case FsQueuePostLoadType_Anm:
                    result = Fs_QueuePostLoadAnm(entry);
                    break;

                default:
                    break;
            }
            break;

        default:
            break;
    }

    return result;
}

bool Fs_QueuePostLoadTim(s_FsQueueEntry* entry)
{
    TIM_IMAGE tim;
    RECT      tempRect;
#ifdef SH_PC_PORT
    RECT      pixelRect = {0};
    RECT      clutRect = {0};
    bool      haveClut = false;
    int       discBitDepth = 0;
    /* Virtual chunk-pool slot (resident_textures; encoding in
     * hires_override.h): clutY names a VRAM row that doesn't exist. Skip
     * both VRAM uploads — the pixel rect aliases a real pool page and would
     * stomp it — and instead decode the TIM straight into the slot's
     * persistent GL texture. */
    bool      pcVirtualSlot = entry->extra.image.u != UCHAR_MAX &&
                              entry->extra.image.clutY >= HIRES_POOL_CLUT_ROW_BASE;
    /* First CLUT row still owed from a previous tick that ran out of compose
     * budget. Non-zero means VRAM, the loose overrides and the base pool
     * registration all already happened on that first pass — only the
     * outstanding pack rows are redone here, and redoing the rest would undo
     * the rows already composed. */
    s32       composeResume = (s_composeResumeEntry == entry &&
                               s_composeResumeIdx == g_FsQueue.postLoad.idx)
                                  ? s_composeResumeRow : 0;

    s_composeResumeEntry = NULL;
#endif

    OpenTIM((u64*)entry->externalData);
    ReadTIM(&tim);

    tempRect = *tim.prect;
    if (entry->extra.image.u != UCHAR_MAX)
    {
        // This contraption simply extracts XY from tPage value.
        // For some reason it seems to be byte swapped, or maybe tPage is stored as u8[2]?
        // Same as `tempRect.x = (entry->extra.image.tPage & 0x0F) * 64` for normal tPage.
        tempRect.x = entry->extra.image.u + ((entry->extra.image.tPage[1] & 0xF) << 6);

        // Same as `tempRect.y = (entry->extra.image.tPage & 0x10) * 16` for normal tPage.
        tempRect.y = entry->extra.image.v + ((entry->extra.image.tPage[1] << 4) & 0x100);
    }

#ifdef SH_PC_PORT
    if (FSQ_INFO_VALID(entry->info) &&
        (int)(entry->info - &g_FileTable[0]) == FILE_1ST_FONT16_TIM)
    {
        /* A font pack built for the other region stores the same glyphs in a
         * different shape, and the destination comes from the descriptor
         * rather than the file, so it would smear across VRAM. Re-lay it to
         * the active layout first; a pack already in the right shape, which is
         * every pack in use today, is left untouched. */
        void* pix = tim.paddr;
        int   fw  = tim.prect->w;
        int   fh  = tim.prect->h;

        if (Font_FitAtlasToLayout(&pix, &fw, &fh))
        {
            tim.paddr   = (u_long*)pix;
            tempRect.w  = (short)fw;
            tempRect.h  = (short)fh;
        }

        /* A pack language ships no FONT16 of its own: build its letterforms
         * into the atlas pixels right before upload. Covers every FONT16
         * reload site (boot, Konami, title, save-select) since they all pass
         * through here, and dispatches on which pack is active -- Polish adds
         * a few cells, Russian replaces the atlas. */
        if ((Pc_LangPackActive() || Pc_RuActive()) && !Font_HiresGridLive())
        {
            /* Not while the pinned grid carries the pack's cells: this strip
             * is not what the pack draws, and the patchers would only report
             * that a strip has no room for them. */
            Font_PatchPackGlyphs(tim.paddr, fw, fh);
        }
    }

    /* A resumed post-load already uploaded this TIM to VRAM on its first pass. */
    if (!pcVirtualSlot && !composeResume)
#endif
    {
        LoadImage(&tempRect, tim.paddr);
    }
#ifdef SH_PC_PORT
    pixelRect = tempRect;
    /* tim.mode bits 0-2: 0=4bpp, 1=8bpp, 2=16bpp, 3=24bpp. */
    {
        int code = (int)(tim.mode & 0x7);
        discBitDepth = (code == 0) ? 4 : (code == 1) ? 8 :
                       (code == 2) ? 16 : (code == 3) ? 24 : 0;
    }
#endif

    if (tim.caddr != NULL)
    {
        tempRect = *tim.crect;
        if (entry->extra.image.clutX != NO_VALUE)
        {
            tempRect.x = entry->extra.image.clutX;
            tempRect.y = entry->extra.image.clutY;
        }

#ifdef SH_PC_PORT
        if (!pcVirtualSlot && !composeResume)
#endif
        {
            LoadImage(&tempRect, tim.caddr);
        }
#ifdef SH_PC_PORT
        clutRect = tempRect;
        haveClut = true;
#endif
    }
#ifdef SH_PC_PORT

    /* Texture dump (dump_textures): hand this upload to the dumper, which crops
     * it to the pieces the geometry that names this TIM actually draws. Sits
     * ABOVE the pool/VRAM split on purpose — every texture class goes through
     * here with the same (pixels, palette, bpp) triple the pack matcher hashes,
     * so one call site covers chara pool, VRAM-resident and BG chunks and the
     * dumps are guaranteed to be loadable back. The file name is what ties the
     * upload to the geometry TexPack_DumpScanLm registered at LM load. A resumed
     * post-load already dumped this TIM on its first pass. */
    if (g_PcConfig.dumpTextures && !composeResume && discBitDepth > 0)
    {
        char timName[16] = { 0 };
        int  clutW = (tim.caddr != NULL && tim.crect != NULL) ? (int)tim.crect->w : 0;
        int  rows  = (haveClut && tim.crect != NULL) ? (int)clutRect.h : 1;

        if (FSQ_INFO_VALID(entry->info))
        {
            Fs_GetFileInfoName(timName, entry->info);
        }
        TexPack_DumpUpload(timName, (const unsigned char*)tim.paddr,
                           (int)pixelRect.w, (int)pixelRect.h,
                           (const unsigned short*)tim.caddr, clutW, rows, discBitDepth);
    }

    /* Point-sample the font atlas: an HD font pack paints gutterless glyph cells
     * edge-to-edge, so bilinear sampling bleeds the neighbour glyph's ink across
     * the cell boundary ("ghost text" beside A/O). Force GL_NEAREST for the font
     * TIMs only (FONT16 = the 12x16 menu/UI/dialogue font; FONT24 = credits) —
     * every other override keeps bilinear. Cleared before return. */
    {
        int fidx = FSQ_INFO_VALID(entry->info) ? (int)(entry->info - &g_FileTable[0]) : -1;
        HiresOverride_SetForceNearestUpload(
            fidx == FILE_1ST_FONT16_TIM || fidx == FILE_TIM_FONT24_TIM);
    }

    /* Virtual pool slot: decode the TIM (or a loose PNG/TIM replacement)
     * into the slot's persistent GL texture. slotId comes from the synthetic
     * clutY the slot was initialized with; native pixel dims come from the
     * disc TIM so replacement UVs map 0..1 over the original. */
    if (pcVirtualSlot)
    {
        /* Inverse of the slot-id encoding in hires_override.h: the id is
         * split across 16-row-spaced clutY groups and the clutX cell bits. */
        s32 slotId = (((s32)entry->extra.image.clutY - HIRES_POOL_CLUT_ROW_BASE)
                      / HIRES_POOL_MAX_ROWS) * 64
                   + ((s32)entry->extra.image.clutX / 16);
        /* Only PostLoadTim ever sees the disc TIM's real CLUT rect; record it
         * so the restamp path can relate ABSOLUTE prim cluts to this slot. */
        if (haveClut)
        {
            extern void HiresOverride_PoolSlotSetNativeClut(int, int, int);
            HiresOverride_PoolSlotSetNativeClut(slotId, (int)clutRect.x, (int)clutRect.y);
        }
        int nativeW = (discBitDepth == 4)  ? (int)pixelRect.w * 4 :
                      (discBitDepth == 8)  ? (int)pixelRect.w * 2 :
                      (discBitDepth == 24) ? ((int)pixelRect.w * 2) / 3 :
                                             (int)pixelRect.w;
        int nativeH = (int)pixelRect.h;
        const char* loosePath = HiresPending_PopPath(entry);
        /* Piece replacements: a folder named after the TIM, beside it. */
        {
            extern void HiresOverride_PoolSlotSetPieces(int slotId, const char* dir);
            char        pieceDir[176], pieceFolder[16], pieceName[32];
            char*       dot;

            /* Asked with loose files off too: the port's own pieces live
             * under the same names. */
            if (FSQ_INFO_VALID(entry->info))
            {
                Loose_BasePathForFile(entry->info, 0, pieceDir, sizeof(pieceDir), pieceFolder, sizeof(pieceFolder),
                                      pieceName, sizeof(pieceName));
                dot = strrchr(pieceDir, '.');
                if (dot != NULL && strchr(dot, '/') == NULL)
                    *dot = '\0';
                HiresOverride_PoolSlotSetPieces(slotId, pieceDir);
            }
            else
            {
                HiresOverride_PoolSlotSetPieces(slotId, NULL);
            }
        }
        int registered = 0;
        /* Ownership is enforced inside HiresPending_PopPath now (file-keyed +
         * name-checked), so every pop site is covered, not just this one. */
        int perRow = Loose_HasPerRow(loosePath);

        if (discBitDepth <= 0 || !FSQ_INFO_VALID(entry->info))
        {
            SH_DBG("[POOLTEX] slot %d: bad TIM (mode=%u) or invalid info — not registered",
                   slotId, (unsigned)tim.mode);
        }
        else
        {
            /* Whole-image loose replacement (no per-row set): a single palette
             * covers the slot — ideal for the many single-CLUT-row monsters
             * (CLD1/ICU/...). A per-row set instead overlays onto the disc base
             * below, so untouched palette rows keep the native art. */
            if (!perRow && loosePath != NULL && loosePath[0] != '\0')
            {
                char whole[176];
                if (Loose_ResolveWhole(loosePath, whole, sizeof(whole)))
                {
                    long           lsz  = 0;
                    unsigned char* lbuf = PcFile_Slurp(whole, &lsz);
                    if (lbuf != NULL)
                    {
                        SH_DBG("[POOLTEX] slot %d: loose replacement %s", slotId, whole);
                        HiresOverride_PbrBegin(whole);
                        registered = HiresOverride_PoolSlotRegister(
                            slotId, lbuf, (unsigned int)lsz, nativeW, nativeH) == 0;
                        HiresOverride_PbrEnd();
                        free(lbuf);
                    }
                    if (!registered)
                    {
                        SH_DBG("[POOLTEX] slot %d: loose %s unusable — falling back to disc TIM",
                               slotId, whole);
                    }
                    else
                    {
                        extern void HiresOverride_PoolSlotSetLoose(int slotId);
                        int rows = (haveClut && tim.crect != NULL) ? (int)clutRect.h : 1;
                        int r;

                        HiresOverride_PoolSlotSetLoose(slotId);
                        if (rows > HIRES_POOL_MAX_ROWS) rows = HIRES_POOL_MAX_ROWS;
                        for (r = 1; r < rows; r++)
                        {
                            char           pr[192];
                            int            form = Loose_CompositeRow(whole, r, pr, sizeof(pr));
                            long           psz  = 0;
                            unsigned char* pbuf = form ? PcFile_Slurp(pr, &psz) : NULL;

                            if (pbuf == NULL) continue;
                            /* The composite's material maps serve its other colours too. */
                            HiresOverride_PbrBegin(whole);
                            if (form == 2)
                                HiresOverride_PoolSlotRegisterDdsKeyed(
                                    slotId, r, pbuf, (size_t)psz, nativeW, nativeH, 0);
                            else
                                HiresOverride_PoolSlotLoosePngRow(
                                    slotId, r, pbuf, (unsigned int)psz, nativeW, nativeH);
                            HiresOverride_PbrEnd();
                            free(pbuf);
                        }
                    }
                }
            }

            /* Base content first — the disc TIM, one texture per CLUT row
             * (prims select palette rows with baked clut deltas). A whole-image
             * loose replacement above fully covers the slot instead. */
            if (!registered)
            {
                /* Skipped when resuming: this rewrites EVERY row of the slot with
                 * the disc art, which would wipe the pack rows the earlier tick
                 * already composed. */
                if (!composeResume)
                {
                    unsigned int discSize = (unsigned int)ALIGN(
                        entry->info->blockCount * FS_BLOCK_SIZE, FS_SECTOR_SIZE);
                    HiresOverride_PoolSlotRegister(slotId, (const unsigned char*)entry->externalData,
                                                   discSize, nativeW, nativeH);
                }

                /* Per-CLUT-row loose overlay: replace only the palette rows the
                 * modder supplied ("{base}.pNN.png"); untouched rows keep the
                 * disc art. This is what recolours a whole multi-CLUT monster
                 * region-by-region. */
                int looseRowsApplied = 0;
                if (perRow)
                {
                    int rows = (haveClut && tim.crect != NULL) ? (int)clutRect.h : 1;
                    int r;

                    if (rows < 1) rows = 1;
                    if (rows > HIRES_POOL_MAX_ROWS) rows = HIRES_POOL_MAX_ROWS;

                    for (r = 0; r < rows; r++)
                    {
                        char  pr[176];
                        FILE* chk;
                        /* BC7 .dds row first (a full compressed image for palette
                         * r, 4x cheaper than RGBA): when both ship, .dds wins. */
                        int   ddsRow = 1;
                        snprintf(pr, sizeof(pr), "%s.p%02d.dds", loosePath, r);
                        chk = Loose_FOpen(pr, "rb");
                        if (chk == NULL)
                        {
                            snprintf(pr, sizeof(pr), "%s.p%02d.png", loosePath, r);
                            chk = Loose_FOpen(pr, "rb");
                            ddsRow = 0;
                        }
                        if (chk == NULL) continue; /* row not supplied — keep disc art */
                        fclose(chk);
                        {
                            long           psz  = 0;
                            unsigned char* pbuf = PcFile_Slurp(pr, &psz);
                            if (pbuf != NULL)
                            {
                                int ok;
                                HiresOverride_PbrBegin(pr);
                                ok = ddsRow
                                    ? (HiresOverride_PoolSlotRegisterDdsKeyed(
                                           slotId, r, pbuf, (size_t)psz, nativeW, nativeH, 0) == 0)
                                    : (HiresOverride_PoolSlotLoosePngRow(
                                           slotId, r, pbuf, (unsigned int)psz, nativeW, nativeH) == 0);
                                HiresOverride_PbrEnd();
                                if (ok) looseRowsApplied++;
                                free(pbuf);
                            }
                        }
                    }
                    if (looseRowsApplied > 0)
                    {
                        extern void HiresOverride_PoolSlotSetLoose(int slotId);
                        HiresOverride_PoolSlotSetLoose(slotId);
                        SH_DBG("[POOLTEX] slot %d: %d loose CLUT-row override(s) from %s",
                               slotId, looseRowsApplied, loosePath);
                    }
                }

                /* DuckStation texture pack: DEMAND-DRIVEN (pc_port/src/texpack_lazy.c).
                 * An explicit loose per-row override still wins for this slot.
                 *
                 * Composing every CLUT row here was the load hitch. The per-tick
                 * compose budget above is bypassed roughly 1000x: it is refilled at
                 * the top of EVERY Fs_QueueUpdatePostLoad, and Gfx_InGameDraw runs
                 * 2 passes x up to 500 Fs_QueueUpdate() calls synchronously inside
                 * one frame, so a cell crossing ran hundreds of ~7.6ms composes in a
                 * single frame (worst measured ~1.36s). On top of that a measured
                 * mean 9.23 rows/slot were composed when only 2-3 are ever drawn.
                 *
                 * So retain the compose inputs and let the rows a prim actually
                 * SAMPLES compose from the frame pump. Until a row composes it draws
                 * the disc art HiresOverride_PoolSlotRegister uploaded above at
                 * native resolution - right art, right palette, no hole - so the only
                 * visible cost is HD pop-in. PRECONDITION: that base registration
                 * succeeded. Its return value is ignored above, and on failure
                 * glTexture[row] stays 0 and the prim gets no override at all (raw
                 * VRAM art), exactly as before packs existed.
                 *
                 * tim.paddr and tim.caddr point INTO entry->externalData, which the
                 * queue hands to the next file it reads, so the retain COPIES both
                 * blocks rather than holding pointers. */
                /* The texture tool shows and saves the disc art, so once it has
                 * been opened the art is kept with no pack installed too. */
                if (!looseRowsApplied && (TexPack_HasEntries() || g_PcTextureToolUsed))
                {
                    int  clutW = (tim.caddr != NULL && tim.crect != NULL) ? (int)tim.crect->w : 0;
                    int  rows  = (haveClut && tim.crect != NULL) ? (int)clutRect.h : 1;
                    char timName[16] = { 0 };

                    if (rows < 1) rows = 1;
                    if (rows > HIRES_POOL_MAX_ROWS) rows = HIRES_POOL_MAX_ROWS;

                    if (FSQ_INFO_VALID(entry->info))
                    {
                        Fs_GetFileInfoName(timName, entry->info);
                    }

                    TexPackLazy_RegisterSlotSource(
                        slotId, timName,
                        (const unsigned char*)tim.paddr, (int)pixelRect.w, (int)pixelRect.h,
                        (const unsigned short*)tim.caddr, clutW, rows,
                        discBitDepth, nativeW, nativeH);
                }
            }
        }
    }
    else
    /* Hi-res override: if Fs_QueueTickRead detected a loose TIM bigger than
     * the disc buffer, register it now with the rects we just used for the
     * native upload. Sample-time lookup will key by (tpage, clut), which
     * derive from these same coords. */
    {
        const char* base = HiresPending_PopPath(entry);
        int         looseHires = 0;
        int         packCovers = 0;

        /* This upload just rewrote VRAM: any rect-keyed override covering
         * those cells now shows the wrong image. A resumed post-load wrote no
         * VRAM this tick, and invalidating again would drop the pack rows the
         * earlier tick already registered over this very rect. */
        if (!composeResume)
        {
            {
                extern void Pc_PoolStompProbe(int x, int y, int w, int h);
                Pc_PoolStompProbe((int)pixelRect.x, (int)pixelRect.y,
                                  (int)pixelRect.w, (int)pixelRect.h);
            }
            HiresOverride_InvalidateVramRect((int)pixelRect.x, (int)pixelRect.y,
                                             (int)pixelRect.w, (int)pixelRect.h);
            if (haveClut)
            {
                HiresOverride_InvalidateVramRect((int)clutRect.x, (int)clutRect.y,
                                                 (int)clutRect.w, (int)clutRect.h);
            }
        }

        if (base && base[0])
        {
            if (discBitDepth <= 0)
            {
                SH_DBG("[LOOSE/HIRES/SKIP] %s: disc TIM bit-depth unknown (mode=%u); cannot register override",
                       base, (unsigned)tim.mode);
            }
            else if (Loose_HasPerRow(base))
            {
                /* Per-CLUT-row overlay: register each supplied palette row at
                 * its own clut cell (clutRect.y + r), so every body region a
                 * prim draws through row r samples the override; unsupplied
                 * rows fall through to native VRAM. */
                int rows = haveClut ? (int)clutRect.h : 1;
                int r, applied = 0;

                if (rows < 1) rows = 1;
                if (rows > 16) rows = 16;

                for (r = 0; r < rows; r++)
                {
                    char  pr[176];
                    FILE* chk;
                    /* .dds row first: when both ship, .dds wins. */
                    int   ddsRow = 1;
                    snprintf(pr, sizeof(pr), "%s.p%02d.dds", base, r);
                    chk = Loose_FOpen(pr, "rb");
                    if (chk == NULL)
                    {
                        snprintf(pr, sizeof(pr), "%s.p%02d.png", base, r);
                        chk = Loose_FOpen(pr, "rb");
                        ddsRow = 0;
                    }
                    if (chk == NULL) continue;
                    fclose(chk);
                    {
                        long           sz  = 0;
                        unsigned char* buf = PcFile_Slurp(pr, &sz);
                        if (buf != NULL)
                        {
                            char label[24];
                            int  clutY = haveClut ? ((int)clutRect.y + r) : -1;
                            int  clutX = haveClut ? (int)clutRect.x : -1;
                            snprintf(label, sizeof(label), "loose row %d", r);
                            HiresOverride_PbrBegin(pr);
                            if ((ddsRow
                                     ? HiresOverride_RegisterDdsKeyed(
                                           label, buf, (size_t)sz,
                                           (int)pixelRect.x, (int)pixelRect.y,
                                           (int)pixelRect.w, (int)pixelRect.h,
                                           clutX, clutY, discBitDepth, 0)
                                     : HiresOverride_RegisterLoosePngRow(
                                           label, buf, (unsigned int)sz,
                                           (int)pixelRect.x, (int)pixelRect.y,
                                           (int)pixelRect.w, (int)pixelRect.h,
                                           clutX, clutY, discBitDepth)) == 0)
                                applied++;
                            HiresOverride_PbrEnd();
                            free(buf);
                        }
                    }
                }
                if (applied > 0)
                {
                    looseHires = 1;
                    SH_DBG("[LOOSE/HIRES] %s: %d loose CLUT-row override(s)", base, applied);
                }
            }
            else
            {
                /* One whole-image PNG (e.g. BOS.png) with no per-row set replaces
                 * EVERY palette of this texture: register it across all the disc
                 * TIM's clut rows so any palette a prim selects samples it. */
                char whole[176];
                if (Loose_ResolveWhole(base, whole, sizeof(whole)))
                {
                    long           sz  = 0;
                    unsigned char* buf = PcFile_Slurp(whole, &sz);
                    if (buf != NULL)
                    {
                        int cx   = haveClut ? (int)clutRect.x : -1;
                        int cy   = haveClut ? (int)clutRect.y : -1;
                        int rows = haveClut ? (int)clutRect.h : 1;

                        if (rows < 1) rows = 1;
                        if (rows > 16) rows = 16;
                        SH_DBG("[LOOSE/HIRES] registering %s across %d clut row(s): pixelRect=(%d,%d %dx%d) clut=(%d,%d) discBpp=%d",
                            whole, rows,
                            (int)pixelRect.x, (int)pixelRect.y,
                            (int)pixelRect.w, (int)pixelRect.h,
                            cx, cy, discBitDepth);
                        /* A hi-res font pack is built for one region's atlas
                         * shape, and this maps it onto the rect the descriptor
                         * names, so the other region's pack came out garbled.
                         * Re-lay its cells first; its pixel size says which
                         * shape it is, because only one atlas divides it
                         * evenly. A pack already matching is untouched. */
                        int relaid   = 0;
                        int declined = 0; /* a pack this language must not use */

                        if (FSQ_INFO_VALID(entry->info) &&
                            (int)(entry->info - &g_FileTable[0]) == FILE_1ST_FONT16_TIM)
                        {
                            unsigned char* rgba = NULL;
                            int            rw = 0, rh = 0;

                            if (HiresOverride_DecodeToRGBA(buf, (unsigned int)sz,
                                                           &rgba, &rw, &rh) == 0)
                            {
                                /* A US-cut pack is for US English on a USA disc
                                 * only; the PAL pack has all 126 cells and
                                 * travels. And no Latin pack at all can stand in
                                 * for Russian, which replaces every cell with
                                 * Cyrillic: covering them drew Latin letterforms
                                 * at Cyrillic byte values. The upload above has
                                 * already dropped the previous override for this
                                 * rect, so declining here leaves the native
                                 * atlas showing, which is the right font. Only
                                 * where Cyrillic is IN this rect, though: on a
                                 * disc whose grid is the pinned override, the
                                 * strip under this entry is never drawn by
                                 * Russian, and the entry has to be ready for the
                                 * next language that does draw the strip. */
                                const char* why =
                                    !Font_HiresPackUsable(Font_HiresPackShape(rw, rh))
                                        ? "it is cut for the US atlas"
                                  : Font_RussianLayoutActive() && !Font_HiresGridLive()
                                        ? "Cyrillic is in force and the pack is Latin art"
                                        : NULL;

                                if (why != NULL)
                                {
                                    SH_LOG("[FONT] hi-res font pack declined: %s; "
                                           "this language uses the disc font", why);
                                    free(rgba);
                                    rgba     = NULL;
                                    declined = 1;
                                }
                            }
                            if (rgba != NULL)
                            {
                                unsigned char* fit = NULL;
                                unsigned char* use = rgba;
                                int            fw = rw, fh = rh;
                                int            units = (int)pixelRect.w;
                                int            uh    = (int)pixelRect.h;
                                int            built = 0;

                                if (Font_FitHiresAtlasToLayout(rgba, rw, rh,
                                                               &fit, &fw, &fh,
                                                               &units, &uh))
                                {
                                    use = fit;
                                }

                                /* A pack language's built letters -- the
                                 * Portuguese tildes, the Polish forms -- exist
                                 * only in the 4bpp patch, which a hi-res pack
                                 * never goes through. Same cell work, on the
                                 * image. */
                                built = Font_PatchPackGlyphsHires(
                                    use, fw, fh, Font_HiresAtlasScale(fw, fh));

                                if (use != rgba || built)
                                {
                                    looseHires = HiresOverride_RegisterRGBAKeyed(
                                        whole, use, fw, fh,
                                        (int)pixelRect.x, (int)pixelRect.y,
                                        units, uh, cx, cy, discBitDepth, 0) == 0;
                                    relaid = 1;
                                }
                                free(fit);
                                free(rgba);
                            }
                        }

                        if (!relaid && !declined)
                        {
                            char     rowPath[16][192];
                            char     rowForm[16];
                            unsigned ownRows = 0;
                            int      r;

                            for (r = 0; r < 16; r++)
                            {
                                rowForm[r] = (haveClut && r < rows)
                                    ? (char)Loose_CompositeRow(whole, r, rowPath[r], sizeof(rowPath[r]))
                                    : 0;
                                if (rowForm[r]) ownRows |= 1u << r;
                            }
                            HiresOverride_PbrBegin(whole);
                            looseHires = HiresOverride_RegisterLoosePngAllRows(
                                whole, buf, (unsigned int)sz,
                                (int)pixelRect.x, (int)pixelRect.y,
                                (int)pixelRect.w, (int)pixelRect.h,
                                cx, cy, rows, discBitDepth, ownRows) == 0;
                            for (r = 1; r < rows && ownRows != 0; r++)
                            {
                                long           vsz  = 0;
                                unsigned char* vbuf = rowForm[r] ? PcFile_Slurp(rowPath[r], &vsz) : NULL;

                                if (vbuf == NULL) continue;
                                if ((rowForm[r] == 2
                                         ? HiresOverride_RegisterDdsKeyed(
                                               rowPath[r], vbuf, (size_t)vsz,
                                               (int)pixelRect.x, (int)pixelRect.y,
                                               (int)pixelRect.w, (int)pixelRect.h,
                                               cx, cy + r, discBitDepth, 0)
                                         : HiresOverride_RegisterLoosePngRow(
                                               rowPath[r], vbuf, (unsigned int)vsz,
                                               (int)pixelRect.x, (int)pixelRect.y,
                                               (int)pixelRect.w, (int)pixelRect.h,
                                               cx, cy + r, discBitDepth)) == 0)
                                    looseHires = 1;
                                free(vbuf);
                            }
                            HiresOverride_PbrEnd();
                        }
                        free(buf);
                    }
                }
            }
        }

        /* The Cyrillic HD font has its own file, and the Latin pack above was
         * declined (or absent): register it over the atlas the Russian cells
         * were just built into. Where the grid is the pinned override instead
         * (off PAL), Font_HiresGridSync carries it. */
        if (!looseHires && discBitDepth > 0 &&
            FSQ_INFO_VALID(entry->info) &&
            (int)(entry->info - &g_FileTable[0]) == FILE_1ST_FONT16_TIM &&
            Font_RussianLayoutActive() && !Font_HiresGridLive())
        {
            int                  rw = 0, rh = 0;
            const unsigned char* ru = Font_RuHiresImage(&rw, &rh);

            if (ru != NULL)
            {
                /* Gutterless glyph cells bleed under bilinear sampling, as in
                 * Font_HiresGridSync. */
                HiresOverride_SetForceNearestUpload(1);
                looseHires = HiresOverride_RegisterRGBAKeyed(
                    "FONT16_RU", ru, rw, rh,
                    (int)pixelRect.x, (int)pixelRect.y,
                    (int)pixelRect.w, (int)pixelRect.h,
                    haveClut ? (int)clutRect.x : -1, haveClut ? (int)clutRect.y : -1,
                    discBitDepth, 0) == 0;
                HiresOverride_SetForceNearestUpload(0);
            }
        }

        /* DuckStation texture pack for VRAM-resident TIMs (items, HUD,
         * charas, 2D backgrounds), matched by content hash of the upload.
         * A loose hi-res replacement above takes priority.
         *
         * Character/item TIMs carry multiple CLUT ROWS — palette variants
         * a draw selects with a clut-row offset. Each row hashes to a
         * different pack palette, so match and compose per row and register
         * each under its own clut coordinate; rows without pack entries
         * simply fall back to the native art. */
        if (!looseHires && discBitDepth > 0 && TexPack_HasEntries())
        {
            int clutW = (haveClut && tim.crect != NULL) ? (int)tim.crect->w : 0;
            int rows  = haveClut ? (int)clutRect.h : 1;
            int r;
            u32 missMask = 0;
            s32 matched  = 0;

            /* Until it returns unmatched below, a pack may still cover it. */
            packCovers = 1;

            if (rows < 1) rows = 1;
            if (rows > 16) rows = 16;

            for (r = composeResume; r < rows; r++)
            {
                int cw = 0, ch = 0;
                const unsigned short* clutRow;
                const unsigned char* canvas;

                if (HiresOverride_PackBudgetExceeded())
                {
                    static int s_budgetLog2 = 0;
                    if (!s_budgetLog2)
                    {
                        s_budgetLog2 = 1;
                        SH_DBG("[TEXPACK] GL byte budget reached — further VRAM rows keep native art");
                    }
                    break;
                }

                /* Out of compose budget for this tick — park the cursor on row r
                 * and report the post-load unfinished so the queue comes back to
                 * it. Deferred, never dropped. */
                if (s_texpackComposeBudget <= 0)
                {
                    s_composeResumeEntry = entry;
                    s_composeResumeIdx   = g_FsQueue.postLoad.idx;
                    s_composeResumeRow   = r;
                    HiresOverride_SetForceNearestUpload(0);
                    return false;
                }

                clutRow = (tim.caddr != NULL)
                    ? (const unsigned short*)tim.caddr + (size_t)r * (size_t)clutW
                    : NULL;
                canvas = TexPack_Compose(
                    (const unsigned char*)tim.paddr, (int)pixelRect.w, (int)pixelRect.h,
                    clutRow, clutW, discBitDepth, &cw, &ch);
                if (TexPack_LastComposeWasBuilt()) s_texpackComposeBudget--;
                if (canvas != NULL)
                {
                    char packLabel[24];
                    snprintf(packLabel, sizeof(packLabel), "texpack row %d", r);
                    /* canvas is owned by the compose cache — no free. Key on the
                     * compose content hash so an unchanged re-upload of this VRAM
                     * rect skips the glTexImage2D churn. */
                    HiresOverride_RegisterRGBAKeyed(packLabel, canvas, cw, ch,
                                               (int)pixelRect.x, (int)pixelRect.y,
                                               (int)pixelRect.w, (int)pixelRect.h,
                                               haveClut ? (int)clutRect.x : -1,
                                               haveClut ? ((int)clutRect.y + r) : -1,
                                               discBitDepth, TexPack_LastComposeHash());
                    matched++;
                }
                else if (TexPack_LastComposeIsDds())
                {
                    char                 packLabel[24];
                    size_t               ddsSize = 0;
                    const unsigned char* dds     = TexPack_LastComposeDds(&ddsSize);
                    snprintf(packLabel, sizeof(packLabel), "texpack row %d", r);
                    HiresOverride_RegisterDdsKeyed(packLabel, dds, ddsSize,
                                               (int)pixelRect.x, (int)pixelRect.y,
                                               (int)pixelRect.w, (int)pixelRect.h,
                                               haveClut ? (int)clutRect.x : -1,
                                               haveClut ? ((int)clutRect.y + r) : -1,
                                               discBitDepth, TexPack_LastComposeHash());
                    matched++;
                }
                else if (r < 32)
                {
                    missMask |= 1u << r;
                }
            }

            TexPack_ReportUncoveredRows(entry, -1, missMask, matched);
            packCovers = (matched > 0);
        }

        /* The port's own drawn font, where nothing installed replaced the
         * atlas and the atlas is the retail Latin one. */
        if (!looseHires && !packCovers && discBitDepth > 0 &&
            FSQ_INFO_VALID(entry->info) &&
            (int)(entry->info - &g_FileTable[0]) == FILE_1ST_FONT16_TIM &&
            !(Font_RussianLayoutActive() && !Font_HiresGridLive()) &&
            Font_AtlasIsRetailLatin(tim.paddr, (int)pixelRect.w, (int)pixelRect.h))
        {
            int            fw = 0, fh = 0;
            unsigned char* face = Font_DefaultFaceImage(&fw, &fh);

            if (face != NULL)
            {
                unsigned char* fit = NULL;
                unsigned char* use = face;
                int            rw = fw, rh = fh;
                int            units = (int)pixelRect.w;
                int            uh    = (int)pixelRect.h;

                if (Font_FitHiresAtlasToLayout(face, fw, fh, &fit, &rw, &rh, &units, &uh))
                    use = fit;
                Font_PatchPackGlyphsHires(use, rw, rh, Font_HiresAtlasScale(rw, rh));
                HiresOverride_SetForceNearestUpload(1);
                looseHires = HiresOverride_RegisterRGBAKeyed(
                    "default font", use, rw, rh,
                    (int)pixelRect.x, (int)pixelRect.y, units, uh,
                    haveClut ? (int)clutRect.x : -1, haveClut ? (int)clutRect.y : -1,
                    discBitDepth, 0) == 0;
                HiresOverride_SetForceNearestUpload(0);
                free(fit);
                free(face);
            }
        }
    }

    HiresOverride_SetForceNearestUpload(0);
#endif

    return true;
}

bool Fs_QueuePostLoadAnm(s_FsQueueEntry* entry)
{
    Fs_CharaAnimDataUpdate(entry->extra.anm.field_0, entry->extra.anm.charaId, entry->externalData, entry->extra.anm.coords_8);
    return true;
}

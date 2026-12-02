/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"
#include "pc_builtin_hires.h"
#include "pc_config.h"
#include "sh_log.h"

#define BH_PATH    "gamedata/hires.dat"
#define BH_KEY_LEN 4093

typedef struct {
    char*        name;
    unsigned int offset, packed, raw;
} BhEntry;

static BhEntry* s_entries;
static int      s_count;
static int      s_state; /* 0 not looked for yet, 1 open, 2 absent or unusable */
static int      s_mode = -1;

/* tools/pack_builtin_hires.py makes the same stream. */
static void bh_unmask(unsigned char* buf, unsigned int len, unsigned int seed)
{
    unsigned char key[BH_KEY_LEN];
    unsigned int  x = seed * 2654435761u ^ 0x5348A17Eu, i;

    if (x == 0)
        x = 0x5348A17Eu;
    for (i = 0; i < BH_KEY_LEN; i++)
    {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        key[i] = (unsigned char)(x >> 11);
    }
    for (i = 0; i < len; i++)
        buf[i] ^= key[i % BH_KEY_LEN];
}

static unsigned int bh_u32(const unsigned char* p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static unsigned char* bh_unpack(FILE* f, unsigned int offset, unsigned int packed, unsigned int raw)
{
    unsigned char* in  = (unsigned char*)malloc(packed ? packed : 1);
    unsigned char* out = (unsigned char*)malloc(raw ? raw : 1);
    mz_ulong       n   = raw;

    if (in != NULL && out != NULL && fseek(f, (long)offset, SEEK_SET) == 0 && fread(in, 1, packed, f) == packed)
    {
        bh_unmask(in, packed, offset);
        if (mz_uncompress(out, &n, in, packed) == MZ_OK && n == raw)
        {
            free(in);
            return out;
        }
    }
    free(in);
    free(out);
    return NULL;
}

static void bh_open(void)
{
    unsigned char  head[20];
    unsigned char* table;
    unsigned int   count, tPacked, tRaw, pos = 0;
    FILE*          f;
    int            i;

    if (s_state != 0)
        return;
    s_state = 2;
    f       = fopen(BH_PATH, "rb");
    if (f == NULL)
        return;
    if (fread(head, 1, sizeof(head), f) != sizeof(head) || memcmp(head, "SHHR\1\0\0\0", 8) != 0)
    {
        SH_WARN("[HIRES] %s is not a texture set this build reads", BH_PATH);
        fclose(f);
        return;
    }
    count   = bh_u32(head + 8);
    tPacked = bh_u32(head + 12);
    tRaw    = bh_u32(head + 16);
    if (count == 0 || count > 65536 || tPacked > (16u << 20) || tRaw > (16u << 20) ||
        (table = bh_unpack(f, sizeof(head), tPacked, tRaw)) == NULL)
    {
        fclose(f);
        return;
    }
    fclose(f);
    s_entries = (BhEntry*)calloc(count, sizeof(BhEntry));
    for (i = 0; s_entries != NULL && i < (int)count; i++)
    {
        unsigned int len;

        if (pos + 2 > tRaw)
            break;
        len = (unsigned int)table[pos] | ((unsigned int)table[pos + 1] << 8);
        pos += 2;
        if (pos + len + 12 > tRaw)
            break;
        s_entries[i].name = (char*)malloc(len + 1);
        if (s_entries[i].name == NULL)
            break;
        memcpy(s_entries[i].name, table + pos, len);
        s_entries[i].name[len] = '\0';
        pos += len;
        s_entries[i].offset = bh_u32(table + pos);
        s_entries[i].packed = bh_u32(table + pos + 4);
        s_entries[i].raw    = bh_u32(table + pos + 8);
        pos += 12;
        s_count = i + 1;
    }
    free(table);
    if (s_count > 0)
        s_state = 1;
    SH_LOG("[HIRES] %s: %d included file(s)", BH_PATH, s_count);
}

int PcBuiltinHires_Count(void)
{
    bh_open();
    return s_count;
}

const char* PcBuiltinHires_Name(int index)
{
    bh_open();
    return (index >= 0 && index < s_count) ? s_entries[index].name : NULL;
}

static int bh_same_name(const char* a, const char* b)
{
    for (; *a != '\0' && *b != '\0'; a++, b++)
    {
        const int ca = (*a >= 'a' && *a <= 'z') ? *a - 32 : *a;
        const int cb = (*b >= 'a' && *b <= 'z') ? *b - 32 : *b;

        if (ca != cb)
            return 0;
    }
    return *a == *b;
}

unsigned char* PcBuiltinHires_Read(const char* name, long* outSize)
{
    int i;

    bh_open();
    for (i = 0; i < s_count; i++)
    {
        if (bh_same_name(s_entries[i].name, name))
        {
            /* Opened per read: a handful of files in a session, and an open
             * handle would hold the file against the launcher's updater. */
            FILE*          f = fopen(BH_PATH, "rb");
            unsigned char* out;

            if (f == NULL)
                return NULL;
            out = (s_entries[i].packed <= (256u << 20) && s_entries[i].raw <= (256u << 20))
                      ? bh_unpack(f, s_entries[i].offset, s_entries[i].packed, s_entries[i].raw)
                      : NULL;
            fclose(f);
            if (out != NULL && outSize != NULL)
                *outSize = (long)s_entries[i].raw;
            return out;
        }
    }
    return NULL;
}

void PcBuiltinHires_ModeRefresh(void)
{
    int mode = g_PcConfig.builtinHires;

    if (mode < PC_BUILTIN_HIRES_OFF || mode > PC_BUILTIN_HIRES_AFTER_PACK)
        mode = PC_BUILTIN_HIRES_BEFORE_PACK;
    /* A preset owns the choice between off and on; after-the-pack is the
     * player's own and survives any preset but Original. */
    if (g_PcConfig.simpleMode)
    {
        if (PcConfig_SimplePresetDetect() == PC_SIMPLE_ORIGINAL)
            mode = PC_BUILTIN_HIRES_OFF;
        else if (mode == PC_BUILTIN_HIRES_OFF)
            mode = PC_BUILTIN_HIRES_BEFORE_PACK;
    }
    s_mode = mode;
}

int PcBuiltinHires_Mode(void)
{
    if (s_mode < 0)
        PcBuiltinHires_ModeRefresh();
    return s_mode;
}

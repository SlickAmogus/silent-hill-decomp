#include "game.h"

#include <psyq/libetc.h>

#include "bodyprog/bodyprog.h"
#include "bodyprog/math/math.h"
#include "bodyprog/memcard.h"
#include "bodyprog/screen/screen_data.h"
#include "bodyprog/screen/screen_fade.h"
#include "bodyprog/text/text_draw.h"
#include "bodyprog/game_boot/game_boot.h"
#include "screens/saveload.h"

#ifdef SH_PC_PORT
#include "lang_text.h" /* Pc_LangMenuText/Width - centre the drawn string, not the English one */
#include "lang_ar.h"
#endif

#define SAVE_FLASH_TIMER_MAX 40
#define SLOT_COLUMN_OFFSET   150
#define SLOT_ROW_OFFSET      20

// TODO: Not sure if calling them "layers" is accurate. -- Sezz
#ifdef SH_PC_PORT
#include "pc_mouse_cursor.h"
#define LAYER_24 PSX_OT_OFS(24)
#define LAYER_28 PSX_OT_OFS(28)
#define LAYER_32 PSX_OT_OFS(32)
#define LAYER_36 PSX_OT_OFS(36)
#else
#define LAYER_24 24
#define LAYER_28 28
#define LAYER_32 32
#define LAYER_36 36
#endif

static const int pad = 0;

char* g_Savegame_SaveLocationNames[] = {
    "Anywhere",
    "Cafe",
    "Bus",
    "Store",
    "Infirmary",
    "Doghouse",
    "Gordon",
    "Church",
    "Garage",
    "Police",
    "Reception",
    "Room_302",
    "Director's",
    "Jewelry_shop",
    "Pool_hall",
    "Antique_shop",
    "Theme_park",
    "Boat",
    "Bridge",
    "Motel",
    "Lighthouse",
    "Sewer",
    "Nowhere",
    "Child's_room",
    "Next_fear"
};

/** @brief Reduntant code. Some overwrite status.
 * Indicates if the player is or have overwritten
 * a save.
 *
 * This is used in a switch statement from
 * `SaveScreen_WriteOptionsStepDraw` with two cases:
 ** 0: Prepares to draw overwritting options message.
 ** 1: Draws overwritting options message.
 * However, the preparation is unnecessary as the only
 * useful thing it does is assigning the value of `0`
 * to `g_SaveScreen_MemCardStateDisplay`, the other
 * two things the code does are useless, most noticiably
 * it assign itself the value of `1`, however, this
 * is useless as the case 0 have fallthrough to the case 1.
 */
s32 g_SaveScreen_OverwriteActive = 0;

/** @brief Reduntant code. Some display state status.
 * Indicates if memory card or a save state is
 * or have been display.
 *
 * This is used in a switch statement from
 * `SaveScreen_MemCardStateDraw` with two cases:
 ** 0: Prepares to draw process status message.
 ** 1: Draws process status message.
 * However, the preparation is unnecessary as the only
 * useful thing it does is assigning the value of `0`
 * to `g_SaveScreen_OverwriteActive` and updates some
 * global variables in case the memory card have been
 * disconnected during the load of a save, the other
 * two things the code does are useless. It assign itself
 * the value of `1`, however, the case 0 have fallthrough
 * to case 1 and it assign to `D_801E7554` the value
 * of the string index to be display, but it only used as
 * an unnecessary double check for updating the message
 * that indicates a save have been done successfully.
 */
s32 g_SaveScreen_MemCardStateDisplay = 0;

/** @brief Dead code
 * Some boolean statuses for each save slot.
 *
 * This seems to be related to the color of the
 * borders of the file, but appears to do nothing
 * as the code only defines it as 1 or 0.
 * It might also be buggy as it constantly oscillates
 * between 0 and 1. For example:
 * in `SaveScreen_SavesSlotDraw`, the code has a conditional
 * that writes 1, but a little later
 * in the same function, it writes 1 again
 * without any conditional.
 */
s16 D_801E7514[MEMCARD_SLOT_COUNT_MAX] = { false, false };

/** @brief Broken code.
 * This is used in some way to determine the y position
 * of some save/memcard states strings from `e_SavegameEntryType`.
 * This code works in a strange way as it is multiplied by 20
 * and then it get 20 added, each time the function
 * `SaveScreen_SavesSlotDraw` is run it get +1 added to it's value until
 * it reaches 5 or if one of the elements to be draw is the last
 * element of the memory card.
 */
s16 D_801E7518[MEMCARD_SLOT_COUNT_MAX] = { 0, 0 };

s32 g_SaveScreen_State = SaveScreenState_None; /** `e_SaveScreenState` */

/** @brief Timer used when displaying the text after finishing any of the following states:
 * - Formatting
 * - Saving
 * - Loading
 * - Error
 */
s32 g_SaveScreen_MemCardStateTextTimer = 0;

// Only used in `GameState_LoadSavegameScreen_Update`.
void (*g_GameState_SaveScreen_Funcs[])() = {
    SaveScreen_Init,
    SaveScreen_LogicUpdate,
    SaveScreen_FormatCard,
    SaveScreen_SaveGame,
    SaveScreen_LoadSave,
    SaveScreen_Continue
};

bool g_SaveScreen_IsFormatting = false; // `false` - Overwrite, `true` - Format.

bool g_SaveScreen_IsNewSaveSelected = false; // `false` - User has `New save` selected, `true` - User has a save selected.

// Only used in `GameState_AutoLoadSavegame_Update`.
void (*g_GameState_AutoLoadSavegame_Funcs[])() = {
    SaveScreen_Init,
    func_801E737C,
    SaveScreen_LoadSave,
    SaveScreen_Continue
};

static s32 D_801E7560; // Unused/Pad.

/** @brief Dead code.
 * Only used when booting the save screen where both
 * values are defined as 0, the memory card is being
 * loaded, or the user has the last save selected in
 * the slot (where it asks if the value corresponding
 * to the slot is 0 to then overwrite it with 1).
 *
 * Used in: `SaveScreen_MemCardInfoReset` and `SaveScreen_SavesSlotDraw`.
 */
static s32 D_801E7564[MEMCARD_SLOT_COUNT_MAX];

/** @brief Dead code.
 * Constantly updates changing the value from 0 up to
 * the amount of files available in the slot.
 *
 * Code indicate that it is related the draw of file borders color.
 */
static s16 D_801E756C[MEMCARD_SLOT_COUNT_MAX];

/** @brief Count of saves hidden as the user scrolls down
 * through the displayed saves in the slot.
 */
static s16 g_SaveScreen_HiddenSaves[MEMCARD_SLOT_COUNT_MAX];

#ifdef SH_PC_PORT
/* Set for the frame in which the mouse pointer moved the save-list selection,
 * read by the auto-scroll in SaveScreen_ElementDraw. See the comment there. */
static s32 g_PcSaveHoverPinScroll = 0;
#endif

/** @brief Dead code.
 * The only usage it is given is to check it is in `SaveScreen_SavesSlotDraw`
 * where it is used to check if the value is not the same as
 * `g_SaveScreen_HiddenSaves` if the condition is true then it assigns
 * `D_801E7514` a true value. However, the only instance where a value
 * is assigned is when booting the save screen when it get assigned
 * the value of -1 so it's always realizing the conditional.
 */
static s16 D_801E7574[MEMCARD_SLOT_COUNT_MAX];

/** @brief Stores the index of the element selected in each
 * slot based on what is visually available in the slot.
 *
 * For example: if the user has 9 savegames in the slot and
 * wants to create a new, separate savegame, the index of the
 * `New Save` element will be 4 and not 9 (index starting from 0)
 * as it is the fifth element visually available in the slot.
 */
static s16 g_SaveScreen_VisualElementIdx[MEMCARD_SLOT_COUNT_MAX];

static s8 D_801E757C[8]; // Unused/Pad.

/** @brief Dead code. */
static s8 D_801E7584[SAVEGAME_COUNT_MAX * MEMCARD_SLOT_COUNT_MAX];

/** @brief Stores the index of the last save done.
 *
 * Depending on the slot where the last save was done
 * the value representing the other slot is turn into -1.
 */
static s8 g_SaveScreen_LastSaveIdx[MEMCARD_SLOT_COUNT_MAX];

/** @brief Boolean. State if save information should be displayed. */
static s8 g_SaveScreen_DisplaySaveInfo;

static s8 D_801E76D1; // Unused/Pad.

static u8 g_SaveScreen_IsMemCardNotInserted[MEMCARD_SLOT_COUNT_MAX];

static s8 g_SaveScreen_SaveFlashTimer;

static u8 g_SaveScreen_IsNextFearMode;

static u8 g_SaveScreen_IsGameSaving;

void SaveScreen_ScreenInfoClear(void) // 0x801E2D8C
{
    s32 i;
    s32 j;

    func_80037124();

    g_SaveScreen_OverwriteActive     = 0;
    g_SaveScreen_MemCardStateDisplay = 0;
    g_SaveScreen_SaveFlashTimer      = SAVE_FLASH_TIMER_MAX;
    g_SaveScreen_IsGameSaving        = 0;

    for (i = 0; i < MEMCARD_SLOT_COUNT_MAX; i++)
    {
        g_SaveScreen_IsMemCardNotInserted[i] = true;
        g_SaveScreen_LastSaveIdx[i]          = NO_VALUE;
        D_801E7564[i]                        = 0;
        D_801E756C[i]                        = 0;
        g_SaveScreen_HiddenSaves[i]          = NO_VALUE;
        D_801E7574[i]                        = NO_VALUE;
        g_SaveScreen_VisualElementIdx[i]     = 0;
        D_801E7514[i]                        = true;
        D_801E7518[i]                        = 0;

        for (j = 0; j < SAVEGAME_COUNT_MAX; j++)
        {
            D_801E7584[j + (SAVEGAME_COUNT_MAX * i)] = 0;
        }

        g_SaveScreen_DisplaySaveInfo = true;
    }
}

void SaveScreen_SlotStrAndBottomRectDraw(void) // 0x801E2EBC
{
    s_Line2d line;
    s32      i;

#ifdef SH_PC_PORT
    const DVECTOR SLOT_STR_POS_TABLE[] =
    {
        { PC_AR_PAL(43, 59), 16 },
        { PC_AR_PAL(193, 209), 16 }
    };
#else
    const DVECTOR SLOT_STR_POS_TABLE[] =
    {
        { 59, 16 },
        { 209, 16 }
    };
#endif

    const char* SLOT_STRS[] = {
        "SLOT1",
        "SLOT2"
    };

    Gfx_StringSetColor(StringColorId_White);

    for (i = 0; i < MEMCARD_SLOT_COUNT_MAX; i++)
    {
        Gfx_StringSetPosition(SLOT_STR_POS_TABLE[i].vx, SLOT_STR_POS_TABLE[i].vy);
        Gfx_StringDraw(SLOT_STRS[i], 50);
    }

    line.vertex0.vx = -136;
    line.vertex0.vy = 60;
    line.vertex1.vx = 272;
    line.vertex1.vy = 40;
    SaveScreen_RectSaveInfoDraw(&line);
}

void SaveScreen_SelectedElementIdxUpdate(s32 slotIdx, s32 unused) // 0x801E2F90
{
    g_SaveScreen_VisualElementIdx[slotIdx] = g_SlotElementSelectedIdx[slotIdx] - g_SaveScreen_HiddenSaves[slotIdx];
}

void SaveScreen_FileIdxDraw(s32 saveIdx, s32 slotIdx, s32 fileId, s32 entryType) // 0x801E2FCC
{
    #define OFFSET_X             SCREEN_POSITION_X(47.0f)
#ifdef SH_PC_PORT
    /* USA Arabic anchors right edges (text runs leftward); PAL Arabic respaces. */
    #define FILE_STR_MARGIN_X    PC_AR_USA(145, PC_AR_PAL(39, SCREEN_POSITION_X(10.0f)))
    #define FILE_ID_STR_MARGIN_X PC_AR_USA(120, PC_AR_PAL(127, SCREEN_POSITION_X(10.0f) + SCREEN_POSITION_X(15.75f)))
#else
    #define FILE_STR_MARGIN_X    SCREEN_POSITION_X(10.0f)
    #define FILE_ID_STR_MARGIN_X FILE_STR_MARGIN_X + SCREEN_POSITION_X(15.75f)
#endif
    #define POS_Y                SCREEN_POSITION_Y(14.75f)

    const char* FILE_STR = "FILE";

    if (saveIdx == g_SlotElementSelectedIdx[slotIdx] && entryType >= SavegameEntryType_OutOfBlocks)
    {
        Gfx_StringSetColor(StringColorId_White);

        // Draw "FILE" string.
        Gfx_StringSetPosition((slotIdx * OFFSET_X) + FILE_STR_MARGIN_X, POS_Y);
        Gfx_StringDraw(FILE_STR, 50);

        // Draw file ID string.
        Gfx_StringSetPosition((slotIdx * OFFSET_X) + FILE_ID_STR_MARGIN_X, POS_Y);
        Gfx_StringDrawInt(1, fileId);
    }

    #undef OFFSET_X
    #undef FILE_STR_MARGIN_X
    #undef FILE_ID_STR_MARGIN_X
    #undef POS_Y
}

bool SaveScreen_NextFearModeSave(s_MemCard_SaveMetadata* saveEntry) // 0x801E3078
{
    if (saveEntry != NULL && saveEntry->isNextFearMode)
    {
        Gfx_StringSetColor(StringColorId_Gold);
        return true;
    }

    Gfx_StringSetColor(StringColorId_White);
    return false;
}

void SaveScreen_SaveLocationDraw(s_SaveScreenElement* saveEntry, s32 saveIdx, s32 slotIdx) // 0x801E30C4
{
    #define OFFSET_X SCREEN_POSITION_X(47.0f)
    #define MARGIN_X SCREEN_POSITION_X(28.25f)
    #define OFFSET_Y SCREEN_POSITION_Y(8.5f)
    #define MARGIN_Y SCREEN_POSITION_Y(22.25f)

    s32 nameIdx = saveEntry->locationId;

    const u8 X_OFFSETS[] = {
        82, 37, 30, 44,
        81, 81, 61, 61,
        59, 51, 84, 81,
        81, 109, 75, 111,
        97, 38, 55, 45,
        95, 48, 71, 102,
        77
    };

    s32 selectedSaveIdx;
    s16 hiddenSaveCount;
    s32 colorId;

    hiddenSaveCount = g_SaveScreen_HiddenSaves[slotIdx];

    if (saveIdx >= hiddenSaveCount && (hiddenSaveCount + 4) >= saveIdx)
    {
        selectedSaveIdx = saveIdx - hiddenSaveCount;

        SaveScreen_NextFearModeSave(saveEntry->saveMetadata);

        if (g_SaveScreen_IsGameSaving != 0 && g_SelectedSaveSlotIdx == slotIdx && g_SlotElementSelectedIdx[slotIdx] == saveIdx)
        {
            if (g_SaveScreen_IsNextFearMode)
            {
                colorId = StringColorId_Gold;
            }
            else
            {
                colorId = StringColorId_White;
            }
            Gfx_StringSetColor(colorId);
        }

#ifdef SH_PC_PORT
        /* X_OFFSETS holds the pixel width of each ENGLISH name (X_OFFSETS[0] is
         * exactly the 82px of "Anywhere"), which centres it only while English
         * is what gets drawn. Measure the string that will actually be drawn —
         * identical arithmetic on a US disc, and correctly centred once a
         * translation, or the disc's own Japanese, is in play. */
        /* The Arabic discs' text was laid out for their patches' width tables.
         * USA's patch also anchors the right edge (+w/2) and strides slots by
         * 170, not 150; ported as the patch has it. */
        static const u8 AR_USA_X_OFFSETS[] = {
            36, 25, 27, 27, 27, 51, 35, 32, 26, 29, 42, 61, 58,
            29, 26, 51, 28, 27, 23, 24, 26, 32, 41, 55, 62
        };
        static const u8 AR_PAL_X_OFFSETS[] = {
            104, 29, 67, 54, 91, 55, 61, 61, 53, 81, 84, 71, 92,
            60, 63, 87, 119, 47, 57, 45, 37, 104, 102, 90, 102
        };

        if (Pc_ArDisc() == AR_DISC_USA_MANSOUR && nameIdx < (s32)ARRAY_SIZE(AR_USA_X_OFFSETS))
        {
            Gfx_StringSetPosition(((slotIdx * 170) + MARGIN_X) + (AR_USA_X_OFFSETS[nameIdx] / 2),
                                  (selectedSaveIdx * OFFSET_Y) + MARGIN_Y);
        }
        else if (Pc_ArDisc() == AR_DISC_PAL_AHMED && nameIdx < (s32)ARRAY_SIZE(AR_PAL_X_OFFSETS))
        {
            Gfx_StringSetPosition(((slotIdx * OFFSET_X) + MARGIN_X) - (AR_PAL_X_OFFSETS[nameIdx] / 2),
                                  (selectedSaveIdx * OFFSET_Y) + MARGIN_Y);
        }
        else
        {
            Gfx_StringSetPosition(((slotIdx * OFFSET_X) + MARGIN_X) -
                                      (Pc_LangMenuTextWidth(
                                           Pc_LangMenuText(g_Savegame_SaveLocationNames[nameIdx])) / 2),
                                  (selectedSaveIdx * OFFSET_Y) + MARGIN_Y);
        }
#else
        Gfx_StringSetPosition(((slotIdx * OFFSET_X) + MARGIN_X) - (X_OFFSETS[nameIdx] / 2),
                              (selectedSaveIdx * OFFSET_Y) + MARGIN_Y);
#endif
        Gfx_StringDraw(g_Savegame_SaveLocationNames[nameIdx], 50);
    }

    #undef OFFSET_X
    #undef MARGIN_X
    #undef OFFSET_Y
    #undef MARGIN_Y
}

void SaveScreen_SaveBorder(s_SaveScreenElement* saveEntry, s_SaveScreenElement* nextSaveEntry, s32 saveIdx, s32 slotIdx) // 0x801E326C
{
    if (saveIdx == 0)
    {
        D_801E756C[slotIdx] = 0;
    }

    if (saveIdx < g_SaveScreen_HiddenSaves[slotIdx] || (g_SaveScreen_HiddenSaves[slotIdx] + 4) < saveIdx)
    {
        if (D_801E756C[slotIdx] != saveEntry->fileIdx)
        {
            D_801E756C[slotIdx] = saveEntry->fileIdx;
        }
    }
    else
    {
        SaveScreen_SaveBorderDraw(saveEntry, nextSaveEntry, saveIdx, slotIdx);
    }
}

void SaveScreen_SavesSlotDraw(s_SaveScreenElement* saveEntry, s32 saveIdx, s32 slotIdx) // 0x801E3304
{
    const char* DIALOG_STRS[11] = {
        "\x07MEMORY_CARD\nis_not_inserted",
        "\x07MEMORY_CARD\nis_\x01not_\x01""formatted",
        "\x07MEMORY_CARD\nmay_be_broken",
        "\x07Now_checking\nMEMORY_CARD",
        "\x07Out_of_blocks",
        "\x07No_data_file",
        "\x07No_data_file",
        "\x07____Fil""\x01""e_\x01\x01is_\x01\x01""da\x01ma\x01g\x01""ed",
        "\x07",
        "\x07________\x01New_save",
        "\x07____Crea\x01t\x01""e_\x01n\x01""e\x01w_\x01""fi\x01le"
    };

    s32 i;
    s32 entryType;

    entryType = saveEntry->type;

    if (g_SelectedSaveSlotIdx == slotIdx && saveIdx == 0 && entryType >= SavegameEntryType_CorruptedSave)
    {
        SaveScreen_SlotBorder();
    }

    if (saveIdx == 0)
    {
        SaveScreen_SaveFlash();

        g_SaveScreen_SaveFlashTimer++;
        g_SaveScreen_SaveFlashTimer = CLAMP(g_SaveScreen_SaveFlashTimer, 0, SAVE_FLASH_TIMER_MAX);

        if (entryType != SavegameEntryType_LoadMemCard)
        {
            D_801E7518[slotIdx] = 0;
        }

        if (g_SaveScreen_HiddenSaves[slotIdx] == NO_VALUE)
        {
            g_SaveScreen_HiddenSaves[slotIdx] = 0;
        }

        if (g_SaveScreen_IsMemCardNotInserted[slotIdx])
        {
            if (g_SlotElementSelectedIdx[slotIdx] == (g_Savegame_ElementCount1[slotIdx] - 2))
            {
                g_SaveScreen_HiddenSaves[slotIdx] = g_SlotElementSelectedIdx[slotIdx] - 3;
            }
            else
            {
                g_SaveScreen_HiddenSaves[slotIdx] = g_SlotElementSelectedIdx[slotIdx] - 2;
            }
        }

#ifdef SH_PC_PORT
        /* While the pointer owns the list, it owns the scroll offset too.
         *
         * This block DERIVES the offset from the selection, keeping the selected
         * entry inside rows 1..3 of the 5 visible. That is fine for a d-pad,
         * where selecting and scrolling are the same gesture, but it makes
         * "highlight whatever is under the cursor" impossible: highlighting the
         * top or bottom visible row scrolls, which slides a different entry
         * under the stationary cursor, which highlights, and the list rockets to
         * the end on the smallest movement.
         *
         * So SaveScreen_LogicUpdate sets the flag whenever the pointer is over
         * the list, and sets g_SaveScreen_HiddenSaves itself for the explicit
         * scroll gestures (drag the list, drag the bar, wheel). Hover then only
         * highlights. Any pad/keyboard input clears the flag and this derived
         * behaviour resumes unchanged. */
        if (g_PcSaveHoverPinScroll)
        {
            /* leave g_SaveScreen_HiddenSaves[slotIdx] untouched */
        }
        else
#endif
        if (g_Savegame_ElementCount1[slotIdx] < 6 || g_SlotElementSelectedIdx[slotIdx] == 0)
        {
            g_SaveScreen_HiddenSaves[slotIdx] = 0;
        }
        else
        {
            if ((g_Savegame_ElementCount1[slotIdx] - 2) < g_SlotElementSelectedIdx[slotIdx])
            {
                g_SaveScreen_HiddenSaves[slotIdx] = g_Savegame_ElementCount1[slotIdx] - 5;
            }
            else
            {
                while ((g_SlotElementSelectedIdx[slotIdx] - g_SaveScreen_HiddenSaves[slotIdx]) >= 4)
                {
                    g_SaveScreen_HiddenSaves[slotIdx]++;
                }

                while ((g_SlotElementSelectedIdx[slotIdx] - 1) < g_SaveScreen_HiddenSaves[slotIdx])
                {
                    g_SaveScreen_HiddenSaves[slotIdx]--;
                }
            }
        }

        if (g_SaveScreen_HiddenSaves[slotIdx] != D_801E7574[slotIdx])
        {
            D_801E7514[slotIdx] = true;
        }
    }

    switch (entryType)
    {
        case SavegameEntryType_UnformattedMemCard:
            g_SaveScreen_IsMemCardNotInserted[slotIdx] = false;

            if (g_GameWork.gameState == GameState_SaveScreen)
            {
                SaveScreen_SlotStatusMsgShineDraw(slotIdx);
            }

            break;

        case SavegameEntryType_LoadMemCard:
            g_SaveScreen_IsMemCardNotInserted[slotIdx] = true;

            for (i = 0; i < SAVEGAME_COUNT_MAX; i++)
            {
                D_801E7584[i + (slotIdx * SAVEGAME_COUNT_MAX)] = 0;
            }

            g_SaveScreen_HiddenSaves[slotIdx] = NO_VALUE;
            break;

        case SavegameEntryType_CorruptedSave:
        case SavegameEntryType_Save:
        case SavegameEntryType_NewSave:
        case SavegameEntryType_NewFile:
            g_SaveScreen_IsMemCardNotInserted[slotIdx] = false;

            if (saveIdx == 0)
            {
                SaveScreen_NavigationDraw(slotIdx, g_Savegame_ElementCount1[slotIdx], g_SlotElementSelectedIdx[slotIdx], g_SaveScreen_VisualElementIdx[slotIdx]);
            }
            break;
    }

    if (saveIdx < g_SaveScreen_HiddenSaves[slotIdx] || ((g_SaveScreen_HiddenSaves[slotIdx] + 4) < saveIdx))
    {
        return;
    }

    D_801E7514[slotIdx] = true;
    Gfx_StringSetColor(StringColorId_White);

    // Draw memory card message string.
    switch (entryType)
    {
        case SavegameEntryType_NoMemCard:
        case SavegameEntryType_UnformattedMemCard:
        case SavegameEntryType_CorruptedMemCard:
        case SavegameEntryType_LoadMemCard:
#ifdef SH_PC_PORT
            Gfx_StringSetPosition((slotIdx * SLOT_COLUMN_OFFSET) + PC_AR_USA(147, 22), 82);
#else
            Gfx_StringSetPosition((slotIdx * SLOT_COLUMN_OFFSET) + 22, 82);
#endif
            break;

        case SavegameEntryType_NoDataInMemCard:
        case SavegameEntryType_Unk6:
#ifdef SH_PC_PORT
            Gfx_StringSetPosition((slotIdx * SLOT_COLUMN_OFFSET) + PC_AR_USA(282, PC_AR_PAL(34, 38)), 90);
#else
            Gfx_StringSetPosition((slotIdx * SLOT_COLUMN_OFFSET) + 38, 90);
#endif
            break;

        case SavegameEntryType_OutOfBlocks:
#ifdef SH_PC_PORT
            Gfx_StringSetPosition((slotIdx * SLOT_COLUMN_OFFSET) + PC_AR_USA(288, 32), 90);
#else
            Gfx_StringSetPosition((slotIdx * SLOT_COLUMN_OFFSET) + 32, 90);
#endif
            break;

        default:
#ifdef SH_PC_PORT
            Gfx_StringSetPosition((slotIdx * SLOT_COLUMN_OFFSET) + PC_AR_USA(130, PC_AR_PAL(7, 6)), (D_801E7518[slotIdx] * 20) + 53);
#else
            Gfx_StringSetPosition((slotIdx * SLOT_COLUMN_OFFSET) + 6, (D_801E7518[slotIdx] * 20) + 53);
#endif
            break;
    }
    Gfx_StringDraw(DIALOG_STRS[entryType], 50);

    // Draw memory card message box.
    if (entryType < SavegameEntryType_CorruptedSave)
    {
        SaveScreen_SlotStatusMsgDraw(slotIdx, entryType);
    }

    D_801E7518[slotIdx]++;
    if (D_801E7518[slotIdx] == 5 || saveIdx == (g_Savegame_ElementCount1[slotIdx] - 1))
    {
        if (D_801E7564[slotIdx] == 0)
        {
            D_801E7564[slotIdx] = 1;
        }
        D_801E7514[slotIdx] = false;

        if (entryType != SavegameEntryType_LoadMemCard)
        {
            D_801E7518[slotIdx] = 0;
        }
    }
}

void SaveScreen_MemCardStateDraw(s32 g_SaveScreen_SaveScreenState, s32 memCardState) // 0x801E3910
{
    s32        strIdx;
    static s32 D_801E7554;

    const char* DIALOG_STRS[] = {
        " ",
        "\x07You_\x01\x01removed_\x01\x01the_\x01\x01MEMORY_\x01\x01""CARD!",
        "\x07Now_formatting...",
        "\x07Now_saving...",
        "\x07Unable_to_create_a_new_file.",
        "\x07""Finished_saving.",
        "\x07""Failed_to_save!",
        "\x07The_data_is_not_found!",
        "\x07The_data_is_damaged!",
        "\x07""Failed_to_load!",
        "\x07""Finished_loading.",
        "\x07Now_loading..."
    };

    const s16 X_OFFSETS[] = {
        0,   268,
        141, 107,
        223, 136,
        119, 182,
        170, 117,
        143, 114
    };

    switch (g_SaveScreen_SaveScreenState)
    {
        case SaveScreenState_Format:
            strIdx = (memCardState == g_SaveScreen_SaveScreenState) ? 1 : 2;
            break;

        case SaveScreenState_Save:
            switch (memCardState)
            {
                case MemCardResult_NotConnected:
                    strIdx = 1;
                    break;

                case MemCardResult_Success:
                    strIdx = 3;
                    break;

                case MemCardResult_FileCreateError:
                    strIdx = 4;
                    break;

                case MemCardResult_FileIoComplete:
                    strIdx = 5;
                    break;

                case MemCardResult_FileIoError:
                    strIdx = 6;
                    break;

                default:
                    strIdx = 0;
                    break;
            }
            break;

        case SaveScreenState_Load:
            switch (memCardState)
            {
                // Now loading.
                case MemCardResult_Success:
                    strIdx = 11;
                    break;

                case MemCardResult_DamagedData:
                    strIdx = 8;
                    break;

                case MemCardResult_FileIoError:
                    strIdx = 9;
                    break;

                case MemCardResult_FileIoComplete:
                    strIdx = 10;
                    break;

                case MemCardResult_NotConnected:
                    strIdx = 1;
                    break;

                case MemCardResult_Full:
                    strIdx = 1;
                    break;

                default:
                    strIdx = 0;
                    break;
            }
            break;

        default:
            strIdx = 0;
            break;
    }

    switch (g_SaveScreen_MemCardStateDisplay)
    {
        case 0:
            g_SaveScreen_OverwriteActive = 0;
            D_801E7554 = 0;

            if (strIdx == 1)
            {
                g_GameWork.gameStateSteps[2]                      = 0;
                g_SaveScreen_HiddenSaves[g_SelectedSaveSlotIdx]      = NO_VALUE;
                g_SaveScreen_VisualElementIdx[g_SelectedSaveSlotIdx] = NO_VALUE;
            }

            D_801E7554 = strIdx;
            g_SaveScreen_MemCardStateDisplay++;

        case 1:
            if (g_SaveScreen_SaveScreenState == SaveScreenState_Save && memCardState == MemCardResult_Success)
            {
                g_SaveScreen_IsGameSaving = memCardState;
            }

            // Finished saving and `D_801E7554` isn't required string.
            if (strIdx == 5 && D_801E7554 != strIdx)
            {
                g_SaveScreen_LastSaveIdx[g_SelectedSaveSlotIdx]     = g_SlotElementSelectedIdx[g_SelectedSaveSlotIdx];
                g_SaveScreen_LastSaveIdx[1 - g_SelectedSaveSlotIdx] = NO_VALUE;
                g_SaveScreen_SaveFlashTimer                         = 0;
            }

            D_801E7554 = strIdx;
#ifdef SH_PC_PORT
            /* Same as the save-name centring above: X_OFFSETS measures the
             * ENGLISH dialog, so measure what is actually drawn instead. */
            /* Arabic: the patches' message widths; USA anchors the right edge. */
            {
                static const s16 AR_USA_X_OFFSETS[] = { 0, 105, 66, 60, 99, 64, 54, 77, 89, 68, 60, 74 };
                static const s16 AR_PAL_X_OFFSETS[] = { 0, 260, 114, 96, 206, 140, 146, 270, 210, 136, 130, 88 };

                if (Pc_ArDisc() == AR_DISC_USA_MANSOUR && strIdx < (s32)ARRAY_SIZE(AR_USA_X_OFFSETS))
                    Gfx_StringSetPosition(160 + (AR_USA_X_OFFSETS[strIdx] >> 1), 186);
                else if (Pc_ArDisc() == AR_DISC_PAL_AHMED && strIdx < (s32)ARRAY_SIZE(AR_PAL_X_OFFSETS))
                    Gfx_StringSetPosition(160 - (AR_PAL_X_OFFSETS[strIdx] >> 1), 186);
                else
                    Gfx_StringSetPosition(160 - (Pc_LangMenuTextWidth(
                                                     Pc_LangMenuText(DIALOG_STRS[strIdx])) / 2), 186);
            }
#else
            Gfx_StringSetPosition(160 - (X_OFFSETS[strIdx] >> 1), 186);
#endif
            Gfx_StringDraw(DIALOG_STRS[strIdx], DEFAULT_MAP_MESSAGE_LENGTH);

            // Finished saving.
            if (strIdx == 5)
            {
                g_SaveScreen_IsGameSaving = 0;
            }
            break;
    }
}

void SaveScreen_WriteOptionsStepDraw(s32 stringIdx, bool optionSelected) // 0x801E3C44
{
    s8          color;
    u32         time;
    GsOT*       ot;
    POLY_F4*    poly;
    static bool D_801E7558;

    const char* DIALOG_STRS[] = {
        "\x07Is_it_OK_to_overwrite?",
        "\x07Is_it_OK_to_format?",
        "\x07Yes__________No"
    };

    const u8 X_OFFSETS[] = {
        180, 154
    };

    g_SaveScreen_DisplaySaveInfo = false;
    time                         = (u8)g_SysWork.counters_1C[0] & 0x3F;
    ot                           = &g_OrderingTable2[g_ActiveBufferIdx];

    switch (g_SaveScreen_OverwriteActive)
    {
        case 0:
            g_SaveScreen_MemCardStateDisplay = 0;
            D_801E7558 = stringIdx != 0;
            g_SaveScreen_OverwriteActive = 1;

        case 1:
#ifdef SH_PC_PORT
            /* Same as the save-name centring above: X_OFFSETS measures the
             * ENGLISH dialog, so measure what is actually drawn instead. */
            /* USA Arabic: the patch's widths, right-edge anchored. */
            {
                static const u8 AR_USA_X_OFFSETS[] = { 92, 109 };

                if (Pc_ArDisc() == AR_DISC_USA_MANSOUR && stringIdx < (s32)ARRAY_SIZE(AR_USA_X_OFFSETS))
                    Gfx_StringSetPosition(160 + (AR_USA_X_OFFSETS[stringIdx] / 2), 178);
                else
                    Gfx_StringSetPosition(160 - (Pc_LangMenuTextWidth(
                                                     Pc_LangMenuText(DIALOG_STRS[stringIdx])) / 2), 178);
            }
#else
            Gfx_StringSetPosition(160 - (X_OFFSETS[stringIdx] / 2), 178);
#endif
            Gfx_StringDraw(DIALOG_STRS[stringIdx], DEFAULT_MAP_MESSAGE_LENGTH);
#ifdef SH_PC_PORT
            Gfx_StringSetPosition(PC_AR_USA(216, 104), 196);
#else
            Gfx_StringSetPosition(104, 196);
#endif
            Gfx_StringDraw("\x07Yes__________No", DEFAULT_MAP_MESSAGE_LENGTH);

            poly = (POLY_F4*)GsOUT_PACKET_P;
            setPolyF4(poly);
            setSemiTrans(poly, true);

            if (time < 32)
            {
                color = (time * 2) + 32;
                setRGB0(poly, color, color, 32);
            }
            else
            {
                color = 96 - ((time - 32) * 2);
                setRGB0(poly, color, color, 32);
            }

#ifdef SH_PC_PORT
            /* The USA Arabic patch re-fits both boxes to its own "Yes ... No" line. */
            if (Pc_ArDisc() == AR_DISC_USA_MANSOUR)
            {
                if (optionSelected)
                    setXY4(poly, -54, 83, -54, 99, -34, 83, -34, 99);
                else
                    setXY4(poly, 32, 83, 32, 99, 52, 83, 52, 99);
            }
            else
#endif
            if (optionSelected)
            {
                // Player has "YES" selected.
                setXY4(poly, -66, 82, -66, 98, -18, 82, -18, 98);
            }
            else
            {
                // Player has "NO" selected.
                setXY4(poly, 18, 82, 18, 98, 66, 82, 66, 98);
            }

            GsOUT_PACKET_P = (u8*)poly + sizeof(POLY_F4);
            addPrim((u8*)ot->org + LAYER_28, poly);

            Gfx_Primitive2dTextureSet(0, 0, 7, 1);
            break;
    }
}

void SaveScreen_SaveFlash(void) // 0x801E3E78
{
    s32      slotIdx;
    q19_12   sinFlashTimer;
    s8       color;
    u32      rowIdx;
    GsOT*    ot;
    POLY_F4* poly;

    ot      = &g_OrderingTable2[g_ActiveBufferIdx];
    slotIdx = (g_SaveScreen_LastSaveIdx[0] == NO_VALUE) ? 1 : 0;
    rowIdx  = g_SaveScreen_LastSaveIdx[slotIdx] - g_SaveScreen_HiddenSaves[slotIdx];

    if (rowIdx < 5)
    {
        sinFlashTimer  = Math_Sin((g_SaveScreen_SaveFlashTimer << 10) / SAVE_FLASH_TIMER_MAX);
        poly = (POLY_F4*)GsOUT_PACKET_P;
        setPolyF4(poly);
        setSemiTrans(poly, true);

        color = ~FP_FROM(sinFlashTimer * 255, Q12_SHIFT);
        setRGB0(poly, color, color, color);

        setXY4(poly,
               (slotIdx * SLOT_COLUMN_OFFSET) - 130, (rowIdx * SLOT_ROW_OFFSET) - 62,
               (slotIdx * SLOT_COLUMN_OFFSET) - 130, (rowIdx * SLOT_ROW_OFFSET) - 43,
               (slotIdx * SLOT_COLUMN_OFFSET) - 11,  (rowIdx * SLOT_ROW_OFFSET) - 62,
               (slotIdx * SLOT_COLUMN_OFFSET) - 11,  (rowIdx * SLOT_ROW_OFFSET) - 43);

        GsOUT_PACKET_P = (u8*)poly + sizeof(POLY_F4);
        addPrim((u8*)ot->org + LAYER_24, poly);

        Gfx_Primitive2dTextureSet(0, 0, 6, 1);
    }
}

void SaveScreen_SlotBorder(void) // 0x801E4010
{
    #define BORDER_LINE_COUNT  5
    #define BORDER_PIXEL_WIDTH 2

    GsOT*    ot;
    LINE_F2* borderLine;
    POLY_G4* glowPoly;
    s32      i;
    s32      j;

    // Lines for green border around slot. Each line is doubled for 2-pixel width.
    const s_Line2d BORDER_LINES[BORDER_LINE_COUNT][BORDER_PIXEL_WIDTH] = {
        // Top-left.
        {
            { { -107, -88 }, { -146, -88 } },
            { { -107, -87 }, { -146, -87 } }
        },
        // Top-right.
        {
            { { -42, -88 }, { -2, -88 } },
            { { -42, -87 }, { -2, -87 } }
        },
        // Left.
        {
            { { -146, -88 }, { -146, 42 } },
            { { -145, -87 }, { -145, 41 } }
        },
        // Right.
        {
            { { -2, -88 }, { -2, 42 } },
            { { -3, -87 }, { -3, 41 } }
        },
        // Bottom.
        {
            { { -146, 42 }, { -2, 42 } },
            { { -145, 41 }, { -3, 41 } }
        }
    };

    // Polygons for green glow of border around slot. Each line has 2 quads for inner and outer glow.
    const s_Quad2d BORDER_GLOW_QUADS[BORDER_LINE_COUNT][BORDER_PIXEL_WIDTH] = {
        // Top-left.
        {
            { { -106, -88 }, { -106, -92 }, { -146, -88 }, { -150, -92 } },
            { { -106, -87 }, { -106, -83 }, { -146, -87 }, { -142, -83 } }
        },
        // Top-right.
        {
            { { -42, -88 }, { -42, -92 }, { -2, -88 }, { 2,  -92 } },
            { { -42, -87 }, { -42, -83 }, { -2, -87 }, { -6, -83 } }
        },
        // Left.
        {
            { { -146, -88 }, { -150, -92 }, { -146, 42 }, { -150, 46 } },
            { { -145, -87 }, { -141, -83 }, { -145, 41 }, { -141, 37 } }
        },
        // Right.
        {
            { { -2, -88 }, { 2,  -92 }, { -2, 42 }, {  2, 46 } },
            { { -3, -87 }, { -7, -83 }, { -3, 41 }, { -7, 37 } }
        },
        // Bottom.
        {
            { { -146, 42 }, { -150, 46 }, { -2, 42 }, {  2, 46 } },
            { { -145, 41 }, { -141, 37 }, { -3, 41 }, { -7, 37 } }
        }
    };

#ifdef SH_PC_PORT
    /* The PAL Arabic patch widens the top gap for its "SLOTn" label and nudges
     * the bottom edge 1 px. */
    static const s_Line2d AR_PAL_BORDER_LINES[BORDER_LINE_COUNT][BORDER_PIXEL_WIDTH] = {
        {
            { { -122, -88 }, { -146, -88 } },
            { { -122, -87 }, { -146, -87 } }
        },
        {
            { { -25, -88 }, { -2, -88 } },
            { { -25, -87 }, { -2, -87 } }
        },
        {
            { { -146, -88 }, { -146, 42 } },
            { { -145, -87 }, { -145, 41 } }
        },
        {
            { { -2, -88 }, { -2, 42 } },
            { { -3, -87 }, { -3, 41 } }
        },
        {
            { { -146, 42 }, { -1, 42 } },
            { { -145, 41 }, { -2, 41 } }
        }
    };
    static const s_Quad2d AR_PAL_BORDER_GLOW_QUADS[BORDER_LINE_COUNT][BORDER_PIXEL_WIDTH] = {
        {
            { { -122, -88 }, { -122, -92 }, { -146, -88 }, { -150, -92 } },
            { { -122, -87 }, { -122, -83 }, { -146, -87 }, { -142, -83 } }
        },
        {
            { { -25, -88 }, { -25, -92 }, { -2, -88 }, { 2,  -92 } },
            { { -25, -87 }, { -25, -83 }, { -2, -87 }, { -6, -83 } }
        },
        {
            { { -146, -88 }, { -150, -92 }, { -146, 42 }, { -150, 46 } },
            { { -145, -87 }, { -141, -83 }, { -145, 41 }, { -141, 37 } }
        },
        {
            { { -2, -88 }, { 2,  -92 }, { -2, 42 }, {  2, 46 } },
            { { -3, -87 }, { -7, -83 }, { -3, 41 }, { -7, 37 } }
        },
        {
            { { -146, 42 }, { -150, 46 }, { -2, 42 }, {  2, 46 } },
            { { -145, 41 }, { -141, 37 }, { -3, 41 }, { -7, 37 } }
        }
    };
    const s_Line2d (*borderLines)[BORDER_PIXEL_WIDTH] = PC_AR_PAL(AR_PAL_BORDER_LINES, BORDER_LINES);
    const s_Quad2d (*glowQuads)[BORDER_PIXEL_WIDTH]   = PC_AR_PAL(AR_PAL_BORDER_GLOW_QUADS, BORDER_GLOW_QUADS);
#endif

    ot = &g_OrderingTable2[g_ActiveBufferIdx];

    // Draw green border around slot.
    for (i = 0; i < BORDER_PIXEL_WIDTH; i++)
    {
        for (j = 0; j < BORDER_LINE_COUNT; j++)
        {
            borderLine = (LINE_F2*)GsOUT_PACKET_P;
            setLineF2(borderLine);

            setRGB0(borderLine, Q8_COLOR(0.0f), Q8_COLOR(1.0f), Q8_COLOR(0.0f));

#ifdef SH_PC_PORT
            setXY2(borderLine,
                   borderLines[j][i].vertex0.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), borderLines[j][i].vertex0.vy,
                   borderLines[j][i].vertex1.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), borderLines[j][i].vertex1.vy);
#else
            setXY2(borderLine,
                   BORDER_LINES[j][i].vertex0.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), BORDER_LINES[j][i].vertex0.vy,
                   BORDER_LINES[j][i].vertex1.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), BORDER_LINES[j][i].vertex1.vy);
#endif

            addPrim((u8*)ot->org + LAYER_28, borderLine);
            GsOUT_PACKET_P = (u8*)borderLine + sizeof(LINE_F2);
        }
    }

    // Draw green border glow around slot.
    for (i = 0; i < BORDER_PIXEL_WIDTH; i++)
    {
        for (j = 0; j < BORDER_LINE_COUNT; j++)
        {
            glowPoly = (POLY_G4*)GsOUT_PACKET_P;
            setPolyG4(glowPoly);
            setSemiTrans(glowPoly, true);

            setRGB0(glowPoly, Q8_COLOR(0.0f), Q8_COLOR(0.5f), Q8_COLOR(0.0f));
            setRGB1(glowPoly, Q8_COLOR(0.0f), Q8_COLOR(0.0f), Q8_COLOR(0.0f));
            setRGB2(glowPoly, Q8_COLOR(0.0f), Q8_COLOR(0.5f), Q8_COLOR(0.0f));
            setRGB3(glowPoly, Q8_COLOR(0.0f), Q8_COLOR(0.0f), Q8_COLOR(0.0f));

#ifdef SH_PC_PORT
            setXY4(glowPoly,
                   glowQuads[j][i].vertex0.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), glowQuads[j][i].vertex0.vy,
                   glowQuads[j][i].vertex1.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), glowQuads[j][i].vertex1.vy,
                   glowQuads[j][i].vertex2.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), glowQuads[j][i].vertex2.vy,
                   glowQuads[j][i].vertex3.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), glowQuads[j][i].vertex3.vy);
#else
            setXY4(glowPoly,
                   BORDER_GLOW_QUADS[j][i].vertex0.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), BORDER_GLOW_QUADS[j][i].vertex0.vy,
                   BORDER_GLOW_QUADS[j][i].vertex1.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), BORDER_GLOW_QUADS[j][i].vertex1.vy,
                   BORDER_GLOW_QUADS[j][i].vertex2.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), BORDER_GLOW_QUADS[j][i].vertex2.vy,
                   BORDER_GLOW_QUADS[j][i].vertex3.vx + (g_SelectedSaveSlotIdx * SLOT_COLUMN_OFFSET), BORDER_GLOW_QUADS[j][i].vertex3.vy);
#endif

            addPrim((u8*)ot->org + LAYER_28, glowPoly);
            GsOUT_PACKET_P = (u8*)glowPoly + sizeof(POLY_G4);
        }
    }

    Gfx_Primitive2dTextureSet(0, 0, 7, 1);

    #undef BORDER_LINE_COUNT
    #undef BORDER_PIXEL_WIDTH
}

void SaveScreen_SlotStatusMsgShineDraw(s32 slotIdx) // 0x801E43C8
{
    GsOT*    ot;
    s16      colorTimer;
    s32      temp;
    s8       color;
    POLY_F4* poly;

    temp       = ((u8)g_SysWork.counters_1C[0]) & 0x3F;
    colorTimer = temp;
    ot         = &g_OrderingTable2[g_ActiveBufferIdx];

    if (g_SelectedSaveSlotIdx == slotIdx)
    {
        poly = (POLY_F4*)GsOUT_PACKET_P;
        setPolyF4(poly);
        setSemiTrans(poly, true);

        if ((u16)colorTimer < Q8_COLOR(0.125f))
        {
            color = (colorTimer * 2) + Q8_COLOR(0.125f);
            setRGB0(poly, color, color, Q8_COLOR(0.125f));
        }
        else
        {
            color = Q8_COLOR(0.375f) - ((colorTimer - Q8_COLOR(0.125f)) * 2);
            setRGB0(poly, color, color, Q8_COLOR(0.125f));
        }

        setXY4(poly,
               (slotIdx * SLOT_COLUMN_OFFSET) - 142, -35, (slotIdx * SLOT_COLUMN_OFFSET) - 142, 2,
               (slotIdx * SLOT_COLUMN_OFFSET) - 6,   -35, (slotIdx * SLOT_COLUMN_OFFSET) - 6,   2);

        GsOUT_PACKET_P = (u8*)poly + sizeof(POLY_F4);
        addPrim((u8*)ot->org + LAYER_28, poly);

        Gfx_Primitive2dTextureSet(0, 0, 7, 1);
    }
}

void SaveScreen_NavigationDraw(s32 slotIdx, s32 saveCount, s32 selectedSaveIdx, s32 selectedSaveOffsetY) // 0x801E451C
{
    #define SCROLL_BAR_THUMB_RECT_COUNT 2
    #define SCROLL_BAR_ARROW_COUNT      2
    #define SCROLL_BAR_OFFSET_Y         60

    GsOT*    ot;
    POLY_F4* thumbPoly;
    POLY_F4* highlightPoly;
    POLY_G4* trackPoly;
    POLY_G3* arrowPoly;
    POLY_F4* unkPoly;
    s32      trackOffsetX;
    s32      thumbOffsetY;
    s32      thumbOffsetTopY;
    u32      thumbOffsetBottomY;
    s32      thumbOffsetX;
    s32      arrowOffsetX;
    u8       highlightColor;
    s32      i;
    s32      j;

    u32 selectedSaveHighlightTimer = (u8)g_SysWork.counters_1C[0] & 0x3F;

    const s_Quad2d SCROLL_BAR_TRACK_QUADS[] = {
        { { 0, 0 }, { 0, 96 }, { 4, 0 }, { 4, 96 } }, // Left half.
        { { 8, 0 }, { 8, 96 }, { 4, 0 }, { 4, 96 } }  // Right half.
    };

    const s_Triangle2d SCROLL_BAR_ARROW_TRIS[MEMCARD_SLOT_COUNT_MAX][SCROLL_BAR_ARROW_COUNT] = {
        // Up arrows.
        {
            { { 4, -1 }, { -1, 7 }, { 8, 7 } }, // Slot 1 up arrow.
            { { 5,  1 }, {  0, 8 }, { 9, 8 } }  // Slot 2 up arrow.
        },
        // Down arrows.
        {
            { { 4, 96 }, { 0, 88 }, { 8, 88 } }, // Slot 1 down arrow.
            { { 5, 97 }, { 1, 89 }, { 9, 89 } }  // Slot 2 down arrow.
        }
    };

    const u8 THUMB_Y_OFFESTS[] = {
        79, 40, 27, 20, 16, 14, 12, 10,
        9, 8, 8, 7, 7, 6, 6, 5,
        5, 5, 5, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 4, 4, 4, 4, 4, 4,
        4, 4, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0
    };

    ot = &g_OrderingTable2[g_ActiveBufferIdx];

    if (g_SaveScreen_DisplaySaveInfo == true && slotIdx == g_SelectedSaveSlotIdx)
    {
        SaveScreen_ElementInfoDraw(slotIdx, selectedSaveIdx);
    }

    // Draw scroll bar thumb.
    if (saveCount != 0)
    {
#ifdef SH_PC_PORT
        /* Track the WINDOW, not the selection. Retail derives the scroll offset
         * from the selection, so "where the selection is" and "where the view
         * is" were the same thing and either could drive the thumb. The pointer
         * path decouples them (it scrolls the view without moving the
         * selection), so the thumb has to follow the view or it reports the
         * wrong place while dragging. Scaled over maxHidden so the thumb reaches
         * the bottom of the track exactly when the list is fully scrolled — the
         * drag in SaveScreen_LogicUpdate inverts this same mapping. */
        {
            s32 maxHidden = (saveCount > 5) ? (saveCount - 5) : 0;
            s32 hidden    = g_SaveScreen_HiddenSaves[slotIdx];

            if (hidden < 0)         hidden = 0;
            if (hidden > maxHidden) hidden = maxHidden;

            thumbOffsetY = (maxHidden > 0) ? (((hidden * 79) / maxHidden) + 8) : 8;
        }
#else
        thumbOffsetY       = ((selectedSaveIdx * 79) / saveCount) + 8;
#endif
        thumbOffsetBottomY = THUMB_Y_OFFESTS[saveCount - 1];

        // Inner and outer rectangles.
        for (i = 0; i < SCROLL_BAR_THUMB_RECT_COUNT; i++)
        {
            thumbPoly = (POLY_F4*)GsOUT_PACKET_P;
            setPolyF4(thumbPoly);

            // Inner rectangle color.
            if (i != 0)
            {
                setRGB0(thumbPoly, 0x70, 0x70, 0x70);
            }
            // Outer rectangle color.
            else
            {
                setRGB0(thumbPoly, 0x50, 0x50, 0x50);
            }

            // Reference track vertices for accurate thumb.
            thumbOffsetX    = (slotIdx * SLOT_COLUMN_OFFSET) - 139;
            thumbOffsetTopY = i - SCROLL_BAR_OFFSET_Y;
            setXY4(thumbPoly,
                   (SCROLL_BAR_TRACK_QUADS[0].vertex0.vx + thumbOffsetX) + i,  (SCROLL_BAR_TRACK_QUADS[0].vertex0.vy + thumbOffsetY) + thumbOffsetTopY,
                   (SCROLL_BAR_TRACK_QUADS[0].vertex0.vx + thumbOffsetX) + i, ((SCROLL_BAR_TRACK_QUADS[0].vertex0.vy + thumbOffsetY) + thumbOffsetBottomY) - (i + SCROLL_BAR_OFFSET_Y),
                   (SCROLL_BAR_TRACK_QUADS[1].vertex0.vx + thumbOffsetX) - i,  (SCROLL_BAR_TRACK_QUADS[1].vertex0.vy + thumbOffsetY) + thumbOffsetTopY,
                   (SCROLL_BAR_TRACK_QUADS[1].vertex0.vx + thumbOffsetX) - i, ((SCROLL_BAR_TRACK_QUADS[1].vertex0.vy + thumbOffsetY) + thumbOffsetBottomY) - (i + SCROLL_BAR_OFFSET_Y));

            // Ensure inner rectangle is on top.
#ifdef SH_PC_PORT
            addPrim(((u8*)ot->org + LAYER_28) - (i * (int)sizeof(GsOT_TAG)), thumbPoly);
#else
            addPrim(((u8*)ot->org + LAYER_28) - (i * 4), thumbPoly);
#endif
            GsOUT_PACKET_P = (u8*)thumbPoly + sizeof(POLY_F4);
        }
    }

    // Draw selected save highlight.
    if (g_SelectedSaveSlotIdx == slotIdx)
    {
        highlightPoly = (POLY_F4*)GsOUT_PACKET_P;
        setPolyF4(highlightPoly);
        setSemiTrans(highlightPoly, true);

        // Fade in and out.
        if (selectedSaveHighlightTimer < 0x20u)
        {
            highlightColor = (selectedSaveHighlightTimer * 2) + 0x20;
            setRGB0(highlightPoly, highlightColor, highlightColor, 0x20);
        }
        else
        {
            highlightColor = 0x60 - ((selectedSaveHighlightTimer - 0x20) * 2);
            setRGB0(highlightPoly, highlightColor, highlightColor, 0x20);
        }

        setXY4(highlightPoly,
               (slotIdx * SLOT_COLUMN_OFFSET) - 130, (selectedSaveOffsetY * SLOT_ROW_OFFSET) - 62,
               (slotIdx * SLOT_COLUMN_OFFSET) - 130, (selectedSaveOffsetY * SLOT_ROW_OFFSET) - 43,
               (slotIdx * SLOT_COLUMN_OFFSET) - 10,  (selectedSaveOffsetY * SLOT_ROW_OFFSET) - 62,
               (slotIdx * SLOT_COLUMN_OFFSET) - 10,  (selectedSaveOffsetY * SLOT_ROW_OFFSET) - 43);

        addPrim((u8*)ot->org + LAYER_28, highlightPoly);
        GsOUT_PACKET_P = (u8*)highlightPoly + sizeof(POLY_F4);

        Gfx_Primitive2dTextureSet(0, 0, 7, 1);
    }

    // Draw scroll bar arrows.
    for (i = 0; i < SCROLL_BAR_ARROW_COUNT; i++)
    {
        for (j = 0; j < 1; j++)
        {
            arrowPoly = (POLY_G3*)GsOUT_PACKET_P;
            setPolyG3(arrowPoly);

            setRGB0(arrowPoly, Q8_COLOR(0.625f), Q8_COLOR(0.625f), Q8_COLOR(0.625f));
            setRGB1(arrowPoly, Q8_COLOR(0.625f), Q8_COLOR(0.625f), Q8_COLOR(0.625f));
            setRGB2(arrowPoly, Q8_COLOR(0.625f), Q8_COLOR(0.625f), Q8_COLOR(0.625f));

            arrowOffsetX = (slotIdx * SLOT_COLUMN_OFFSET) - 139;
            setXY3(arrowPoly,
                   SCROLL_BAR_ARROW_TRIS[i][j].vertex0.vx + arrowOffsetX, SCROLL_BAR_ARROW_TRIS[i][j].vertex0.vy - SCROLL_BAR_OFFSET_Y,
                   SCROLL_BAR_ARROW_TRIS[i][j].vertex1.vx + arrowOffsetX, SCROLL_BAR_ARROW_TRIS[i][j].vertex1.vy - SCROLL_BAR_OFFSET_Y,
                   SCROLL_BAR_ARROW_TRIS[i][j].vertex2.vx + arrowOffsetX, SCROLL_BAR_ARROW_TRIS[i][j].vertex2.vy - SCROLL_BAR_OFFSET_Y);

            addPrim((u8*)ot->org + LAYER_28, arrowPoly);
            GsOUT_PACKET_P = (u8*)arrowPoly + sizeof(POLY_G3);
        }
    }

    // Draw scroll bar track.
    for (i = 0; i < 2; i++)
    {
        trackPoly = (POLY_G4*)GsOUT_PACKET_P;
        setPolyG4(trackPoly);

        setRGB0(trackPoly, Q8_COLOR(0.125f), Q8_COLOR(0.125f), Q8_COLOR(0.125f));
        setRGB1(trackPoly, Q8_COLOR(0.125f), Q8_COLOR(0.125f), Q8_COLOR(0.125f));
        setRGB2(trackPoly, Q8_COLOR(0.5f),   Q8_COLOR(0.5f),   Q8_COLOR(0.5f));
        setRGB3(trackPoly, Q8_COLOR(0.5f),   Q8_COLOR(0.5f),   Q8_COLOR(0.5f));

        trackOffsetX = (slotIdx * SLOT_COLUMN_OFFSET) - 139;
        setXY4(trackPoly,
               SCROLL_BAR_TRACK_QUADS[i].vertex0.vx + trackOffsetX, SCROLL_BAR_TRACK_QUADS[i].vertex0.vy - SCROLL_BAR_OFFSET_Y,
               SCROLL_BAR_TRACK_QUADS[i].vertex1.vx + trackOffsetX, SCROLL_BAR_TRACK_QUADS[i].vertex1.vy - SCROLL_BAR_OFFSET_Y,
               SCROLL_BAR_TRACK_QUADS[i].vertex2.vx + trackOffsetX, SCROLL_BAR_TRACK_QUADS[i].vertex2.vy - SCROLL_BAR_OFFSET_Y,
               SCROLL_BAR_TRACK_QUADS[i].vertex3.vx + trackOffsetX, SCROLL_BAR_TRACK_QUADS[i].vertex3.vy - SCROLL_BAR_OFFSET_Y);

        addPrim((u8*)ot->org + LAYER_32, trackPoly);
        GsOUT_PACKET_P = (u8*)trackPoly + sizeof(POLY_G4);
    }

    // Draw transparent background.
    unkPoly = (POLY_F4*)GsOUT_PACKET_P;
    setPolyF4(unkPoly);
    setSemiTrans(unkPoly, true);

    setRGB0(unkPoly, Q8_COLOR(0.1875f), Q8_COLOR(0.1875f), Q8_COLOR(0.1875f));

    setXY4(unkPoly,
           (slotIdx * SLOT_COLUMN_OFFSET) - 139, -81,
           (slotIdx * SLOT_COLUMN_OFFSET) - 139,  37,
           (slotIdx * SLOT_COLUMN_OFFSET) - 9,   -81,
           (slotIdx * SLOT_COLUMN_OFFSET) - 9,    37);

    addPrim((u8*)ot->org + LAYER_32, unkPoly);
    GsOUT_PACKET_P = (u8*)unkPoly + sizeof(POLY_F4);

    Gfx_Primitive2dTextureSet(0, 0, 8, 1);

    #undef SCROLL_BAR_THUMB_RECT_COUNT
    #undef SCROLL_BAR_ARROW_COUNT
    #undef SCROLL_BAR_OFFSET_Y
}

void SaveScreen_SaveBorderDraw(s_SaveScreenElement* saveEntry, s_SaveScreenElement* nextSaveEntry, s32 saveIdx, s32 slotIdx) // 0x801E4D90
{
    GsOT* ot;
    u32   entryIdx         = saveEntry->elementIdx;
    s32   fileColorIdx     = saveEntry->fileIdx + 1;
    s32   nextFileColorIdx = nextSaveEntry->fileIdx + 1;
    s16   tileOffsetX1;
    s16   tileOffsetX0;
    s32   borderLineOffsetX;
    s32   borderLineOffsetY;
    s32   rowIdx;
    s32   i;
    s32   firstLineIdx;

    s_Line2d entryBorderLines[] = {
        { { -131, -62 }, { -11, -62 } },
        { { -131, -43 }, { -11, -43 } },
        { { -131, -62 }, { -131, -44 } },
        { { -11,  -62 }, { -11, -44 } }
    };

    s_PrimColor fileColors[] = {
        { 0x20, 0xA0, 0x20, 0x00 },
        { 0x60, 0xA0, 0x20, 0x00 },
        { 0xA0, 0xA0, 0x20, 0x00 },
        { 0xA0, 0x80, 0x20, 0x00 },
        { 0xA0, 0x60, 0x20, 0x00 },
        { 0xA0, 0x20, 0x20, 0x00 },
        { 0xA0, 0x20, 0x60, 0x00 },
        { 0xA0, 0x20, 0x80, 0x00 },
        { 0xA0, 0x20, 0xA0, 0x00 },
        { 0x80, 0x20, 0xA0, 0x00 },
        { 0x60, 0x20, 0xA0, 0x00 },
        { 0x20, 0x20, 0xA0, 0x00 },
        { 0x20, 0x40, 0xA0, 0x00 },
        { 0x20, 0x60, 0xA0, 0x00 },
        { 0x20, 0xA0, 0xA0, 0x00 }
    };

    LINE_F2* borderLine;
    TILE*    cornerTile;

    ot     = &g_OrderingTable2[g_ActiveBufferIdx];
    rowIdx = saveIdx - g_SaveScreen_HiddenSaves[slotIdx];

    // Draw border around savegame entry.
    firstLineIdx = rowIdx ? (entryIdx > 0) : 0;
    for (i = firstLineIdx; i < 4; i++)
    {
        borderLine = (LINE_F2*)GsOUT_PACKET_P;
        setLineF2(borderLine);
        setRGB0(borderLine, fileColors[fileColorIdx - 1].r, fileColors[fileColorIdx - 1].g, fileColors[fileColorIdx - 1].b);

        borderLineOffsetX = slotIdx * SLOT_COLUMN_OFFSET;
        borderLineOffsetY = rowIdx  * SLOT_ROW_OFFSET;

        // Regular entry.
        if (firstLineIdx == 0)
        {
            setXY2(borderLine,
                   entryBorderLines[i].vertex0.vx + borderLineOffsetX, entryBorderLines[i].vertex0.vy + borderLineOffsetY,
                   entryBorderLines[i].vertex1.vx + borderLineOffsetX, entryBorderLines[i].vertex1.vy + borderLineOffsetY);
        }
        // Entry at boundary between files.
        else
        {
            setXY2(borderLine,
                   entryBorderLines[i].vertex0.vx + borderLineOffsetX, (entryBorderLines[i].vertex0.vy + borderLineOffsetY) - ((i + (s32)((u32)i >> 31)) >> 1),
                   entryBorderLines[i].vertex1.vx + borderLineOffsetX,  entryBorderLines[i].vertex1.vy + borderLineOffsetY);
        }

        addPrim((u8*)ot->org + LAYER_24, borderLine);
        GsOUT_PACKET_P = (u8*)borderLine + sizeof(LINE_F2);
    }

    // Draw file start corner markers.
    if (entryIdx == 0)
    {
        for (i = 0; i < 2; i++)
        {
            cornerTile = (TILE*)GsOUT_PACKET_P;
            setTile(cornerTile);

            setRGB0(cornerTile, fileColors[fileColorIdx - 1].r, fileColors[fileColorIdx - 1].g, fileColors[fileColorIdx - 1].b);

            tileOffsetX0 = (slotIdx * SLOT_COLUMN_OFFSET) - 131;
            setXY0(cornerTile, tileOffsetX0 + (i * 117), (rowIdx * 20) - 62);
            setWH(cornerTile, 4, 4);

            addPrim((u8*)ot->org + LAYER_24, cornerTile);
            GsOUT_PACKET_P = (u8*)cornerTile + sizeof(TILE);
        }
    }

    // Draw file end corner markers.
    if (fileColorIdx != nextFileColorIdx || (saveIdx + 1) == g_Savegame_ElementCount1[slotIdx])
    {
        for (i = 0; i < 2; i += 1)
        {
            cornerTile = (TILE*)GsOUT_PACKET_P;
            setTile(cornerTile);

            setRGB0(cornerTile, fileColors[fileColorIdx - 1].r, fileColors[fileColorIdx - 1].g, fileColors[fileColorIdx - 1].b);

            tileOffsetX1 = (slotIdx * SLOT_COLUMN_OFFSET) - 131;
            setXY0(cornerTile, tileOffsetX1 + (i * 117), (rowIdx * 20) - 46);
            setWH(cornerTile, 4, 4);

            addPrim((u8*)ot->org + LAYER_24, cornerTile);
            GsOUT_PACKET_P = (u8*)cornerTile + sizeof(TILE);
        }
    }

    if (D_801E756C[slotIdx] != fileColorIdx)
    {
        D_801E756C[slotIdx] = fileColorIdx;
    }
}

void SaveScreen_SlotStatusMsgDraw(s32 slotIdx, s32 entryType) // 0x801E52D8
{
    const s_ColoredLine2d COLORED_LINES[MEMCARD_SLOT_COUNT_MAX] = {
        // Red line.
        {
            { { -142, -33 }, { 136, 33 } },
            255, 0, 0,
            0,
        },
        // Green line.
        {
            { { -142, -33 }, { 136, 33 } },
            0, 255, 0,
            0
        }
    };

    const s_LineBorder BORDER_LINES = {
        {
            { { -144, -36 }, { -4,  -36 } },
            { { -144,  2  }, { -4,   2  } },
            { { -144, -36 }, { -144, 2  } },
            { { -4,   -36 }, { -4,   2  } }
        }
    };

    const s_QuadBorder BORDER_GLOW_QUADS = {
        {
            { { -144, -36 }, { -148, -40 }, { -4,  -36 }, { 0,   -40 } },
            { { -144,  2  }, { -148,  6  }, { -4,   2  }, { 0,    6  } },
            { { -144, -36 }, { -148, -40 }, { -144, 2  }, { -148, 6  } },
            { { -4,   -36 }, {  0,   -40 }, { -4,   2  }, { 0,    6  } }
        }
    };

    if (entryType == SavegameEntryType_UnformattedMemCard && g_GameWork.gameState == GameState_SaveScreen)
    {
        SaveScreen_SlotStatusMsgStepDraw(&BORDER_LINES, &BORDER_GLOW_QUADS, &COLORED_LINES[1], slotIdx);
    }
    else
    {
        SaveScreen_SlotStatusMsgStepDraw(&BORDER_LINES, &BORDER_GLOW_QUADS, &COLORED_LINES[0], slotIdx);
    }
}

void SaveScreen_SlotStatusMsgStepDraw(s_LineBorder* borderLines, s_QuadBorder* borderGlowQuads, s_ColoredLine2d* coloredLine, s32 slotIdx) // 0x801E54DC
{
    s32       i;
    GsOT*     ot;
    LINE_F2*  borderLine;
    POLY_G4*  glowPoly;
    POLY_F4*  unkPoly;
    s_Line2d* glowLine;

    ot = &g_OrderingTable2[g_ActiveBufferIdx];

    // Draw border around message.
    for (i = 0; i < 4; i++)
    {
        borderLine = (LINE_F2*)GsOUT_PACKET_P;
        setLineF2(borderLine);
        setRGB0(borderLine, coloredLine->r, coloredLine->g, coloredLine->b);

        setXY2(borderLine,
               borderLines->lines[i].vertex0.vx + (slotIdx * SLOT_COLUMN_OFFSET), borderLines->lines[i].vertex0.vy,
               borderLines->lines[i].vertex1.vx + (slotIdx * SLOT_COLUMN_OFFSET), borderLines->lines[i].vertex1.vy);

        addPrim((u8*)ot->org + LAYER_28, borderLine);
        GsOUT_PACKET_P = (u8*)borderLine + sizeof(LINE_F2);
    }

    // Draw border glow around message.
    for (i = 0; i < 4; i++)
    {
        glowPoly = (POLY_G4*)GsOUT_PACKET_P;
        setPolyG4(glowPoly);
        setSemiTrans(glowPoly, true);

        setRGB0(glowPoly, coloredLine->r / 2, coloredLine->g / 2, coloredLine->b / 2);
        setRGB1(glowPoly, 0, 0, 0);
        setRGB2(glowPoly, coloredLine->r / 2, coloredLine->g / 2, coloredLine->b / 2);
        setRGB3(glowPoly, 0, 0, 0);

        glowLine = (s_Line2d*)&borderGlowQuads->quads[i].vertex2;
        setXY4(glowPoly,
               borderGlowQuads->quads[i].vertex0.vx + (slotIdx * SLOT_COLUMN_OFFSET), borderGlowQuads->quads[i].vertex0.vy,
               borderGlowQuads->quads[i].vertex1.vx + (slotIdx * SLOT_COLUMN_OFFSET), borderGlowQuads->quads[i].vertex1.vy,
               borderGlowQuads->quads[i].vertex2.vx + (slotIdx * SLOT_COLUMN_OFFSET), glowLine->vertex0.vy,
               glowLine->vertex1.vx + (slotIdx * SLOT_COLUMN_OFFSET), glowLine->vertex1.vy);

        addPrim((u8*)ot->org + LAYER_32, glowPoly);
        GsOUT_PACKET_P = (u8*)glowPoly + sizeof(POLY_G4);
    }

    Gfx_Primitive2dTextureSet(0, 0, 5, 1);

    // Draw (???)'
    unkPoly = (POLY_F4*)GsOUT_PACKET_P;
    setPolyF4(unkPoly);
    setSemiTrans(unkPoly, true);

    setRGB0(unkPoly, Q8_COLOR(0.1875f), Q8_COLOR(0.1875f), Q8_COLOR(0.1875f));

    setXY4(unkPoly,
           coloredLine->line.vertex0.vx + (slotIdx * SLOT_COLUMN_OFFSET),                                    coloredLine->line.vertex0.vy,
           coloredLine->line.vertex0.vx + (slotIdx * SLOT_COLUMN_OFFSET),                                    coloredLine->line.vertex0.vy + coloredLine->line.vertex1.vy,
           coloredLine->line.vertex0.vx + coloredLine->line.vertex1.vx + (slotIdx * SLOT_COLUMN_OFFSET), coloredLine->line.vertex0.vy,
           coloredLine->line.vertex0.vx + coloredLine->line.vertex1.vx + (slotIdx * SLOT_COLUMN_OFFSET), coloredLine->line.vertex0.vy + coloredLine->line.vertex1.vy);

    addPrim((u8*)ot->org + LAYER_32, unkPoly);
    GsOUT_PACKET_P = (u8*)unkPoly + sizeof(POLY_F4);

    Gfx_Primitive2dTextureSet(0, 0, 8, 1);
}

void SaveScreen_RectSaveInfoDraw(s_Line2d* line) // 0x801E5898
{
    s32      color;
    s32      i;
    GsOT*    ot;
    POLY_F3* poly_f3;
    POLY_F4* poly_f4;
    LINE_G2* line_g2;

    // Adjusted lines?
    DVECTOR adjLines[] = {
        { line->vertex0.vx,                            line->vertex0.vy },
        { (line->vertex0.vx + line->vertex1.vx) - 8, line->vertex0.vy },
        { line->vertex0.vx + line->vertex1.vx,       line->vertex0.vy + 8},
        { line->vertex0.vx + line->vertex1.vx,       line->vertex0.vy + line->vertex1.vy },
        { line->vertex0.vx + 8,                        line->vertex0.vy + line->vertex1.vy },
        { line->vertex0.vx,                            (line->vertex0.vy + line->vertex1.vy) - 8 }
    };

    s_Triangle2d tris[] = {
        {
            { line->vertex0.vx + line->vertex1.vx,       line->vertex0.vy },
            { (line->vertex0.vx + line->vertex1.vx) - 8, line->vertex0.vy },
            { line->vertex0.vx + line->vertex1.vx,       line->vertex0.vy + 8 },
        },
        {
            { line->vertex0.vx,     line->vertex0.vy + line->vertex1.vy },
            { line->vertex0.vx + 8, line->vertex0.vy + line->vertex1.vy },
            { line->vertex0.vx,     (line->vertex0.vy + line->vertex1.vy) - 8 }
        }
    };

    ot = &g_OrderingTable2[g_ActiveBufferIdx];

    for (i = 0; i < 2; i++)
    {
        poly_f3 = (POLY_F3*)GsOUT_PACKET_P;
        setPolyF3(poly_f3);

        color = Q8_COLOR(0.1875f); // @hack

        setSemiTrans(poly_f3, true);
        setRGB0(poly_f3, color, Q8_COLOR(0.1875f), Q8_COLOR(0.1875f));

        setXY3(poly_f3,
               tris[i].vertex0.vx, tris[i].vertex0.vy,
               tris[i].vertex1.vx, tris[i].vertex1.vy,
               tris[i].vertex2.vx, tris[i].vertex2.vy);

        addPrim((u8*)ot->org + LAYER_32, poly_f3);
        GsOUT_PACKET_P  = (u8*)poly_f3;
        GsOUT_PACKET_P += sizeof(POLY_F3);
    }

    Gfx_Primitive2dTextureSet(0, 0, 8, 2);

    poly_f4 = (POLY_F4*)GsOUT_PACKET_P;
    setPolyF4(poly_f4);
    setSemiTrans(poly_f4, true);

    setRGB0(poly_f4, Q8_COLOR(0.1875f), Q8_COLOR(0.1875f), Q8_COLOR(0.1875f));

    setXY4(poly_f4,
           line->vertex0.vx,                      line->vertex0.vy,
           line->vertex0.vx,                      line->vertex0.vy + line->vertex1.vy,
           line->vertex0.vx + line->vertex1.vx, line->vertex0.vy,
           line->vertex0.vx + line->vertex1.vx, line->vertex0.vy + line->vertex1.vy);

    addPrim((u8*)ot->org + LAYER_36, poly_f4);
    GsOUT_PACKET_P = (u8*)poly_f4 + sizeof(POLY_F4);

    Gfx_Primitive2dTextureSet(0, 0, 9, 1);

    for (i = 0; i < 6; i++)
    {
        line_g2 = (LINE_G2*)GsOUT_PACKET_P;
        setLineG2(line_g2);

        if (i & 0x1)
        {
            setRGB0(line_g2, Q8_COLOR(0.625f),  Q8_COLOR(0.5f),    Q8_COLOR(0.25f));
            setRGB1(line_g2, Q8_COLOR(0.6875f), Q8_COLOR(0.6875f), Q8_COLOR(0.6875f));
        }
        else
        {
            setRGB0(line_g2, Q8_COLOR(0.6875f), Q8_COLOR(0.6875f), Q8_COLOR(0.6875f));
            setRGB1(line_g2, Q8_COLOR(0.625f),  Q8_COLOR(0.5f),    Q8_COLOR(0.25f));
        }

        setXY2(line_g2,
               adjLines[i].vx, adjLines[i].vy,
               adjLines[(i + 1) % 6].vx,adjLines[(i + 1) % 6].vy);

        addPrim((u8*)ot->org + LAYER_28, line_g2);
        GsOUT_PACKET_P = (u8*)line_g2 + sizeof(LINE_G2);
    }
}

void SaveScreen_ElementInfoDraw(s32 slotIdx, s32 selectedSaveIdx) // 0x801E5E18
{
    char* labelStrs[] = {
        "Data",
        "Save",
        "Time",
        "hyper blaster",
        "power up",
        "You_need_1_free_block\n__to_create_a_new_file."
    };

    GsOT*               ot;
    s32                 saveId;
    s32                 mins;
    s32                 beamColorFlag;
    s32                 sec;
    s32                 hours;
    s32                 saveDataIdx;
    s32                 i;
    s32                 digitCount;
    s32                 offset;
    u32                 hyperBlasterBeamColor;
    u32                 timeInSec;
    s_MemCard_SaveMetadata* ptr;
    POLY_G4*            poly;

    ot = &g_OrderingTable2[g_ActiveBufferIdx];

    g_MemCard_ActiveMemCardSlotSaves = MemCard_ActiveMemCardSlotGet(slotIdx);

    if (g_MemCard_ActiveMemCardSlotSaves[selectedSaveIdx].type == SavegameEntryType_NewFile)
    {
        Gfx_StringSetColor(StringColorId_White);
#ifdef SH_PC_PORT
        Gfx_StringSetPosition(PC_AR_USA(254, PC_AR_PAL(67, 66)), 178);
#else
        Gfx_StringSetPosition(66, 178);
#endif
        Gfx_StringDraw("You_need_1_free_block\n__to_create_a_new_file.", 0x32);
    }
    else if (g_MemCard_ActiveMemCardSlotSaves[selectedSaveIdx].type == SavegameEntryType_Save)
    {
        saveId      = g_MemCard_ActiveMemCardSlotSaves[selectedSaveIdx].savegameCount;
        saveDataIdx = g_MemCard_ActiveMemCardSlotSaves[selectedSaveIdx].elementIdx + 1;

        saveId = CLAMP(saveId, 0, 999);

        ptr = g_MemCard_ActiveMemCardSlotSaves[selectedSaveIdx].saveMetadata;

        timeInSec = FP_FROM(ptr->gameplayTimer, Q12_SHIFT);

        offset = ptr->add290Hours;
#ifdef SH_PC_PORT
        /* Shown as it will load: a broken clock restarts from zero
         * (MemCard_Process_Load). */
        if (offset != 0)
        {
            timeInSec = 0;
            offset    = 0;
        }
#endif
        hours  = (timeInSec / 3600) + offset * 290;

        hyperBlasterBeamColor = ptr->pickedUpSpecialItemCount;

        mins = (timeInSec / 60) % 60;
        sec  = timeInSec % 60;

        Gfx_StringSetColor(StringColorId_White);
#ifdef SH_PC_PORT
        /* Arabic patches: USA mirrors the block (right-edge anchors); PAL's
         * longer "Save"/"Time" words get bigger glyph budgets and the Save
         * number moves past them. */
        Gfx_StringSetPosition(PC_AR_USA(280, 40), 178);
        Gfx_StringDraw("Data", 5);

        digitCount = saveDataIdx < 10;

        Gfx_StringSetPosition(digitCount * 5 + PC_AR_USA(228, 92), 178);
        Gfx_StringDrawInt(2, saveDataIdx);

        Gfx_StringSetPosition(PC_AR_USA(280, 40), 196);
        Gfx_StringDraw("Save", PC_AR_PAL(9, 5));

        digitCount = saveId < 10;

        Gfx_StringSetPosition(digitCount * 5 + PC_AR_USA(228, PC_AR_PAL(136, 92)), 196);
        Gfx_StringDrawInt(2, saveId);

        Gfx_StringSetPosition(PC_AR_USA(180, 128), 178);
        Gfx_StringDraw("Time", PC_AR_PAL(6, 5));
#else
        Gfx_StringSetPosition(40, 178);
        Gfx_StringDraw("Data", 5);

        digitCount = saveDataIdx < 10;

        Gfx_StringSetPosition(digitCount * 5 + 92, 178);
        Gfx_StringDrawInt(2, saveDataIdx);

        Gfx_StringSetPosition(40, 196);
        Gfx_StringDraw("Save", 5);

        digitCount = saveId < 10;

        Gfx_StringSetPosition(digitCount * 5 + 92, 196);
        Gfx_StringDrawInt(2, saveId);

        Gfx_StringSetPosition(128, 178);
        Gfx_StringDraw("Time", 5);
#endif

        digitCount = 0;
        if (hours < 100)
        {
            if (hours >= 10)
            {
                digitCount = 1;
            }
            else
            {
                digitCount = 2;
            }
        }

#ifdef SH_PC_PORT
        /* The USA Arabic patch pins the time fields and draws each ":" before
         * its number, since the text runs leftward. */
        if (Pc_ArDisc() == AR_DISC_USA_MANSOUR)
        {
            Gfx_StringSetPosition(70, 178);
            Gfx_StringDraw("_:_", 3);
            Gfx_StringDrawInt(3, hours);

            Gfx_StringSetPosition(105, 178);
            Gfx_StringDraw("_:_", 3);
            Gfx_StringDrawInt(2, mins);

            Gfx_StringSetPosition(125, 178);
            Gfx_StringDrawInt(2, sec);
        }
        else
        {
            Gfx_StringSetPosition((digitCount * 10) + PC_AR_PAL(182, 176), 178);
            Gfx_StringDrawInt(3, hours);
            Gfx_StringDraw("_:_", 3);

            digitCount = mins < 10;

            Gfx_StringSetPosition((digitCount * 10) + PC_AR_PAL(226, 220), 178);
            Gfx_StringDrawInt(2, mins);
            Gfx_StringDraw("_:_", 3);

            digitCount = sec < 10;

            Gfx_StringSetPosition((digitCount * 10) + PC_AR_PAL(260, 254), 178);
            Gfx_StringDrawInt(2, sec);
        }
#else
        Gfx_StringSetPosition((digitCount * 10) + 176, 178);
        Gfx_StringDrawInt(3, hours);
        Gfx_StringDraw("_:_", 3);

        digitCount = mins < 10;

        Gfx_StringSetPosition((digitCount * 10) + 220, 178);
        Gfx_StringDrawInt(2, mins);
        Gfx_StringDraw("_:_", 3);

        digitCount = sec < 10;

        Gfx_StringSetPosition((digitCount * 10) + 254, 178);
        Gfx_StringDrawInt(2, sec);
#endif

        if (!(hyperBlasterBeamColor & 0x18)) // Checks if the player have no special hyper blaster beam color unlocked.
        {
            return;
        }

        Text_Debug_PositionSet(152, 194);
        Text_Debug_Draw("hyper blaster");
        Text_Debug_PositionSet(172, 202);
        Text_Debug_Draw("power up");

        for (i = 0; i < 2; i++)
        {
            poly = (POLY_G4*)GsOUT_PACKET_P;
            setPolyG4(poly);
            setSemiTrans(poly, true);

            beamColorFlag = hyperBlasterBeamColor & 0x10;

            if (i != 0)
            {
                setRGB0(poly, (beamColorFlag > 0) ? Q8_COLOR(0.0f) : Q8_COLOR(1.0f), Q8_COLOR(1.0f), Q8_COLOR(0.0f));
                setRGB2(poly, (beamColorFlag > 0) ? Q8_COLOR(0.0f) : Q8_COLOR(1.0f), Q8_COLOR(1.0f), Q8_COLOR(0.0f));
                setRGB1(poly, Q8_COLOR(0.0f), Q8_COLOR(0.0f), Q8_COLOR(0.0f));
                setRGB3(poly, Q8_COLOR(0.0f), Q8_COLOR(0.0f), Q8_COLOR(0.0f));
                setXY4(poly, -30, 89, -30, 93, 120, 89, 120, 93);
            }
            else
            {
                setRGB0(poly, Q8_COLOR(0.0f), Q8_COLOR(0.0f), Q8_COLOR(0.0f));
                setRGB2(poly, Q8_COLOR(0.0f), Q8_COLOR(0.0f), Q8_COLOR(0.0f));
                setRGB1(poly, (beamColorFlag > 0) ? Q8_COLOR(0.0f) : Q8_COLOR(1.0f), Q8_COLOR(1.0f), Q8_COLOR(0.0f));
                setRGB3(poly, (beamColorFlag > 0) ? Q8_COLOR(0.0f) : Q8_COLOR(1.0f), Q8_COLOR(1.0f), Q8_COLOR(0.0f));
                setXY4(poly, -30, 85, -30, 89, 120, 85, 120, 89);
            }

            GsOUT_PACKET_P = (u8*)poly + sizeof(POLY_G4);
            addPrim((u8*)ot->org + LAYER_28, poly);

            Gfx_Primitive2dTextureSet(0, 0, 7, 1);
        }
    }
}

void GameState_LoadSavegameScreen_Update(void) // 0x801E6320
{
    g_SaveScreen_DisplaySaveInfo = true;

    if (g_GameWork.gameStateSteps[0] == 0)
    {
        g_GameState_SaveScreen_Funcs[0]();
    }

    g_GameState_SaveScreen_Funcs[g_GameWork.gameStateSteps[0]]();

    SaveScreen_BackgroundAndInfoDraw();
    SaveScreen_MemCardState();
    SaveScreen_ScreenDraw();

    if (g_GameWork.gameState == GameState_SaveScreen)
    {
        func_800363D0();
    }
}

void SaveScreen_Init(void) // 0x801E63C0
{
    if (g_GameWork.gameStatePrev == GameState_MainMenu)
    {
        VSync(SyncMode_Wait8);
    }

    g_IntervalVBlanks = 1;
    ScreenFade_Start(true, true, false);

    g_GameWork.background2dColor.r = 0;
    g_GameWork.background2dColor.g = 0;
    g_GameWork.background2dColor.b = 0;

    D_800BCD39 = false;
    if (g_GameWork.gameState == GameState_AutoLoadSavegame || g_GameWork.gameState == GameState_LoadSavegameScreen)
    {
        if (D_800A97D8 != 0)
        {
            g_MemCard_AllMemCardsStatus = 0;
        }
    }

    g_SaveScreen_MemCardStateTextTimer = 0;
    D_800A97D8              = g_GameWork.gameState == GameState_SaveScreen;

    SaveScreen_ScreenInfoClear();

    g_SysWork.counters_1C[1] = 0;
    g_GameWork.gameStateSteps[0]++;
    g_GameWork.gameStateSteps[1] = 0;
    g_GameWork.gameStateSteps[2] = 0;
}

void SaveScreen_LogicUpdate(void) // 0x801E649C
{
    s32                  gameStateSteps = g_GameWork.gameStateSteps[1];
    s_SaveScreenElement* saveEntry;
    static bool          isSaveWriteOptionSelected;
#ifdef SH_PC_PORT
    const s32            pcStepsAtEntry = g_GameWork.gameStateSteps[0];
#endif

#ifdef SH_PC_PORT
    /* Mouse: hover selects a save entry (and switches slot column), click
     * confirms it, the wheel scrolls the list, right-click backs out. On the
     * overwrite/format prompt, hovering Yes/No selects (via Left/Right, which
     * is what the stock code reads) and a click confirms the hovered option.
     * Everything is injected controller bits, read by the switch below. */
    {
        int       mx, my;
        const int pcTouch = Pc_MouseCursor_TouchDriving();

        /* A mouse button that is ALSO bound to a PSX button (key_cross = Mouse1
         * is the common one) arrived on this screen twice: once here, where the
         * pointer logic decides what a click MEANS, and once as a raw Cross
         * press that the switch below reads as "load the selected save". So
         * pressing the scroll bar, or starting a drag anywhere, loaded whatever
         * row happened to be selected before the pointer code could say
         * otherwise. Drop the bits the mouse is producing this frame; every
         * injection below is added afterwards, and pad or keyboard presses of
         * the same buttons are unaffected. */
        {
            extern unsigned int Pc_MouseCursor_BoundPadBits(void);
            const u32 pcMouseBits = Pc_MouseCursor_BoundPadBits();

            g_Controller0->clickedBtnFlags &= ~pcMouseBits;
            g_Controller0->pulsedBtnFlags  &= ~pcMouseBits;
            g_Controller0->heldBtnFlags    &= ~pcMouseBits;
        }

        /* Re-armed every frame: only a hover that actually moves the selection
         * (below) pins the scroll, so pad/keyboard navigation still scrolls
         * normally. Consumed later in the frame by SaveScreen_ScreenDraw ->
         * SaveScreen_SavesSlotDraw. */
        g_PcSaveHoverPinScroll = 0;

        /* The mouse rules below are for a mouse. While a finger drives, the
         * mouse SDL synthesises from it would apply them to the same taps --
         * the touch block after this one handles the screen instead. */
        if (!pcTouch && Pc_MouseCursor_UiPos(&mx, &my))
        {
            if (gameStateSteps == 0 && g_MemCard_TotalElementsCount > 0)
            {
                int wheel   = Pc_MouseCursor_WheelStep();
                s32 hitSlot = (mx >= 153) ? 1 : 0;
                s32 visRow  = -1;
                s32 i;

                /* Rows at y = 53 + n*20, 5 visible, both slot columns. */
                for (i = 0; i < 5; i++)
                {
                    s32 top = 53 + (i * 20) - 3;
                    if (my >= top && my < top + 20) { visRow = i; break; }
                }

                if (hitSlot != g_SelectedSaveSlotIdx && Pc_MouseCursor_Moved() &&
                    g_Savegame_ElementCount0[0] != 0 && g_Savegame_ElementCount0[1] != 0)
                {
                    g_SelectedSaveSlotIdx = hitSlot;
                    SD_Call(Sfx_MenuMove);
                }

                /* ---- Pointer ownership of the list ----------------------
                 * The stock screen DERIVES the scroll offset from the selection
                 * every frame (SaveScreen_SavesSlotDraw), so "highlight the row
                 * under the cursor" and "do not scroll" are in direct conflict:
                 * highlighting the top/bottom visible row scrolls, which slides
                 * a different entry under the stationary cursor, which
                 * highlights, and the list runs away.
                 *
                 * So while the pointer is driving, it OWNS the scroll: the
                 * derived recompute is pinned off and this code sets
                 * g_SaveScreen_HiddenSaves directly. Hover then only ever
                 * highlights, and scrolling is an explicit act - drag the list,
                 * drag the bar, or wheel. Any pad/keyboard input hands the list
                 * straight back to the stock behaviour.
                 *
                 * Bar geometry comes from what SaveScreen_NavigationDraw builds:
                 * SCROLL_BAR_TRACK_QUADS (local x 0..8, y 0..96) at
                 * x = slot*SLOT_COLUMN_OFFSET - 139, y - SCROLL_BAR_OFFSET_Y, in
                 * centre-origin prim space with draw offset (160, 112) => x
                 * 21..29 (slot 0) / 171..179 (slot 1), y 52..148. Counts use
                 * ElementCount1, which is what the bar itself is drawn with
                 * (line 551) - ElementCount0 is a different total and produced a
                 * wrong thumb mapping. */
                #define SAVE_BAR_X(slot)  (((slot) * SLOT_COLUMN_OFFSET) - 139 + 160)
                /* 112 (prim draw offset Y) - 60 (SCROLL_BAR_OFFSET_Y, which
                 * SaveScreen_NavigationDraw #undefs before we get here). */
                #define SAVE_BAR_TOP_Y    (112 - 60)
                #define SAVE_BAR_TRAVEL   79
                #define SAVE_BAR_GRAB     4
                #define SAVE_VIS_ROWS     5
                #define SAVE_DRAG_SLOP    3   /* px of travel that still counts as a click */

                static s32 s_barDrag    = -1; /* slot whose bar is held, else -1 */
                static s32 s_listDrag   = -1; /* slot whose list is held, else -1 */
                static s32 s_pressX     = 0;
                static s32 s_pressY     = 0;
                static s32 s_pressMoved = 0;
                static s32 s_pressValid = 0;  /* press landed on a loadable row */

                s32 listCount = g_Savegame_ElementCount1[hitSlot];
                s32 maxHidden = (listCount > SAVE_VIS_ROWS) ? (listCount - SAVE_VIS_ROWS) : 0;
                s32 barX      = SAVE_BAR_X(hitSlot);
                s32 onBar     = (mx >= barX - SAVE_BAR_GRAB && mx <= barX + 8 + SAVE_BAR_GRAB &&
                                 my >= SAVE_BAR_TOP_Y && my <= SAVE_BAR_TOP_Y + 96);

                /* Pad/keyboard reclaims the list from the pointer. */
                if (g_Controller0->pulsedBtnFlags & (ControllerFlag_LStickUp | ControllerFlag_LStickDown))
                {
                    g_PcSaveHoverPinScroll = 0;
                    s_barDrag  = -1;
                    s_listDrag = -1;
                }
                else if (g_SaveScreen_HiddenSaves[hitSlot] != NO_VALUE)
                {
                    /* Pointer is over the list: hold the view still. */
                    g_PcSaveHoverPinScroll = 1;
                }

                /* --- press: grab the bar, or arm a list drag / load --- */
                if (Pc_MouseCursor_LeftClicked() && s_barDrag < 0 && s_listDrag < 0)
                {
                    s_pressX     = mx;
                    s_pressY     = my;
                    s_pressMoved = 0;

                    if (onBar && listCount > 0)
                    {
                        s_barDrag    = hitSlot;
                        s_pressValid = 0;
                    }
                    else if (visRow >= 0 && hitSlot == g_SelectedSaveSlotIdx)
                    {
                        s32 target = g_SaveScreen_HiddenSaves[hitSlot] + visRow;

                        s_listDrag   = hitSlot;
                        s_pressValid = (target >= 0 && target < g_Savegame_ElementCount0[hitSlot]);
                    }
                }

                /* --- bar drag: thumb follows the pointer (absolute) --- */
                if (s_barDrag >= 0 && Pc_MouseCursor_LeftHeld())
                {
                    s32 cnt = g_Savegame_ElementCount1[s_barDrag];
                    s32 mh  = (cnt > SAVE_VIS_ROWS) ? (cnt - SAVE_VIS_ROWS) : 0;

                    if (mh > 0)
                    {
                        /* Inverse of the thumb mapping in SaveScreen_NavigationDraw
                         * (thumbY = hidden*79/maxHidden + 8). Keep the two in step. */
                        s32 h = ((my - SAVE_BAR_TOP_Y - 8) * mh) / SAVE_BAR_TRAVEL;

                        if (h < 0)  h = 0;
                        if (h > mh) h = mh;

                        if (g_SaveScreen_HiddenSaves[s_barDrag] != h)
                        {
                            g_SaveScreen_HiddenSaves[s_barDrag] = (s16)h;
                            SD_Call(Sfx_MenuMove);
                        }
                    }
                }
                /* --- list drag: pull the content with the pointer (relative) --- */
                else if (s_listDrag >= 0 && Pc_MouseCursor_LeftHeld())
                {
                    s32 dx = mx - s_pressX;
                    s32 dy = my - s_pressY;

                    if (dx < 0) dx = -dx;
                    if (dy < 0) dy = -dy;
                    if (dx > SAVE_DRAG_SLOP || dy > SAVE_DRAG_SLOP)
                        s_pressMoved = 1;

                    if (s_pressMoved && maxHidden > 0)
                    {
                        s32 rows = (s_pressY - my) / 20; /* one row per row-height */

                        if (rows != 0)
                        {
                            s32 h = g_SaveScreen_HiddenSaves[hitSlot] + rows;

                            if (h < 0)         h = 0;
                            if (h > maxHidden) h = maxHidden;

                            if (g_SaveScreen_HiddenSaves[hitSlot] != h)
                            {
                                g_SaveScreen_HiddenSaves[hitSlot] = (s16)h;
                                SD_Call(Sfx_MenuMove);
                            }
                            s_pressY = my; /* consume the travel */
                        }
                    }
                }
                /* --- release --- */
                else if (s_barDrag >= 0 || s_listDrag >= 0)
                {
                    /* A quick click that never travelled loads; a drag does not.
                     * The stock code injected Enter on the press EDGE, so any
                     * drag beginning on a row loaded that save the instant you
                     * pressed. */
                    if (s_listDrag >= 0 && !s_pressMoved && s_pressValid)
                        g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.enter;

                    s_barDrag    = -1;
                    s_listDrag   = -1;
                    s_pressMoved = 0;
                    s_pressValid = 0;
                }

                /* Keep the selection inside the visible window whenever the
                 * pointer scrolled the view. SaveScreen_NavigationDraw places the
                 * selection highlight at (selected - hidden) * SLOT_ROW_OFFSET,
                 * so once those two decouple the quad is drawn outside the list —
                 * the stray highlight that appeared down in the info panel while
                 * dragging. Clamping also keeps the info panel showing a save the
                 * player can actually see. */
                if ((s_barDrag >= 0 || s_listDrag >= 0 || wheel != 0) && listCount > 0)
                {
                    s32 lo  = g_SaveScreen_HiddenSaves[hitSlot];
                    s32 hi  = lo + (SAVE_VIS_ROWS - 1);
                    s32 sel = g_SlotElementSelectedIdx[hitSlot];

                    if (hi > listCount - 1) hi = listCount - 1;
                    if (lo < 0)             lo = 0;

                    if (sel < lo) sel = lo;
                    if (sel > hi) sel = hi;

                    g_SlotElementSelectedIdx[hitSlot] = (u8)sel;
                }

                /* --- hover: highlight only, never scroll --- */
                if (s_barDrag < 0 && s_listDrag < 0 &&
                    visRow >= 0 && hitSlot == g_SelectedSaveSlotIdx)
                {
                    s32 target = g_SaveScreen_HiddenSaves[hitSlot] + visRow;

                    if (target >= 0 && target < g_Savegame_ElementCount0[hitSlot] &&
                        Pc_MouseCursor_Moved() && g_SlotElementSelectedIdx[hitSlot] != target)
                    {
                        g_SlotElementSelectedIdx[hitSlot] = target;
                        SD_Call(Sfx_MenuMove);
                    }
                }

                if (wheel != 0 && maxHidden > 0)
                {
                    /* Scroll the VIEW, not the selection. Injecting LStick moved
                     * the selection and let the derived scroll drag the list back
                     * under the cursor, which is what made a wheel notch appear
                     * to scroll and then snap straight back. */
                    s32 h = g_SaveScreen_HiddenSaves[hitSlot] - wheel;

                    if (h < 0)         h = 0;
                    if (h > maxHidden) h = maxHidden;

                    if (g_SaveScreen_HiddenSaves[hitSlot] != h)
                    {
                        g_SaveScreen_HiddenSaves[hitSlot] = (s16)h;
                        SD_Call(Sfx_MenuMove);
                    }
                }
                if (Pc_MouseCursor_RightClicked())
                {
                    g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.cancel;
                }
            }
            else if (gameStateSteps == 1)
            {
                /* Yes/No highlight boxes: authored x 94..142 / 178..226, y 194..210. */
                static s32 s_lastHoverOpt; /* 0 = none, 1 = Yes, 2 = No */
                s32 opt = 0;

                if (my >= 191 && my < 213)
                {
                    if (mx >= 90 && mx < 146)       opt = 1;
                    else if (mx >= 174 && mx < 230) opt = 2;
                }

                if (opt != 0 && opt != s_lastHoverOpt && Pc_MouseCursor_Moved())
                {
                    g_Controller0->clickedBtnFlags |= (opt == 1) ? ControllerFlag_LStickLeft
                                                                 : ControllerFlag_LStickRight;
                }
                s_lastHoverOpt = opt;

                if (opt != 0 && Pc_MouseCursor_LeftClicked())
                {
                    /* Select + confirm in one frame: the Left/Right reads come
                     * before the enter read in case 1 below. */
                    g_Controller0->clickedBtnFlags |= (opt == 1) ? ControllerFlag_LStickLeft
                                                                 : ControllerFlag_LStickRight;
                    g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.enter;
                }
                if (Pc_MouseCursor_RightClicked())
                {
                    g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.cancel;
                }
            }
        }

        /* ---- Touch ---------------------------------------------------------
         * A finger is not a mouse, and treating it as one made this screen
         * unusable on a phone (reported): the synthesised mouse moves and clicks
         * in the same frame, so the tap meant to pick a save also loaded one,
         * and not necessarily the one touched.
         *
         * Read from the finger instead, with phone rules:
         *   - tap an entry to highlight it; tap the highlighted entry to act
         *   - drag the list to scroll it; drag the bar to jump
         *   - on the Yes/No prompt, tap to highlight, tap again to confirm
         * Nothing acts on the first touch of anything, and a drag never acts.
         * Where the finger lands is what is selected. The corner Back button
         * (pc_touch.c) is the way out. */
        #define SAVE_TOUCH_SLOP 6 /* fingers wobble more than a mouse */

        if (pcTouch && gameStateSteps == 0 && g_MemCard_TotalElementsCount > 0)
        {
            static s32 s_tBar    = -1; /* slot whose bar the finger holds */
            static s32 s_tSlot   = -1; /* slot column the finger landed in */
            static s32 s_tStartX = 0;
            static s32 s_tStartY = 0;
            static s32 s_tLastY  = 0;
            static s32 s_tMoved  = 0;
            int        tx = 0, ty = 0;

            /* Pad/keyboard reclaims the list, as it does from the mouse. */
            if (g_Controller0->pulsedBtnFlags & (ControllerFlag_LStickUp | ControllerFlag_LStickDown))
            {
                s_tBar  = -1;
                s_tSlot = -1;
            }
            else if (g_SaveScreen_HiddenSaves[g_SelectedSaveSlotIdx] != NO_VALUE)
            {
                /* Touch owns the scroll: highlighting the top or bottom visible
                 * row must not slide a different save under the finger. */
                g_PcSaveHoverPinScroll = 1;
            }

            if (Pc_MouseCursor_TouchPressed() && Pc_MouseCursor_TouchDown(&tx, &ty))
            {
                s32 slot = (tx >= 153) ? 1 : 0;
                s32 barX = SAVE_BAR_X(slot);

                s_tSlot   = slot;
                s_tStartX = tx;
                s_tStartY = ty;
                s_tLastY  = ty;
                s_tMoved  = 0;
                s_tBar    = (tx >= barX - SAVE_BAR_GRAB && tx <= barX + 8 + SAVE_BAR_GRAB &&
                             ty >= SAVE_BAR_TOP_Y && ty <= SAVE_BAR_TOP_Y + 96 &&
                             g_Savegame_ElementCount1[slot] > 0) ? slot : -1;
            }
            else if (s_tSlot >= 0 && Pc_MouseCursor_TouchDown(&tx, &ty))
            {
                s32 cnt = g_Savegame_ElementCount1[s_tSlot];
                s32 mh  = (cnt > SAVE_VIS_ROWS) ? (cnt - SAVE_VIS_ROWS) : 0;
                s32 dx  = tx - s_tStartX;
                s32 dy  = ty - s_tStartY;

                if (dx < 0) dx = -dx;
                if (dy < 0) dy = -dy;
                if (dx > SAVE_TOUCH_SLOP || dy > SAVE_TOUCH_SLOP)
                    s_tMoved = 1;

                if (s_tBar >= 0)
                {
                    if (mh > 0)
                    {
                        /* Same inverse thumb mapping as the mouse bar drag. */
                        s32 h = ((ty - SAVE_BAR_TOP_Y - 8) * mh) / SAVE_BAR_TRAVEL;

                        if (h < 0)  h = 0;
                        if (h > mh) h = mh;

                        if (g_SaveScreen_HiddenSaves[s_tBar] != h)
                        {
                            g_SaveScreen_HiddenSaves[s_tBar] = (s16)h;
                            SD_Call(Sfx_MenuMove);
                        }
                    }
                }
                else if (s_tMoved && mh > 0)
                {
                    /* Content follows the finger, a row per row-height. Only
                     * whole rows are consumed, so a slow drag still arrives. */
                    s32 rows = (s_tLastY - ty) / 20;

                    if (rows != 0)
                    {
                        s32 h = g_SaveScreen_HiddenSaves[s_tSlot] + rows;

                        if (h < 0)  h = 0;
                        if (h > mh) h = mh;

                        if (g_SaveScreen_HiddenSaves[s_tSlot] != h)
                        {
                            g_SaveScreen_HiddenSaves[s_tSlot] = (s16)h;
                            SD_Call(Sfx_MenuMove);
                        }
                        s_tLastY -= rows * 20;
                    }
                }

                /* Keep that column's selection inside what is visible, for the
                 * same reason the mouse path does: the highlight is drawn
                 * relative to the scroll and would otherwise land off the list. */
                if (cnt > 0 && g_SaveScreen_HiddenSaves[s_tSlot] != NO_VALUE)
                {
                    s32 lo  = g_SaveScreen_HiddenSaves[s_tSlot];
                    s32 hi  = lo + (SAVE_VIS_ROWS - 1);
                    s32 sel = g_SlotElementSelectedIdx[s_tSlot];

                    if (hi > cnt - 1) hi = cnt - 1;
                    if (lo < 0)       lo = 0;
                    if (sel < lo)     sel = lo;
                    if (sel > hi)     sel = hi;

                    g_SlotElementSelectedIdx[s_tSlot] = (u8)sel;
                }
            }
            else if (s_tSlot >= 0 && Pc_MouseCursor_TouchReleased(&tx, &ty))
            {
                if (s_tBar < 0 && !s_tMoved && g_SaveScreen_HiddenSaves[s_tSlot] != NO_VALUE)
                {
                    /* A tap, hit-tested where the finger landed. */
                    s32 slot   = s_tSlot;
                    s32 visRow = -1;
                    s32 i;

                    for (i = 0; i < SAVE_VIS_ROWS; i++)
                    {
                        s32 top = 53 + (i * 20) - 3;

                        if (s_tStartY >= top && s_tStartY < top + 20)
                        {
                            visRow = i;
                            break;
                        }
                    }

                    if (visRow >= 0)
                    {
                        s32 target = g_SaveScreen_HiddenSaves[slot] + visRow;

                        if (target >= 0 && target < g_Savegame_ElementCount0[slot])
                        {
                            if (slot != g_SelectedSaveSlotIdx)
                            {
                                /* The other card's column: move there and
                                 * highlight, never act. */
                                if (g_Savegame_ElementCount0[0] != 0 && g_Savegame_ElementCount0[1] != 0)
                                {
                                    g_SelectedSaveSlotIdx          = slot;
                                    g_SlotElementSelectedIdx[slot] = (u8)target;
                                    SD_Call(Sfx_MenuMove);
                                }
                            }
                            else if (g_SlotElementSelectedIdx[slot] != target)
                            {
                                g_SlotElementSelectedIdx[slot] = (u8)target;
                                SD_Call(Sfx_MenuMove);
                            }
                            else
                            {
                                /* Tapped the save that was already highlighted. */
                                g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.enter;
                            }
                        }
                    }
                }

                s_tSlot  = -1;
                s_tBar   = -1;
                s_tMoved = 0;
            }
        }
        else if (pcTouch && gameStateSteps == 1)
        {
            /* Yes/No: the same boxes the mouse path hit-tests. The highlight is
             * isSaveWriteOptionSelected (true = Yes); No is the default, so a
             * stray single tap can never overwrite or format a card. */
            static s32 s_tOpt = 0; /* 0 = none, 1 = Yes, 2 = No */
            int        tx = 0, ty = 0;
            s32        opt = 0;

            if (Pc_MouseCursor_TouchPressed() && Pc_MouseCursor_TouchDown(&tx, &ty))
            {
                if (ty >= 191 && ty < 213)
                {
                    if (tx >= 90 && tx < 146)       s_tOpt = 1;
                    else if (tx >= 174 && tx < 230) s_tOpt = 2;
                    else                            s_tOpt = 0;
                }
                else
                {
                    s_tOpt = 0;
                }
            }
            else if (Pc_MouseCursor_TouchReleased(&tx, &ty))
            {
                if (ty >= 191 && ty < 213)
                {
                    if (tx >= 90 && tx < 146)       opt = 1;
                    else if (tx >= 174 && tx < 230) opt = 2;
                }

                /* Released on the option it pressed, so a slide off cancels. */
                if (opt != 0 && opt == s_tOpt)
                {
                    const s32 yesLit = isSaveWriteOptionSelected ? 1 : 0;

                    if ((opt == 1) == yesLit)
                    {
                        g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.enter;
                    }
                    else
                    {
                        g_Controller0->clickedBtnFlags |= (opt == 1) ? ControllerFlag_LStickLeft
                                                                     : ControllerFlag_LStickRight;
                    }
                }
                s_tOpt = 0;
            }
        }
    }
#endif

    switch (gameStateSteps)
    {
        case 0:
            if (MemCard_ElementsUpdate() == false)
            {
#ifdef SH_PC_PORT
                /* Leaving is allowed even when the card layer is not ready.
                 * The exit below sits inside the ready path, so a status that
                 * never resolves swallowed every input: a failed file create
                 * parks the device at status 0, the slots then read "Now
                 * checking MEMORY CARD" for good, and Back did nothing --
                 * quitting the game was the only way out (reported on iOS,
                 * 2026-09-23). Nothing here is mid-write: this is the browse
                 * state, and the write states are cases 2 and 3. */
                if (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.cancel)
                {
                    ScreenFade_Start(false, false, false);
                    g_GameWork.gameStateSteps[1] = 2;
                    g_GameWork.gameStateSteps[2] = 0;

                    SD_Call(Sfx_MenuCancel);

                    if (g_GameWork.gameStatePrev == GameState_InventoryScreen)
                    {
                        SD_Call(23);
                        GameFs_TitleGfxLoad();
                        GameFs_StreamBinSeek();
                    }
                }
#endif
                break;
            }

            // Memory cards are inserted and user is moving between slots.
            if (g_Savegame_ElementCount0[0] != 0 && g_Savegame_ElementCount0[1] != 0 &&
                (g_Controller0->clickedBtnFlags & (ControllerFlag_LStickRight | ControllerFlag_LStickLeft)))
            {
                g_SelectedSaveSlotIdx ^= 1;
                SD_Call(Sfx_MenuMove);
            }

            // A memory card is inserted.
            if (g_MemCard_TotalElementsCount > 0)
            {
                g_SaveScreen_IsFormatting        = false;
                g_SaveScreen_IsNewSaveSelected   = false;
                g_MemCard_ActiveMemCardSlotSaves = MemCard_ActiveMemCardSlotGet(g_SelectedSaveSlotIdx);

                // Move down savegame entry.
                if (g_Controller0->pulsedBtnFlags & ControllerFlag_LStickUp)
                {
                    if (g_SlotElementSelectedIdx[g_SelectedSaveSlotIdx] != 0)
                    {
                        g_SlotElementSelectedIdx[g_SelectedSaveSlotIdx]--;
                        SD_Call(Sfx_MenuMove);
                    }
                }

                // Move up savegame entry.
                if (g_Controller0->pulsedBtnFlags & ControllerFlag_LStickDown)
                {
                    if (g_SlotElementSelectedIdx[g_SelectedSaveSlotIdx] < g_Savegame_ElementCount0[g_SelectedSaveSlotIdx] - 1)
                    {
                        g_SlotElementSelectedIdx[g_SelectedSaveSlotIdx]++;
                        SD_Call(Sfx_MenuMove);
                    }
                }

                saveEntry                        = &g_MemCard_ActiveMemCardSlotSaves[g_SlotElementSelectedIdx[g_SelectedSaveSlotIdx]];
                g_MemCard_ActiveMemCardSlotSaves = saveEntry;
                g_SelectedDeviceId               = saveEntry->deviceId;
                g_SelectedFileIdx                = saveEntry->fileIdx;
                g_Savegame_SelectedElementIdx    = saveEntry->elementIdx;

                // Show "Yes/No" option.
                if (g_SaveScreen_SaveScreenState == SaveScreenState_Save)
                {
                    if (saveEntry->totalSavegameCount == 31600)
                    {
                        g_SaveScreen_IsFormatting = true;
                    }

                    // Defines if the selected element is the `New Save` option.
                    // @bug While an edge case, reaching the maximum makes it
                    // impossible to select or overwrite files.
                    if ((u16)(saveEntry->totalSavegameCount - 1) < 31099)
                    {
                        g_SaveScreen_IsNewSaveSelected = true;
                    }
                }

                // Overwrite or format savegame entry.
                if (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.enter)
                {
                    if (g_SaveScreen_IsFormatting | g_SaveScreen_IsNewSaveSelected)
                    {
                        isSaveWriteOptionSelected    = false;
                        g_GameWork.gameStateSteps[2] = 0;
                        g_GameWork.gameStateSteps[1]++;
                    }
                    else
                    {
                        g_SysWork.counters_1C[1]      = 0;
                        g_GameWork.gameStateSteps[1]  = 0;
                        g_GameWork.gameStateSteps[2]  = 0;
                        g_GameWork.gameStateSteps[0] += g_SaveScreen_SaveScreenState;
                    }

                    SD_Call(Sfx_MenuConfirm);
                }
            }

            // Exit save screen.
#ifdef SH_PC_PORT
            /* One key bound to both an enter and a cancel button (Escape on Start
             * and Square is a common one) confirmed a load and backed out in the
             * same frame: the fade-out ran over SaveScreen_LoadSave entered past
             * its first step, which never asked the card for anything and so
             * either waited forever on a black screen or dropped back to this
             * list behind the fade. A confirm that already acted wins. */
            if ((g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.cancel) &&
                g_GameWork.gameStateSteps[0] == pcStepsAtEntry && g_GameWork.gameStateSteps[1] == gameStateSteps)
#else
            if (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.cancel)
#endif
            {
                ScreenFade_Start(false, false, false);
                g_GameWork.gameStateSteps[1] = 2;
                g_GameWork.gameStateSteps[2] = 0;

                SD_Call(Sfx_MenuCancel);

                if (g_GameWork.gameStatePrev == GameState_InventoryScreen)
                {
                    SD_Call(23);
                    GameFs_TitleGfxLoad();
                    GameFs_StreamBinSeek();
                }
            }
            break;

        case 1:
            if (MemCard_ElementsUpdate() == false)
            {
                break;
            }

            g_SaveScreen_MemCardStateTextTimer = 0;

            if (g_Controller0->clickedBtnFlags & ControllerFlag_LStickLeft)
            {
                isSaveWriteOptionSelected = gameStateSteps;
                SD_Call(Sfx_MenuMove);
            }

            if (g_Controller0->clickedBtnFlags & ControllerFlag_LStickRight)
            {
                isSaveWriteOptionSelected = false;
                SD_Call(Sfx_MenuMove);
            }

            if (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.enter)
            {
                if (!isSaveWriteOptionSelected)
                {
                    g_GameWork.gameStateSteps[0] = gameStateSteps;
                    g_SysWork.counters_1C[1]     = 0;
                    g_GameWork.gameStateSteps[1] = 0;
                    g_GameWork.gameStateSteps[2] = 0;
                }
                else
                {
                    g_SysWork.counters_1C[1]     = 0;
                    g_GameWork.gameStateSteps[1] = 0;
                    g_GameWork.gameStateSteps[2] = 0;
                    g_GameWork.gameStateSteps[0] = g_SaveScreen_IsNewSaveSelected + 2;
                }
                SD_Call(Sfx_MenuConfirm);
            }

            // Cancel overwrite.
            if (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.cancel)
            {
                g_GameWork.gameStateSteps[1] = 0;
                g_GameWork.gameStateSteps[2] = 0;
                SD_Call(Sfx_MenuCancel);
            }

            SaveScreen_WriteOptionsDraw(g_SaveScreen_IsFormatting, isSaveWriteOptionSelected);
            break;

        case 2:
            if (ScreenFade_IsFinished())
            {
                g_GameWork.background2dColor.r = 0;
                g_GameWork.background2dColor.g = 0;
                g_GameWork.background2dColor.b = 0;

                Fs_QueueWaitForEmpty();

                // Unused or cut debug feature?
                // This redirects to the status screen/inventory if the user
                // was in the status screen/inventory before saving.
                // However, it is impossible to access the save screen from there.
                if (g_GameWork.gameStatePrev == GameState_InventoryScreen)
                {
                    Game_StateSetNext(g_GameWork.gameStatePrev);
                }
                else
                {
                    if (g_SaveScreen_SaveScreenState == gameStateSteps)
                    {
                        MemCard_SysDisable();
                        Game_StateSetNext(GameState_InGame);
                    }
#ifdef SH_PC_PORT
                    /* Backing out of the LOAD screen went to the title unconditionally,
                     * because on PSX that screen is only reachable FROM the title. The
                     * port's quick-load key opens it from gameplay, so cancelling
                     * teleported the player to a main menu that had never run its own
                     * init -- hence the garbage over the title art (SAVELOAD.TIM still
                     * owns that VRAM) and the wrong SFX bank under OPTION. This is the
                     * only route into GameState_MainMenu that does not come from the
                     * boot/attract path in stream.c, so honouring where we came from
                     * closes all three symptoms at once. */
                    else if (g_GameWork.gameStatePrev == GameState_InGame)
                    {
                        MemCard_SysDisable();
                        Game_StateSetNext(GameState_InGame);
                    }
#endif
                    else
                    {
                        Game_StateSetNext(GameState_MainMenu);
                    }
                }
            }
            break;
    }
}

void SaveScreen_FormatCard(void) // 0x801E69E8
{
    #define STR_TIMER_MAX (TICKS_PER_SECOND / 2)

    // Handle memory card format state.
    switch (g_GameWork.gameStateSteps[1])
    {
        case 0:
            g_SaveScreen_State                 = SaveScreenState_Format;
            g_SaveScreen_MemCardStateTextTimer = STR_TIMER_MAX;
            g_GameWork.gameStateSteps[1]       = 1;
            g_GameWork.gameStateSteps[2]       = 0;

        case 1:
            g_GameWork.gameStateSteps[1]++;
            g_GameWork.gameStateSteps[2] = 0;
            break;

        case 2:
            MemCard_ProcessSet(MemCardProcess_Format, g_SelectedDeviceId, 0, 0);

            g_GameWork.gameStateSteps[1]++;
            g_GameWork.gameStateSteps[2] = 0;
            break;

        case 3:
            switch (MemCard_LastMemCardResultGet())
            {
                case MemCardResult_FileIoError:
                    g_SaveScreen_MemCardStateTextTimer = STR_TIMER_MAX;
                    g_GameWork.gameStateSteps[0] = 1;
                    g_SysWork.counters_1C[1]     = 0;
                    g_GameWork.gameStateSteps[1] = 0;
                    g_GameWork.gameStateSteps[2] = 0;
                    break;

                case MemCardResult_FileIoComplete:
                    g_SysWork.counters_1C[1]     = 0;
                    g_GameWork.gameStateSteps[0]++;
                    g_GameWork.gameStateSteps[1] = 0;
                    g_GameWork.gameStateSteps[2] = 0;
                    break;
            }
            break;
    }

    #undef STR_TIMER_MAX
}

void SaveScreen_SaveGame(void) // 0x801E6B18
{
    s_MemCard_SaveMetadata* saveEntry;

    // Handle save state.
    switch (g_GameWork.gameStateSteps[1])
    {
        case 0:
            g_SaveScreen_State = SaveScreenState_Save;
            saveEntry          = MemCard_SaveMetadataGet(g_SelectedDeviceId, g_SelectedFileIdx, g_Savegame_SelectedElementIdx);

            if (g_SavegamePtr->locationId == SaveLocationId_NextFear)
            {
                saveEntry->savegameCount = 0;
            }
            else
            {
                g_SavegamePtr->savegameCount++;
                saveEntry->savegameCount = g_SavegamePtr->savegameCount;
            }

            saveEntry->locationId    = g_SavegamePtr->locationId;
            saveEntry->gameplayTimer = g_SavegamePtr->gameplayTimer;

            g_SaveScreen_IsNextFearMode = saveEntry->isNextFearMode;

            saveEntry->isNextFearMode           = g_SavegamePtr->isNextFearMode;
            saveEntry->add290Hours              = g_SavegamePtr->add290Hours;
            saveEntry->pickedUpSpecialItemCount = g_SavegamePtr->pickedUpSpecialItemCount;

            MemCard_ProcessSet(MemCardProcess_Save_5, g_SelectedDeviceId, g_SelectedFileIdx, g_Savegame_SelectedElementIdx);
            g_GameWork.gameStateSteps[1]++;
            g_GameWork.gameStateSteps[2] = 0;

        case 1:
            switch (MemCard_LastMemCardResultGet())
            {
                default:
                    g_GameWork.gameStateSteps[0] = 1;
                    g_SysWork.counters_1C[1]     = 0;
                    g_GameWork.gameStateSteps[1] = 0;
                    g_GameWork.gameStateSteps[2] = 0;
                    break;

                case MemCardResult_Success:
                    g_SaveScreen_MemCardStateTextTimer = 30;
                    break;

                case MemCardResult_FileIoComplete:
                    MemCard_ProcessSet(MemCardProcess_Save_3, g_SelectedDeviceId, g_SelectedFileIdx, 0);
                    g_GameWork.gameStateSteps[1]++;
                    g_GameWork.gameStateSteps[2] = 0;
                    break;
            }
            break;

        case 2:
            switch (MemCard_LastMemCardResultGet())
            {
                case MemCardResult_Success:
                    g_SaveScreen_MemCardStateTextTimer = 30;
                    break;

                case MemCardResult_FileIoComplete:
                    g_GameWork.autosave = g_GameWork.savegame;

                default:
                    g_GameWork.gameStateSteps[0] = 1;
                    g_SysWork.counters_1C[1]     = 0;
                    g_GameWork.gameStateSteps[1] = 0;
                    g_GameWork.gameStateSteps[2] = 0;
                    break;
            }
            break;
    }
}

void SaveScreen_LoadSave(void) // 0x801E6DB0
{
    s32 memCardStateResult;

    // Handle load state.
    switch (g_GameWork.gameStateSteps[1])
    {
        case 0:
            g_SaveScreen_State = SaveScreenState_Load;

            MemCard_ProcessSet(MemCardProcess_Load_Settings, g_SelectedDeviceId, g_SelectedFileIdx, g_Savegame_SelectedElementIdx);

            g_GameWork.gameStateSteps[1]++;
            g_GameWork.gameStateSteps[2] = 0;

        case 1:
            memCardStateResult = MemCard_LastMemCardResultGet();
            if (memCardStateResult != MemCardResult_Success)
            {
                if (memCardStateResult != MemCardResult_FileIoComplete)
                {
                    D_800BCD39                   = true;
                    g_GameWork.gameStateSteps[0] = 1;
                    g_SysWork.counters_1C[1]     = 0;
                    g_GameWork.gameStateSteps[1] = 0;
                    g_GameWork.gameStateSteps[2] = 0;
                    break;
                }

                MemCard_ProcessSet(MemCardProcess_Load_Game, g_SelectedDeviceId, 0, 0);

                g_GameWork.gameStateSteps[1]++;
                g_GameWork.gameStateSteps[2] = 0;
                break;
            }

            g_SaveScreen_MemCardStateTextTimer = 30;
            break;

        case 2:
            memCardStateResult = MemCard_LastMemCardResultGet();
            if (memCardStateResult == MemCardResult_Success)
            {
                g_SaveScreen_MemCardStateTextTimer = 30;
                break;
            }

            if (memCardStateResult != MemCardResult_FileIoComplete)
            {
                D_800BCD39                   = true;
                g_GameWork.gameStateSteps[0] = 1;
                g_SysWork.counters_1C[1]     = 0;
                g_GameWork.gameStateSteps[1] = 0;
                g_GameWork.gameStateSteps[2] = 0;
                break;
            }

            g_SaveScreen_MemCardStateTextTimer = 300;
            g_SysWork.counters_1C[1]           = 0;
            g_GameWork.gameStateSteps[0]++;
            g_GameWork.gameStateSteps[1]       = 0;
            g_GameWork.gameStateSteps[2]       = 0;
            break;
    }
}

void SaveScreen_Continue(void) // 0x801E6F38
{
    // Handle continue state.
    switch (g_GameWork.gameStateSteps[1])
    {
        case 0:
            MemCard_SysDisable();

            D_800A97D7             = 1;
            g_GameWork.autosave = g_GameWork.savegame;

            GameBoot_PlayerInit();

            g_SysWork.processFlags = ProcessFlag_LoadSave;

            GameBoot_MapLoad(g_SavegamePtr->mapIdx);

            ScreenFade_Start(true, false, false);
            g_GameWork.gameStateSteps[1]++;
            g_GameWork.gameStateSteps[2] = 0;
            break;

        case 1:
        {
            if (ScreenFade_IsFinished())
            {
                Fs_QueueWaitForEmpty();
                Settings_ScreenAndVolUpdate();

                Game_StateSetNext(GameState_MainLoadScreen);
            }
            break;
        }
    }
}

void SaveScreen_BackgroundAndInfoDraw(void) // 0x801E709C
{
    // Draw "SLOT 1"/"SLOT 2" strings and bottom transparent rectangle.
    SaveScreen_SlotStrAndBottomRectDraw();

    // Draws background image.
    Screen_BackgroundImgDraw(&g_ItemInspectionImg);
}

void SaveScreen_ScreenDraw(void) // 0x801E70C8
{
    s32              i;
    s32              j;
    s_SaveScreenElement* nextSaveEntry;

    // Run through save slots.
    for (i = 0; i < MEMCARD_SLOT_COUNT_MAX; i++)
    {
        g_MemCard_ActiveMemCardSlotSaves = MemCard_ActiveMemCardSlotGet(i);

        // Run through savegame entries.
        for (j = 0; j < (s32)g_Savegame_ElementCount1[i]; j++)
        {
            if (g_MemCard_ActiveMemCardSlotSaves->totalSavegameCount >= 0)
            {
                SaveScreen_FileIdxDraw(j, i, g_MemCard_ActiveMemCardSlotSaves->fileIdx + 1, g_MemCard_ActiveMemCardSlotSaves->type);
            }

            SaveScreen_SavesSlotDraw(g_MemCard_ActiveMemCardSlotSaves, j, i);

            if (g_MemCard_ActiveMemCardSlotSaves->type >= SavegameEntryType_CorruptedSave)
            {
                nextSaveEntry = g_MemCard_ActiveMemCardSlotSaves;
                if (j != g_Savegame_ElementCount1[i])
                {
                    nextSaveEntry++;
                }

                SaveScreen_SaveBorder(g_MemCard_ActiveMemCardSlotSaves, nextSaveEntry, j, i);
            }

            if (g_MemCard_ActiveMemCardSlotSaves->type == SavegameEntryType_Save)
            {
                SaveScreen_SaveLocationDraw(g_MemCard_ActiveMemCardSlotSaves, j, i);
            }

            g_MemCard_ActiveMemCardSlotSaves++;
        }

        if (g_GameWork.gameState == GameState_AutoLoadSavegame)
        {
            SaveScreen_SelectedElementIdxUpdate(i, g_MemCard_SavegameCount);
        }
        else
        {
            SaveScreen_SelectedElementIdxUpdate(i, g_MemCard_TotalElementsCount);
        }
    }

#ifdef SH_PC_PORT
    /* No pointer on the input-less auto-load flow. */
    if (g_GameWork.gameState != GameState_AutoLoadSavegame)
    {
        Pc_MouseCursor_Show();
    }
#endif
}

void SaveScreen_MemCardState(void) // 0x801E7244
{
    if (g_SaveScreen_MemCardStateTextTimer <= 0)
    {
        return;
    }

    g_SaveScreen_DisplaySaveInfo = false;
    g_SaveScreen_MemCardStateTextTimer--;

    switch (g_SaveScreen_State)
    {
        case SaveScreenState_Format:
            SaveScreen_MemCardStateDraw(g_SaveScreen_State, MemCard_StatusGet(g_MemCard_AllMemCardsStatus, g_SelectedDeviceId));
            break;

        case SaveScreenState_Save:
        case SaveScreenState_Load:
            SaveScreen_MemCardStateDraw(g_SaveScreen_State, MemCard_LastMemCardResultGet());
            break;
    }
}

void SaveScreen_WriteOptionsDraw(s32 stringIdx, bool optionSelected) // 0x801E72DC
{
    SaveScreen_WriteOptionsStepDraw(stringIdx, optionSelected);
}

void GameState_AutoLoadSavegame_Update(void) // 0x801E72FC
{
    if (g_GameWork.gameStateSteps[0] == 0)
    {
        g_GameState_AutoLoadSavegame_Funcs[0]();
    }

    g_GameState_AutoLoadSavegame_Funcs[g_GameWork.gameStateSteps[0]]();

    SaveScreen_BackgroundAndInfoDraw();
    SaveScreen_MemCardState();
    SaveScreen_ScreenDraw();
}

void func_801E737C(void) // 0x801E737C
{
    if (MemCard_ElementsUpdate() == false)
    {
        return;
    }

    if (g_MemCard_SavegameCount == 0 || D_800BCD39 || MemCard_ElementsUpdate() == false)
    {
        g_GameWork.gameState = GameState_LoadSavegameScreen;

        if (g_GameWork.gameStatePrev == GameState_KcetLogo)
        {
            g_GameWork.gameStateSteps[0] = 1;
            g_GameWork.gameStateSteps[1] = g_GameWork.gameStatePrev;

            ScreenFade_Start(false, false, false);

            GameFs_TitleGfxLoad();
        }

        return;
    }

    g_MemCard_ActiveMemCardSlotSaves = MemCard_ActiveMemCardSlotGet(g_SelectedSaveSlotIdx);
    g_MemCard_ActiveMemCardSlotSaves = &g_MemCard_ActiveMemCardSlotSaves[g_SlotElementSelectedIdx[g_SelectedSaveSlotIdx]];
    g_SelectedDeviceId               = g_MemCard_ActiveMemCardSlotSaves->deviceId;
    g_SelectedFileIdx                = g_MemCard_ActiveMemCardSlotSaves->fileIdx;
    g_Savegame_SelectedElementIdx    = g_MemCard_ActiveMemCardSlotSaves->elementIdx;

    g_GameWork.gameStateSteps[0]++;
    g_SysWork.counters_1C[1]     = 0;
    g_GameWork.gameStateSteps[1] = 0;
    g_GameWork.gameStateSteps[2] = 0;
}

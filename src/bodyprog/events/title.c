#include "game.h"
#ifdef SH_PC_PORT
#include "sh_log.h"
#include <stdio.h>
#include <stdlib.h> /* exit() for the port's main-menu Exit row */
#include "psx_memory.h"
#include "pc_config.h"
#include "map_registry.h"
#include "lang_text.h" /* menu translations + width for recentred entries */
#include "lang_ar.h"
#include "pc_title_style.h"
#include "pc_ach_screen.h"
#include "pc_mouse_cursor.h"
#include "pc_native_menu_draw.h"
#include "pc_pause_menu_core.h"
#include "pc_qol_update.h"
#include "pc_qol_mods.h"
#include "pc_retroachievements.h"
#endif

#include <psyq/libetc.h>
#include <psyq/libpad.h>
#include <psyq/strings.h>

#include "bodyprog/bodyprog.h"
#include "bodyprog/game_boot/game_boot.h"
#include "bodyprog/memcard.h"
#include "bodyprog/screen/screen_data.h"
#include "bodyprog/screen/screen_draw.h"
#include "bodyprog/text/text_draw.h"
#include "bodyprog/math/math.h"
#include "bodyprog/sound/sound_system.h"
#include "main/fsqueue.h"

/* Each of these is called earlier in this file than it is defined. Without a
 * prototype the call creates an implicit `int f()` declaration that then
 * conflicts with the real definition -- GCC tolerates that, Clang (the Android
 * NDK compiler) rejects it. */
void func_8003B560(void);
void MainMenu_FogUpdate(void);

#ifdef SH_PC_PORT
/* Forward declarations for static functions used before definition */
static void MainMenu_MainTextDraw(void);
static void MainMenu_DifficultyTextDraw(s32 idx);
static void MainMenu_BackgroundDraw(void);
static void func_8003BCF4(void);
#endif
#include "main/rng.h"
#include "screens/stream/stream.h"

/* Called above their definitions. Without a prototype in scope Clang
 * synthesises `int f()` at the call site and then rejects the real
 * definition as a conflicting type; GCC only warns. */
void func_8003B560(void);

void MainMenu_FogUpdate(void);

#define MAIN_MENU_FOG_COUNT 21

#ifndef PAD_HACK_IGNORE
    const s32 pad_rodata_8002547C = 0;
#endif

// ========================================
// STATIC VARIABLES
// ========================================

static s32 g_MainMenuState              = 0;
static s32 g_MainMenu_SelectedEntry     = MainMenuEntry_Start;
#ifdef SH_PC_PORT
/* The port adds an Exit row, always available alongside Option. Not in the
 * browser: exit() there halts the game inside a page that stays open, and the
 * tab is closed instead. */
#ifdef __EMSCRIPTEN__
#define MAINMENU_BASE_ENTRY_FLAGS ((1 << MainMenuEntry_Start) | (1 << MainMenuEntry_Option))
#else
#define MAINMENU_BASE_ENTRY_FLAGS ((1 << MainMenuEntry_Start) | (1 << MainMenuEntry_Option) | (1 << MainMenuEntry_Exit))
#endif
#else
#define MAINMENU_BASE_ENTRY_FLAGS ((1 << MainMenuEntry_Start) | (1 << MainMenuEntry_Option))
#endif

static u32 g_MainMenu_VisibleEntryFlags = MAINMENU_BASE_ENTRY_FLAGS;

#ifdef SH_PC_PORT
/* Every row fits, so the window never scrolls and the arrows stay hidden. The
 * scroll path is kept for when rows outgrow the screen: set this back to 5 to
 * bring it back (the arrow positions below are tuned for 5). */
#define MAINMENU_WINDOW_SLOTS MainMenuEntry_Count
#define MAINMENU_ROW_PITCH    20
/* Rows are bottom-aligned in the window, so the last one always lands on
 * y 264, above the US copyright (~y 286), however many slots there are. */
#define MAINMENU_LAST_ROW_Y   264
#define MAINMENU_ROW_Y        (MAINMENU_LAST_ROW_Y - (MAINMENU_WINDOW_SLOTS - 1) * MAINMENU_ROW_PITCH)
/* Scroll mode only: the column moves up one row so the down arrow ends above
 * the copyright; the arrows sit 4 px clear of the glyphs. */
#define MAINMENU_SCROLL_ROW_Y (MAINMENU_ROW_Y - MAINMENU_ROW_PITCH)
#define MAINMENU_ARROW_NM_X   160
#define MAINMENU_ARROW_UP_NM_Y   132
#define MAINMENU_ARROW_DOWN_NM_Y 191

static NmScroll s_MainMenu_Scroll;
static s32      s_MainMenu_Order[MainMenuEntry_Count];
static s32      s_MainMenu_RowCount;
static NmConfirm s_ExitConfirm;

static void MainMenu_LayoutSync(void)
{
    s32 i;

    s_MainMenu_RowCount = Nm_CompactRows(g_MainMenu_VisibleEntryFlags, MainMenuEntry_Count, s_MainMenu_Order);
    s_MainMenu_Scroll.visible = (s_MainMenu_RowCount < MAINMENU_WINDOW_SLOTS) ? s_MainMenu_RowCount : MAINMENU_WINDOW_SLOTS;
    NmScroll_SetCount(&s_MainMenu_Scroll, s_MainMenu_RowCount);

    for (i = 0; i < s_MainMenu_RowCount; i++)
    {
        if (s_MainMenu_Order[i] == (s32)g_MainMenu_SelectedEntry)
        {
            NmScroll_Select(&s_MainMenu_Scroll, i);
            break;
        }
    }
}

static s32 MainMenu_RowY(void)
{
    return (s_MainMenu_RowCount > MAINMENU_WINDOW_SLOTS) ? MAINMENU_SCROLL_ROW_Y : MAINMENU_ROW_Y;
}

/* The Exit prompt is drawn with the rows' own Gfx_String path, not the native
 * menu font, so it keeps the title's vertically squashed glyphs. The question
 * takes OPTION's row and the answers the row below it. */
#define MAINMENU_COLUMN_X 158

static const char* const s_ExitConfirmLabels[2] = { "YES", "NO" };
static const s32         s_ExitConfirmCx[2]     = { MAINMENU_COLUMN_X - 40, MAINMENU_COLUMN_X + 40 };

static s32 MainMenu_ExitConfirmY(void)
{
    s32 i;

    MainMenu_LayoutSync();
    for (i = 0; i < s_MainMenu_RowCount; i++)
    {
        if (s_MainMenu_Order[i] == MainMenuEntry_Option)
        {
            break;
        }
    }
    return MainMenu_RowY() +
           ((Nm_SlotBase(s_MainMenu_RowCount, MAINMENU_WINDOW_SLOTS) + i - s_MainMenu_Scroll.top) * MAINMENU_ROW_PITCH);
}

static s32 MainMenu_TextWidth(const char* str)
{
    return Pc_LangMenuTextWidth(Pc_LangMenuText(str));
}

static s32 MainMenu_MarkedX(s32 cx, const char* label)
{
    return cx - ((MainMenu_TextWidth(label) + MainMenu_TextWidth("[")) >> 1);
}

static void MainMenu_ExitConfirmDraw(void)
{
    s32 y = MainMenu_ExitConfirmY();
    s32 i;

    Gfx_StringSetColor(StringColorId_White);
    Gfx_StringSetPosition(MAINMENU_COLUMN_X - (MainMenu_TextWidth("QUIT_THE_GAME?") >> 1), y);
    Gfx_StringDraw("QUIT_THE_GAME?", DEFAULT_MAP_MESSAGE_LENGTH);

    for (i = 0; i < 2; i++)
    {
        s32 sel = (i == 0) ? (s_ExitConfirm.yes != 0) : (s_ExitConfirm.yes == 0);

        Gfx_StringSetPosition(MainMenu_MarkedX(s_ExitConfirmCx[i], s_ExitConfirmLabels[i]), y + MAINMENU_ROW_PITCH);
        Gfx_StringDraw(sel ? "[" : "_", DEFAULT_MAP_MESSAGE_LENGTH);
        Gfx_StringDraw(s_ExitConfirmLabels[i], DEFAULT_MAP_MESSAGE_LENGTH);
        if (sel)
        {
            Gfx_StringDraw("]", DEFAULT_MAP_MESSAGE_LENGTH);
        }
    }
}

/* -1 none, 0 Yes, 1 No. */
static s32 MainMenu_ExitConfirmHover(void)
{
    s32 mx, my;
    s32 top = MainMenu_ExitConfirmY() + MAINMENU_ROW_PITCH - 3;
    s32 i;

    if (!Pc_MouseCursor_UiPos(&mx, &my) || my < top || my >= top + MAINMENU_ROW_PITCH)
    {
        return -1;
    }

    for (i = 0; i < 2; i++)
    {
        const char* label = s_ExitConfirmLabels[i];
        s32         x     = MainMenu_MarkedX(s_ExitConfirmCx[i], label);
        s32         w     = MainMenu_TextWidth("[") + MainMenu_TextWidth(label) + MainMenu_TextWidth("]");

        if (mx >= x && mx < x + w)
        {
            return i;
        }
    }
    return -1;
}

/* True from the Achievements pick through both fades, which the screen's own
 * open state does not cover: it opens only once the title has faded out. */
int Pc_TitleAchievementsActive(void)
{
    return g_GameWork.gameState == GameState_MainMenu && g_MainMenuState == MenuState_Achievements;
}
#endif

// ========================================
// GLOBAL VARIABLES
// ========================================

s8  g_Demo_ReproducedCount = 0;
s8* D_800BCDE0;

// ========================================
// CORE
// ========================================

void GameState_MainMenu_Update(void) // 0x8003AB28
{
#ifdef SH_PC_PORT
    /* The old "auto-start" block that lived here ran the entire boot pipeline
     * (savegame init, map DLL load, STREAM.BIN load, FS wait, memcard disable)
     * on the first menu frame for any non-map0_s00 config — but never switched
     * g_GameWork.gameState, so the menu kept displaying over a half-booted
     * map. Mostly invisible because New Game re-initializes everything, but
     * maps whose load path differs (map4_s00) crashed at the menu. The config
     * map must have NO effect until New Game selects it (title.c New Game
     * path below). */
#endif
#ifdef SH_PC_PORT
    #define MAIN_MENU_GAME_STATE_COUNT MainMenuEntry_Count
#else
    #define MAIN_MENU_GAME_STATE_COUNT 5
#endif

    s32 NEXT_GAME_STATES[MAIN_MENU_GAME_STATE_COUNT] =
    {
        GameState_LoadSavegameScreen,
        GameState_AutoLoadSavegame,
        GameState_MovieOpening,
        GameState_OptionScreen,
#ifdef SH_PC_PORT
        GameState_MainMenu, /* Achievements: handled in MenuState_Achievements, never handed off. */
#endif
        GameState_MovieIntro
    };

    bool        playInGameDemo;
    s32         prevGameDifficultyIdx;
    s32         nextGameDifficultyIdx;
    e_GameState prevState;
    static s32  newGameSelectedDifficultyIdx = 1;
    static s32  prevSavegameCount            = 0;
#ifdef SH_PC_PORT
    static s32  achStep                      = 0;
    static bool achUnavailableLogged         = false;
#endif
#ifdef SH_PC_PORT
    /* skip_intros=2 drives the stock New Game path rather than duplicating it:
     * arm on the first menu frame, synthesise START, then NORMAL, then retarget
     * the hand-off past the opening movie. Consumed at hand-off so a later warm
     * boot back to the title behaves normally. */
    static s32  skipToGameStep = 0;
    bool        exitConfirmActive;

    if (skipToGameStep == 0 && g_PcConfig.skipIntros >= 2)
    {
        skipToGameStep = 1;
    }
#endif

    func_80033548();

    // After staying idle in the title screen for some time, this checks if the intro FMV or a
    // demo gameplay segment should be played. If the next value from `g_Demo_ReproducedCount`
    // is a value divisible by 3, the intro FMV will play. Otherwise, it defaults to a gameplay demo.
#ifdef SH_PC_PORT
    /* The whole demo pipeline is wired on PC -- Demo_ControllerDataUpdate is
     * already spliced between Joy_ReadP1 and Joy_ControllerDataUpdate
     * (game_main.c), the PSX vblank-derived dt is used instead of the port's
     * wall-clock one while SysFlag_DemoActive is set (game_main.c), and
     * PsyCross reports idle pads as 0xFFFF so the any-button exit works. Left
     * off historically because it had never been exercised; config-gated so it
     * can be turned off without a rebuild. */
    /* Neither the gameplay demo nor the intro FMV may take the screen while the
     * achievements screen is up -- the player is reading, not idle. */
    playInGameDemo = g_PcConfig.attractDemos && g_MainMenuState != MenuState_Achievements &&
                     !s_ExitConfirm.open && !Pc_QolUpdate_IsOpen() &&
                     (((g_Demo_ReproducedCount + 1) % 3) != 0);
#else
    playInGameDemo = ((g_Demo_ReproducedCount + 1) % 3) != 0;
#endif

    if (g_GameWork.gameStateSteps[0] == 0)
    {
        g_MainMenuState = 0;

        if (playInGameDemo)
        {
            g_SysWork.processFlags = ProcessFlag_BootDemo;
        }
        else
        {
            g_GameWork.gameStateSteps[0] = 1;
        }
    }

    switch (g_MainMenuState)
    {
        case MenuState_Start:
            g_GameWork.background2dColor.r = 0;
            g_GameWork.background2dColor.g = 0;
            g_GameWork.background2dColor.b = 0;
            Screen_RectInterlacedClear(0, 32, SCREEN_WIDTH, FRAMEBUFFER_HEIGHT_INTERLACED, 0, 0, 0);
            Screen_Init(SCREEN_WIDTH, true);

            g_IntervalVBlanks    = 1;
            ScreenFade_Start(true, true, false);
            g_ScreenFadeTimestep = Q12(2.0f);
            g_MainMenuState++;

        case MenuState_Main:
            if (playInGameDemo)
            {
                GameBoot_GameStartup();

                if (g_GameWork.gameStateSteps[0] == 1 && g_SysWork.counters_1C[1] == 0)
                {
                    g_Demo_ReproducedCount++;
                }

                if (g_GameWork.gameState == GameState_MainLoadScreen)
                {
                    g_Demo_ReproducedCount++;
                }
            }

            g_MainMenu_VisibleEntryFlags = MAINMENU_BASE_ENTRY_FLAGS;

            if (g_GameWork.autosave.playerHealth > Q12(0.0f))
            {
                g_MainMenu_VisibleEntryFlags = (1 << MainMenuEntry_Continue) | MAINMENU_BASE_ENTRY_FLAGS;
            }

            // Memory card present and savegames exist.
            if (g_MemCard_SavegameCount > 0)
            {
                g_MainMenu_VisibleEntryFlags |= (1 << MainMenuEntry_Load) | (1 << MainMenuEntry_Continue);

                if (prevSavegameCount < g_MemCard_SavegameCount && g_MainMenu_SelectedEntry != MainMenuEntry_Load)
                {
                    g_MainMenu_SelectedEntry = MainMenuEntry_Continue;
                }
            }
            // No savegames exist, but did previously (e.g. memory card removed before player death).
            else if (prevSavegameCount > 0)
            {
                while(!(g_MainMenu_VisibleEntryFlags & (1 << g_MainMenu_SelectedEntry)))
                {
                    g_MainMenu_SelectedEntry++;
                }
            }

#ifdef SH_PC_PORT
#ifdef SH_RETROACHIEVEMENTS
            /* Hidden like CONTINUE without a save; re-evaluated every frame so the
             * row appears once a set finishes loading. */
            if (Pc_Ra_SetLoaded())
            {
                g_MainMenu_VisibleEntryFlags |= 1 << MainMenuEntry_Achievements;
            }
            else if (!achUnavailableLogged && g_PcConfig.retroAchievements && !Pc_Ra_IsPending())
            {
                SH_DBG("[RA] ACHIEVEMENTS row hidden: %s", Pc_Ra_UnavailableReason());
                achUnavailableLogged = true;
            }
#endif
            /* A set that unloads under the cursor. Upward, so the cursor lands on
             * Option rather than on Exit, where the next confirm quits. */
            {
                s32 entry = g_MainMenu_SelectedEntry;

                while (entry >= 0 && !(g_MainMenu_VisibleEntryFlags & (1 << entry)))
                {
                    entry--;
                }

                if (entry < 0)
                {
                    entry = g_MainMenu_SelectedEntry;
                    while (!(g_MainMenu_VisibleEntryFlags & (1 << entry)))
                    {
                        entry++;
                    }
                }

                g_MainMenu_SelectedEntry = entry;
            }
#endif

            g_MainMenu_VisibleEntryFlags |= g_MainMenu_VisibleEntryFlags << MainMenuEntry_Count;

#ifdef SH_PC_PORT
            exitConfirmActive = s_ExitConfirm.open;
            if (exitConfirmActive)
            {
                NmInput         in;
                NmInput         c;
                s32             hoverAnswer;
                NmConfirmResult res;

                NmInput_FromGame(&in);
                hoverAnswer = MainMenu_ExitConfirmHover();
                c           = PmConfirm_ApplyHover(&s_ExitConfirm, &in, hoverAnswer);

                res = NmConfirm_Update(&s_ExitConfirm, &c);
                if (res == NM_CONFIRM_YES)
                {
                    SH_DBG("[MENU] Exit selected — closing game");
                    if (g_ShDebugLog)
                        fflush(g_ShDebugLog);
                    exit(0);
                }
                else if (res == NM_CONFIRM_NO)
                {
                    SD_Call(Sfx_MenuCancel);
                }

                g_Controller0->pulsedBtnFlags  = 0;
                g_Controller0->clickedBtnFlags = 0;
            }
            else
            {
                /* A mod update waiting to be offered (pc_qol_update.c). While its
                 * question is up the menu under it takes no input, the same way
                 * the exit question holds it. */
                NmInput in;

                NmInput_FromGame(&in);
                if (Pc_QolUpdate_TitleFrame(in.left, in.right, in.confirm, in.cancel))
                {
                    exitConfirmActive              = true;
                    g_Controller0->pulsedBtnFlags  = 0;
                    g_Controller0->clickedBtnFlags = 0;
                }
            }
#endif

            if (g_Controller0->pulsedBtnFlags & (ControllerFlag_LStickUp | ControllerFlag_LStickDown))
            {
                SD_Call(Sfx_MenuMove);
                g_GameWork.gameState = GameState_MainMenu;

                if (g_GameWork.gameStateSteps[0] != 1)
                {
                    g_GameWork.gameStateSteps[0] = 1;
                    Fs_QueueReset();
                }
            }

            if (g_Controller0->pulsedBtnFlags & ControllerFlag_LStickUp)
            {
                g_MainMenu_SelectedEntry += MainMenuEntry_Count;
                while(!(g_MainMenu_VisibleEntryFlags & (1 << --g_MainMenu_SelectedEntry)));
            }

            if (g_Controller0->pulsedBtnFlags & ControllerFlag_LStickDown)
            {
                while(!(g_MainMenu_VisibleEntryFlags & (1 << ++g_MainMenu_SelectedEntry)));
            }

            // Wrap selection.
            g_MainMenu_SelectedEntry %= MainMenuEntry_Count;

#ifdef SH_PC_PORT
            /* Mouse: hover a drawn row to select it, left-click to confirm, wheel
             * to scroll. Rows are hit-tested where MainMenu_MainTextDraw puts them
             * after scrolling, so slot -> compact index -> entry id. */
            MainMenu_LayoutSync();
            if (!exitConfirmActive)
            {
                s32 mx, my;
                s32 rowY  = MainMenu_RowY();
                s32 base  = Nm_SlotBase(s_MainMenu_RowCount, MAINMENU_WINDOW_SLOTS);
                s32 slot;
                s32 notches;

                if (Pc_MouseCursor_UiPos(&mx, &my))
                {
                    for (slot = base; slot < base + s_MainMenu_Scroll.visible; slot++)
                    {
                        /* Same 3 px lead-in above the glyph top as Pc_MouseCursor_MenuRowHover. */
                        s32 top = rowY + (slot * MAINMENU_ROW_PITCH) - 3;
                        s32 idx = Nm_SlotToIndex(slot, base, s_MainMenu_Scroll.top, s_MainMenu_RowCount);
                        s32 row;

                        if (idx < 0 || my < top || my >= top + MAINMENU_ROW_PITCH)
                        {
                            continue;
                        }

                        row = s_MainMenu_Order[idx];
                        if (Pc_MouseCursor_LeftClicked())
                        {
                            g_MainMenu_SelectedEntry        = row;
                            g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.enter;
                        }
                        else if (Pc_MouseCursor_Moved() && (s32)g_MainMenu_SelectedEntry != row)
                        {
                            g_MainMenu_SelectedEntry = row;
                            SD_Call(Sfx_MenuMove);
                        }
                        break;
                    }
                }

                /* A wheel bound to a pad direction already moved the selection
                 * through the up/down code above. */
                notches = Pc_MouseCursor_WheelNotches();
                if (notches != 0 && !(Pc_MouseCursor_BoundPadBits() & (ControllerFlag_LStickUp | ControllerFlag_LStickDown)))
                {
                    MainMenu_LayoutSync();
                    NmScroll_Wheel(&s_MainMenu_Scroll, notches);
                    if (s_MainMenu_Order[s_MainMenu_Scroll.sel] != (s32)g_MainMenu_SelectedEntry)
                    {
                        g_MainMenu_SelectedEntry = s_MainMenu_Order[s_MainMenu_Scroll.sel];
                        SD_Call(Sfx_MenuMove);
                    }
                }
            }
            MainMenu_LayoutSync();
#endif

#ifdef SH_PC_PORT
            if (skipToGameStep == 1)
            {
                g_MainMenu_SelectedEntry        = MainMenuEntry_Start;
                g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.enter;
                skipToGameStep                  = 2;
            }

            if (g_MainMenu_SelectedEntry == MainMenuEntry_Exit &&
                (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.enter))
            {
                NmConfirm_Open(&s_ExitConfirm);
                SD_Call(Sfx_MenuConfirm);
                g_Controller0->clickedBtnFlags &= ~g_GameWorkPtr->config.controllerConfig.enter;
            }
#endif

            if (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.enter)
            {
                g_GameWork.gameState = GameState_MainMenu;

                if (g_GameWork.gameStateSteps[0] != 1)
                {
                    g_GameWork.gameStateSteps[0] = 1;
                    Fs_QueueReset();
                }

                ScreenFade_Start(true, false, false);
                g_MainMenuState++;

                if (g_MainMenu_SelectedEntry < (u32)MainMenuEntry_Start) // TODO: Odd cast.
                {
                    SD_Call(Sfx_MenuStartGame);
                }
                else
                {
                    SD_Call(Sfx_MenuConfirm);
                }

                switch (g_MainMenu_SelectedEntry)
                {
                    case MainMenuEntry_Continue:
                        if (g_GameWork.autosave.playerHealth > Q12(0.0f))
                        {
                            g_GameWork.savegame = g_GameWork.autosave;
                        }
                        else
                        {
                            GameFs_SaveLoadBinLoad();
                        }

                        GameBoot_PlayerInit();
                        g_SysWork.processFlags = ProcessFlag_Continue;
                        GameBoot_MapLoad(g_SavegamePtr->mapIdx);
                        break;

                    case MainMenuEntry_Load:
                        GameFs_SaveLoadBinLoad();
                        break;

                    case MainMenuEntry_Start:
                        ScreenFade_Reset();
                        g_MainMenuState = MenuState_DifficultySelector;
                        break;

                    case MainMenuEntry_Option:
                        GameFs_OptionBinLoad();
                        break;

#ifdef SH_PC_PORT
                    case MainMenuEntry_Achievements:
                        g_MainMenuState = MenuState_Achievements;
                        achStep         = 0;
                        break;

                    /* Retail leaves the Extra slot dead (never made visible,
                     * empty handler). The port shows Exit and quits here, the
                     * same way the console QUIT command and the debug overlay
                     * close the game — exit() runs the registered teardown. */
                    case MainMenuEntry_Exit:
                        SH_DBG("[MENU] Exit selected — closing game");
                        if (g_ShDebugLog)
                            fflush(g_ShDebugLog);
                        exit(0);
                        break;
#else
                    case MainMenuEntry_Extra: // @unused See `e_MainMenuEntry`.
                        break;
#endif
                }
            }

            prevSavegameCount = g_MemCard_SavegameCount;

        default:
            break;

        case MenuState_DifficultySelector:
            if (playInGameDemo)
            {
                GameBoot_GameStartup();

                if (g_GameWork.gameStateSteps[0] == 1 && g_SysWork.counters_1C[1] == 0)
                {
                    g_Demo_ReproducedCount++;
                }

                if (g_GameWork.gameState == GameState_MainLoadScreen)
                {
                    g_Demo_ReproducedCount++;
                }
            }

#ifdef SH_PC_PORT
            /* Mouse: hover EASY/NORMAL/HARD to select, left-click to confirm.
             * Injected before the input handling below so a click behaves like a
             * real Cross press (rows at y = 204 + i*20; see MainMenu_DifficultyTextDraw). */
            {
                extern int Pc_MouseCursor_MenuRowHover(int, int, int, unsigned int, int*);
                extern int Pc_MouseCursor_Moved(void);
                extern int Pc_MouseCursor_RightClicked(void);
                int mcClicked = 0;
                int mcRow     = Pc_MouseCursor_MenuRowHover(204, 20, 3, ~0u, &mcClicked);
                if (mcRow >= 0)
                {
                    if (mcClicked)
                    {
                        newGameSelectedDifficultyIdx = mcRow;
                        g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.enter;
                    }
                    else if (Pc_MouseCursor_Moved() && newGameSelectedDifficultyIdx != mcRow)
                    {
                        newGameSelectedDifficultyIdx = mcRow;
                        SD_Call(Sfx_MenuMove);
                    }
                }
                else if (Pc_MouseCursor_LeftClicked())
                {
                    /* A click that lands on no row backs out. Cancel already had
                     * a mouse route (right-click), but touch has no second
                     * button -- so on a touchscreen this screen could only be
                     * left by starting a game. Empty space is free here: the
                     * three rows above are the only thing a tap can hit. */
                    g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.cancel;
                }
                if (Pc_MouseCursor_RightClicked())
                {
                    g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.cancel;
                }
            }
#endif

            if (g_Controller0->pulsedBtnFlags & (ControllerFlag_LStickUp | ControllerFlag_LStickDown) ||
                g_Controller0->clickedBtnFlags & (g_GameWorkPtr->config.controllerConfig.enter |
                                                 g_GameWorkPtr->config.controllerConfig.cancel))
            {
                g_GameWork.gameState = GameState_MainMenu;

                if (g_GameWork.gameStateSteps[0] != 1)
                {
                    g_GameWork.gameStateSteps[0] = 1;
                    Fs_QueueReset();
                }
            }

            // Scroll game difficulty options.
            if (g_Controller0->pulsedBtnFlags & ControllerFlag_LStickUp)
            {
                prevGameDifficultyIdx = 2;
                if (newGameSelectedDifficultyIdx > 0)
                {
                    prevGameDifficultyIdx = newGameSelectedDifficultyIdx - 1;
                }
                newGameSelectedDifficultyIdx = prevGameDifficultyIdx;
            }
            if (g_Controller0->pulsedBtnFlags & ControllerFlag_LStickDown)
            {
                nextGameDifficultyIdx = 0;
                if (newGameSelectedDifficultyIdx < 2)
                {
                    nextGameDifficultyIdx = newGameSelectedDifficultyIdx + 1;
                }
                newGameSelectedDifficultyIdx = nextGameDifficultyIdx;
            }

            // Play scroll sound.
            if (g_Controller0->pulsedBtnFlags & (ControllerFlag_LStickUp | ControllerFlag_LStickDown))
            {
                SD_Call(Sfx_MenuMove);
            }

            // Select game difficulty.
#ifdef SH_PC_PORT
            /* After the scroll/mouse handling above, so a stray cursor hover
             * cannot override NORMAL on the frame the confirm is synthesised. */
            if (skipToGameStep == 2)
            {
                newGameSelectedDifficultyIdx    = 1;
                g_Controller0->clickedBtnFlags |= g_GameWorkPtr->config.controllerConfig.enter;
                skipToGameStep                  = 3;
            }
#endif
            if (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.enter)
            {

#ifdef SH_PC_PORT
                {
                    int mapId = MapRegistry_FindByName(g_PcConfig.mapName);
                    if (mapId < 0) mapId = 0;
                    GameBoot_SavegameInitialize(mapId, newGameSelectedDifficultyIdx - 1);

                    /* Randomizer: start the run here, after the savegame wipe and
                     * before GameBoot_MapLoad, so its per-map hook sees a live run
                     * on the very first area. No-op unless the mode is enabled. */
                    {
                        extern void Pc_Rando_OnNewGame(void);
                        Pc_Rando_OnNewGame();
                    }

                    /* Gameplay plugins: same timing rationale as the randomizer
                     * hook above. No-op with zero plugins loaded. */
                    {
                        extern void Pc_Plugins_OnNewGame(void);
                        Pc_Plugins_OnNewGame();
                    }
                }
#else
                GameBoot_SavegameInitialize(0, newGameSelectedDifficultyIdx - 1);
#endif
                GameBoot_PlayerInit();

                g_SysWork.processFlags = ProcessFlag_NewGame;


#ifdef SH_PC_PORT
                GameBoot_MapLoad(g_SavegamePtr->mapIdx);
                /* Re-apply console-set flags (setending/setflag) wiped by the
                 * savegame init above, so they persist into a New Game boot to a
                 * config-selected map (e.g. ending testing). No-op unless the
                 * console set any. */
                {
                    extern void Pc_ConsoleApplyPendingFlags(void);
                    Pc_ConsoleApplyPendingFlags();
                }
#else
                GameBoot_MapLoad(MapOverlayId_MAP0_S00);
#endif
                GameFs_StreamBinLoad();
                SD_Call(Sfx_MenuStartGame);
                ScreenFade_Start(true, false, false);
                g_MainMenuState     = 4;
            }
            // Cancel.
            else if (g_Controller0->clickedBtnFlags & g_GameWorkPtr->config.controllerConfig.cancel)
            {
                SD_Call(Sfx_MenuCancel);
                g_MainMenuState = 1;
            }
            break;

#ifdef SH_PC_PORT
        case MenuState_Achievements:
            switch (achStep)
            {
                case 0:
                    if (ScreenFade_IsFinished())
                    {
                        Pc_AchScreen_Open();
                        ScreenFade_Start(true, true, false);
                        achStep = 1;
                    }
                    break;

                case 1:
                    {
                        NmInput in;

                        NmInput_FromGame(&in);
                        if (!Pc_AchScreen_Update(&in))
                        {
                            ScreenFade_Start(true, false, false);
                            achStep = 2;
                        }
                    }
                    break;

                default:
                    if (ScreenFade_IsFinished())
                    {
                        Pc_AchScreen_Close();
                        g_MainMenuState = MenuState_Main;
                        ScreenFade_Start(true, true, false);
                    }
                    break;
            }
            break;
#endif

        case MenuState_LoadGame:
        case MenuState_NewGameStart:
            if (ScreenFade_IsFinished())
            {
                Screen_Refresh(SCREEN_WIDTH, 0);
                Fs_QueueWaitForEmpty();

                if (g_GameWork.autosave.playerHealth > Q12(0.0f))
                {
                    NEXT_GAME_STATES[1] = GameState_MainLoadScreen;
                }

                if (g_MainMenu_SelectedEntry == MainMenuEntry_Start)
                {
#ifdef SH_PC_PORT
                    /* A New Game started straight on map2_s00 (map = config):
                     * its point 0 is a parking spot outside the town, which the
                     * PSX never uses because Harry always arrives through the
                     * cafe door, point 1. */
                    Chara_PositionSet(&g_MapOverlayHdr.mapPoints[g_SavegamePtr->mapIdx == MapIdx_MAP2_S00 ? 1 : 0]);
#else
                    Chara_PositionSet(&g_MapOverlayHdr.mapPoints[0]);
#endif
                }

#ifdef SH_PC_PORT
                /* GameState_MovieOpening only plays the opening movie and then
                 * hands off to GameState_MainLoadScreen, so retargeting drops the
                 * movie and nothing else. NEXT_GAME_STATES is a plain local, so
                 * this lasts one frame. */
                if (skipToGameStep == 3)
                {
                    NEXT_GAME_STATES[MainMenuEntry_Start] = GameState_MainLoadScreen;
                    skipToGameStep                        = 4;
                }
#endif

                MemCard_SysDisable();

                prevState                       = g_GameWork.gameState;
                g_GameWork.gameStateSteps[0] = prevState;
                g_GameWork.gameState        = NEXT_GAME_STATES[g_MainMenu_SelectedEntry];
                g_SysWork.counters_1C[0]        = 0;
                g_GameWork.gameStatePrev    = prevState;
                g_GameWork.gameStateSteps[0] = 0;
                g_SysWork.counters_1C[1]        = 0;
                g_GameWork.gameStateSteps[1] = 0;
                g_GameWork.gameStateSteps[2] = 0;
                SysWork_StateSetNext(SysState_Gameplay);
            }
            break;
    }

    if (g_Controller0->heldBtnFlags != 0)
    {
        g_SysWork.counters_1C[1] = 0;
    }

#ifdef SH_PC_PORT
    /* The mouse and touch are the player too, and the pad bits above never see
     * them: someone pointing at the menu was not idle, yet the demo started. */
    if (Pc_MouseCursor_PointerActive())
    {
        g_SysWork.counters_1C[1] = 0;
    }
#endif

#ifdef SH_PC_PORT
    /* Hold the idle timer at zero while the achievements screen is up. Scrolling
     * a list is not idling, and at 1740 this loads STREAM.BIN and cuts to the
     * intro movie. The QoL mods window too: it swallows the pad, so the
     * held-button reset above never sees the player using it. */
    {
        extern int Pc_QolMods_IsOpen(void);
        if (g_MainMenuState == MenuState_Achievements || s_ExitConfirm.open || Pc_QolMods_IsOpen() ||
            Pc_QolUpdate_IsOpen())
        {
            g_SysWork.counters_1C[1] = 0;
        }
    }
#endif

    if (!playInGameDemo)
    {
        switch (g_GameWork.gameStateSteps[0])
        {
            case 1:
                if (g_SysWork.counters_1C[1] > 1740)
                {
                    GameFs_StreamBinLoad();
                    g_GameWork.gameStateSteps[0]++;
                }
                break;

            case 2:
                if (Fs_QueueGetLength() == 0)
                {
                    g_Demo_ReproducedCount++;

                    g_GameWork.background2dColor.r = 0;
                    g_GameWork.background2dColor.g = 0;
                    g_GameWork.background2dColor.b = 0;

                    Game_StateSetNext(GameState_MovieIntro);
                }
                break;
        }
    }

    if (g_GameWork.gameState == GameState_MainMenu)
    {
#ifdef SH_PC_PORT
        /* Skip-to-game passes through the menu for a couple of frames; drawing
         * it would flash the title art before the fade into gameplay. Both calls
         * below are draw-only (func_8003B560 is a nullsub), so nothing is lost. */
        if (skipToGameStep != 0 && skipToGameStep < 4)
        {
            return;
        }
#endif

#ifdef SH_PC_PORT
        if (g_MainMenuState == MenuState_Achievements && achStep != 0)
        {
            Pc_AchScreen_Draw();
            Pc_MouseCursor_Show();
            return;
        }
#endif

        MainMenu_BackgroundDraw();
        func_8003B560();

#ifdef SH_PC_PORT
        if (g_MainMenuState < 3 || g_MainMenuState == MenuState_Achievements)
#else
        if (g_MainMenuState < 3)
#endif
        {
#ifdef SH_PC_PORT
            if (s_ExitConfirm.open)
            {
                MainMenu_ExitConfirmDraw();
            }
            else
#endif
            MainMenu_MainTextDraw();
#ifdef SH_PC_PORT
            Pc_MouseCursor_Show();
#endif
            return;
        }

        MainMenu_DifficultyTextDraw(newGameSelectedDifficultyIdx);
#ifdef SH_PC_PORT
        Pc_MouseCursor_Show();
#endif
        return;
    }
    else
    {
#ifdef SH_PC_PORT
        {
            RECT clearRect;
            /* Original writes to PSX scratch: 0x200000 -> x=0,y=32; 0x01C00140 -> w=320,h=448 */
            setRECT(&clearRect, 0, 32, 320, 448);
            ClearImage2(&clearRect, 0u, 0u, 0u);
        }
#else
        *(s32*)0x1F800000 = 0x200000;
        *(s32*)0x1F800004 = 0x01C00140;
        ClearImage2((RECT*)0x1F800000, 0u, 0u, 0u);
#endif
        Screen_Init(SCREEN_WIDTH, false);
        return;
    }

    #undef MAIN_MENU_GAME_STATE_COUNT
}

void MainMenu_SelectedOptionIdxReset(void) // 0x8003B550
{
    g_MainMenu_SelectedEntry = MainMenuEntry_Continue;
}

void func_8003B560(void) {} // 0x8003B560

static void MainMenu_MainTextDraw(void) // 0x8003B568
{
    #define COLUMN_POS_X 158
    #define COLUMN_POS_Y 184
    #define STR_OFFSET_Y 20

    static const char* MAIN_MENU_ENTRY_STRINGS[] = {
        "LOAD",
        "CONTINUE",
        "START",
        "OPTION",
#ifdef SH_PC_PORT
        "ACHIEVEMENTS",
        "EXIT" /* PC port: quits the game. */
#else
        "EXTRA" /** @unused See `e_MainMenuEntry`. */
#endif
    };
    static const u8 STR_OFFSETS_X[] = { 29, 50, 32, 39, 33 }; // @unused Element at index 4. See `g_MainMenu_VisibleEntryFlags`.
#ifdef SH_PC_PORT
#endif

    s32 i;

#ifdef SH_PC_PORT
    s32 base;
    s32 rowY;
    s32 slot;

    MainMenu_LayoutSync();
    base = Nm_SlotBase(s_MainMenu_RowCount, MAINMENU_WINDOW_SLOTS);
    rowY = MainMenu_RowY();

    for (slot = base; slot < base + s_MainMenu_Scroll.visible; slot++)
    {
        s32 id;

        i = Nm_SlotToIndex(slot, base, s_MainMenu_Scroll.top, s_MainMenu_RowCount);
        if (i < 0)
        {
            continue;
        }
        id = s_MainMenu_Order[i];

        /* Translated entries and patch-specific selection markers can have
         * different widths; untranslated retail rows keep their constants. */
        {
            const char* tr   = Pc_LangMenuText(MAIN_MENU_ENTRY_STRINGS[id]);
            /* STR_OFFSETS_X holds hand-measured centres for the retail rows, so
             * keep using them when the text is untranslated. The port's rows
             * have no authored offset (index 4's was for "EXTRA"), so centre
             * them from the measured width in every language, English included. */
            s32         offX = (tr == MAIN_MENU_ENTRY_STRINGS[id] && id < MainMenuEntry_Achievements)
                                   ? STR_OFFSETS_X[id]
                                   : ((Pc_LangMenuTextWidth(tr) +
                                       Pc_LangMenuTextWidth(Pc_LangMenuText("["))) >> 1);
            s32         posX = COLUMN_POS_X - offX;

            /* Both Arabic patches' offset tables pair with their own column
             * origins (the PAL one drew its rows left of centre, the USA one a
             * few pixels right of the port's own rows), so every row is centred
             * from its measured width. The USA drawer walks leftward from the
             * start through the leading marker, then the label. */
            if (Pc_ArRtl())
            {
                posX = COLUMN_POS_X + (Pc_LangMenuTextWidth(tr) >> 1) +
                       ((id == g_MainMenu_SelectedEntry) ? Pc_LangMenuTextWidth(Pc_LangMenuText("["))
                                                          : FONT_12X16_SPACE_SIZE);
            }
            Gfx_StringSetPosition(posX, rowY + (slot * MAINMENU_ROW_PITCH));
        }
        Gfx_StringSetColor(StringColorId_White);

        if (id == g_MainMenu_SelectedEntry)
        {
            Gfx_StringDraw("[", DEFAULT_MAP_MESSAGE_LENGTH);
        }
        else
        {
            Gfx_StringDraw("_", DEFAULT_MAP_MESSAGE_LENGTH);
        }

        Gfx_StringDraw(MAIN_MENU_ENTRY_STRINGS[id], DEFAULT_MAP_MESSAGE_LENGTH);

        if (id == g_MainMenu_SelectedEntry)
        {
            Gfx_StringDraw("]", DEFAULT_MAP_MESSAGE_LENGTH);
        }

        Gfx_StringDraw("\n", DEFAULT_MAP_MESSAGE_LENGTH);
    }

    if (s_MainMenu_RowCount > MAINMENU_WINDOW_SLOTS)
    {
        Nm_ScrollArrowDraw(MAINMENU_ARROW_NM_X, MAINMENU_ARROW_UP_NM_Y, 1, NmScroll_CanUp(&s_MainMenu_Scroll));
        Nm_ScrollArrowDraw(MAINMENU_ARROW_NM_X, MAINMENU_ARROW_DOWN_NM_Y, 0, NmScroll_CanDown(&s_MainMenu_Scroll));
    }
#else
    // Draw selection strings.
    for (i = 0; i < MainMenuEntry_Count; i++)
    {
        // Check entry visibility flag.
        if (!(g_MainMenu_VisibleEntryFlags & (1 << i)))
        {
            continue;
        }

        Gfx_StringSetPosition(COLUMN_POS_X - STR_OFFSETS_X[i], COLUMN_POS_Y + (i * STR_OFFSET_Y));
        Gfx_StringSetColor(StringColorId_White);

        if (i == g_MainMenu_SelectedEntry)
        {
            Gfx_StringDraw("[", DEFAULT_MAP_MESSAGE_LENGTH);
        }
        else
        {
            Gfx_StringDraw("_", DEFAULT_MAP_MESSAGE_LENGTH);
        }

        Gfx_StringDraw(MAIN_MENU_ENTRY_STRINGS[i], DEFAULT_MAP_MESSAGE_LENGTH);

        if (i == g_MainMenu_SelectedEntry)
        {
            Gfx_StringDraw("]", DEFAULT_MAP_MESSAGE_LENGTH);
        }

        Gfx_StringDraw("\n", DEFAULT_MAP_MESSAGE_LENGTH);
    }
#endif
}

static void MainMenu_DifficultyTextDraw(s32 idx) // 0x8003B678
{
    #define DIFFICULTY_MENU_SELECTION_COUNT 3
    #define COLUMN_POS_X                    158
    #define COLUMN_POS_Y                    204
    #define STR_OFFSET_Y                    20

    static const char* DIFFICULTY_MENU_ENTRY_STRINGS[] = {
        "EASY",
        "NORMAL",
        "HARD"
    };
    static const u8 STR_OFFSETS_X[] = { 28, 43, 30 };
#ifdef SH_PC_PORT
#endif

    s32 i;

    // Draw selection strings.
    for (i = 0; i < DIFFICULTY_MENU_SELECTION_COUNT; i++)
    {
#ifdef SH_PC_PORT
        {
            const char* tr   = Pc_LangMenuText(DIFFICULTY_MENU_ENTRY_STRINGS[i]);
            s32         offX = (tr == DIFFICULTY_MENU_ENTRY_STRINGS[i])
                                   ? STR_OFFSETS_X[i]
                                   : ((Pc_LangMenuTextWidth(tr) +
                                       Pc_LangMenuTextWidth(Pc_LangMenuText("["))) >> 1);
            s32         posX = COLUMN_POS_X - offX;

            /* As MainMenu_MainTextDraw: measured, from the right on the USA disc. */
            if (Pc_ArRtl())
            {
                posX = COLUMN_POS_X + (Pc_LangMenuTextWidth(tr) >> 1) +
                       ((i == idx) ? Pc_LangMenuTextWidth(Pc_LangMenuText("[")) : FONT_12X16_SPACE_SIZE);
            }
            Gfx_StringSetPosition(posX, COLUMN_POS_Y + (i * STR_OFFSET_Y));
        }
#else
        Gfx_StringSetPosition(COLUMN_POS_X - STR_OFFSETS_X[i], COLUMN_POS_Y + (i * STR_OFFSET_Y));
#endif
        Gfx_StringSetColor(StringColorId_White);

        if (i == idx)
        {
            Gfx_StringDraw("[", DEFAULT_MAP_MESSAGE_LENGTH);
        }
        else
        {
            Gfx_StringDraw("_", DEFAULT_MAP_MESSAGE_LENGTH);
        }

        Gfx_StringDraw(DIFFICULTY_MENU_ENTRY_STRINGS[i], DEFAULT_MAP_MESSAGE_LENGTH);

        if (i == idx)
        {
            Gfx_StringDraw("]", DEFAULT_MAP_MESSAGE_LENGTH);
        }

        Gfx_StringDraw("\n", DEFAULT_MAP_MESSAGE_LENGTH);
    }
}

#ifdef SH_PC_PORT
#include "main/fileinfo.h"                    /* g_GameRegion */
#include "bodyprog/screen/background_draw.h"  /* g_Screen_BackgroundImgGamma */

/* PAL title compose, mirroring the retail SLES draw (decrypted EUR bodyprog
 * 0x8003B0D0): the PAL TITLE_E.TIM is only a 4bpp 320x96 logo+copyright
 * block, drawn as SPRT strips over the black clear with the shared fog on
 * top — there is no full-screen title picture on the PAL disc. Strip layout
 * is retail-exact (logo rows 0..79 at y=-120 in two 256+64 strips, split at
 * the tpage boundary); the copyright band (rows 80..95) sits 32 lines above
 * the bottom edge like retail (their 512-line space put it at y=224, our
 * 448-line display puts it at y=192). Loaded at (896,0) via the EUR
 * g_TitleImg desc patch in font_region.c. */
static void Pc_TitleLogoDrawEur(void)
{
    extern s32 g_Pc2dBackgroundActive;

    static const struct { s16 x, y; u8 u, v, tpageCol; s16 w, h; } STRIPS[4] = {
        { -160, -120, 0, 0,  14, 256, 80 }, /* logo left */
        {   96, -120, 0, 0,  15,  64, 80 }, /* logo right */
        { -160,  192, 0, 80, 14, 256, 16 }, /* copyright left */
        {   96,  192, 0, 80, 15,  64, 16 }, /* copyright right */
    };

    GsOT*     ot     = (GsOT*)&g_OtTags1[g_ActiveBufferIdx + 1][0];
    PACKET*   packet = GsOUT_PACKET_P;
    s32       i;

    g_Pc2dBackgroundActive = 2; /* keep the black clear (no fog-color override) */

    for (i = 0; i < 4; i++)
    {
        SPRT*     sprt = (SPRT*)packet;
        DR_TPAGE* tPage;

        addPrimFast(ot, sprt, 4);
        setRGBC0(sprt, g_Screen_BackgroundImgGamma, g_Screen_BackgroundImgGamma,
                 g_Screen_BackgroundImgGamma, PRIM_RECT | RECT_TEXTURE);
        setWH(sprt, STRIPS[i].w, STRIPS[i].h);
        setXY0Fast(sprt, STRIPS[i].x, STRIPS[i].y);
        *((u32*)&sprt->u0) = STRIPS[i].u + (STRIPS[i].v << 8) +
                             (getClut(g_TitleImg.clutX, g_TitleImg.clutY) << 16);

        packet += sizeof(SPRT);
        tPage   = (DR_TPAGE*)packet;
        setDrawTPage(tPage, 0, 1, getTPage(0, 0, STRIPS[i].tpageCol << 6, 0));
        AddPrim(ot, tPage);
        packet += sizeof(DR_TPAGE);
    }

    GsOUT_PACKET_P              = packet;
    g_SysWork.bgmStatusFlags   |= BgmStatusFlag_Pause;
    g_Screen_BackgroundImgGamma = Q8(0.5f);
}
#endif

static void MainMenu_BackgroundDraw(void) // 0x8003B758
{
    if (g_SysWork.sysState == SysState_Gameplay)
    {
        SysWork_StateSetNext(SysState_OptionsMenu);
        func_8003BCF4();
    }

#ifdef SH_PC_PORT
    if (Pc_TitleUsesPalLogo())
    {
        Pc_TitleLogoDrawEur();
    }
    else
#endif
    Screen_BackgroundImgDraw(&g_TitleImg);
    MainMenu_FogUpdate();
}

// ========================================
// FOG
// ========================================

// Could this be an image or an embed texture instead?
static u32 D_800A9AAC[256] = {
    0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000,
    0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000,
    0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000,
    0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000,
    0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000,
    0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000,
    0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000,
    0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000,
    0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A000000, 0x3A010101,
    0x3A020202, 0x3A040403, 0x3A050505, 0x3A070706, 0x3A080807, 0x3A0A0A09, 0x3A0C0B0A, 0x3A0D0D0B,
    0x3A0F0E0D, 0x3A10100E, 0x3A12120F, 0x3A131311, 0x3A151512, 0x3A171613, 0x3A181815, 0x3A1A1916,
    0x3A1B1B17, 0x3A1D1C19, 0x3A1E1E1A, 0x3A20201C, 0x3A22211D, 0x3A23231E, 0x3A252420, 0x3A262621,
    0x3A282722, 0x3A292924, 0x3A2B2A25, 0x3A2D2C26, 0x3A2E2D28, 0x3A302F29, 0x3A31312A, 0x3A33322C,
    0x3A34342D, 0x3A36352E, 0x3A383730, 0x3A393831, 0x3A3B3A32, 0x3A3C3B34, 0x3A3E3D35, 0x3A403F37,
    0x3A413F37, 0x3A424038, 0x3A434139, 0x3A444139, 0x3A45423A, 0x3A46433B, 0x3A47443B, 0x3A48443C,
    0x3A49453D, 0x3A4A463D, 0x3A4B463E, 0x3A4C473F, 0x3A4D483F, 0x3A4E4940, 0x3A504941, 0x3A514A42,
    0x3A524B42, 0x3A534C43, 0x3A544C44, 0x3A554D44, 0x3A564E45, 0x3A574E46, 0x3A584F46, 0x3A595047,
    0x3A5A5148, 0x3A5B5148, 0x3A5C5249, 0x3A5D534A, 0x3A5F544B, 0x3A60544C, 0x3A61554D, 0x3A62564D,
    0x3A63574E, 0x3A64574F, 0x3A655850, 0x3A665950, 0x3A685951, 0x3A695A52, 0x3A6A5B53, 0x3A6B5C53,
    0x3A6C5C54, 0x3A6D5D55, 0x3A6E5E56, 0x3A6F5E56, 0x3A705F57, 0x3A716058, 0x3A726059, 0x3A736159,
    0x3A74625A, 0x3A75635B, 0x3A77635C, 0x3A78645C, 0x3A79655D, 0x3A7A655E, 0x3A7B665F, 0x3A7C675F,
    0x3A7D6860, 0x3A7E6861, 0x3A7F6962, 0x3A806A62, 0x3A816A63, 0x3A826B64, 0x3A836C65, 0x3A856D66,
    0x3A806D67, 0x3A806E68, 0x3A816F68, 0x3A827069, 0x3A83706A, 0x3A84716B, 0x3A85726C, 0x3A86736D,
    0x3A87746E, 0x3A88756E, 0x3A89766F, 0x3A897770, 0x3A8A7871, 0x3A8B7872, 0x3A8C7973, 0x3A8D7A74,
    0x3A8E7B74, 0x3A8F7C75, 0x3A907D76, 0x3A917E77, 0x3A927F78, 0x3A928079, 0x3A93807A, 0x3A94817A,
    0x3A95827B, 0x3A96837C, 0x3A97847D, 0x3A98857E, 0x3A99867F, 0x3A9A8780, 0x3A9B8881, 0x3A9C8982,
    0x3A9C8A83, 0x3A9D8B84, 0x3A9E8C85, 0x3A9F8D86, 0x3AA08E87, 0x3AA08F88, 0x3AA18F89, 0x3AA2908A,
    0x3AA3918B, 0x3AA4928C, 0x3AA4938D, 0x3AA5948E, 0x3AA6958F, 0x3AA7968F, 0x3AA79790, 0x3AA89891,
    0x3AA99892, 0x3AAA9993, 0x3AAB9A94, 0x3AAB9B95, 0x3AAC9C96, 0x3AAD9D97, 0x3AAE9E98, 0x3AAF9F99,
    0x3AAFA09A, 0x3AB0A19B, 0x3AB1A29C, 0x3AB2A29D, 0x3AB3A39E, 0x3AB3A49F, 0x3AB4A59F, 0x3AB5A6A0,
    0x3AB6A7A1, 0x3AB6A8A2, 0x3AB7A9A3, 0x3AB8AAA4, 0x3AB9ABA5, 0x3ABAABA6, 0x3ABAACA7, 0x3ABBADA8,
    0x3ABCAEA9, 0x3ABDAFAA, 0x3ABEB0AB, 0x3ABEB1AC, 0x3ABFB2AD, 0x3AC0B3AE, 0x3AC1B4AF, 0x3AC2B5B0
};

static void func_8003B7BC(void) // 0x8003B7BC
{
    // Can't be `s32*` since 462 doesn't divide by 4, so guessing `s8`.
#ifdef SH_PC_PORT
    s8* s0 = (s8*)PSX_ADDR(0x001E2432);
#else
    s8* s0 = 0x801E2432;
#endif

    memset(s0, 0, 462);
    D_800BCDE0 = s0;
}

static u32 func_8003B7FC(s32 idx) // 0x8003B7FC
{
    u8  idx0 = D_800BCDE0[idx];
    u32 val  = D_800A9AAC[idx0];

    if (idx < 210)
    {
        return 0x3A000000;
    }

    return val;
}

static PACKET* MainMenu_FogPacketGet(GsOT* ot, PACKET* packet) // 0x8003B838
{
    s32      yOffset;
    s32      i;
    s32      j;
    s32      color0;
    s32      color2;
    s32      color3;
    s32      color1;
    POLY_G4* poly;

    for (i = 10; i < MAIN_MENU_FOG_COUNT; i++)
    {
        color1 = func_8003B7FC(MAIN_MENU_FOG_COUNT * (i - 1));
        color3 = func_8003B7FC(MAIN_MENU_FOG_COUNT * i);

        for (j = 1; j < MAIN_MENU_FOG_COUNT; j++)
        {
            color2 = color3;
            color0 = color1;

            color1 = func_8003B7FC(j + (MAIN_MENU_FOG_COUNT * (i - 1)));
            color3 = func_8003B7FC(j + (MAIN_MENU_FOG_COUNT * i));

            poly = packet;
            setPolyG4(poly);

            yOffset = (i - 1) * 24;

            setXY4(poly,
                   -176 + (16 * j), yOffset - 208,
                   -160 + (16 * j), yOffset - 208,
                   -176 + (16 * j), yOffset - 184,
                   -160 + (16 * j), yOffset - 184);

            *((u32*)&poly->r0) = color0;
            *((u32*)&poly->r1) = color1;
            *((u32*)&poly->r2) = color2;
            *((u32*)&poly->r3) = color3;

            addPrim(ot, poly);
            packet += sizeof(POLY_G4);
        }
    }

    return packet;
}

static void MainMenu_FogDraw(void) // 0x8003BA08
{
    PACKET*   packet;
    GsOT_TAG* tag;

    tag    = g_OrderingTable2[g_ActiveBufferIdx].org;
    packet = MainMenu_FogPacketGet(&tag[6], GsOUT_PACKET_P);
    SetDrawMode((DR_MODE*)packet, 0, 1, 42, NULL);
    addPrim(&tag[6], packet);
    GsOUT_PACKET_P = packet + sizeof(DR_MODE);
}

static void MainMenu_FogRandomize(void) // 0x8003BAC4
{
    s32 idx;
    s32 i;
    s32 val;
    s8* ptr;
    u8* ptr1;
    s8* ptr2;

    static q19_12 randAngle = Q12_ANGLE(0.0f);

    ptr   = D_800BCDE0;
    ptr1  = ptr + 441;
    randAngle += Rng_GenerateInt(4, 11u);
    val   = Q12_MULT(Math_Sin(randAngle), 10) - 122;
    ptr2  = ptr + 461;

    for (i = 20; i >= 0; i--)
    {
        *ptr2-- = val;
    }

    for (i = 0; i < 16; i++)
    {
        idx       = Rng_GenerateInt(0, MAIN_MENU_FOG_COUNT - 1);
        ptr1[idx] = NO_VALUE;
    }

    for (i = 0; i < 9; i++)
    {
        idx       = Rng_GenerateInt(0, MAIN_MENU_FOG_COUNT - 1);
        ptr1[idx] = 0;
    }
}

static void MainMenu_FogScatter(void) // 0x8003BBF4
{
    s32 i;
    s32 j;
    s32 val;
    u8* ptr;

    MainMenu_FogRandomize();

    for (i = 0; i < MAIN_MENU_FOG_COUNT; i++)
    {
        ptr = &D_800BCDE0[i * MAIN_MENU_FOG_COUNT];

        for (j = 0; j < MAIN_MENU_FOG_COUNT; j++)
        {
            val   = ptr[j + MAIN_MENU_FOG_COUNT];
            val  += ptr[j - 1];
            val  += ptr[j];
            val  += ptr[j + 1];
            val >>= 2;
            val--;

            if (val <= 0)
            {
                ptr[j] = 0;
            }
            else
            {
                ptr[j] = val;
            }
        }
    }
}

void MainMenu_FogUpdate(void) // 0x8003BC8C
{
    static s32 fogCount = 0;

#ifdef SH_PC_PORT
    if (D_800BCDE0 == NULL) {
        /* Fog buffer not initialized - skip fog update to avoid NULL deref */
        fogCount++;
        return;
    }
#endif

    if (fogCount == ((fogCount / 5) * 5))
    {
        MainMenu_FogScatter();
    }

    fogCount++;
    MainMenu_FogDraw();
}

static void func_8003BCF4(void) // 0x8003BCF4
{
    s32 i;

    func_8003B7BC();

    for (i = 0; i < 30; i++)
    {
        MainMenu_FogScatter();
    }
}

#undef MAIN_MENU_FOG_COUNT

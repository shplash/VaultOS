#include "main.h"

#include <atomic>
#include <limits.h>
#include <stddef.h>
#include <string.h>

#include "art.h"
#include "autorun.h"
#include "character_selector.h"
#include "color.h"
#include "credits.h"
#include "cycle.h"
#include "db.h"
#include "debug.h"
#include "draw.h"
#include "endgame.h"
#include "game.h"
#include "game_mouse.h"
#include "game_movie.h"
#include "game_sound.h"
#include "input.h"
#include "kb.h"
#include "loadsave.h"
#include "mainmenu.h"
#include "map.h"
#include "mouse.h"
#include "object.h"
#include "palette.h"
#include "platform_compat.h"
#include "preferences.h"
#include "proto.h"
#include "random.h"
#include "scripts.h"
#include "settings.h"
#include "sfall_config.h"
#include "sfall_global_scripts.h"
#include "svga.h"
#include "text_font.h"
#include "window.h"
#include "window_manager.h"
#include "window_manager_private.h"
#include "word_wrap.h"
#include "worldmap.h"

// The launcher's entry points into Fallout 2's saves. Upstream's own loadsave
// header is left as it is, so they live in a header of ours.
#include "engine_fallout2_saves.h"

namespace fallout {

#define DEATH_WINDOW_WIDTH 640
#define DEATH_WINDOW_HEIGHT 480

static bool falloutInit(int argc, char** argv);
static int main_reset_system();
static void main_exit_system();
static int _main_load_new(char* fname);
static int main_loadgame_new();
static void main_unload_new();
static void mainLoop();
static void showDeath();
static void _main_death_voiceover_callback();
static int _mainDeathGrabTextFile(const char* fileName, char* dest, size_t destCapacity);
static int _mainDeathWordWrap(char* text, int width, short* beginnings, short* count);

// 0x5194C8
static char _mainMap[] = "artemple.map";

// 0x5194D8
static int _main_game_paused = 0;

// 0x5194E8
static bool _main_show_death_scene = false;

// 0x614838
// Written by the speech end callback, which may run on the audio thread:
// atomic so the wait loop below never races a plain bool.
static std::atomic<bool> _main_death_voiceover_done{ false };

// 0x48099C
int falloutMain(int argc, char** argv)
{
    // Same-process relaunch: no death/pause state from the previous run.
    _main_game_paused = 0;
    _main_show_death_scene = false;
    _main_death_voiceover_done.store(false);

    if (!autorunMutexCreate()) {
        return 1;
    }

    if (!falloutInit(argc, argv)) {
        // Close on every exit path: a leaked mutex would fail every later
        // launch in this process.
        autorunMutexClose();
        return 1;
    }

    // A save picked in the launcher opens its own map: the logo, the intros and
    // the menu are all skipped, because the load happens before the menu
    // exists. The menu used to be made first, the load ran on a game that was
    // never set up for it, and the menu was all that was left on screen.
    const bool opensSave = loadsave_pending_slot() >= 0;

    // Pictures for the saves written before the launcher showed any: the
    // picture is inside each save, and the game owns the palette.
    loadsave_preview_all();

    if (opensSave) {
        // The game's waiting cursor is a planet on a grey plate of its own,
        // and on a display that holds nothing else it reads as a stray box in
        // the middle of the screen. The screen is painted in the back colour
        // instead, and the cursor stays down until the map is there: opening
        // a save directly is the one load with no screen of the game's own to
        // sit on.
        int wash = windowCreate(0, 0, screenGetWidth(), screenGetHeight(), _colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
        if (wash != -1) {
            windowRefresh(wash);
        }

        main_loadgame_new();
        colorPaletteLoad("color.pal");
        paletteFadeTo(_cmap);

        mouseHideCursor();
        int loaded = lsgLoadGame(LOAD_SAVE_MODE_FROM_MAIN_MENU);

        if (wash != -1) {
            windowDestroy(wash);
        }

        if (loaded == -1) {
            // The save did not open: the pointer comes back, so the menu
            // below is reached with a cursor rather than without one. The
            // half-initialised map/dude state is unloaded and reset exactly
            // as the menu load path does, instead of sitting behind the menu.
            mouseShowCursor();
            paletteFadeTo(gPaletteWhite);
            main_unload_new();
            main_reset_system();
            _main_show_death_scene = 0;
        } else {
            mainLoop();
            paletteFadeTo(gPaletteWhite);

            // NOTE: Uninline.
            main_unload_new();

            // NOTE: Uninline.
            main_reset_system();

            if (_main_show_death_scene != 0) {
                showDeath();
                _main_show_death_scene = 0;
            }
        }
    } else {
        // SFALL: Allow to skip intro movies
        int skipOpeningMovies = 0;
        configGetInt(&gSfallConfig, SFALL_CONFIG_MISC_KEY, SFALL_CONFIG_SKIP_OPENING_MOVIES_KEY, &skipOpeningMovies);
        if (skipOpeningMovies < 1) {
            gameMoviePlay(MOVIE_IPLOGO, GAME_MOVIE_FADE_IN);
            gameMoviePlay(MOVIE_INTRO, 0);
            gameMoviePlay(MOVIE_CREDITS, 0);
        }
    }

    if (mainMenuWindowInit() == 0) {
        bool done = false;
        while (!done) {
            keyboardReset();
            _gsound_background_play_level_music("07desert", 11);
            mainMenuWindowUnhide(1);

            mouseShowCursor();
            int mainMenuRc = mainMenuWindowHandleEvents();
            mouseHideCursor();

            switch (mainMenuRc) {
            case MAIN_MENU_INTRO:
                mainMenuWindowHide(true);
                gameMoviePlay(MOVIE_INTRO, GAME_MOVIE_STOP_MUSIC);
                gameMoviePlay(MOVIE_CREDITS, 0);
                break;
            case MAIN_MENU_NEW_GAME:
                mainMenuWindowHide(true);
                mainMenuWindowFree();
                if (characterSelectorOpen() == 2) {
                    gameMoviePlay(MOVIE_ELDER, GAME_MOVIE_STOP_MUSIC);
                    randomSeedPrerandom(-1);

                    // SFALL: Override starting map.
                    char* mapName = nullptr;
                    if (configGetString(&gSfallConfig, SFALL_CONFIG_MISC_KEY, SFALL_CONFIG_STARTING_MAP_KEY, &mapName)) {
                        if (mapName == nullptr || *mapName == '\0') {
                            mapName = nullptr;
                        }
                    }

                    char* mapNameCopy = compat_strdup(mapName != nullptr ? mapName : _mainMap);
                    if (mapNameCopy != nullptr) {
                        _main_load_new(mapNameCopy);
                        free(mapNameCopy);
                    } else {
                        _main_load_new(_mainMap);
                    }

                    // SFALL: AfterNewGameStartHook.
                    sfall_gl_scr_exec_start_proc();

                    mainLoop();
                    paletteFadeTo(gPaletteWhite);

                    // NOTE: Uninline.
                    main_unload_new();

                    // NOTE: Uninline.
                    main_reset_system();

                    if (_main_show_death_scene != 0) {
                        showDeath();
                        _main_show_death_scene = 0;
                    }
                }

                mainMenuWindowInit();

                break;
            case MAIN_MENU_LOAD_GAME:
                if (1) {
                    int win = windowCreate(0, 0, screenGetWidth(), screenGetHeight(), _colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
                    mainMenuWindowHide(true);
                    mainMenuWindowFree();

                    // NOTE: Uninline.
                    main_loadgame_new();

                    colorPaletteLoad("color.pal");
                    paletteFadeTo(_cmap);
                    int loadGameRc = lsgLoadGame(LOAD_SAVE_MODE_FROM_MAIN_MENU);
                    if (loadGameRc == -1) {
                        debugPrint("\n ** Error running LoadGame()! **\n");
                    } else if (loadGameRc != 0) {
                        if (win != -1) {
                            windowDestroy(win);
                        }
                        win = -1;
                        mainLoop();
                    }
                    paletteFadeTo(gPaletteWhite);
                    if (win != -1) {
                        windowDestroy(win);
                    }

                    // NOTE: Uninline.
                    main_unload_new();

                    // NOTE: Uninline.
                    main_reset_system();

                    if (_main_show_death_scene != 0) {
                        showDeath();
                        _main_show_death_scene = 0;
                    }
                    mainMenuWindowInit();
                }
                break;
            case MAIN_MENU_TIMEOUT:
                debugPrint("Main menu timed-out\n");
                // FALLTHROUGH
            case MAIN_MENU_SCREENSAVER:
                mainMenuWindowHide(true);
                gameMoviePlay(MOVIE_INTRO, GAME_MOVIE_PAUSE_MUSIC);
                break;
            case MAIN_MENU_OPTIONS:
                mainMenuWindowHide(true);
                doPreferences(true);
                break;
            case MAIN_MENU_CREDITS:
                mainMenuWindowHide(true);
                creditsOpen("credits.txt", -1, false);
                break;
            case MAIN_MENU_QUOTES:
                // NOTE: There is a strange cmp at 0x480C50. Both operands are
                // zero, set before the loop and do not modify afterwards. For
                // clarity this condition is omitted.
                mainMenuWindowHide(true);
                creditsOpen("quotes.txt", -1, true);
                break;
            case MAIN_MENU_EXIT:
            case -1:
                done = true;
                mainMenuWindowHide(true);
                mainMenuWindowFree();
                backgroundSoundDelete();
                break;
            case MAIN_MENU_SELFRUN:
                break;
            }
        }
    }

    // NOTE: Uninline.
    main_exit_system();

    autorunMutexClose();

    return 0;
}

// 0x480CC0
static bool falloutInit(int argc, char** argv)
{
    if (gameInitWithOptions("FALLOUT II", false, 0, 0, argc, argv) == -1) {
        return false;
    }

    return true;
}

// NOTE: Inlined.
//
// 0x480D0C
static int main_reset_system()
{
    gameReset();

    return 1;
}

// NOTE: Inlined.
//
// 0x480D18
static void main_exit_system()
{
    backgroundSoundDelete();

    gameExit();
}

// 0x480D4C
static int _main_load_new(char* mapFileName)
{
    _game_user_wants_to_quit = 0;
    _main_show_death_scene = 0;
    if (gDude == nullptr || mapFileName == nullptr) {
        _game_user_wants_to_quit = 1;
        return -1;
    }
    gDude->flags &= ~OBJECT_FLAT;
    objectShow(gDude, nullptr);
    mouseHideCursor();

    int win = windowCreate(0, 0, screenGetWidth(), screenGetHeight(), _colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win != -1) {
        windowRefresh(win);
    }

    colorPaletteLoad("color.pal");
    paletteFadeTo(_cmap);
    _map_init();
    gameMouseSetCursor(MOUSE_CURSOR_NONE);
    mouseShowCursor();
    mapLoadByName(mapFileName);

    // A new game has reached the world: its three automatic saves are written
    // once the map settles. A game opened from a save does not come through
    // here, so its saves are never written over.
    loadsave_new_game_started();

    wmMapMusicStart();
    paletteFadeTo(gPaletteWhite);
    if (win != -1) {
        windowDestroy(win);
    }
    colorPaletteLoad("color.pal");
    paletteFadeTo(_cmap);
    return 0;
}

// NOTE: Inlined.
//
// 0x480DF8
static int main_loadgame_new()
{
    _game_user_wants_to_quit = 0;
    _main_show_death_scene = 0;

    if (gDude == nullptr) {
        _game_user_wants_to_quit = 1;
        return -1;
    }

    gDude->flags &= ~OBJECT_FLAT;

    objectShow(gDude, nullptr);
    mouseHideCursor();

    _map_init();

    gameMouseSetCursor(MOUSE_CURSOR_NONE);
    mouseShowCursor();

    return 0;
}

// 0x480E34
static void main_unload_new()
{
    if (gDude != nullptr) {
        objectHide(gDude, nullptr);
    }
    _map_exit();
}

// 0x480E48
static void mainLoop()
{
    bool cursorWasHidden = cursorIsHidden();
    if (cursorWasHidden) {
        mouseShowCursor();
    }

    _main_game_paused = 0;

    scriptsEnable();

    while (_game_user_wants_to_quit == 0) {
        sharedFpsLimiter.mark();

        loadsave_play_time_tick();

        int keyCode = inputGetInput();

        // SFALL: MainLoopHook.
        sfall_gl_scr_process_main();

        gameHandleKey(keyCode, false);

        scriptsHandleRequests();

        mapHandleTransition();

        if (_main_game_paused != 0) {
            _main_game_paused = 0;
        }

        if (gDude != nullptr
            && (gDude->data.critter.combat.results & (DAM_DEAD | DAM_KNOCKED_OUT)) != 0) {
            endgameSetupDeathEnding(ENDGAME_DEATH_ENDING_REASON_DEATH);
            _main_show_death_scene = 1;
            _game_user_wants_to_quit = 2;
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    scriptsDisable();

    if (cursorWasHidden) {
        mouseHideCursor();
    }
}

// 0x48118C
static void showDeath()
{
    artCacheFlush();
    colorCycleDisable();
    gameMouseSetCursor(MOUSE_CURSOR_NONE);

    bool oldCursorIsHidden = cursorIsHidden();
    if (oldCursorIsHidden) {
        mouseShowCursor();
    }

    // The death art is 640x480, but the window must fit the actual screen:
    // on a smaller screen the centred position went negative and the blit
    // below would overrun the window buffer.
    const int screenWidth = screenGetWidth();
    const int screenHeight = screenGetHeight();
    const int deathWindowWidth = screenWidth < DEATH_WINDOW_WIDTH ? screenWidth : DEATH_WINDOW_WIDTH;
    const int deathWindowHeight = screenHeight < DEATH_WINDOW_HEIGHT ? screenHeight : DEATH_WINDOW_HEIGHT;
    if (deathWindowWidth <= 0 || deathWindowHeight <= 0) {
        if (oldCursorIsHidden) {
            mouseHideCursor();
        }
        gameMouseSetCursor(MOUSE_CURSOR_ARROW);
        colorCycleEnable();
        return;
    }
    int deathWindowX = (screenWidth - deathWindowWidth) / 2;
    int deathWindowY = (screenHeight - deathWindowHeight) / 2;
    int win = windowCreate(deathWindowX,
        deathWindowY,
        deathWindowWidth,
        deathWindowHeight,
        0,
        WINDOW_MOVE_ON_TOP);
    if (win != -1) {
        do {
            unsigned char* windowBuffer = windowGetBuffer(win);
            if (windowBuffer == nullptr) {
                break;
            }

            // DEATH.FRM
            FrmImage backgroundFrmImage;
            int fid = buildFid(OBJ_TYPE_INTERFACE, 309, 0, 0, 0);
            if (!backgroundFrmImage.lock(fid)) {
                break;
            }

            while (mouseGetEvent() != 0) {
                sharedFpsLimiter.mark();

                inputGetInput();

                renderPresent();
                sharedFpsLimiter.throttle();
            }

            keyboardReset();
            inputEventQueueReset();

            if (backgroundFrmImage.getData() != nullptr) {
                blitBufferToBuffer(backgroundFrmImage.getData(), deathWindowWidth, deathWindowHeight, DEATH_WINDOW_WIDTH, windowBuffer, deathWindowWidth);
            }
            backgroundFrmImage.unlock();

            const char* deathFileName = endgameDeathEndingGetFileName();

            if (settings.preferences.subtitles && deathFileName != nullptr) {
                char text[512];
                if (_mainDeathGrabTextFile(deathFileName, text, sizeof(text)) == 0) {
                    debugPrint("\n((ShowDeath)): %s\n", text);

                    const int lineHeight = fontGetLineHeight();
                    const int textWidth = deathWindowWidth > 80 ? (deathWindowWidth - 80 < 560 ? deathWindowWidth - 80 : 560) : 0;
                    short beginnings[WORD_WRAP_MAX_COUNT];
                    short count = 0;
                    if (lineHeight > 0 && textWidth > 0
                        && _mainDeathWordWrap(text, textWidth, beginnings, &count) == 0
                        && count > 0) {
                        // Clamp the line count and every offset to the
                        // window: a long subtitle must not blit above or
                        // below the death window buffer.
                        const int maxLines = (deathWindowHeight - 16) / lineHeight;
                        if (count > maxLines) {
                            count = (short)(maxLines > 0 ? maxLines : 0);
                        }
                        if (count > 0) {
                            int textY = deathWindowHeight - lineHeight * count - 8;
                            if (textY < 0) {
                                textY = 0;
                            }
                            const int fillX = deathWindowWidth >= 602 ? 38 : 0;
                            const int fillWidth = deathWindowWidth - fillX < 564 ? deathWindowWidth - fillX : 564;
                            const int fillHeight = lineHeight * count + 2 < deathWindowHeight - textY
                                ? lineHeight * count + 2
                                : deathWindowHeight - textY;
                            if (fillWidth > 0 && fillHeight > 0) {
                                bufferFill(windowBuffer + deathWindowWidth * textY + fillX,
                                    fillWidth, fillHeight, deathWindowWidth, 0);
                            }
                            const size_t textLength = strlen(text);
                            for (int index = 0; index < count; index++) {
                                if (beginnings[index] < 0
                                    || (size_t)beginnings[index] >= textLength) {
                                    continue;
                                }
                                unsigned char* p = windowBuffer
                                    + deathWindowWidth * (textY + index * lineHeight)
                                    + fillX + 2;
                                if (fillX + 2 < deathWindowWidth) {
                                    fontDrawText(p, text + beginnings[index], textWidth, deathWindowWidth, _colorTable[32767]);
                                }
                            }
                        }
                    }
                }
            }

            windowRefresh(win);

            colorPaletteLoad("art\\intrface\\death.pal");
            paletteFadeTo(_cmap);

            _main_death_voiceover_done.store(false);
            speechSetEndCallback(_main_death_voiceover_callback);

            unsigned int delay;
            if (deathFileName == nullptr || speechLoad(deathFileName, 10, 14, 15) == -1) {
                delay = 3000;
            } else {
                // Capped: a voiceover whose end callback never fires must
                // not hang the death screen forever.
                delay = 30000;
            }

            _gsound_speech_play_preloaded();

            // SFALL: Fix the playback of the speech sound file for the death
            // screen.
            inputBlockForTocks(100);

            unsigned int time = getTicks();
            int keyCode;
            do {
                sharedFpsLimiter.mark();

                keyCode = inputGetInput();

                renderPresent();
                sharedFpsLimiter.throttle();
            } while (keyCode == -1 && !_main_death_voiceover_done.load() && getTicksSince(time) < delay);

            speechSetEndCallback(nullptr);

            speechDelete();

            while (mouseGetEvent() != 0) {
                sharedFpsLimiter.mark();

                inputGetInput();

                renderPresent();
                sharedFpsLimiter.throttle();
            }

            if (keyCode == -1) {
                inputPauseForTocks(500);
            }

            paletteFadeTo(gPaletteBlack);
            colorPaletteLoad("color.pal");
        } while (0);
        windowDestroy(win);
    }

    if (oldCursorIsHidden) {
        mouseHideCursor();
    }

    gameMouseSetCursor(MOUSE_CURSOR_ARROW);

    colorCycleEnable();
}

// 0x4814A8
static void _main_death_voiceover_callback()
{
    _main_death_voiceover_done.store(true);
}

// Read endgame subtitle.
//
// 0x4814B4
static int _mainDeathGrabTextFile(const char* fileName, char* dest, size_t destCapacity)
{
    if (fileName == nullptr || dest == nullptr || destCapacity == 0) {
        return -1;
    }
    dest[0] = '\0';

    const char* p = strrchr(fileName, '\\');
    if (p == nullptr || p[1] == '\0') {
        return -1;
    }

    // The language is interpolated into a path: only a single plain path
    // component is accepted, anything else falls back to English rather
    // than escaping the text folder.
    const char* language = settings.system.language.c_str();
    bool languageValid = language != nullptr && language[0] != '\0';
    if (languageValid) {
        for (const char* c = language; *c != '\0'; c++) {
            const bool plain = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z')
                || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-';
            if (!plain) {
                languageValid = false;
                break;
            }
        }
    }
    if (!languageValid) {
        language = "english";
    }

    char path[COMPAT_MAX_PATH];
    int written = snprintf(path, sizeof(path), "text\\%s\\cuts\\%s%s", language, p + 1, ".TXT");
    if (written < 0 || (size_t)written >= sizeof(path)) {
        return -1;
    }

    File* stream = fileOpen(path, "rt");
    if (stream == nullptr) {
        return -1;
    }

    // Bounded copy: a subtitle file longer than the caller's buffer is
    // truncated, never overflowed.
    size_t length = 0;
    while (length + 1 < destCapacity) {
        int c = fileReadChar(stream);
        if (c == -1) {
            break;
        }

        if (c == '\n') {
            c = ' ';
        }

        dest[length++] = (char)(c & 0xFF);
    }
    dest[length] = '\0';

    fileClose(stream);

    return 0;
}

// 0x481598
static int _mainDeathWordWrap(char* text, int width, short* beginnings, short* count)
{
    if (text == nullptr || beginnings == nullptr || count == nullptr || width <= 0) {
        return -1;
    }
    *count = 0;

    while (true) {
        char* sep = strchr(text, ':');
        if (sep == nullptr) {
            break;
        }

        sep[0] = ' ';
        if (sep > text) {
            sep[-1] = ' ';
        }
    }

    if (wordWrap(text, width, beginnings, count) == -1) {
        *count = 0;
        return -1;
    }

    if (*count <= 0) {
        *count = 0;
        return -1;
    }

    // TODO: Probably wrong.
    *count -= 1;
    if (*count > WORD_WRAP_MAX_COUNT - 1) {
        *count = WORD_WRAP_MAX_COUNT - 1;
    }

    const size_t textLength = strlen(text);
    for (int index = 1; index < *count; index++) {
        if (beginnings[index] < 0 || (size_t)beginnings[index] > textLength) {
            beginnings[index] = (short)textLength;
            continue;
        }
        char* p = text + beginnings[index];
        while (p >= text && *p != ' ') {
            p--;
            beginnings[index]--;
        }

        if (p >= text && *p == ' ') {
            *p = '\0';
            beginnings[index]++;
        } else {
            // No space before this line (one long word): p walked before
            // the buffer. Write nothing and restart the line at the text.
            beginnings[index] = 0;
        }
    }

    return 0;
}

} // namespace fallout

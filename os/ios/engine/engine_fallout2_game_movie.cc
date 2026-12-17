#include "game_movie.h"

#include <stdio.h>
#include <string.h>

#include <SDL.h>

#include "color.h"
#include "cycle.h"
#include "debug.h"
#include "engine_glue.h"
#include "game.h"
#include "game_mouse.h"
#include "game_sound.h"
#include "input.h"
#include "mouse.h"
#include "movie.h"
#include "movie_effect.h"
#include "palette.h"
#include "platform_compat.h"
#include "settings.h"
#include "svga.h"
#include "text_font.h"
#include "touch.h"
#include "window_manager.h"

namespace fallout {

int gMovieCurrent = -1;

static char* gameMovieBuildSubtitlesFilePath(char* movieFilePath);

// The language setting is interpolated into art/text paths. Only a single
// plain path component is accepted; anything else (separators, "..", an
// over-long value) falls back to English instead of escaping the folder or
// truncating the path into a different file.
static const char* gameMovieLanguage()
{
    const char* language = settings.system.language.c_str();
    if (language == nullptr || language[0] == '\0' || strlen(language) > 32) {
        return ENGLISH;
    }
    for (const char* c = language; *c != '\0'; c++) {
        const bool plain = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z')
            || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-';
        if (!plain) {
            return ENGLISH;
        }
    }
    return language;
}

// 0x50352A
static const float flt_50352A = 0.032258064f;

// 0x518DA0
static const char* gMovieFileNames[MOVIE_COUNT] = {
    "iplogo.mve",
    "intro.mve",
    "elder.mve",
    "vsuit.mve",
    "afailed.mve",
    "adestroy.mve",
    "car.mve",
    "cartucci.mve",
    "timeout.mve",
    "tanker.mve",
    "enclave.mve",
    "derrick.mve",
    "artimer1.mve",
    "artimer2.mve",
    "artimer3.mve",
    "artimer4.mve",
    "credits.mve",
};

// 0x518DE4
static const char* gMoviePaletteFilePaths[MOVIE_COUNT] = {
    nullptr,
    "art\\cuts\\introsub.pal",
    "art\\cuts\\eldersub.pal",
    nullptr,
    "art\\cuts\\artmrsub.pal",
    nullptr,
    nullptr,
    nullptr,
    "art\\cuts\\artmrsub.pal",
    nullptr,
    nullptr,
    nullptr,
    "art\\cuts\\artmrsub.pal",
    "art\\cuts\\artmrsub.pal",
    "art\\cuts\\artmrsub.pal",
    "art\\cuts\\artmrsub.pal",
    "art\\cuts\\crdtssub.pal",
};

// 0x518E28
static bool gGameMovieIsPlaying = false;

// 0x518E2C
static bool gGameMovieFaded = false;

// 0x596C78
static unsigned char gGameMoviesSeen[MOVIE_COUNT];

// 0x596C89
static char gGameMovieSubtitlesFilePath[COMPAT_MAX_PATH];

// gmovie_init
// 0x44E5C0
int gameMoviesInit()
{
    int v1 = 0;
    if (backgroundSoundIsEnabled()) {
        v1 = backgroundSoundGetVolume();
    }

    movieSetVolume(v1);

    movieSetBuildSubtitleFilePathProc(gameMovieBuildSubtitlesFilePath);

    memset(gGameMoviesSeen, 0, sizeof(gGameMoviesSeen));

    gGameMovieIsPlaying = false;
    gGameMovieFaded = false;

    return 0;
}

// 0x44E60C
void gameMoviesReset()
{
    memset(gGameMoviesSeen, 0, sizeof(gGameMoviesSeen));

    gGameMovieIsPlaying = false;
    gGameMovieFaded = false;
}

// 0x44E638
int gameMoviesLoad(File* stream)
{
    if (fileRead(gGameMoviesSeen, sizeof(*gGameMoviesSeen), MOVIE_COUNT, stream) != MOVIE_COUNT) {
        return -1;
    }

    return 0;
}

// 0x44E664
int gameMoviesSave(File* stream)
{
    if (fileWrite(gGameMoviesSeen, sizeof(*gGameMoviesSeen), MOVIE_COUNT, stream) != MOVIE_COUNT) {
        return -1;
    }

    return 0;
}

// gmovie_play
// 0x44E690
int gameMoviePlay(int movie, int flags)
{
    if (movie < 0 || movie >= MOVIE_COUNT) {
        return -1;
    }

    gGameMovieIsPlaying = true;
    gMovieCurrent = -1;

    const char* movieFileName = gMovieFileNames[movie];
    debugPrint("\nPlaying movie: %s\n", movieFileName);

    const char* language = gameMovieLanguage();
    char movieFilePath[COMPAT_MAX_PATH];
    movieFilePath[0] = '\0';
    int movieFileSize = 0;
    bool movieFound = false;

    if (compat_stricmp(language, ENGLISH) != 0) {
        int written = snprintf(movieFilePath, sizeof(movieFilePath), "art\\%s\\cuts\\%s", language, gMovieFileNames[movie]);
        movieFound = written >= 0 && (size_t)written < sizeof(movieFilePath)
            && dbGetFileSize(movieFilePath, &movieFileSize) == 0;
    }

    if (!movieFound) {
        int written = snprintf(movieFilePath, sizeof(movieFilePath), "art\\cuts\\%s", gMovieFileNames[movie]);
        movieFound = written >= 0 && (size_t)written < sizeof(movieFilePath)
            && dbGetFileSize(movieFilePath, &movieFileSize) == 0;
    }

    if (!movieFound) {
        debugPrint("\ngmovie_play() - Error: Unable to open %s\n", gMovieFileNames[movie]);
        gGameMovieIsPlaying = false;
        return -1;
    }

    if ((flags & GAME_MOVIE_FADE_IN) != 0) {
        paletteFadeTo(gPaletteBlack);
        gGameMovieFaded = true;
    }

    int win = windowCreate(0,
        0,
        screenGetWidth(),
        screenGetHeight(),
        0,
        WINDOW_MODAL);
    if (win == -1) {
        if (gGameMovieFaded) {
            paletteFadeTo(_cmap);
            gGameMovieFaded = false;
        }
        gGameMovieIsPlaying = false;
        gMovieCurrent = -1;
        return -1;
    }

    gMovieCurrent = movie;

    if ((flags & GAME_MOVIE_STOP_MUSIC) != 0) {
        backgroundSoundDelete();
    } else if ((flags & GAME_MOVIE_PAUSE_MUSIC) != 0) {
        backgroundSoundPause();
    }

    windowRefresh(win);

    bool subtitlesEnabled = settings.preferences.subtitles;
    int v1 = 4;
    if (subtitlesEnabled) {
        char* subtitlesFilePath = gameMovieBuildSubtitlesFilePath(movieFilePath);

        int subtitlesFileSize;
        if (dbGetFileSize(subtitlesFilePath, &subtitlesFileSize) == 0) {
            v1 = 12;
        } else {
            subtitlesEnabled = false;
        }
    }

    movieSetFlags(v1);

    int oldTextColor = 0;
    int oldFont = 0;
    if (subtitlesEnabled) {
        const char* subtitlesPaletteFilePath;
        if (gMoviePaletteFilePaths[movie] != nullptr) {
            subtitlesPaletteFilePath = gMoviePaletteFilePaths[movie];
        } else {
            subtitlesPaletteFilePath = "art\\cuts\\subtitle.pal";
        }

        colorPaletteLoad(subtitlesPaletteFilePath);

        oldTextColor = windowGetTextColor();
        windowSetTextColor(1.0, 1.0, 1.0);

        oldFont = fontGetCurrent();
        windowSetFont(101);
    }

    // Cursor save/restore is symmetric: whatever visibility the movie was
    // entered with is the visibility it is left with.
    const bool cursorWasHidden = cursorIsHidden();

    // Drain everything that was already queued (the tap/key/gesture that
    // launched the movie) so it cannot skip the first frame. Bounded, so a
    // stuck queue cannot hang here.
    for (int drained = 0; drained < 256 && mouseGetEvent() != 0; drained++) {
        _mouse_info();
    }
    for (int drained = 0; drained < 256 && inputGetInput() != -1; drained++) {
    }
    {
        Gesture gesture;
        for (int drained = 0; drained < 256 && touch_get_gesture(&gesture); drained++) {
        }
    }

    gameMouseSetCursor(MOUSE_CURSOR_NONE);
    mouseHideCursor();
    colorCycleDisable();

    movieEffectsLoad(movieFilePath);

    _zero_vid_mem();
    const bool movieStarted = _movieRun(win, movieFilePath) == 0 && _moviePlaying() != 0;

    // Skip grace period, mirroring Fallout 1: input in the first 300 ms is
    // drained and ignored, so the launching tap cannot skip the movie. The
    // wait also yields instead of busy-polling.
    const Uint32 movieStartTicks = SDL_GetTicks();
    int v11 = 0;
    int buttons = 0;
    while (movieStarted && _moviePlaying() && !_game_user_wants_to_quit) {
        const bool inGrace = SDL_GetTicks() - movieStartTicks < 300;

        const int keyCode = inputGetInput();
        if (!inGrace && keyCode != -1) {
            break;
        }

        Gesture gesture;
        if (touch_get_gesture(&gesture) && !inGrace && gesture.state == kEnded) {
            break;
        }

        int x;
        int y;
        _mouse_get_raw_state(&x, &y, &buttons);
        if (!inGrace) {
            v11 |= buttons;
            // A press followed by its release skips, as before.
            if (((v11 & 1) != 0 || (v11 & 2) != 0)
                && (buttons & 1) == 0 && (buttons & 2) == 0) {
                break;
            }
        }

        SDL_Delay(5);
    }

    _movieStop();
    _moviefx_stop();
    _movieUpdate();
    paletteSetEntries(gPaletteBlack);

    // Only a movie that actually started counts as seen.
    if (movieStarted) {
        gGameMoviesSeen[movie] = 1;
    }

    colorCycleEnable();

    gameMouseSetCursor(MOUSE_CURSOR_ARROW);

    if (cursorWasHidden) {
        mouseHideCursor();
    } else {
        mouseShowCursor();
    }

    if (subtitlesEnabled) {
        colorPaletteLoad("color.pal");

        windowSetFont(oldFont);

        float r = (float)((Color2RGB(oldTextColor) & 0x7C00) >> 10) * flt_50352A;
        float g = (float)((Color2RGB(oldTextColor) & 0x3E0) >> 5) * flt_50352A;
        float b = (float)(Color2RGB(oldTextColor) & 0x1F) * flt_50352A;
        windowSetTextColor(r, g, b);
    }

    windowDestroy(win);

    // CE: Destroying a window redraws only content it was covering (centered
    // 640x480). This leads to everything outside this rect to remain black.
    windowRefreshAll(&_scr_size);

    if ((flags & GAME_MOVIE_PAUSE_MUSIC) != 0) {
        backgroundSoundResume();
    }

    if ((flags & GAME_MOVIE_FADE_OUT) != 0) {
        if (!subtitlesEnabled) {
            colorPaletteLoad("color.pal");
        }

        paletteFadeTo(_cmap);
        gGameMovieFaded = false;
    }

    gGameMovieIsPlaying = false;
    gMovieCurrent = -1;

    // The overlay is not refreshed while the engine is busy, so the skip button
    // belongs off the screen before the loading screen that usually follows a
    // movie draws.
    fallout_engine_refresh_controls_now();

    return 0;
}

// 0x44EAE4
void gameMovieFadeOut()
{
    if (gGameMovieFaded) {
        paletteFadeTo(_cmap);
        gGameMovieFaded = false;
    }
}

// 0x44EB04
bool gameMovieIsSeen(int movie)
{
    if (movie < 0 || movie >= MOVIE_COUNT) {
        return false;
    }
    return gGameMoviesSeen[movie] == 1;
}

// 0x44EB14
bool gameMovieIsPlaying()
{
    return gGameMovieIsPlaying;
}

// 0x44EB1C
static char* gameMovieBuildSubtitlesFilePath(char* movieFilePath)
{
    gGameMovieSubtitlesFilePath[0] = '\0';
    if (movieFilePath == nullptr || movieFilePath[0] == '\0') {
        return gGameMovieSubtitlesFilePath;
    }

    const char* path = movieFilePath;

    const char* separator = strrchr(path, '\\');
    if (separator != nullptr) {
        path = separator + 1;
    }
    if (path[0] == '\0') {
        return gGameMovieSubtitlesFilePath;
    }

    int written = snprintf(gGameMovieSubtitlesFilePath, sizeof(gGameMovieSubtitlesFilePath),
        "text\\%s\\cuts\\%s", gameMovieLanguage(), path);
    if (written < 0 || (size_t)written >= sizeof(gGameMovieSubtitlesFilePath)) {
        gGameMovieSubtitlesFilePath[0] = '\0';
        return gGameMovieSubtitlesFilePath;
    }

    // Strip the extension only if the dot is in the final component, and
    // append the subtitle extension with a bounded write: no null strrchr
    // dereference and no write past the buffer on a truncated path.
    char* component = strrchr(gGameMovieSubtitlesFilePath, '\\');
    component = component != nullptr ? component + 1 : gGameMovieSubtitlesFilePath;
    char* pch = strrchr(component, '.');
    if (pch != nullptr && pch != component) {
        *pch = '\0';
    }

    const size_t length = strlen(gGameMovieSubtitlesFilePath);
    written = snprintf(gGameMovieSubtitlesFilePath + length,
        sizeof(gGameMovieSubtitlesFilePath) - length, ".SVE");
    if (written < 0 || (size_t)written >= sizeof(gGameMovieSubtitlesFilePath) - length) {
        gGameMovieSubtitlesFilePath[0] = '\0';
    }

    return gGameMovieSubtitlesFilePath;
}

} // namespace fallout

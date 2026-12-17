#include "int/movie.h"

#include <string.h>

#include <SDL.h>

#include "game/gconfig.h"
#include "game/moviefx.h"
#include "int/memdbg.h"
#include "int/movie_subtitles.h"
#include "int/sound.h"
#include "int/window.h"
#include "movie_lib.h"
#include "platform_compat.h"
#include "plib/color/color.h"
#include "plib/db/db.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"
#include "plib/gnw/winmain.h"

namespace fallout {

typedef void(MovieCallback)();
typedef int(MovieBlitFunc)(int win, unsigned char* data, int width, int height, int pitch);

typedef struct MovieSubtitleListNode {
    int num;
    char* text;
    struct MovieSubtitleListNode* next;
} MovieSubtitleListNode;

static void* movieMalloc(size_t size);
static void movieFree(void* ptr);
static bool movieRead(int fileHandle, void* buf, int count);
static void movie_MVE_ShowFrame(SDL_Surface* a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9);
static void movieScaleFrame(unsigned char* dest, int destWidth, int destHeight, int destPitch, const unsigned char* src, int srcWidth, int srcHeight, int srcPitch);
static void movieShowFrame(SDL_Surface* a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9);
static int movieScaleSubRect(int win, unsigned char* data, int width, int height, int pitch);
static int movieScaleWindowAlpha(int win, unsigned char* data, int width, int height, int pitch);
static int movieScaleSubRectAlpha(int win, unsigned char* data, int width, int height, int pitch);
static int blitAlpha(int win, unsigned char* data, int width, int height, int pitch);
static int movieScaleWindow(int win, unsigned char* data, int width, int height, int pitch);
static int blitNormal(int win, unsigned char* data, int width, int height, int pitch);
static void movieSetPalette(unsigned char* palette, int start, int end);
static int noop();
static void cleanupMovie(int a1);
static void cleanupLast();
static DB_FILE* openFile(char* filePath);
static void openSubtitle(char* filePath);
static void doSubtitle();
static int movieStart(int win, char* filePath, int (*a3)());
static bool localMovieCallback();
static int stepMovie();

// 0x505B30
static int GNWWin = -1;

// 0x505B34
static int subtitleFont = -1;

// 0x505B38
static MovieBlitFunc* showFrameFuncs[2][2][2] = {
    {
        {
            blitNormal,
            blitNormal,
        },
        {
            movieScaleWindow,
            movieScaleSubRect,
        },
    },
    {
        {
            blitAlpha,
            blitAlpha,
        },
        {
            movieScaleSubRectAlpha,
            movieScaleWindowAlpha,
        },
    },
};

// 0x505B58
static MoviePaletteFunc* paletteFunc = setSystemPaletteEntries;

// 0x505B5C
static int subtitleR = 31;

// 0x505B60
static int subtitleG = 31;

// 0x505B64
static int subtitleB = 31;

// 0x637370
static Rect winRect;

// 0x637380
static Rect movieRect;

// 0x637390
static MovieCallback* movieCallback;

// 0x6373A0
static MovieEndFunc* endMovieFunc;

// 0x637394
static MovieUpdateCallbackProc* updateCallbackFunc;

// 0x6373C0
static MovieFailedOpenFunc* failedOpenFunc;

// 0x6373D4
static MovieSubtitleFunc* subtitleFilenameFunc;

// 0x6373DC
static MovieStartFunc* startMovieFunc;

// 0x6373E4
static int subtitleW;

// 0x637398
static int lastMovieBH;

// 0x63739C
static int lastMovieBW;

// 0x6373A4
static int lastMovieSX;

// 0x6373A8
static int lastMovieSY;

// 0x6373AC
static int movieScaleFlag;

// 0x6373B0
static MoviePreDrawFunc* preDrawFunc;

// 0x6373B4
static int lastMovieH;

// 0x6373B8
static int lastMovieW;

// 0x6373F0
static int lastMovieX;

// 0x6373BC
static int lastMovieY;

// 0x6373F4
static MovieSubtitleListNode* subtitleList;

// 0x6373C4
static unsigned int movieFlags;

// 0x6373C8
static int movieAlphaFlag;

// 0x6373CC
static bool movieSubRectFlag;

// 0x6373F8
static int movieH;

// 0x6373FC
static int movieOffset;

// 0x6373D0
static MovieCaptureFrameProc* movieCaptureFrameFunc;

// 0x637410
static unsigned char* lastMovieBuffer;

// 0x637414
static int movieW;

// 0x6373D8
static MovieFrameGrabProc* movieFrameGrabFunc;

// 0x637420
static int subtitleH;

// 0x6373E0
static int running;

// 0x6373E8
static DB_FILE* handle;

// 0x6373EC
static unsigned char* alphaWindowBuf;

// 0x637400
static int movieX;

// 0x637404
static int movieY;

// 0x63740C
static DB_FILE* alphaHandle;

// 0x637418
static unsigned char* alphaBuf;
static unsigned long alphaBufSize;

static SDL_Surface* gMovieSdlSurface = NULL;

static bool movieFitted = false;

// 0x4783F0
void movieSetPreDrawFunc(MoviePreDrawFunc* func)
{
    preDrawFunc = func;
}

// 0x4783F8
void movieSetFailedOpenFunc(MovieFailedOpenFunc* func)
{
    failedOpenFunc = func;
}

// 0x478400
void movieSetFunc(MovieStartFunc* startFunc, MovieEndFunc* endFunc)
{
    startMovieFunc = startFunc;
    endMovieFunc = endFunc;
}

// 0x47840C
static void* movieMalloc(size_t size)
{
    if (size == 0) size = 1;
    if (size > 256u * 1024 * 1024) return NULL;
    return mymalloc(size, __FILE__, __LINE__);
}

// 0x478424
static void movieFree(void* ptr)
{
    myfree(ptr, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 213
}

// 0x47843C
static bool movieRead(void* handle, void* buf, int count)
{
    if (handle == NULL || buf == NULL || count < 0) return false;
    if (count == 0) return true;
    return db_fread(buf, 1, count, reinterpret_cast<DB_FILE*>(handle)) == (size_t)count;
}

static void movieScaleFrame(unsigned char* dest, int destWidth, int destHeight, int destPitch, const unsigned char* src, int srcWidth, int srcHeight, int srcPitch)
{
    if (dest == NULL || src == NULL || destWidth <= 0 || destHeight <= 0
        || srcWidth <= 0 || srcHeight <= 0
        || destWidth > 16384 || destHeight > 16384 || srcWidth > 16384 || srcHeight > 16384
        || destPitch < destWidth || srcPitch < srcWidth) {
        return;
    }
    for (int y = 0; y < destHeight; y++) {
        const unsigned char* srcRow = src + (size_t)((long long)y * srcHeight / destHeight) * srcPitch;
        unsigned char* destRow = dest + (size_t)y * destPitch;
        for (int x = 0; x < destWidth; x++) {
            destRow[x] = srcRow[(long long)x * srcWidth / destWidth];
        }
    }
}

// 0x478464
static void movie_MVE_ShowFrame(SDL_Surface* surface, int srcWidth, int srcHeight, int srcX, int srcY, int destWidth, int destHeight, int a8, int a9)
{
    // The screen surfaces are rebuilt when the window changes size, and on iOS
    // that can land between two movie frames. A frame with nothing to draw into
    // is dropped rather than blitted through a NULL surface.
    if (surface == NULL || gSdlSurface == NULL || gSdlTextureSurface == NULL
        || surface->pixels == NULL || gSdlSurface->pixels == NULL
        || srcWidth <= 0 || srcHeight <= 0 || srcWidth > 16384 || srcHeight > 16384
        || srcX < 0 || srcY < 0 || srcX + srcWidth > surface->w
        || srcY + srcHeight > surface->h || surface->pitch < srcWidth) {
        return;
    }

    SDL_Rect srcRect;
    srcRect.x = srcX;
    srcRect.y = srcY;
    srcRect.w = srcWidth;
    srcRect.h = srcHeight;

    const int winWidth = winRect.lrx - winRect.ulx + 1;
    const int winHeight = winRect.lry - winRect.uly + 1;
    if (winWidth <= 0 || winHeight <= 0 || winWidth > 16384 || winHeight > 16384) {
        return;
    }

    SDL_Rect destRect;

    // MVE frames are 640x480. Scale them to the largest 4:3 rectangle that
    // fits the window instead of leaving them at native size in the middle.
    // This keeps faces proportioned and leaves black bars only on the sides
    // or top/bottom where the screen is wider or taller than the video.
    const bool scaleToWindow = !movieScaleFlag
        && !movieSubRectFlag
        && (movieFlags & MOVIE_EXTENDED_FLAG_0x08) != 0
        && srcWidth > 0
        && srcHeight > 0;

    movieFitted = false;

    if (scaleToWindow) {
        const int margin = (movieFlags & MOVIE_EXTENDED_FLAG_0x10) != 0 ? subtitleH : 0;
        int fitHeight = winHeight - margin;
        if (fitHeight < 1) {
            fitHeight = winHeight;
        }

        int drawWidth = winWidth;
        int drawHeight = winWidth * srcHeight / srcWidth;
        if (drawHeight > fitHeight) {
            drawHeight = fitHeight;
            drawWidth = fitHeight * srcWidth / srcHeight;
        }

        destRect.x = (winWidth - drawWidth) / 2;
        destRect.y = (fitHeight - drawHeight) / 2;
        destRect.w = drawWidth;
        destRect.h = drawHeight;
        movieFitted = margin > 0;
    } else if (movieScaleFlag) {
        if ((movieFlags & MOVIE_EXTENDED_FLAG_0x08) != 0) {
            destRect.y = (winHeight - destHeight) / 2;
            destRect.x = (winWidth - 4 * srcWidth / 3) / 2;
        } else {
            destRect.y = movieY + winRect.uly;
            destRect.x = winRect.ulx + movieX;
        }

        destRect.w = 4 * srcWidth / 3;
        destRect.h = destHeight;
    } else {
        if ((movieFlags & MOVIE_EXTENDED_FLAG_0x08) != 0) {
            destRect.y = (winHeight - destHeight) / 2;
            destRect.x = (winWidth - destWidth) / 2;
        } else {
            destRect.y = movieY + winRect.uly;
            destRect.x = winRect.ulx + movieX;
        }
        destRect.w = destWidth;
        destRect.h = destHeight;
    }

    lastMovieSX = srcX;
    lastMovieSY = srcY;
    lastMovieX = destRect.x;
    lastMovieY = destRect.y;
    lastMovieBH = srcHeight;
    lastMovieW = destRect.w;
    gMovieSdlSurface = surface;
    lastMovieBW = srcWidth;
    lastMovieH = destRect.h;

    destRect.x += winRect.ulx;
    destRect.y += winRect.uly;

    // One line per run, so a log that stops during a cutscene says what the
    // first frame was asked to draw and what it had to draw into.
    static bool loggedFirstFrame = false;
    if (!loggedFirstFrame) {
        loggedFirstFrame = true;
        debug_printf("[movie] frame %dx%d at %d,%d into %dx%d, screen %dx%d\n",
            srcWidth,
            srcHeight,
            destRect.x,
            destRect.y,
            destRect.w,
            destRect.h,
            gSdlSurface->w,
            gSdlSurface->h);
    }

    if (movieCaptureFrameFunc != NULL) {
        if (SDL_LockSurface(surface) == 0) {
            movieCaptureFrameFunc(static_cast<unsigned char*>(surface->pixels),
                srcWidth,
                srcHeight,
                surface->pitch,
                destRect.x,
                destRect.y,
                destRect.w,
                destRect.h);
            SDL_UnlockSurface(surface);
        }
    }

    const bool indexedFrames = surface->format->BitsPerPixel == 8
        && surface->format->palette != NULL
        && gSdlSurface->format->BitsPerPixel == 8
        && gSdlSurface->format->palette != NULL;

    const bool needsScale = destRect.w != srcRect.w || destRect.h != srcRect.h;

    const bool destInBounds = destRect.x >= 0 && destRect.y >= 0
        && destRect.w > 0 && destRect.h > 0
        && destRect.x + destRect.w <= gSdlSurface->w
        && destRect.y + destRect.h <= gSdlSurface->h
        && gSdlSurface->pitch >= gSdlSurface->w;
    if (destRect.w <= 0 || destRect.h <= 0) {
        return;
    }
    if (scaleToWindow && indexedFrames && needsScale && destInBounds) {
        // Scale indexed pixels ourselves. SDL_BlitScaled leaves some 8-bit
        // movie frames blank, and the engine's drawScaled helper has a broken
        // upscaling path (it can repeat the first source pixel across a row).
        if (SDL_LockSurface(gSdlSurface) == 0) {
            movieScaleFrame(static_cast<unsigned char*>(gSdlSurface->pixels) + gSdlSurface->pitch * destRect.y + destRect.x,
                destRect.w,
                destRect.h,
                gSdlSurface->pitch,
                static_cast<unsigned char*>(surface->pixels) + surface->pitch * srcRect.y + srcRect.x,
                srcRect.w,
                srcRect.h,
                surface->pitch);
            SDL_UnlockSurface(gSdlSurface);
        } else {
            SDL_BlitScaled(surface, &srcRect, gSdlSurface, &destRect);
        }
    } else if (scaleToWindow && needsScale) {
        // Partially off-screen: SDL clips, the manual scaler does not.
        SDL_BlitScaled(surface, &srcRect, gSdlSurface, &destRect);
    } else {
        SDL_BlitSurface(surface, &srcRect, gSdlSurface, &destRect);
    }
    SDL_BlitSurface(gSdlSurface, NULL, gSdlTextureSurface, NULL);
    renderPresent();
}

// 0x478710
static void movieShowFrame(SDL_Surface* a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9)
{
    if (GNWWin == -1 || a1 == NULL || a1->pixels == NULL
        || a2 <= 0 || a3 <= 0 || a2 > 16384 || a3 > 16384 || a1->pitch < a2) {
        return;
    }
    lastMovieBW = a2;
    gMovieSdlSurface = a1;
    lastMovieBH = a3;
    lastMovieW = a6;
    lastMovieH = a7;
    lastMovieX = a4;
    lastMovieY = a5;
    lastMovieSX = a4;
    lastMovieSY = a5;

    if (SDL_LockSurface(a1) != 0) {
        return;
    }

    if (movieCaptureFrameFunc != NULL) {
        movieCaptureFrameFunc(static_cast<unsigned char*>(a1->pixels), a2, a3, a1->pitch, movieRect.ulx, movieRect.uly, a6, a7);
    }

    if (movieFrameGrabFunc != NULL) {
        movieFrameGrabFunc(static_cast<unsigned char*>(a1->pixels), a2, a3, a1->pitch);
    } else {
        MovieBlitFunc* func = showFrameFuncs[movieAlphaFlag ? 1 : 0][movieScaleFlag ? 1 : 0][movieSubRectFlag ? 1 : 0];
        if (func(GNWWin, static_cast<unsigned char*>(a1->pixels), a2, a3, a1->pitch) != 0) {
            if (preDrawFunc != NULL) {
                preDrawFunc(GNWWin, &movieRect);
            }

            win_draw_rect(GNWWin, &movieRect);
        }
    }

    SDL_UnlockSurface(a1);
}

// 0x4788A8
void movieSetFrameGrabFunc(MovieFrameGrabProc* func)
{
    movieFrameGrabFunc = func;
}

// 0x4788B0
void movieSetCaptureFrameFunc(MovieCaptureFrameProc* func)
{
    movieCaptureFrameFunc = func;
}

// 0x478978
static int movieScaleSubRect(int win, unsigned char* data, int width, int height, int pitch)
{
    int windowWidth = win_width(win);
    int windowHeight = win_height(win);
    if (data == NULL || width <= 0 || height <= 0 || pitch < width
        || windowWidth <= 0 || windowHeight <= 0 || win_get_buf(win) == NULL
        || movieX < 0 || movieY < 0 || movieX >= windowWidth || movieY >= windowHeight
        || height > windowHeight - movieY || height > movieH) {
        movieFlags |= 0x01;
        return 0;
    }
    unsigned char* windowBuffer = win_get_buf(win) + windowWidth * movieY + movieX;
    if ((long long)width * 4 / 3 > movieW || (long long)width * 4 / 3 > windowWidth - movieX) {
        movieFlags |= 0x01;
        return 0;
    }

    int v1 = width / 3;
    for (int y = 0; y < height; y++) {
        int x;
        for (x = 0; x < v1; x++) {
            unsigned int value = data[0];
            value |= data[1] << 8;
            value |= data[2] << 16;
            value |= data[2] << 24;

            *(unsigned int*)windowBuffer = value;

            windowBuffer += 4;
            data += 3;
        }

        for (x = x * 3; x < width; x++) {
            *windowBuffer++ = *data++;
        }

        data += pitch - width;
        windowBuffer += windowWidth - movieW;
    }

    return 1;
}

// 0x478A84
static int movieScaleWindowAlpha(int win, unsigned char* data, int width, int height, int pitch)
{
    movieFlags |= 1;
    return 0;
}

// 0x478A84
static int movieScaleSubRectAlpha(int win, unsigned char* data, int width, int height, int pitch)
{
    movieFlags |= 1;
    return 0;
}

// 0x478A90
static int blitAlpha(int win, unsigned char* data, int width, int height, int pitch)
{
    int windowWidth = win_width(win);
    int windowHeight = win_height(win);
    unsigned char* windowBuffer = win_get_buf(win);
    if (data == NULL || alphaWindowBuf == NULL || alphaBuf == NULL || windowBuffer == NULL
        || width <= 0 || height <= 0 || pitch < width
        || movieX < 0 || movieY < 0 || movieX >= windowWidth || movieY >= windowHeight) {
        return 0;
    }
    if (width > movieW) width = movieW;
    if (height > movieH) height = movieH;
    if (width > windowWidth - movieX) width = windowWidth - movieX;
    if (height > windowHeight - movieY) height = windowHeight - movieY;
    if (width <= 0 || height <= 0) return 0;
    alphaBltBuf(data, width, height, pitch, alphaWindowBuf, alphaBuf, windowBuffer + windowWidth * movieY + movieX, windowWidth);
    return 1;
}

// 0x478AE4
static int movieScaleWindow(int win, unsigned char* data, int width, int height, int pitch)
{
    int windowWidth = win_width(win);
    int windowHeight = win_height(win);
    if (data == NULL || width <= 0 || height <= 0 || pitch < width
        || windowWidth <= 0 || height > windowHeight || win_get_buf(win) == NULL) {
        movieFlags |= 1;
        return 0;
    }
    if (width != 3 * windowWidth / 4) {
        movieFlags |= 1;
        return 0;
    }

    unsigned char* windowBuffer = win_get_buf(win);
    for (int y = 0; y < height; y++) {
        int scaledWidth = width / 3;
        for (int x = 0; x < scaledWidth; x++) {
            unsigned int value = data[0];
            value |= data[1] << 8;
            value |= data[2] << 16;
            value |= data[3] << 24;

            *(unsigned int*)windowBuffer = value;

            windowBuffer += 4;
            data += 3;
        }
        data += pitch - width;
    }

    return 1;
}

// 0x478B94
static int blitNormal(int win, unsigned char* data, int width, int height, int pitch)
{
    int windowWidth = win_width(win);
    int windowHeight = win_height(win);
    unsigned char* windowBuffer = win_get_buf(win);
    if (data == NULL || windowBuffer == NULL || width <= 0 || height <= 0 || pitch < width
        || movieX < 0 || movieY < 0 || movieX >= windowWidth || movieY >= windowHeight) {
        return 0;
    }
    int destWidth = movieW;
    int destHeight = movieH;
    if (destWidth > windowWidth - movieX) destWidth = windowWidth - movieX;
    if (destHeight > windowHeight - movieY) destHeight = windowHeight - movieY;
    if (destWidth <= 0 || destHeight <= 0) return 0;
    drawScaled(windowBuffer + windowWidth * movieY + movieX, destWidth, destHeight, windowWidth, data, width, height, pitch);
    return 1;
}

// 0x478BEC
static void movieSetPalette(unsigned char* palette, int start, int end)
{
    if (palette == NULL || paletteFunc == NULL || end <= 0) {
        return;
    }
    if (start < 0) start = 0;
    if (start > 255) return;
    if (end > 256 - start) end = 256 - start;
    paletteFunc(palette + start * 3, start, end + start - 1);
}

// 0x478C18
static int noop()
{
    return 0;
}

// 0x478C1C
void initMovie()
{
    movieLibSetMemoryProcs(movieMalloc, movieFree);
    movieLibSetPaletteEntriesProc(movieSetPalette);
    _MVE_sfSVGA(640, 480, 480, 0, 0, 0, 0, 0, 0);
    movieLibSetReadProc(movieRead);
}

// 0x478CA8
static void cleanupMovie(int a1)
{
    if (!running) {
        return;
    }

    if (endMovieFunc != NULL) {
        endMovieFunc(GNWWin, movieX, movieY, movieW, movieH);
    }

    int frame;
    int dropped;
    _MVE_rmFrameCounts(&frame, &dropped);
    debug_printf("Frames %d, dropped %d\n", frame, dropped);

    if (lastMovieBuffer != NULL) {
        myfree(lastMovieBuffer, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 787
        lastMovieBuffer = NULL;
    }

    if (gMovieSdlSurface != NULL) {
        if (lastMovieBW > 0 && lastMovieBH > 0 && lastMovieBW <= 16384 && lastMovieBH <= 16384
            && lastMovieSX >= 0 && lastMovieSY >= 0
            && lastMovieSX + lastMovieBW <= gMovieSdlSurface->w
            && lastMovieSY + lastMovieBH <= gMovieSdlSurface->h
            && SDL_LockSurface(gMovieSdlSurface) == 0) {
            lastMovieBuffer = (unsigned char*)mymalloc((size_t)lastMovieBH * lastMovieBW, __FILE__, __LINE__);
            // NOTE: X/Y were transposed in the source offset.
            buf_to_buf((unsigned char*)gMovieSdlSurface->pixels + gMovieSdlSurface->pitch * lastMovieSY + lastMovieSX, lastMovieBW, lastMovieBH, gMovieSdlSurface->pitch, lastMovieBuffer, lastMovieBW);
            SDL_UnlockSurface(gMovieSdlSurface);
        } else {
            debug_printf("Couldn't lock movie surface\n");
        }

        gMovieSdlSurface = NULL;
    }

    if (a1) {
        _MVE_rmEndMovie();
    }

    _MVE_ReleaseMem();

    if (handle != NULL) {
        db_fclose(handle);
        handle = NULL;
    }
    if (alphaWindowBuf != NULL && GNWWin != -1 && win_get_buf(GNWWin) != NULL
        && movieX >= 0 && movieY >= 0 && movieW > 0 && movieH > 0
        && movieX + movieW <= win_width(GNWWin)
        && movieY + movieH <= win_height(GNWWin)) {
        buf_to_buf(alphaWindowBuf, movieW, movieH, movieW, win_get_buf(GNWWin) + movieY * win_width(GNWWin) + movieX, win_width(GNWWin));
        win_draw_rect(GNWWin, &movieRect);
    }

    if (alphaHandle != NULL) {
        db_fclose(alphaHandle);
        alphaHandle = NULL;
    }

    if (alphaBuf != NULL) {
        myfree(alphaBuf, __FILE__, __LINE__);
        alphaBuf = NULL;
        alphaBufSize = 0;
    }

    if (alphaWindowBuf != NULL) {
        myfree(alphaWindowBuf, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 845
        alphaWindowBuf = NULL;
    }

    while (subtitleList != NULL) {
        MovieSubtitleListNode* next = subtitleList->next;
        myfree(subtitleList->text, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 851
        myfree(subtitleList, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 852
        subtitleList = next;
    }

    running = 0;
    movieSubRectFlag = 0;
    movieScaleFlag = 0;
    movieAlphaFlag = 0;
    movieFlags = 0;
    movieFitted = false;
    GNWWin = -1;
}

// 0x478F2C
void movieClose()
{
    cleanupMovie(1);

    if (lastMovieBuffer) {
        myfree(lastMovieBuffer, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 869
        lastMovieBuffer = NULL;
    }
}

// 0x478F60
void movieStop()
{
    if (running) {
        movieFlags |= MOVIE_EXTENDED_FLAG_0x02;
    }
}

// 0x478F74
int movieSetFlags(int flags)
{
    if ((flags & MOVIE_FLAG_0x04) != 0) {
        movieFlags |= MOVIE_EXTENDED_FLAG_0x04 | MOVIE_EXTENDED_FLAG_0x08;
    } else {
        movieFlags &= ~MOVIE_EXTENDED_FLAG_0x08;
        if ((flags & MOVIE_FLAG_0x02) != 0) {
            movieFlags |= MOVIE_EXTENDED_FLAG_0x04;
        } else {
            movieFlags &= ~MOVIE_EXTENDED_FLAG_0x04;
        }
    }

    if ((flags & MOVIE_FLAG_0x01) != 0) {
        movieScaleFlag = 1;

        if ((movieFlags & MOVIE_EXTENDED_FLAG_0x04) != 0) {
            _sub_4F4BB(3);
        }
    } else {
        movieScaleFlag = 0;

        if ((movieFlags & MOVIE_EXTENDED_FLAG_0x04) != 0) {
            _sub_4F4BB(4);
        } else {
            movieFlags &= ~MOVIE_EXTENDED_FLAG_0x08;
        }
    }

    if ((flags & MOVIE_FLAG_0x08) != 0) {
        movieFlags |= MOVIE_EXTENDED_FLAG_0x10;
    } else {
        movieFlags &= ~MOVIE_EXTENDED_FLAG_0x10;
    }

    return 0;
}

// 0x47901C
void movieSetSubtitleFont(int font)
{
    subtitleFont = (font < -1 || font > 10000) ? -1 : font;
}

// 0x479024
void movieSetSubtitleColor(float r, float g, float b)
{
    subtitleR = !(r >= 0.0f) ? 0 : (r > 1.0f ? 31 : (int)(r * 31.0f));
    subtitleG = !(g >= 0.0f) ? 0 : (g > 1.0f ? 31 : (int)(g * 31.0f));
    subtitleB = !(b >= 0.0f) ? 0 : (b > 1.0f ? 31 : (int)(b * 31.0f));
}

// 0x479060
void movieSetPaletteFunc(MoviePaletteFunc* func)
{
    paletteFunc = func != NULL ? func : setSystemPaletteEntries;
}

// 0x479078
void movieSetCallback(MovieUpdateCallbackProc* func)
{
    updateCallbackFunc = func;
}

// 0x4790EC
static void cleanupLast()
{
    if (lastMovieBuffer != NULL) {
        myfree(lastMovieBuffer, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 981
        lastMovieBuffer = NULL;
    }

    gMovieSdlSurface = NULL;
}

// 0x479120
static DB_FILE* openFile(char* filePath)
{
    if (filePath == NULL || filePath[0] == '\0') {
        return NULL;
    }
    handle = db_fopen(filePath, "rb");
    if (handle == NULL) {
        if (failedOpenFunc == NULL) {
            debug_printf("Couldn't find movie file %s\n", filePath);
            return 0;
        }

        for (int attempt = 0; handle == NULL && attempt < 1000
             && failedOpenFunc(filePath) != 0; attempt++) {
            handle = db_fopen(filePath, "rb");
        }
    }
    return handle;
}

// 0x479184
static void openSubtitle(char* filePath)
{
    if (filePath == NULL || GNWWin == -1) {
        movieFlags &= ~MOVIE_EXTENDED_FLAG_0x10;
        return;
    }
    subtitleW = win_width(GNWWin);
    subtitleH = text_height() + 4;

    if (subtitleFilenameFunc != NULL) {
        filePath = subtitleFilenameFunc(filePath);
    }

    if (filePath == NULL || strlen(filePath) >= COMPAT_MAX_PATH) {
        movieFlags &= ~MOVIE_EXTENDED_FLAG_0x10;
        return;
    }
    char path[COMPAT_MAX_PATH];
    strcpy(path, filePath);

    debug_printf("Opening subtitle file %s\n", path);
    DB_FILE* stream = db_fopen(path, "r");
    if (stream == NULL) {
        debug_printf("Couldn't open subtitle file %s\n", path);
        movieFlags &= ~MOVIE_EXTENDED_FLAG_0x10;
        return;
    }

    MovieSubtitleListNode* prev = NULL;
    int subtitleCount = 0;
    while (!db_feof(stream)) {
        char string[260];
        string[0] = '\0';
        db_fgets(string, 259, stream);
        if (*string == '\0') {
            break;
        }

        if (subtitleCount >= 100000) break;
        MovieSubtitleListNode* subtitle = (MovieSubtitleListNode*)mymalloc(sizeof(*subtitle), __FILE__, __LINE__);
        subtitle->next = NULL;
        subtitle->text = NULL;
        subtitle->num = 0;

        char* pch;

        pch = strchr(string, '\n');
        if (pch != NULL) {
            *pch = '\0';
        }

        pch = strchr(string, '\r');
        if (pch != NULL) {
            *pch = '\0';
        }

        pch = strchr(string, ':');
        if (pch != NULL) {
            *pch = '\0';
            subtitle->num = atoi(string);
            subtitle->text = mystrdup(pch + 1, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 1058

            if (prev != NULL) {
                prev->next = subtitle;
            } else {
                subtitleList = subtitle;
            }

            prev = subtitle;
            subtitleCount++;
        } else {
            debug_printf("subtitle: couldn't parse %s\n", string);
            myfree(subtitle, __FILE__, __LINE__);
        }
    }

    db_fclose(stream);

    debug_printf("Read %d subtitles\n", subtitleCount);
}

// 0x479360
static void doSubtitle()
{
    if (subtitleList == NULL) {
        return;
    }

    if ((movieFlags & MOVIE_EXTENDED_FLAG_0x10) == 0) {
        return;
    }

    // The row goes on the window's own last lines rather than below wherever
    // the movie was fitted: measured against the window it cannot leave the
    // surface in any window size, which is what stopped the intro on a tall one.
    const int winWidth = win_width(GNWWin);
    const int winHeight = win_height(GNWWin);
    if (winWidth < 1 || winHeight < 1) {
        return;
    }

    const MovieSubtitleRect row = movieSubtitleRect(winWidth, winHeight, text_height());
    if (row.width < 1 || row.height < 1) {
        return;
    }

    // The movie is fitted above the row by its height.
    subtitleW = row.width;
    subtitleH = row.height;

    int frame;
    int dropped;
    _MVE_rmFrameCounts(&frame, &dropped);

    while (subtitleList != NULL) {
        if (frame < subtitleList->num) {
            break;
        }

        MovieSubtitleListNode* next = subtitleList->next;

        win_fill(GNWWin, row.x, row.y, row.width, row.height, 0);

        int oldFont = text_curr();
        if (subtitleFont != -1) {
            oldFont = text_curr();
            text_font(subtitleFont);
        }

        int colorIndex = ((subtitleR & 31) << 10) | ((subtitleG & 31) << 5) | (subtitleB & 31);
        windowWrapLine(GNWWin, subtitleList->text != NULL ? subtitleList->text : (char*)"", row.width, row.height, row.x, row.y, colorTable[colorIndex] | 0x2000000, TEXT_ALIGNMENT_CENTER);

        // Rect edges are inclusive, so the row ends on its last pixel rather
        // than one past it.
        Rect rect;
        rect.ulx = row.x;
        rect.uly = row.y;
        rect.lrx = row.x + row.width - 1;
        rect.lry = row.y + row.height - 1;
        win_draw_rect(GNWWin, &rect);

        myfree(subtitleList->text, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 1108
        myfree(subtitleList, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 1109

        subtitleList = next;

        if (subtitleFont != -1) {
            text_font(oldFont);
        }
    }
}

// 0x479514
static int movieStart(int win, char* filePath, int (*a3)())
{
    int v15;
    int v16;
    int v17;

    if (running || win == -1 || filePath == NULL || filePath[0] == '\0'
        || win_width(win) <= 0 || win_height(win) <= 0 || win_get_buf(win) == NULL) {
        return 1;
    }
    cleanupLast();

    handle = openFile(filePath);
    if (handle == NULL) {
        return 1;
    }

    GNWWin = win;
    running = 1;
    movieFlags &= ~MOVIE_EXTENDED_FLAG_0x01;

    if ((movieFlags & MOVIE_EXTENDED_FLAG_0x10) != 0) {
        openSubtitle(filePath);
    }

    if ((movieFlags & MOVIE_EXTENDED_FLAG_0x04) != 0) {
        debug_printf("Direct ");
        win_get_rect(GNWWin, &winRect);
        debug_printf("Playing at (%d, %d)  ", movieX + winRect.ulx, movieY + winRect.uly);
        _MVE_rmCallbacks(a3);
        _MVE_sfCallbacks(movie_MVE_ShowFrame);

        v17 = 0;
        v16 = movieY + winRect.uly;
        v15 = movieX + winRect.ulx;
    } else {
        debug_printf("Buffered ");
        _MVE_rmCallbacks(a3);
        _MVE_sfCallbacks(movieShowFrame);
        v17 = 0;
        v16 = 0;
        v15 = 0;
    }

    if (_MVE_rmPrepMovie(handle, v15, v16, v17) < 0) {
        // Any negative prep result is terminal: the movie library has
        // already ended the movie, so unwind our own state instead of
        // stepping a dead movie.
        debug_printf("Movie prep failed\n");
        cleanupMovie(1);
        return 1;
    }

    if (movieScaleFlag) {
        debug_printf("scaled\n");
    } else {
        debug_printf("not scaled\n");
    }

    if (startMovieFunc != NULL) {
        startMovieFunc(GNWWin);
    }

    if (alphaHandle != NULL) {
        unsigned long size = 0;
        short tmp = 0;
        if (db_freadLong(alphaHandle, &size) == 0 || size == 0
            || size > 64ul * 1024 * 1024
            || movieW <= 0 || movieH <= 0
            || movieX < 0 || movieY < 0
            || movieX + movieW > win_width(GNWWin)
            || movieY + movieH > win_height(GNWWin)) {
            db_fclose(alphaHandle);
            alphaHandle = NULL;
        } else {
            db_freadInt16(alphaHandle, &tmp);
            db_freadInt16(alphaHandle, &tmp);
            alphaBufSize = size;
            alphaBuf = (unsigned char*)mymalloc(size, __FILE__, __LINE__);
            alphaWindowBuf = (unsigned char*)mymalloc((size_t)movieH * movieW, __FILE__, __LINE__);
            unsigned char* windowBuffer = win_get_buf(GNWWin);
            buf_to_buf(windowBuffer + win_width(GNWWin) * movieY + movieX,
                movieW, movieH, win_width(GNWWin), alphaWindowBuf, movieW);
        }
    }

    movieRect.ulx = movieX < 0 ? 0 : movieX;
    movieRect.uly = movieY < 0 ? 0 : movieY;
    movieRect.lrx = movieW + movieX;
    movieRect.lry = movieH + movieY;
    if (movieRect.lrx >= win_width(GNWWin)) movieRect.lrx = win_width(GNWWin) - 1;
    if (movieRect.lry >= win_height(GNWWin)) movieRect.lry = win_height(GNWWin) - 1;
    if (movieRect.lrx < movieRect.ulx) movieRect.lrx = movieRect.ulx;
    if (movieRect.lry < movieRect.uly) movieRect.lry = movieRect.uly;

    return 0;
}

// 0x479768
static bool localMovieCallback()
{
    doSubtitle();

    if (movieCallback != NULL) {
        movieCallback();
    }

    return get_input() != -1;
}

// 0x4798CC
int movieRun(int win, char* filePath)
{
    if (running || win == -1 || filePath == NULL
        || win_width(win) <= 0 || win_height(win) <= 0) {
        return 1;
    }

    movieX = 0;
    movieY = 0;
    movieOffset = 0;
    movieW = win_width(win);
    movieH = win_height(win);
    movieSubRectFlag = 0;
    return movieStart(win, filePath, noop);
}

// 0x479920
int movieRunRect(int win, char* filePath, int a3, int a4, int a5, int a6)
{
    if (running || win == -1 || filePath == NULL
        || win_width(win) <= 0 || win_height(win) <= 0 || a5 <= 0 || a6 <= 0) {
        return 1;
    }
    // Clip the requested rect to the window.
    if (a3 < 0) { a5 += a3; a3 = 0; }
    if (a4 < 0) { a6 += a4; a4 = 0; }
    if (a3 + a5 > win_width(win)) a5 = win_width(win) - a3;
    if (a4 + a6 > win_height(win)) a6 = win_height(win) - a4;
    if (a5 <= 0 || a6 <= 0) {
        return 1;
    }
    movieX = a3;
    movieY = a4;
    movieOffset = a3 + a4 * win_width(win);
    movieW = a5;
    movieH = a6;
    movieSubRectFlag = 1;

    return movieStart(win, filePath, noop);
}

// 0x479980
static int stepMovie()
{
    int rc;

    if (alphaHandle != NULL) {
        unsigned long size = 0;
        if (alphaBuf == NULL || db_freadLong(alphaHandle, &size) == 0
            || size > alphaBufSize) {
            return -1;
        }
        if (size > 0 && db_fread(alphaBuf, 1, size, alphaHandle) != size) {
            return -1;
        }
    }

    rc = _MVE_rmStepMovie();
    if (rc >= 0) {
        doSubtitle();
    }

    return rc;
}

// 0x4799CC
void movieSetSubtitleFunc(MovieSubtitleFunc* func)
{
    subtitleFilenameFunc = func;
}

// 0x4799D4
void movieSetVolume(int volume)
{
    if (volume < 0) volume = 0;
    if (volume > 32767) volume = 32767;
    int normalized_volume = soundVolumeHMItoDirectSound(volume);
    movieLibSetVolume(normalized_volume);
}

// 0x4799F0
void movieUpdate()
{
    if (!running) {
        return;
    }

    if ((movieFlags & MOVIE_EXTENDED_FLAG_0x02) != 0) {
        debug_printf("Movie aborted\n");
        cleanupMovie(1);
        return;
    }

    if ((movieFlags & MOVIE_EXTENDED_FLAG_0x01) != 0) {
        debug_printf("Movie error\n");
        cleanupMovie(1);
        return;
    }

    if (stepMovie() < 0) {
        cleanupMovie(1);
        return;
    }

    if (updateCallbackFunc != NULL) {
        int frame;
        int dropped;
        _MVE_rmFrameCounts(&frame, &dropped);
        updateCallbackFunc(frame);
    }
}

// 0x479A8C
int moviePlaying()
{
    return running;
}

} // namespace fallout

#include "movie.h"

#include <string.h>

#include <SDL.h>

#include "color.h"
#include "db.h"
#include "debug.h"
#include "draw.h"
#include "geometry.h"
#include "input.h"
#include "int/movie_subtitles.h"
#include "memory_manager.h"
#include "movie_effect.h"
#include "movie_lib.h"
#include "platform_compat.h"
#include "sound.h"
#include "svga.h"
#include "text_font.h"
#include "window.h"
#include "window_manager.h"

namespace fallout {

typedef struct MovieSubtitleListNode {
    int num;
    char* text;
    struct MovieSubtitleListNode* next;
} MovieSubtitleListNode;

static void* movieMallocImpl(size_t size);
static void movieFreeImpl(void* ptr);
static bool movieReadImpl(void* handle, void* buf, int count);
static void movieDirectImpl(unsigned char* pixels, int src_width, int src_height, int src_x, int src_y, int dst_width, int dst_height, int dst_x, int dst_y);
static void movieDrawFitted(unsigned char* pixels, int src_width, int src_height, int src_x, int src_y, int dst_width, int dst_height);
static void movieBufferedImpl(unsigned char* pixels, int src_width, int src_height, int src_x, int src_y, int dst_width, int dst_height, int dst_x, int dst_y);
static int _movieScaleSubRect(int win, unsigned char* data, int width, int height, int pitch);
static int _movieScaleSubRectAlpha(int win, unsigned char* data, int width, int height, int pitch);
static int _movieScaleWindowAlpha(int win, unsigned char* data, int width, int height, int pitch);
static int _blitAlpha(int win, unsigned char* data, int width, int height, int pitch);
static int _movieScaleWindow(int win, unsigned char* data, int width, int height, int pitch);
static int _blitNormal(int win, unsigned char* data, int width, int height, int pitch);
static void movieSetPaletteEntriesImpl(unsigned char* palette, int start, int end);
static void _cleanupMovie(int a1);
static void _cleanupLast();
static File* movieOpen(char* filePath);
static void movieLoadSubtitles(char* filePath);
static void movieRenderSubtitles();
static int _movieStart(int win, char* filePath);
static bool _localMovieCallback();
static int _stepMovie();

// 0x5195B8
static int gMovieWindow = -1;

// 0x5195BC
static int gMovieSubtitlesFont = -1;

// 0x5195C0
static MovieBlitFunc* gMovieBlitFuncs[2][2][2] = {
    {
        {
            _blitNormal,
            _blitNormal,
        },
        {
            _movieScaleWindow,
            _movieScaleSubRect,
        },
    },
    {
        {
            _blitAlpha,
            _blitAlpha,
        },
        {
            _movieScaleWindowAlpha,
            _movieScaleSubRectAlpha,
        },
    },
};

// 0x5195E0
static MovieSetPaletteEntriesProc* gMovieSetPaletteEntriesProc = _setSystemPaletteEntries;

// 0x5195E4
static int gMovieSubtitlesColorR = 31;

// 0x5195E8
static int gMovieSubtitlesColorG = 31;

// 0x5195EC
static int gMovieSubtitlesColorB = 31;

// 0x638E10
static Rect gMovieWindowRect;

// 0x638E20
static Rect _movieRect;

// 0x638E30
static void (*_movieCallback)();

// 0x638E38
static MovieSetPaletteProc* gMoviePaletteProc;

// 0x638E40
static MovieBuildSubtitleFilePathProc* gMovieBuildSubtitleFilePathProc;

// 0x638E48
static int _subtitleW;

// 0x638E4C
static int _lastMovieBH;

// 0x638E50
static int _lastMovieBW;

// 0x638E54
static int _lastMovieSX;

// 0x638E58
static int _lastMovieSY;

// 0x638E5C
static int _movieScaleFlag;

// 0x638E64
static int _lastMovieH;

// 0x638E68
static int _lastMovieW;

// 0x638E6C
static int _lastMovieX;

// 0x638E70
static int _lastMovieY;

// 0x638E74
static MovieSubtitleListNode* gMovieSubtitleHead;

// 0x638E78
static unsigned int gMovieFlags;

// 0x638E7C
static int _movieAlphaFlag;

// 0x638E80
static bool _movieSubRectFlag;

// 0x638E84
static int _movieH;

// 0x638E88
static int _movieOffset;

// 0x638E90
static unsigned char* _lastMovieBuffer;

// 0x638E94
static int _movieW;

// 0x638EA0
static int _subtitleH;

// 0x638EA4
static int _running;

// 0x638EA8
static File* gMovieFileStream;

// 0x638EAC
static unsigned char* _alphaWindowBuf;

// 0x638EB0
static int _movieX;

// 0x638EB4
static int _movieY;

// 0x638EBC
static File* _alphaHandle;

// 0x638EC0
static unsigned char* _alphaBuf;

// Capacity of _alphaBuf. The alpha file declares a size per frame; without
// tracking capacity a later, larger size overflowed the first allocation.
static size_t _alphaBufCapacity = 0;

// Sanity cap for file-declared alpha frame sizes.
static const int kMovieAlphaMaxSize = 64 * 1024 * 1024;

// Checked width*height byte count, 0 when the geometry is invalid or the
// product would overflow.
static size_t movieCheckedByteCount(int width, int height)
{
    if (width <= 0 || height <= 0) {
        return 0;
    }
    const size_t w = (size_t)width;
    const size_t h = (size_t)height;
    if (w > (size_t)-1 / h) {
        return 0;
    }
    return w * h;
}

// True when the movie rect lies fully inside the window.
static bool movieRectFitsWindow(int win, int x, int y, int width, int height)
{
    if (win == -1 || x < 0 || y < 0 || width <= 0 || height <= 0) {
        return false;
    }
    const int windowWidth = windowGetWidth(win);
    const int windowHeight = windowGetHeight(win);
    if (windowWidth <= 0 || windowHeight <= 0) {
        return false;
    }
    return x <= windowWidth - width && y <= windowHeight - height;
}

static unsigned char* MVE_lastBuffer = nullptr;

static bool gMovieFitted = false;

// 0x4865FC
static void* movieMallocImpl(size_t size)
{
    return internal_malloc_safe(size != 0 ? size : 1, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 209
}

// 0x486614
static void movieFreeImpl(void* ptr)
{
    internal_free_safe(ptr, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 213
}

// 0x48662C
static bool movieReadImpl(void* handle, void* buf, int count)
{
    if (handle == nullptr || buf == nullptr || count < 0) {
        return false;
    }
    return fileRead(buf, 1, count, (File*)handle) == count;
}

static void movieDrawFitted(unsigned char* pixels, int src_width, int src_height, int src_x, int src_y, int dst_width, int dst_height)
{
    if (pixels == nullptr || gSdlSurface == nullptr || gSdlTextureSurface == nullptr
        || src_width <= 0 || src_height <= 0
        || dst_width <= 0 || dst_height <= 0
        || src_x < 0 || src_y < 0
        || dst_width > src_width - src_x
        || dst_height > src_height - src_y) {
        return;
    }

    const int screenWidth = gSdlSurface->w;
    const int screenHeight = gSdlSurface->h;
    if (screenWidth <= 0 || screenHeight <= 0 || gSdlSurface->pitch < screenWidth) {
        return;
    }
    // Margin from the same subtitle row rect the renderer uses, computed
    // now, instead of last frame's _subtitleH (one-frame margin lag).
    int margin = 0;
    if ((gMovieFlags & MOVIE_EXTENDED_FLAG_0x10) != 0) {
        const MovieSubtitleRect row = movieSubtitleRect(screenWidth, screenHeight, fontGetLineHeight());
        margin = row.height > 0 ? row.height : 0;
        if (margin >= screenHeight) {
            margin = 0;
        }
    }

    int fitHeight = screenHeight - margin;
    if (fitHeight < 1) {
        fitHeight = screenHeight;
    }

    int drawWidth = screenWidth;
    int drawHeight = (int)((long long)screenWidth * src_height / src_width);
    if (drawHeight > fitHeight) {
        drawHeight = fitHeight;
        drawWidth = (int)((long long)fitHeight * src_width / src_height);
    }
    if (drawWidth > screenWidth) {
        drawWidth = screenWidth;
    }
    if (drawHeight > fitHeight) {
        drawHeight = fitHeight;
    }

    if (drawWidth < 1 || drawHeight < 1) {
        return;
    }

    const int drawX = (screenWidth - drawWidth) / 2;
    const int drawY = (fitHeight - drawHeight) / 2;

    if (SDL_LockSurface(gSdlSurface) != 0) {
        return;
    }

    unsigned char* screen = (unsigned char*)gSdlSurface->pixels;
    if (screen == nullptr) {
        SDL_UnlockSurface(gSdlSurface);
        return;
    }
    const unsigned char* source = pixels + (size_t)src_width * src_y + src_x;
    for (int y = 0; y < drawHeight; y++) {
        const unsigned char* sourceRow = source + (size_t)((long long)y * dst_height / drawHeight) * src_width;
        unsigned char* destRow = screen + (size_t)gSdlSurface->pitch * (drawY + y) + drawX;
        for (int x = 0; x < drawWidth; x++) {
            destRow[x] = sourceRow[(int)((long long)x * dst_width / drawWidth)];
        }
    }

    SDL_UnlockSurface(gSdlSurface);
    SDL_BlitSurface(gSdlSurface, nullptr, gSdlTextureSurface, nullptr);

    _lastMovieX = drawX;
    _lastMovieY = drawY;
    _lastMovieW = drawWidth;
    _lastMovieH = drawHeight;
    gMovieFitted = margin > 0;
}

// 0x486654
static void movieDirectImpl(unsigned char* pixels, int src_width, int src_height, int src_x, int src_y, int dst_width, int dst_height, int dst_x, int dst_y)
{
    if (pixels == nullptr || src_width <= 0 || src_height <= 0
        || dst_width <= 0 || dst_height <= 0 || src_x < 0 || src_y < 0) {
        return;
    }

    int v14;
    int v15;

    SDL_Rect srcRect;
    srcRect.x = src_x;
    srcRect.y = src_y;
    srcRect.w = src_width;
    srcRect.h = src_height;

    v14 = gMovieWindowRect.right - gMovieWindowRect.left;
    v15 = gMovieWindowRect.right - gMovieWindowRect.left + 1;

    SDL_Rect destRect;

    if (_movieScaleFlag) {
        if ((gMovieFlags & MOVIE_EXTENDED_FLAG_0x08) != 0) {
            destRect.y = (gMovieWindowRect.bottom - gMovieWindowRect.top + 1 - dst_height) / 2;
            destRect.x = (v15 - 4 * src_width / 3) / 2;
        } else {
            destRect.y = _movieY + gMovieWindowRect.top;
            destRect.x = gMovieWindowRect.left + _movieX;
        }

        destRect.w = 4 * src_width / 3;
        destRect.h = dst_height;
    } else {
        if ((gMovieFlags & MOVIE_EXTENDED_FLAG_0x08) != 0) {
            destRect.y = (gMovieWindowRect.bottom - gMovieWindowRect.top + 1 - dst_height) / 2;
            destRect.x = (v15 - dst_width) / 2;
        } else {
            destRect.y = _movieY + gMovieWindowRect.top;
            destRect.x = gMovieWindowRect.left + _movieX;
        }
        destRect.w = dst_width;
        destRect.h = dst_height;
    }

    _lastMovieSX = src_x;
    _lastMovieSY = src_y;
    _lastMovieX = destRect.x;
    _lastMovieY = destRect.y;
    _lastMovieBH = src_height;
    _lastMovieW = destRect.w;
    MVE_lastBuffer = pixels;
    _lastMovieBW = src_width;
    _lastMovieH = destRect.h;

    // The code above assumes `gMovieWindowRect` is always at (0,0) which is not
    // the case in HRP. For blitting purposes we have to adjust it relative to
    // the actual origin. We do it here because the variables above need to stay
    // in movie window coordinate space (for proper subtitles positioning).
    destRect.x += gMovieWindowRect.left;
    destRect.y += gMovieWindowRect.top;

    if (_movieSubRectFlag) {
        _scr_blit(pixels, src_width, src_height, src_x, src_y, dst_width, dst_height, dst_x, dst_y);
    } else {
        movieDrawFitted(pixels, src_width, src_height, src_x, src_y, dst_width, dst_height);
    }
    renderPresent();
}

// 0x486900
static void movieBufferedImpl(unsigned char* pixels, int src_width, int src_height, int src_x, int src_y, int dst_width, int dst_height, int dst_x, int dst_y)
{
    if (gMovieWindow == -1 || pixels == nullptr
        || src_width <= 0 || src_height <= 0
        || dst_width <= 0 || dst_height <= 0) {
        return;
    }

    _lastMovieBW = src_width;
    MVE_lastBuffer = pixels;
    // Frame height, not width: cleanup allocates/copies BW*BH from the MVE
    // frame buffer, so recording the width here over-read it.
    _lastMovieBH = src_height;
    _lastMovieW = dst_width;
    _lastMovieH = dst_height;
    _lastMovieX = src_x;
    _lastMovieY = src_y;
    _lastMovieSX = src_x;
    _lastMovieSY = src_y;

    MovieBlitFunc* func = gMovieBlitFuncs[_movieAlphaFlag != 0 ? 1 : 0]
                                         [_movieScaleFlag != 0 ? 1 : 0]
                                         [_movieSubRectFlag ? 1 : 0];
    if (func != nullptr
        && func(gMovieWindow, pixels, src_width, src_height, src_width) != 0) {
        windowRefreshRect(gMovieWindow, &_movieRect);
    }
}

// 0x486B68
int _movieScaleSubRect(int win, unsigned char* data, int width, int height, int pitch)
{
    if (data == nullptr || width <= 0 || height <= 0 || pitch < width
        || !movieRectFitsWindow(win, _movieX, _movieY, _movieW, _movieH)
        || height > _movieH
        || windowGetBuffer(win) == nullptr) {
        gMovieFlags |= 0x01;
        return 0;
    }

    int windowWidth = windowGetWidth(win);
    // Bytes actually written per row: 4 per 3 input bytes plus the remainder.
    const long long writtenWidth = (long long)(width / 3) * 4 + (width - (width / 3) * 3);
    if (writtenWidth > _movieW || writtenWidth > windowWidth - _movieX) {
        gMovieFlags |= 0x01;
        return 0;
    }

    unsigned char* windowBuffer = windowGetBuffer(win) + (size_t)windowWidth * _movieY + _movieX;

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
        windowBuffer += windowWidth - _movieW;
    }

    return 1;
}

// 0x486C74
int _movieScaleSubRectAlpha(int win, unsigned char* data, int width, int height, int pitch)
{
    gMovieFlags |= 1;
    return 0;
}

// NOTE: Uncollapsed 0x486C74.
int _movieScaleWindowAlpha(int win, unsigned char* data, int width, int height, int pitch)
{
    gMovieFlags |= 1;
    return 0;
}

// 0x486C80
int _blitAlpha(int win, unsigned char* data, int width, int height, int pitch)
{
    if (data == nullptr || _alphaWindowBuf == nullptr || _alphaBuf == nullptr
        || width <= 0 || height <= 0 || pitch < width
        || width > _movieW || height > _movieH
        || !movieRectFitsWindow(win, _movieX, _movieY, _movieW, _movieH)
        || windowGetBuffer(win) == nullptr) {
        gMovieFlags |= 0x01;
        return 0;
    }

    int windowWidth = windowGetWidth(win);
    unsigned char* windowBuffer = windowGetBuffer(win);
    _alphaBltBuf(data, width, height, pitch, _alphaWindowBuf, _alphaBuf, windowBuffer + (size_t)windowWidth * _movieY + _movieX, windowWidth);
    return 1;
}

// 0x486CD4
int _movieScaleWindow(int win, unsigned char* data, int width, int height, int pitch)
{
    if (data == nullptr || width <= 0 || height <= 0 || pitch < width
        || windowGetBuffer(win) == nullptr) {
        gMovieFlags |= 1;
        return 0;
    }

    int windowWidth = windowGetWidth(win);
    int windowHeight = windowGetHeight(win);
    if (windowWidth <= 0 || height > windowHeight
        || width != 3 * windowWidth / 4
        || (width / 3) * 4 > windowWidth) {
        gMovieFlags |= 1;
        return 0;
    }

    unsigned char* windowBuffer = windowGetBuffer(win);
    for (int y = 0; y < height; y++) {
        int scaledWidth = width / 3;
        for (int x = 0; x < scaledWidth; x++) {
            unsigned int value = data[0];
            value |= data[1] << 8;
            value |= data[2] << 16;
            // Duplicate the third byte (as _movieScaleSubRect does) instead
            // of reading data[3], which is one past the row at the end.
            value |= data[2] << 24;

            *(unsigned int*)windowBuffer = value;

            windowBuffer += 4;
            data += 3;
        }
        data += pitch - width;
        windowBuffer += windowWidth - scaledWidth * 4;
    }

    return 1;
}

// 0x486D84
int _blitNormal(int win, unsigned char* data, int width, int height, int pitch)
{
    if (data == nullptr || width <= 0 || height <= 0 || pitch < width
        || !movieRectFitsWindow(win, _movieX, _movieY, _movieW, _movieH)
        || windowGetBuffer(win) == nullptr) {
        gMovieFlags |= 0x01;
        return 0;
    }

    int windowWidth = windowGetWidth(win);
    unsigned char* windowBuffer = windowGetBuffer(win);
    _drawScaled(windowBuffer + (size_t)windowWidth * _movieY + _movieX, _movieW, _movieH, windowWidth, data, width, height, pitch);
    return 1;
}

// 0x486DDC
static void movieSetPaletteEntriesImpl(unsigned char* palette, int start, int end)
{
    if (palette == nullptr || gMovieSetPaletteEntriesProc == nullptr || end <= 0) {
        return;
    }
    if (start < 0) {
        start = 0;
    }
    if (start > 255) {
        return;
    }
    if (end > 256 - start) {
        end = 256 - start;
    }
    gMovieSetPaletteEntriesProc(palette + start * 3, start, end + start - 1);
}

// initMovie
// 0x486E0C
void movieInit()
{
    MveSetMemory(movieMallocImpl, movieFreeImpl);
    MveSetPalette(movieSetPaletteEntriesImpl);
    MveSetScreenSize(screenGetWidth() > 0 ? screenGetWidth() : 640,
        screenGetHeight() > 0 ? screenGetHeight() : 480);
    MveSetIO(movieReadImpl);
}

// 0x486E98
static void _cleanupMovie(int a1)
{
    const bool wasRunning = _running != 0;

    if (wasRunning) {
        int frame;
        int dropped;
        MVE_rmFrameCounts(&frame, &dropped);
        debugPrint("Frames %d, dropped %d\n", frame, dropped);
    }

    if (_lastMovieBuffer != nullptr) {
        internal_free_safe(_lastMovieBuffer, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 787
        _lastMovieBuffer = nullptr;
    }

    if (wasRunning && MVE_lastBuffer != nullptr) {
        const size_t byteCount = movieCheckedByteCount(_lastMovieBW, _lastMovieBH);
        if (byteCount != 0) {
            _lastMovieBuffer = (unsigned char*)internal_malloc_safe(byteCount, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 802
            if (_lastMovieBuffer != nullptr) {
                memcpy(_lastMovieBuffer, MVE_lastBuffer, byteCount);
            }
        }
        MVE_lastBuffer = nullptr;
    }

    if (wasRunning) {
        if (a1) {
            MVE_rmEndMovie();
        }

        MVE_ReleaseMem();
    }

    if (gMovieFileStream != nullptr) {
        fileClose(gMovieFileStream);
        gMovieFileStream = nullptr;
    }

    // Restore the alpha backdrop only into a window that still exists and
    // still contains the movie rect.
    if (_alphaWindowBuf != nullptr
        && movieRectFitsWindow(gMovieWindow, _movieX, _movieY, _movieW, _movieH)
        && windowGetBuffer(gMovieWindow) != nullptr) {
        blitBufferToBuffer(_alphaWindowBuf, _movieW, _movieH, _movieW,
            windowGetBuffer(gMovieWindow) + (size_t)_movieY * windowGetWidth(gMovieWindow) + _movieX,
            windowGetWidth(gMovieWindow));
        windowRefreshRect(gMovieWindow, &_movieRect);
    }

    if (_alphaHandle != nullptr) {
        fileClose(_alphaHandle);
        _alphaHandle = nullptr;
    }

    if (_alphaBuf != nullptr) {
        internal_free_safe(_alphaBuf, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 840
        _alphaBuf = nullptr;
    }
    _alphaBufCapacity = 0;

    if (_alphaWindowBuf != nullptr) {
        internal_free_safe(_alphaWindowBuf, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 845
        _alphaWindowBuf = nullptr;
    }

    while (gMovieSubtitleHead != nullptr) {
        MovieSubtitleListNode* next = gMovieSubtitleHead->next;
        internal_free_safe(gMovieSubtitleHead->text, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 851
        internal_free_safe(gMovieSubtitleHead, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 852
        gMovieSubtitleHead = next;
    }

    _running = 0;
    _movieSubRectFlag = 0;
    _movieScaleFlag = 0;
    _movieAlphaFlag = 0;
    gMovieFlags = 0;
    gMovieFitted = false;
    gMovieWindow = -1;
}

// 0x48711C
void movieExit()
{
    _cleanupMovie(1);

    if (_lastMovieBuffer) {
        internal_free_safe(_lastMovieBuffer, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 869
        _lastMovieBuffer = nullptr;
    }
}

// 0x487150
void _movieStop()
{
    if (_running) {
        gMovieFlags |= MOVIE_EXTENDED_FLAG_0x02;
    }
}

// 0x487164
int movieSetFlags(int flags)
{
    if ((flags & MOVIE_FLAG_0x04) != 0) {
        gMovieFlags |= MOVIE_EXTENDED_FLAG_0x04 | MOVIE_EXTENDED_FLAG_0x08;
    } else {
        gMovieFlags &= ~MOVIE_EXTENDED_FLAG_0x08;
        if ((flags & MOVIE_FLAG_0x02) != 0) {
            gMovieFlags |= MOVIE_EXTENDED_FLAG_0x04;
        } else {
            gMovieFlags &= ~MOVIE_EXTENDED_FLAG_0x04;
        }
    }

    if ((flags & MOVIE_FLAG_0x01) != 0) {
        _movieScaleFlag = 1;
    } else {
        _movieScaleFlag = 0;

        if ((gMovieFlags & MOVIE_EXTENDED_FLAG_0x04) == 0) {
            gMovieFlags &= ~MOVIE_EXTENDED_FLAG_0x08;
        }
    }

    if ((flags & MOVIE_FLAG_0x08) != 0) {
        gMovieFlags |= MOVIE_EXTENDED_FLAG_0x10;
    } else {
        gMovieFlags &= ~MOVIE_EXTENDED_FLAG_0x10;
    }

    return 0;
}

// 0x48725C
void _movieSetPaletteFunc(MovieSetPaletteEntriesProc* proc)
{
    gMovieSetPaletteEntriesProc = proc != nullptr ? proc : _setSystemPaletteEntries;
}

// 0x487274
void movieSetPaletteProc(MovieSetPaletteProc* proc)
{
    gMoviePaletteProc = proc;
}

// 0x4872E8
static void _cleanupLast()
{
    if (_lastMovieBuffer != nullptr) {
        internal_free_safe(_lastMovieBuffer, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 981
        _lastMovieBuffer = nullptr;
    }

    MVE_lastBuffer = nullptr;
    _lastMovieBW = 0;
    _lastMovieBH = 0;
    _lastMovieSX = 0;
    _lastMovieSY = 0;
}

// 0x48731C
static File* movieOpen(char* filePath)
{
    if (filePath == nullptr || filePath[0] == '\0') {
        gMovieFileStream = nullptr;
        return nullptr;
    }
    gMovieFileStream = fileOpen(filePath, "rb");
    if (gMovieFileStream == nullptr) {
        debugPrint("Couldn't find movie file %s\n", filePath);
        return nullptr;
    }
    return gMovieFileStream;
}

// 0x487380
static void movieLoadSubtitles(char* filePath)
{
    _subtitleW = gMovieWindow != -1 ? windowGetWidth(gMovieWindow) : 0;
    _subtitleH = fontGetLineHeight() + 4;

    if (filePath == nullptr || filePath[0] == '\0') {
        gMovieFlags &= ~MOVIE_EXTENDED_FLAG_0x10;
        return;
    }

    if (gMovieBuildSubtitleFilePathProc != nullptr) {
        filePath = gMovieBuildSubtitleFilePathProc(filePath);
        if (filePath == nullptr || filePath[0] == '\0') {
            gMovieFlags &= ~MOVIE_EXTENDED_FLAG_0x10;
            return;
        }
    }

    char path[COMPAT_MAX_PATH];
    int written = snprintf(path, sizeof(path), "%s", filePath);
    if (written < 0 || (size_t)written >= sizeof(path)) {
        debugPrint("Subtitle file path too long\n");
        gMovieFlags &= ~MOVIE_EXTENDED_FLAG_0x10;
        return;
    }

    debugPrint("Opening subtitle file %s\n", path);
    File* stream = fileOpen(path, "r");
    if (stream == nullptr) {
        debugPrint("Couldn't open subtitle file %s\n", path);
        gMovieFlags &= ~MOVIE_EXTENDED_FLAG_0x10;
        return;
    }

    MovieSubtitleListNode* prev = nullptr;
    int subtitleCount = 0;
    // Bounded line count: a crafted subtitle file cannot allocate without
    // limit. Real subtitle files are a few hundred lines.
    while (!fileEof(stream) && subtitleCount < 8192) {
        char string[260];
        string[0] = '\0';
        fileReadString(string, 259, stream);
        string[sizeof(string) - 1] = '\0';
        if (*string == '\0') {
            break;
        }

        char* pch;

        pch = strchr(string, '\n');
        if (pch != nullptr) {
            *pch = '\0';
        }

        pch = strchr(string, '\r');
        if (pch != nullptr) {
            *pch = '\0';
        }

        pch = strchr(string, ':');
        if (pch == nullptr) {
            // No node is allocated for an unparseable line (it used to leak
            // one, with uninitialised text, per bad line).
            debugPrint("subtitle: couldn't parse %s\n", string);
            continue;
        }

        MovieSubtitleListNode* subtitle = (MovieSubtitleListNode*)internal_malloc_safe(sizeof(*subtitle), __FILE__, __LINE__); // "..\\int\\MOVIE.C", 1050
        if (subtitle == nullptr) {
            break;
        }
        subtitle->next = nullptr;
        subtitle->num = 0;
        subtitle->text = nullptr;

        *pch = '\0';
        subtitle->num = atoi(string);
        subtitle->text = strdup_safe(pch + 1, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 1058
        if (subtitle->text == nullptr) {
            internal_free_safe(subtitle, __FILE__, __LINE__);
            break;
        }

        if (prev != nullptr) {
            prev->next = subtitle;
        } else {
            gMovieSubtitleHead = subtitle;
        }

        prev = subtitle;
        subtitleCount++;
    }

    fileClose(stream);

    debugPrint("Read %d subtitles\n", subtitleCount);
}

// 0x48755C
static void movieRenderSubtitles()
{
    if (gMovieSubtitleHead == nullptr) {
        return;
    }

    if ((gMovieFlags & MOVIE_EXTENDED_FLAG_0x10) == 0) {
        return;
    }

    if (gMovieWindow == -1) {
        return;
    }

    // The row goes on the window's own last lines rather than below wherever
    // the movie was fitted: measured against the window it cannot leave the
    // surface in any window size, which is what stopped the intro on a tall one.
    const int winWidth = windowGetWidth(gMovieWindow);
    const int winHeight = windowGetHeight(gMovieWindow);
    if (winWidth < 1 || winHeight < 1) {
        return;
    }

    const MovieSubtitleRect row = movieSubtitleRect(winWidth, winHeight, fontGetLineHeight());
    if (row.width < 1 || row.height < 1) {
        return;
    }

    // The movie is fitted above the row by its height.
    _subtitleW = row.width;
    _subtitleH = row.height;

    int frame;
    int dropped;
    MVE_rmFrameCounts(&frame, &dropped);

    while (gMovieSubtitleHead != nullptr) {
        if (frame < gMovieSubtitleHead->num) {
            break;
        }

        MovieSubtitleListNode* next = gMovieSubtitleHead->next;

        windowFill(gMovieWindow, row.x, row.y, row.width, row.height, 0);

        int oldFont = 0;
        if (gMovieSubtitlesFont != -1) {
            oldFont = fontGetCurrent();
            fontSetCurrent(gMovieSubtitlesFont);
        }

        const int colorR = gMovieSubtitlesColorR < 0 ? 0 : (gMovieSubtitlesColorR > 31 ? 31 : gMovieSubtitlesColorR);
        const int colorG = gMovieSubtitlesColorG < 0 ? 0 : (gMovieSubtitlesColorG > 31 ? 31 : gMovieSubtitlesColorG);
        const int colorB = gMovieSubtitlesColorB < 0 ? 0 : (gMovieSubtitlesColorB > 31 ? 31 : gMovieSubtitlesColorB);
        int colorIndex = (colorR << 10) | (colorG << 5) | colorB;
        _windowWrapLine(gMovieWindow, gMovieSubtitleHead->text != nullptr ? gMovieSubtitleHead->text : "",
            row.width, row.height, row.x, row.y, _colorTable[colorIndex] | 0x2000000, TEXT_ALIGNMENT_CENTER);

        // Rect edges are inclusive, so the row ends on its last pixel rather
        // than one past it.
        Rect rect;
        rect.left = row.x;
        rect.top = row.y;
        rect.right = row.x + row.width - 1;
        rect.bottom = row.y + row.height - 1;
        windowRefreshRect(gMovieWindow, &rect);

        internal_free_safe(gMovieSubtitleHead->text, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 1108
        internal_free_safe(gMovieSubtitleHead, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 1109

        gMovieSubtitleHead = next;

        if (gMovieSubtitlesFont != -1) {
            fontSetCurrent(oldFont);
        }
    }
}

// 0x487710
static int _movieStart(int win, char* filePath)
{
    if (_running) {
        return 1;
    }

    if (win == -1 || windowGetWidth(win) <= 0 || windowGetHeight(win) <= 0
        || filePath == nullptr || filePath[0] == '\0'
        || !movieRectFitsWindow(win, _movieX, _movieY, _movieW, _movieH)) {
        return 1;
    }

    _cleanupLast();

    gMovieFileStream = movieOpen(filePath);
    if (gMovieFileStream == nullptr) {
        return 1;
    }

    gMovieWindow = win;
    _running = 1;
    gMovieFlags &= ~MOVIE_EXTENDED_FLAG_0x01;

    if ((gMovieFlags & MOVIE_EXTENDED_FLAG_0x10) != 0) {
        movieLoadSubtitles(filePath);
    }

    if ((gMovieFlags & MOVIE_EXTENDED_FLAG_0x04) != 0) {
        debugPrint("Direct ");
        windowGetRect(gMovieWindow, &gMovieWindowRect);
        debugPrint("Playing at (%d, %d)  ", _movieX + gMovieWindowRect.left, _movieY + gMovieWindowRect.top);
        MveSetShowFrame(movieDirectImpl);
        MVE_rmPrepMovie(gMovieFileStream, _movieX + gMovieWindowRect.left, _movieY + gMovieWindowRect.top, 0);
    } else {
        debugPrint("Buffered ");
        MveSetShowFrame(movieBufferedImpl);
        MVE_rmPrepMovie(gMovieFileStream, 0, 0, 0);
    }

    if (_movieScaleFlag) {
        debugPrint("scaled\n");
    } else {
        debugPrint("not scaled\n");
    }

    if (_alphaHandle != nullptr) {
        int size = 0;
        short tmp = 0;
        const size_t windowByteCount = movieCheckedByteCount(_movieW, _movieH);
        if (fileReadInt32(_alphaHandle, &size) == -1
            || fileReadInt16(_alphaHandle, &tmp) == -1
            || fileReadInt16(_alphaHandle, &tmp) == -1
            || size < 0 || size > kMovieAlphaMaxSize
            || windowByteCount == 0
            || windowGetBuffer(gMovieWindow) == nullptr) {
            debugPrint("Movie alpha data invalid\n");
            _cleanupMovie(1);
            return 1;
        }

        _alphaBuf = (unsigned char*)internal_malloc_safe(size != 0 ? (size_t)size : 1, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 1178
        _alphaWindowBuf = (unsigned char*)internal_malloc_safe(windowByteCount, __FILE__, __LINE__); // "..\\int\\MOVIE.C", 1179
        if (_alphaBuf == nullptr || _alphaWindowBuf == nullptr) {
            _cleanupMovie(1);
            return 1;
        }
        _alphaBufCapacity = (size_t)size;

        unsigned char* windowBuffer = windowGetBuffer(gMovieWindow);
        blitBufferToBuffer(windowBuffer + (size_t)windowGetWidth(gMovieWindow) * _movieY + _movieX,
            _movieW,
            _movieH,
            windowGetWidth(gMovieWindow),
            _alphaWindowBuf,
            _movieW);
    }

    // Rect edges are inclusive (see movieRenderSubtitles), clamped to the
    // window so a refresh can never address outside it.
    _movieRect.left = _movieX;
    _movieRect.top = _movieY;
    _movieRect.right = _movieX + _movieW - 1;
    _movieRect.bottom = _movieY + _movieH - 1;
    if (_movieRect.right >= windowGetWidth(win)) {
        _movieRect.right = windowGetWidth(win) - 1;
    }
    if (_movieRect.bottom >= windowGetHeight(win)) {
        _movieRect.bottom = windowGetHeight(win) - 1;
    }

    return 0;
}

// 0x487964
static bool _localMovieCallback()
{
    movieRenderSubtitles();

    if (_movieCallback != nullptr) {
        _movieCallback();
    }

    return inputGetInput() != -1;
}

// 0x487AC8
int _movieRun(int win, char* filePath)
{
    if (_running || win == -1) {
        return 1;
    }

    _movieX = 0;
    _movieY = 0;
    _movieOffset = 0;
    _movieW = windowGetWidth(win);
    _movieH = windowGetHeight(win);
    _movieSubRectFlag = 0;
    return _movieStart(win, filePath);
}

// 0x487B1C
int _movieRunRect(int win, char* filePath, int a3, int a4, int a5, int a6)
{
    if (_running || !movieRectFitsWindow(win, a3, a4, a5, a6)) {
        return 1;
    }

    _movieX = a3;
    _movieY = a4;
    _movieOffset = (int)((long long)a3 + (long long)a4 * windowGetWidth(win));
    _movieW = a5;
    _movieH = a6;
    _movieSubRectFlag = 1;

    return _movieStart(win, filePath);
}

// 0x487B7C
static int _stepMovie()
{
    if (_alphaHandle != nullptr) {
        int size = 0;
        if (fileReadInt32(_alphaHandle, &size) == -1
            || size < 0 || size > kMovieAlphaMaxSize) {
            gMovieFlags |= MOVIE_EXTENDED_FLAG_0x01;
            return -1;
        }

        // The declared size is file-controlled and can grow between frames:
        // grow the buffer to fit instead of reading past the first frame's
        // allocation.
        if ((size_t)size > _alphaBufCapacity) {
            unsigned char* grown = (unsigned char*)internal_malloc_safe((size_t)size, __FILE__, __LINE__);
            if (grown == nullptr) {
                gMovieFlags |= MOVIE_EXTENDED_FLAG_0x01;
                return -1;
            }
            if (_alphaBuf != nullptr) {
                internal_free_safe(_alphaBuf, __FILE__, __LINE__);
            }
            _alphaBuf = grown;
            _alphaBufCapacity = (size_t)size;
        }

        if (size > 0 && fileRead(_alphaBuf, 1, size, _alphaHandle) != size) {
            gMovieFlags |= MOVIE_EXTENDED_FLAG_0x01;
            return -1;
        }
    }

    int v1 = _MVE_rmStepMovie();
    if (v1 != -1) {
        movieRenderSubtitles();
    }

    return v1;
}

// 0x487BC8
void movieSetBuildSubtitleFilePathProc(MovieBuildSubtitleFilePathProc* proc)
{
    gMovieBuildSubtitleFilePathProc = proc;
}

// 0x487BD0
void movieSetVolume(int volume)
{
    int normalizedVolume = _soundVolumeHMItoDirectSound(volume);
    MveSetVolume(normalizedVolume);
}

// 0x487BEC
void _movieUpdate()
{
    if (!_running) {
        return;
    }

    if ((gMovieFlags & MOVIE_EXTENDED_FLAG_0x02) != 0) {
        debugPrint("Movie aborted\n");
        _cleanupMovie(1);
        return;
    }

    if ((gMovieFlags & MOVIE_EXTENDED_FLAG_0x01) != 0) {
        debugPrint("Movie error\n");
        _cleanupMovie(1);
        return;
    }

    if (_stepMovie() == -1) {
        _cleanupMovie(1);
        return;
    }

    if (gMoviePaletteProc != nullptr) {
        int frame;
        int dropped;
        MVE_rmFrameCounts(&frame, &dropped);
        gMoviePaletteProc(frame);
    }
}

// 0x487C88
int _moviePlaying()
{
    return _running;
}

} // namespace fallout

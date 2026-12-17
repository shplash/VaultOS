#include "svga.h"

#include <limits.h>
#include <string.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <SDL.h>

#include "config.h"
#include "draw.h"
#include "interface.h"
#include "memory.h"
#include "mouse.h"
#include "win32.h"
#include "window_manager.h"
#include "window_manager_private.h"

#if defined(__APPLE__) && TARGET_OS_IOS
#include "engine_present.h"
#endif

namespace fallout {

static bool createRenderer(int width, int height);
static void destroyRenderer();

// f2_res.ini is user-supplied: every value from it is clamped before it can
// reach a division, an SDL window or a surface. The bounds keep any real
// display mode working while rejecting negative/huge geometry.
static int clampDimension(int value, int minimum, int maximum)
{
    if (value < minimum) {
        return minimum;
    }
    if (value > maximum) {
        return maximum;
    }
    return value;
}

// Geometry the existing SDL window/renderer were built for, so a relaunch
// asking for a different size/scale/fullscreen rebuilds instead of silently
// keeping the previous run's.
static int gWindowLogicalWidth = 0;
static int gWindowLogicalHeight = 0;
static int gWindowScale = 0;
static bool gWindowFullscreen = false;

// screen rect
Rect _scr_size;

// 0x6ACA18
void (*_scr_blit)(unsigned char* src, int src_pitch, int a3, int src_x, int src_y, int src_width, int src_height, int dest_x, int dest_y) = _GNW95_ShowRect;

// 0x6ACA1C
void (*_zero_mem)() = nullptr;

SDL_Window* gSdlWindow = nullptr;
SDL_Surface* gSdlSurface = nullptr;
SDL_Renderer* gSdlRenderer = nullptr;
SDL_Texture* gSdlTexture = nullptr;
SDL_Surface* gSdlTextureSurface = nullptr;

// TODO: Remove once migration to update-render cycle is completed.
FpsLimiter sharedFpsLimiter;

// 0x4CAD08
int _init_mode_320_200()
{
    return _GNW95_init_mode_ex(320, 200, 8);
}

// 0x4CAD40
int _init_mode_320_400()
{
    return _GNW95_init_mode_ex(320, 400, 8);
}

// 0x4CAD5C
int _init_mode_640_480_16()
{
    return -1;
}

// 0x4CAD64
int _init_mode_640_480()
{
    return _init_vesa_mode(640, 480);
}

// 0x4CAD94
int _init_mode_640_400()
{
    return _init_vesa_mode(640, 400);
}

// 0x4CADA8
int _init_mode_800_600()
{
    return _init_vesa_mode(800, 600);
}

// 0x4CADBC
int _init_mode_1024_768()
{
    return _init_vesa_mode(1024, 768);
}

// 0x4CADD0
int _init_mode_1280_1024()
{
    return _init_vesa_mode(1280, 1024);
}

// 0x4CADF8
void _get_start_mode_()
{
}

// 0x4CADFC
void _zero_vid_mem()
{
    if (_zero_mem) {
        _zero_mem();
    }
}

// 0x4CAE1C
int _GNW95_init_mode_ex(int width, int height, int bpp)
{
    bool fullscreen = true;
    int scale = 1;

    Config resolutionConfig;
    if (configInit(&resolutionConfig)) {
        if (configRead(&resolutionConfig, "f2_res.ini", false)) {
            int screenWidth;
            if (configGetInt(&resolutionConfig, "MAIN", "SCR_WIDTH", &screenWidth)) {
                width = screenWidth;
            }

            int screenHeight;
            if (configGetInt(&resolutionConfig, "MAIN", "SCR_HEIGHT", &screenHeight)) {
                height = screenHeight;
            }

            bool windowed;
            if (configGetBool(&resolutionConfig, "MAIN", "WINDOWED", &windowed)) {
                fullscreen = !windowed;
            }

            int scaleValue;
            if (configGetInt(&resolutionConfig, "MAIN", "SCALE_2X", &scaleValue)) {
                // Clamp before the +1: SCALE_2X=-1 used to make scale 0 and
                // divide by it below; a huge value overflowed.
                scale = clampDimension(scaleValue, 0, 3) + 1; // 0 = 1x, 1 = 2x
                // Only allow scaling if resulting game resolution is >= 640x480
                if ((width / scale) < 640 || (height / scale) < 480) {
                    scale = 1;
                } else {
                    width /= scale;
                    height /= scale;
                }
            }

            configGetBool(&resolutionConfig, "IFACE", "IFACE_BAR_MODE", &gInterfaceBarMode);
            if (configGetInt(&resolutionConfig, "IFACE", "IFACE_BAR_WIDTH", &gInterfaceBarWidth)) {
                gInterfaceBarWidth = clampDimension(gInterfaceBarWidth, 0, 4096);
            }
            if (configGetInt(&resolutionConfig, "IFACE", "IFACE_BAR_SIDE_ART", &gInterfaceSidePanelsImageId)
                && gInterfaceSidePanelsImageId < 0) {
                gInterfaceSidePanelsImageId = 0;
            }
            configGetBool(&resolutionConfig, "IFACE", "IFACE_BAR_SIDES_ORI", &gInterfaceSidePanelsExtendFromScreenEdge);
        }
        configFree(&resolutionConfig);
    }

    width = clampDimension(width, 320, 4096);
    height = clampDimension(height, 200, 4096);
    scale = clampDimension(scale, 1, 4);

    if (_GNW95_init_window(width, height, fullscreen, scale) == -1) {
        return -1;
    }

    if (directDrawInit(width, height, bpp) == -1) {
        return -1;
    }

    _scr_size.left = 0;
    _scr_size.top = 0;
    _scr_size.right = width - 1;
    _scr_size.bottom = height - 1;

    _mouse_blit_trans = nullptr;
    _scr_blit = _GNW95_ShowRect;
    _zero_mem = _GNW95_zero_vid_mem;
    _mouse_blit = _GNW95_ShowRect;

    return 0;
}

// 0x4CAECC
int _init_vesa_mode(int width, int height)
{
    return _GNW95_init_mode_ex(width, height, 8);
}

// 0x4CAEDC
int _GNW95_init_window(int width, int height, bool fullscreen, int scale)
{
    width = clampDimension(width, 320, 4096);
    height = clampDimension(height, 200, 4096);
    scale = clampDimension(scale, 1, 4);

    if (gSdlWindow != nullptr) {
        const bool geometryMatches = gWindowLogicalWidth == width
            && gWindowLogicalHeight == height
            && gWindowScale == scale
            && gWindowFullscreen == fullscreen;
        if (geometryMatches && gSdlRenderer != nullptr && gSdlTexture != nullptr
            && gSdlTextureSurface != nullptr) {
            return 0;
        }

        // Same-process relaunch with different geometry (or a renderer that
        // failed last time): resize/recreate instead of keeping stale
        // resolution state. The window itself is kept, as SDL and the
        // launcher overlay are shared across engines.
        destroyRenderer();
        SDL_SetWindowSize(gSdlWindow, width * scale, height * scale);
        SDL_SetWindowFullscreen(gSdlWindow, fullscreen ? SDL_WINDOW_FULLSCREEN : 0);
        if (!createRenderer(width, height)) {
            destroyRenderer();
            SDL_DestroyWindow(gSdlWindow);
            gSdlWindow = nullptr;
            gWindowLogicalWidth = 0;
            gWindowLogicalHeight = 0;
            gWindowScale = 0;
            return -1;
        }
        gWindowLogicalWidth = width;
        gWindowLogicalHeight = height;
        gWindowScale = scale;
        gWindowFullscreen = fullscreen;
        return 0;
    }

    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");

    Uint32 windowFlags = SDL_WINDOW_OPENGL | SDL_WINDOW_ALLOW_HIGHDPI;

    if (fullscreen) {
        windowFlags |= SDL_WINDOW_FULLSCREEN;
    }

    gSdlWindow = SDL_CreateWindow(gProgramWindowTitle, SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, width * scale, height * scale, windowFlags);
    if (gSdlWindow == nullptr) {
        return -1;
    }

    if (!createRenderer(width, height)) {
        destroyRenderer();

        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = nullptr;

        return -1;
    }

    gWindowLogicalWidth = width;
    gWindowLogicalHeight = height;
    gWindowScale = scale;
    gWindowFullscreen = fullscreen;

    return 0;
}

// 0x4CAF9C
int directDrawInit(int width, int height, int bpp)
{
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096 || bpp != 8) {
        return -1;
    }

    if (gSdlSurface != nullptr) {
        unsigned char* palette = directDrawGetPalette();
        directDrawFree();

        if (directDrawInit(width, height, bpp) == -1) {
            return -1;
        }

        directDrawSetPalette(palette);

        return 0;
    }

    gSdlSurface = SDL_CreateRGBSurface(0, width, height, bpp, 0, 0, 0, 0);
    if (gSdlSurface == nullptr || gSdlSurface->format == nullptr
        || gSdlSurface->format->palette == nullptr) {
        if (gSdlSurface != nullptr) {
            SDL_FreeSurface(gSdlSurface);
            gSdlSurface = nullptr;
        }
        return -1;
    }

    SDL_Color colors[256];
    for (int index = 0; index < 256; index++) {
        colors[index].r = index;
        colors[index].g = index;
        colors[index].b = index;
        colors[index].a = 255;
    }

    SDL_SetPaletteColors(gSdlSurface->format->palette, colors, 0, 256);

    return 0;
}

// 0x4CB1B0
void directDrawFree()
{
    if (gSdlSurface != nullptr) {
        SDL_FreeSurface(gSdlSurface);
        gSdlSurface = nullptr;
    }
}

// 0x4CB310
void directDrawSetPaletteInRange(unsigned char* palette, int start, int count)
{
    if (palette == nullptr) {
        return;
    }

    // Callers derive count from start/end values that can be out of range;
    // clamp to the 256-entry palette before touching the stack array.
    start = clampDimension(start, 0, 255);
    count = clampDimension(count, 0, 256 - start);
    if (count == 0) {
        return;
    }

    if (gSdlSurface != nullptr && gSdlSurface->format != nullptr
        && gSdlSurface->format->palette != nullptr) {
        SDL_Color colors[256];

        for (int index = 0; index < count; index++) {
            colors[index].r = palette[index * 3] << 2;
            colors[index].g = palette[index * 3 + 1] << 2;
            colors[index].b = palette[index * 3 + 2] << 2;
            colors[index].a = 255;
        }

        SDL_SetPaletteColors(gSdlSurface->format->palette, colors, start, count);
        if (gSdlTextureSurface != nullptr) {
            SDL_BlitSurface(gSdlSurface, nullptr, gSdlTextureSurface, nullptr);
        }
    }
}

// 0x4CB568
void directDrawSetPalette(unsigned char* palette)
{
    if (palette != nullptr && gSdlSurface != nullptr && gSdlSurface->format != nullptr
        && gSdlSurface->format->palette != nullptr) {
        SDL_Color colors[256];

        for (int index = 0; index < 256; index++) {
            colors[index].r = palette[index * 3] << 2;
            colors[index].g = palette[index * 3 + 1] << 2;
            colors[index].b = palette[index * 3 + 2] << 2;
            colors[index].a = 255;
        }

        SDL_SetPaletteColors(gSdlSurface->format->palette, colors, 0, 256);
        if (gSdlTextureSurface != nullptr) {
            SDL_BlitSurface(gSdlSurface, nullptr, gSdlTextureSurface, nullptr);
        }
    }
}

// 0x4CB68C
unsigned char* directDrawGetPalette()
{
    // 0x6ACA24
    static unsigned char palette[768];

    if (gSdlSurface != nullptr && gSdlSurface->format != nullptr
        && gSdlSurface->format->palette != nullptr
        && gSdlSurface->format->palette->colors != nullptr) {
        SDL_Color* colors = gSdlSurface->format->palette->colors;

        for (int index = 0; index < 256; index++) {
            SDL_Color* color = &(colors[index]);
            palette[index * 3] = color->r >> 2;
            palette[index * 3 + 1] = color->g >> 2;
            palette[index * 3 + 2] = color->b >> 2;
        }
    }

    return palette;
}

// 0x4CB850
void _GNW95_ShowRect(unsigned char* src, int srcPitch, int a3, int srcX, int srcY, int srcWidth, int srcHeight, int destX, int destY)
{
    (void)a3;
    if (src == nullptr || gSdlSurface == nullptr || gSdlSurface->pixels == nullptr
        || srcPitch <= 0 || srcWidth <= 0 || srcHeight <= 0) {
        return;
    }

    // Clip the destination rect to the surface, moving the source origin
    // with it, so a partially off-screen blit cannot write outside.
    if (destX < 0) {
        srcX -= destX;
        srcWidth += destX;
        destX = 0;
    }
    if (destY < 0) {
        srcY -= destY;
        srcHeight += destY;
        destY = 0;
    }
    if (srcX < 0 || srcY < 0 || srcWidth <= 0 || srcHeight <= 0
        || destX >= gSdlSurface->w || destY >= gSdlSurface->h) {
        return;
    }
    if (srcWidth > gSdlSurface->w - destX) {
        srcWidth = gSdlSurface->w - destX;
    }
    if (srcHeight > gSdlSurface->h - destY) {
        srcHeight = gSdlSurface->h - destY;
    }
    if (srcWidth > srcPitch - srcX) {
        srcWidth = srcPitch - srcX;
    }
    if (srcWidth <= 0 || srcHeight <= 0) {
        return;
    }

    blitBufferToBuffer(src + (size_t)srcPitch * srcY + srcX, srcWidth, srcHeight, srcPitch,
        (unsigned char*)gSdlSurface->pixels + (size_t)gSdlSurface->pitch * destY + destX,
        gSdlSurface->pitch);

    if (gSdlTextureSurface == nullptr) {
        return;
    }

    SDL_Rect srcRect;
    srcRect.x = destX;
    srcRect.y = destY;
    srcRect.w = srcWidth;
    srcRect.h = srcHeight;

    SDL_Rect destRect;
    destRect.x = destX;
    destRect.y = destY;
    destRect.w = srcWidth;
    destRect.h = srcHeight;
    SDL_BlitSurface(gSdlSurface, &srcRect, gSdlTextureSurface, &destRect);
}

// Clears drawing surface.
//
// 0x4CBBC8
void _GNW95_zero_vid_mem()
{
    if (!gProgramIsActive || gSdlSurface == nullptr || gSdlSurface->pixels == nullptr) {
        return;
    }

    unsigned char* surface = (unsigned char*)gSdlSurface->pixels;
    for (int y = 0; y < gSdlSurface->h; y++) {
        memset(surface, 0, gSdlSurface->w);
        surface += gSdlSurface->pitch;
    }

    if (gSdlTextureSurface != nullptr) {
        SDL_BlitSurface(gSdlSurface, nullptr, gSdlTextureSurface, nullptr);
    }
}

int screenGetWidth()
{
    // TODO: Make it on par with _xres;
    return rectGetWidth(&_scr_size);
}

int screenGetHeight()
{
    // TODO: Make it on par with _yres.
    return rectGetHeight(&_scr_size);
}

int screenGetVisibleHeight()
{
    int windowBottomMargin = 0;

    if (!gInterfaceBarMode) {
        windowBottomMargin = INTERFACE_BAR_HEIGHT;
    }
    const int visibleHeight = screenGetHeight() - windowBottomMargin;
    return visibleHeight > 0 ? visibleHeight : 0;
}

static bool createRenderer(int width, int height)
{
    if (gSdlWindow == nullptr || width <= 0 || height <= 0 || width > 4096 || height > 4096) {
        return false;
    }

    gSdlRenderer = SDL_CreateRenderer(gSdlWindow, -1, 0);
    if (gSdlRenderer == nullptr) {
        return false;
    }

    if (SDL_RenderSetLogicalSize(gSdlRenderer, width, height) != 0) {
        return false;
    }

    gSdlTexture = SDL_CreateTexture(gSdlRenderer, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING, width, height);
    if (gSdlTexture == nullptr) {
        return false;
    }

    Uint32 format;
    if (SDL_QueryTexture(gSdlTexture, &format, nullptr, nullptr, nullptr) != 0) {
        return false;
    }

    gSdlTextureSurface = SDL_CreateRGBSurfaceWithFormat(0, width, height, SDL_BITSPERPIXEL(format), format);
    if (gSdlTextureSurface == nullptr) {
        return false;
    }

    return true;
}

static void destroyRenderer()
{
    if (gSdlTextureSurface != nullptr) {
        SDL_FreeSurface(gSdlTextureSurface);
        gSdlTextureSurface = nullptr;
    }

    if (gSdlTexture != nullptr) {
        SDL_DestroyTexture(gSdlTexture);
        gSdlTexture = nullptr;
    }

    if (gSdlRenderer != nullptr) {
        SDL_DestroyRenderer(gSdlRenderer);
        gSdlRenderer = nullptr;
    }
}

void handleWindowSizeChanged()
{
    destroyRenderer();
    if (!createRenderer(screenGetWidth(), screenGetHeight())) {
        // renderPresent() is a no-op until a later init recreates the
        // renderer; log so a black screen leaves a trail.
        SDL_Log("VaultOS: renderer recreation failed: %s", SDL_GetError());
    }
}

void renderPresent()
{
#if defined(__APPLE__) && TARGET_OS_IOS
    if (gSdlTextureSurface != nullptr
        && fallout_engine_present_frame(gSdlTextureSurface->pixels,
            gSdlTextureSurface->pitch,
            gSdlTextureSurface->w,
            gSdlTextureSurface->h)) {
        return;
    }
#endif

    if (gSdlRenderer == nullptr || gSdlTexture == nullptr
        || gSdlTextureSurface == nullptr || gSdlTextureSurface->pixels == nullptr) {
        return;
    }

    SDL_UpdateTexture(gSdlTexture, nullptr, gSdlTextureSurface->pixels, gSdlTextureSurface->pitch);
    SDL_RenderClear(gSdlRenderer);
    SDL_RenderCopy(gSdlRenderer, gSdlTexture, nullptr, nullptr);
    SDL_RenderPresent(gSdlRenderer);
}

} // namespace fallout

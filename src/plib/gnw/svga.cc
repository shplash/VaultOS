#include "plib/gnw/svga.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/winmain.h"

#if defined(__APPLE__) && TARGET_OS_IOS
// The engine runs as a framework; the launcher's overlay is installed through
// the host callbacks instead of a direct application symbol.
#include "engine_glue.h"
#include "engine_present.h"
#endif

namespace fallout {

static bool createRenderer(int width, int height);
static void destroyRenderer();

// screen rect
Rect scr_size;

// 0x6ACA18
ScreenBlitFunc* scr_blit = GNW95_ShowRect;

SDL_Window* gSdlWindow = NULL;
SDL_Surface* gSdlSurface = NULL;
SDL_Renderer* gSdlRenderer = NULL;
SDL_Texture* gSdlTexture = NULL;
SDL_Surface* gSdlTextureSurface = NULL;

// TODO: Remove once migration to update-render cycle is completed.
FpsLimiter sharedFpsLimiter;

/// Whether there is a screen and something to present it with.
///
/// The renderer and its surface are torn down and rebuilt when the window
/// changes size, which on iOS happens as the interface rotates to landscape -
/// often while the intro movie is running. A rebuild that fails (a lost GL
/// context during rotation, say) used to leave these NULL while every drawing
/// path kept using them, so the first frame after it read through NULL.
static bool canPresent()
{
    return gSdlSurface != NULL
        && gSdlTextureSurface != NULL
        && gSdlTexture != NULL
        && gSdlRenderer != NULL;
}


// 0x4CB310
void GNW95_SetPaletteEntries(unsigned char* palette, int start, int count)
{
    if (palette == NULL || count <= 0) return;
    if (start < 0) {
        palette += (long long)(-start) * 3;
        count += start;
        start = 0;
    }
    if (start > 255 || count <= 0) return;
    if (count > 256 - start) count = 256 - start;
    if (canPresent() && gSdlSurface->format != NULL && gSdlSurface->format->palette != NULL) {
        SDL_Color colors[256];
        for (int index = 0; index < count; index++) {
            colors[index].r = (unsigned char)((palette[index * 3] > 63 ? 63 : palette[index * 3]) << 2);
            colors[index].g = (unsigned char)((palette[index * 3 + 1] > 63 ? 63 : palette[index * 3 + 1]) << 2);
            colors[index].b = (unsigned char)((palette[index * 3 + 2] > 63 ? 63 : palette[index * 3 + 2]) << 2);
            colors[index].a = 255;
        }
        SDL_SetPaletteColors(gSdlSurface->format->palette, colors, start, count);
        SDL_BlitSurface(gSdlSurface, NULL, gSdlTextureSurface, NULL);
    }
}

void GNW95_SetPalette(unsigned char* palette)
{
    if (palette == NULL) return;
    if (canPresent() && gSdlSurface->format != NULL && gSdlSurface->format->palette != NULL) {
        SDL_Color colors[256];

        for (int index = 0; index < 256; index++) {
            colors[index].r = (unsigned char)((palette[index * 3] > 63 ? 63 : palette[index * 3]) << 2);
            colors[index].g = (unsigned char)((palette[index * 3 + 1] > 63 ? 63 : palette[index * 3 + 1]) << 2);
            colors[index].b = (unsigned char)((palette[index * 3 + 2] > 63 ? 63 : palette[index * 3 + 2]) << 2);
            colors[index].a = 255;
        }

        SDL_SetPaletteColors(gSdlSurface->format->palette, colors, 0, 256);
        SDL_BlitSurface(gSdlSurface, NULL, gSdlTextureSurface, NULL);
    }
}


// 0x4CB850
void GNW95_ShowRect(unsigned char* src, unsigned int srcPitch, unsigned int a3, unsigned int srcX, unsigned int srcY, unsigned int srcWidth, unsigned int srcHeight, unsigned int destX, unsigned int destY)
{
    (void)a3;
    if (!canPresent() || src == NULL || srcPitch == 0 || srcWidth == 0 || srcHeight == 0) return;
    if (gSdlSurface->pixels == NULL || gSdlSurface->w <= 0 || gSdlSurface->h <= 0
        || gSdlSurface->pitch <= 0) return;
    // Clip against the destination surface and the source pitch. Callers
    // pass unsigned coordinates, so negative positions arrive huge and are
    // rejected by these bounds.
    if (destX >= (unsigned int)gSdlSurface->w || destY >= (unsigned int)gSdlSurface->h) return;
    if (srcX >= srcPitch) return;
    if (srcWidth > srcPitch - srcX) srcWidth = srcPitch - srcX;
    if (srcWidth > (unsigned int)gSdlSurface->w - destX) srcWidth = (unsigned int)gSdlSurface->w - destX;
    if (srcHeight > (unsigned int)gSdlSurface->h - destY) srcHeight = (unsigned int)gSdlSurface->h - destY;
    if (srcWidth == 0 || srcHeight == 0) return;

    buf_to_buf(src + (size_t)srcPitch * srcY + srcX, (int)srcWidth, (int)srcHeight, (int)srcPitch,
        (unsigned char*)gSdlSurface->pixels + (size_t)gSdlSurface->pitch * destY + destX,
        gSdlSurface->pitch);

    SDL_Rect srcRect;
    srcRect.x = (int)destX;
    srcRect.y = (int)destY;
    srcRect.w = (int)srcWidth;
    srcRect.h = (int)srcHeight;
    SDL_Rect destRect;
    destRect.x = (int)destX;
    destRect.y = (int)destY;
    destRect.w = (int)srcWidth;
    destRect.h = (int)srcHeight;
    SDL_BlitSurface(gSdlSurface, &srcRect, gSdlTextureSurface, &destRect);
}

bool svga_init(VideoOptions* video_options)
{
    if (video_options == NULL || video_options->width <= 0 || video_options->height <= 0
        || video_options->width > 8192 || video_options->height > 8192
        || video_options->scale <= 0 || video_options->scale > 16) {
        return false;
    }
    if (gSdlWindow != NULL || gSdlSurface != NULL) {
        svga_exit();
    }
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");

    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        return false;
    }

    Uint32 windowFlags = SDL_WINDOW_OPENGL | SDL_WINDOW_ALLOW_HIGHDPI;

    if (video_options->fullscreen) {
        windowFlags |= SDL_WINDOW_FULLSCREEN;
    }

    gSdlWindow = SDL_CreateWindow(GNW95_title, SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
        video_options->width * video_options->scale,
        video_options->height * video_options->scale,
        windowFlags);
    if (gSdlWindow == NULL) {
        return false;
    }

    if (!createRenderer(video_options->width, video_options->height)) {
        destroyRenderer();

        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;

        return false;
    }

    gSdlSurface = SDL_CreateRGBSurface(0,
        video_options->width,
        video_options->height,
        8,
        0,
        0,
        0,
        0);
    if (gSdlSurface == NULL) {
        destroyRenderer();

        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;

        // Without a surface there is nothing to set the palette on, so stop
        // here rather than dereference the NULL surface below.
        return false;
    }

    SDL_Color colors[256];
    for (int index = 0; index < 256; index++) {
        colors[index].r = index;
        colors[index].g = index;
        colors[index].b = index;
        colors[index].a = 255;
    }

    if (gSdlSurface->format == NULL || gSdlSurface->format->palette == NULL) {
        SDL_FreeSurface(gSdlSurface);
        gSdlSurface = NULL;
        destroyRenderer();
        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;
        return false;
    }
    SDL_SetPaletteColors(gSdlSurface->format->palette, colors, 0, 256);

    scr_size.ulx = 0;
    scr_size.uly = 0;
    scr_size.lrx = video_options->width - 1;
    scr_size.lry = video_options->height - 1;

    mouse_blit_trans = NULL;
    scr_blit = GNW95_ShowRect;
    mouse_blit = GNW95_ShowRect;

#if defined(__APPLE__) && TARGET_OS_IOS
    // SDL's view is now on screen; put the touch controls above it.
    fallout_engine_install_controls();
#endif

    return true;
}


void svga_exit()
{
    destroyRenderer();
    if (gSdlSurface != NULL) {
        SDL_FreeSurface(gSdlSurface);
        gSdlSurface = NULL;
    }
    if (gSdlWindow != NULL) {
        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;
    }
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

int screenGetWidth()
{
    // TODO: Make it on par with _xres;
    return rectGetWidth(&scr_size);
}

int screenGetHeight()
{
    // TODO: Make it on par with _yres.
    return rectGetHeight(&scr_size);
}

static bool createRenderer(int width, int height)
{
    if (gSdlWindow == NULL || width <= 0 || height <= 0 || width > 8192 || height > 8192) {
        return false;
    }
    gSdlRenderer = SDL_CreateRenderer(gSdlWindow, -1, 0);
    if (gSdlRenderer == NULL) {
        return false;
    }

    if (SDL_RenderSetLogicalSize(gSdlRenderer, width, height) != 0) {
        return false;
    }

    gSdlTexture = SDL_CreateTexture(gSdlRenderer, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING, width, height);
    if (gSdlTexture == NULL) {
        return false;
    }

    Uint32 format;
    if (SDL_QueryTexture(gSdlTexture, &format, NULL, NULL, NULL) != 0) {
        return false;
    }

    gSdlTextureSurface = SDL_CreateRGBSurfaceWithFormat(0, width, height, SDL_BITSPERPIXEL(format), format);
    if (gSdlTextureSurface == NULL) {
        return false;
    }

    return true;
}

static void destroyRenderer()
{
    if (gSdlTextureSurface != NULL) {
        SDL_FreeSurface(gSdlTextureSurface);
        gSdlTextureSurface = NULL;
    }

    if (gSdlTexture != NULL) {
        SDL_DestroyTexture(gSdlTexture);
        gSdlTexture = NULL;
    }

    if (gSdlRenderer != NULL) {
        SDL_DestroyRenderer(gSdlRenderer);
        gSdlRenderer = NULL;
    }
}

void handleWindowSizeChanged()
{
    destroyRenderer();

    if (!createRenderer(screenGetWidth(), screenGetHeight())) {
        // Half a renderer is worse than none: drop whatever was made and say
        // so, rather than leaving a NULL surface for the next blit to find.
        destroyRenderer();
        debug_printf("[svga] renderer could not be rebuilt for %dx%d\n", screenGetWidth(), screenGetHeight());
    }
}

void renderPresent()
{
    if (!canPresent()) {
        return;
    }

#if defined(__APPLE__) && TARGET_OS_IOS
    if (fallout_engine_present_frame(gSdlTextureSurface->pixels,
            gSdlTextureSurface->pitch,
            gSdlTextureSurface->w,
            gSdlTextureSurface->h)) {
        return;
    }
#endif

    SDL_UpdateTexture(gSdlTexture, NULL, gSdlTextureSurface->pixels, gSdlTextureSurface->pitch);
    SDL_RenderClear(gSdlRenderer);
    SDL_RenderCopy(gSdlRenderer, gSdlTexture, NULL, NULL);
    SDL_RenderPresent(gSdlRenderer);
}

} // namespace fallout

#include "plib/gnw/gnw.h"

#include <algorithm>

#include "game/palette.h"
#include "plib/color/color.h"
#include "plib/db/db.h"
#include "plib/gnw/button.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/intrface.h"
#include "plib/gnw/memory.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"
#include "plib/gnw/vcr.h"
#include "plib/gnw/winmain.h"

namespace fallout {

#define MAX_WINDOW_COUNT 50

// Encoded window colors are 257..262, selecting GNW_wcolor[0..5]. Anything
// else with the 0xFF00 bits set (script-controlled values included) falls
// back to its low byte instead of indexing GNW_wcolor/colorTable OOB.
static int gnw_resolve_color(int color)
{
    if ((color & 0xFF00) == 0) {
        return color;
    }
    int colorIndex = (color & 0xFF) - 1;
    if (colorIndex < 0 || colorIndex >= 6) {
        return (color & ~0xFFFF) | (color & 0xFF);
    }
    return (color & ~0xFFFF) | colorTable[GNW_wcolor[colorIndex] & 0x7FFF];
}

static int gnw_clamp_int(long long value, int low, int high)
{
    if (value < low) return low;
    if (value > high) return high;
    return (int)value;
}

static void win_free(int win);
static void win_clip(Window* window, RectPtr* rectListNodePtr, unsigned char* a3);
static void refresh_all(Rect* rect, unsigned char* a2);
static void* colorOpen(const char* path);
static int colorRead(void* handle, void* buf, size_t count);
static int colorClose(void* handle);

// 0x53A22C
static bool GNW95_already_running = false;

#ifdef _WIN32
// 0x53A230
static HANDLE GNW95_title_mutex = INVALID_HANDLE_VALUE;
#endif

// 0x53A234
bool GNW_win_init_flag = false;

// 0x53A238
int GNW_wcolor[6] = {
    0,
    0,
    0,
    0,
    0,
    0,
};

// 0x53A250
static unsigned char* screen_buffer = NULL;

// 0x6AC120
static int window_index[MAX_WINDOW_COUNT];

// 0x6AC1E8
static Window* window[MAX_WINDOW_COUNT];

// 0x6AC2B4
static int num_windows;

// 0x6AC2B8
static int window_flags;

// 0x6AC2BC
static bool buffering;

// 0x6AC2C0
static int bk_color;

// 0x6AC2C8
static int doing_refresh_all;

// 0x6AC2CC
void* GNW_texture;

// 0x4C1CF0
int win_init(VideoOptions* video_options, int flags)
{
#ifdef _WIN32
    CloseHandle(GNW95_mutex);
    GNW95_mutex = INVALID_HANDLE_VALUE;
#endif

    if (GNW95_already_running) {
        return WINDOW_MANAGER_ERR_ALREADY_RUNNING;
    }

#ifdef _WIN32
    if (GNW95_title_mutex == INVALID_HANDLE_VALUE) {
        return WINDOW_MANAGER_ERR_TITLE_NOT_SET;
    }
#endif

    if (GNW_win_init_flag) {
        return WINDOW_MANAGER_ERR_WINDOW_SYSTEM_ALREADY_INITIALIZED;
    }

    for (int index = 0; index < MAX_WINDOW_COUNT; index++) {
        window_index[index] = -1;
    }

    if (db_total() == 0) {
        if (db_init(NULL, NULL, "", 1) == INVALID_DATABASE_HANDLE) {
            return WINDOW_MANAGER_ERR_INITIALIZING_DEFAULT_DATABASE;
        }
    }

    if (GNW_text_init() == -1) {
        return WINDOW_MANAGER_ERR_INITIALIZING_TEXT_FONTS;
    }

    if (!svga_init(video_options)) {
        svga_exit();

        return WINDOW_MANAGER_ERR_INITIALIZING_VIDEO_MODE;
    }

    if ((flags & 1) != 0) {
        long long screenWidth = (long long)scr_size.lrx - scr_size.ulx + 1;
        long long screenHeight = (long long)scr_size.lry - scr_size.uly + 1;
        if (screenWidth <= 0 || screenHeight <= 0 || screenWidth > 8192 || screenHeight > 8192) {
            svga_exit();
            return WINDOW_MANAGER_ERR_INITIALIZING_VIDEO_MODE;
        }
        screen_buffer = (unsigned char*)mem_malloc((size_t)screenWidth * (size_t)screenHeight);
        if (screen_buffer == NULL) {
            svga_exit();

            return WINDOW_MANAGER_ERR_NO_MEMORY;
        }
    }

    buffering = false;
    doing_refresh_all = 0;

    colorInitIO(colorOpen, colorRead, colorClose);
    colorRegisterAlloc(mem_malloc, mem_realloc, mem_free);

    if (!initColors()) {
        unsigned char* palette = (unsigned char*)mem_malloc(768);
        if (palette == NULL) {
            svga_exit();

            if (screen_buffer != NULL) {
                mem_free(screen_buffer);
                screen_buffer = NULL;
            }

            return WINDOW_MANAGER_ERR_NO_MEMORY;
        }

        buf_fill(palette, 768, 1, 768, 0);

        // TODO: Incomplete.
        // _colorBuildColorTable(getSystemPalette(), palette);

        mem_free(palette);
    }

    GNW_debug_init();

    if (GNW_input_init(flags) == -1) {
        return WINDOW_MANAGER_ERR_INITIALIZING_INPUT;
    }

    GNW_intr_init();

    Window* w = window[0] = (Window*)mem_malloc(sizeof(*w));
    if (w == NULL) {
        svga_exit();

        if (screen_buffer != NULL) {
            mem_free(screen_buffer);
        }

        return WINDOW_MANAGER_ERR_NO_MEMORY;
    }

    w->id = 0;
    w->flags = 0;
    w->rect.ulx = scr_size.ulx;
    w->rect.uly = scr_size.uly;
    w->rect.lrx = scr_size.lrx;
    w->rect.lry = scr_size.lry;
    w->width = scr_size.lrx - scr_size.ulx + 1;
    w->height = scr_size.lry - scr_size.uly + 1;
    w->tx = 0;
    w->ty = 0;
    w->buffer = NULL;
    w->buttonListHead = NULL;
    w->hoveredButton = NULL;
    w->clickedButton = 0;
    w->menuBar = NULL;

    num_windows = 1;
    GNW_win_init_flag = 1;
    window_index[0] = 0;
    bk_color = 0;
    window_flags = flags;

    // NOTE: Uninline.
    win_no_texture();

    static bool winExitRegistered = false;
    if (!winExitRegistered) {
        winExitRegistered = true;
        atexit(win_exit);
    }

    return WINDOW_MANAGER_OK;
}

// 0x4C2224
int win_active()
{
    return GNW_win_init_flag;
}


// 0x4C222C
void win_exit(void)
{
    static bool insideWinExit = false;

    if (!insideWinExit) {
        insideWinExit = true;
        if (GNW_win_init_flag) {
            GNW_win_init_flag = false;
            GNW_intr_exit();

            int count = num_windows;
            if (count < 0) count = 0;
            if (count > MAX_WINDOW_COUNT) count = MAX_WINDOW_COUNT;
            for (int index = count - 1; index >= 0; index--) {
                if (window[index] != NULL) {
                    win_free(window[index]->id);
                    window[index] = NULL;
                }
            }
            num_windows = 0;
            for (int index = 0; index < MAX_WINDOW_COUNT; index++) {
                window_index[index] = -1;
                window[index] = NULL;
            }

            if (GNW_texture != NULL) {
                mem_free(GNW_texture);
                GNW_texture = NULL;
            }
            if (screen_buffer != NULL) {
                mem_free(screen_buffer);
                screen_buffer = NULL;
            }
            buffering = false;

            svga_exit();
            GNW_input_exit();
            GNW_rect_exit();
            GNW_text_exit();
            colorsClose();

#ifdef _WIN32
            CloseHandle(GNW95_title_mutex);
            GNW95_title_mutex = INVALID_HANDLE_VALUE;
#endif
        }
        insideWinExit = false;
    }
}

int win_add(int x, int y, int width, int height, int color, int flags)
{
    int v23;
    int v25, v26;
    Window* tmp;

    if (!GNW_win_init_flag) {
        return -1;
    }

    if (num_windows < 0 || num_windows >= MAX_WINDOW_COUNT) {
        return -1;
    }
    if (width <= 0 || height <= 0
        || width > rectGetWidth(&scr_size)
        || height > rectGetHeight(&scr_size)) {
        return -1;
    }

    Window* w = window[num_windows] = (Window*)mem_malloc(sizeof(*w));
    if (w == NULL) {
        return -1;
    }

    w->buffer = (unsigned char*)mem_malloc((size_t)width * (size_t)height);
    if (w->buffer == NULL) {
        mem_free(w);
        return -1;
    }

    int index = 1;
    while (index < MAX_WINDOW_COUNT && GNW_find(index) != NULL) {
        index++;
    }
    if (index >= MAX_WINDOW_COUNT) {
        mem_free(w->buffer);
        mem_free(w);
        return -1;
    }

    w->id = index;

    if ((flags & WINDOW_USE_DEFAULTS) != 0) {
        flags |= window_flags;
    }

    w->width = width;
    w->height = height;
    w->flags = flags;
    w->tx = rand() & 0xFFFE;
    w->ty = rand() & 0xFFFE;

    if (color == 256) {
        if (GNW_texture == NULL) {
            color = colorTable[GNW_wcolor[0] & 0x7FFF];
        }
    } else {
        color = gnw_resolve_color(color);
    }

    w->rect.ulx = x;
    w->rect.uly = y;
    w->rect.lrx = x + width - 1;
    w->rect.lry = y + height - 1;
    w->buttonListHead = 0;
    w->hoveredButton = 0;
    w->clickedButton = 0;
    w->menuBar = NULL;
    w->blitProc = trans_buf_to_buf;
    w->color = color;
    window_index[index] = num_windows;
    num_windows++;

    win_fill(index, 0, 0, width, height, color);

    w->flags |= WINDOW_HIDDEN;
    win_move(index, x, y);
    w->flags = flags;

    if ((flags & WINDOW_MOVE_ON_TOP) == 0) {
        v23 = num_windows - 2;
        while (v23 > 0) {
            if (!(window[v23]->flags & WINDOW_MOVE_ON_TOP)) {
                break;
            }
            v23--;
        }

        if (v23 != num_windows - 2) {
            v25 = v23 + 1;
            v26 = num_windows - 1;
            while (v26 > v25) {
                tmp = window[v26 - 1];
                window[v26] = tmp;
                window_index[tmp->id] = v26;
                v26--;
            }

            window[v25] = w;
            window_index[index] = v25;
        }
    }

    return index;
}


// 0x4C2524
void win_delete(int win)
{
    if (!GNW_win_init_flag) {
        return;
    }
    Window* w = GNW_find(win);
    if (w == NULL) {
        return;
    }
    Rect rect;
    rectCopy(&rect, &(w->rect));
    int v1 = window_index[w->id];
    if (v1 < 0 || v1 >= num_windows || num_windows <= 0) {
        return;
    }
    win_free(win);
    window_index[win] = -1;
    for (int index = v1; index < num_windows - 1; index++) {
        window[index] = window[index + 1];
        if (window[index] != NULL
            && window[index]->id >= 0 && window[index]->id < MAX_WINDOW_COUNT) {
            window_index[window[index]->id] = index;
        }
    }
    num_windows--;
    if (num_windows >= 0 && num_windows < MAX_WINDOW_COUNT) {
        window[num_windows] = NULL;
    }
    win_refresh_all(&rect);
}

static void win_free(int win)
{
    Window* w = GNW_find(win);
    if (w == NULL) {
        return;
    }

    if (w->buffer != NULL) {
        mem_free(w->buffer);
    }

    if (w->menuBar != NULL) {
        mem_free(w->menuBar);
    }

    Button* curr = w->buttonListHead;
    while (curr != NULL) {
        Button* next = curr->next;
        GNW_delete_button(curr);
        curr = next;
    }

    mem_free(w);
}

// 0x4C2614
void win_buffering(bool state)
{
    if (screen_buffer != NULL) {
        buffering = state;
    }
}

// 0x4C2624
void win_border(int win)
{
    if (!GNW_win_init_flag) {
        return;
    }

    Window* w = GNW_find(win);
    if (w == NULL || w->buffer == NULL || w->width < 12 || w->height < 12) {
        return;
    }

    lighten_buf(w->buffer + 5, w->width - 10, 5, w->width);
    lighten_buf(w->buffer, 5, w->height, w->width);
    lighten_buf(w->buffer + w->width - 5, 5, w->height, w->width);
    lighten_buf(w->buffer + w->width * (w->height - 5) + 5, w->width - 10, 5, w->width);

    draw_box(w->buffer, w->width, 0, 0, w->width - 1, w->height - 1, colorTable[0]);

    draw_shaded_box(w->buffer, w->width, 1, 1, w->width - 2, w->height - 2, colorTable[GNW_wcolor[1] & 0x7FFF], colorTable[GNW_wcolor[2] & 0x7FFF]);
    draw_shaded_box(w->buffer, w->width, 5, 5, w->width - 6, w->height - 6, colorTable[GNW_wcolor[2] & 0x7FFF], colorTable[GNW_wcolor[1] & 0x7FFF]);
}

// 0x4C2754
void win_no_texture()
{
    if (GNW_win_init_flag) {
        if (GNW_texture != NULL) {
            mem_free(GNW_texture);
            GNW_texture = NULL;
        }

        GNW_wcolor[0] = 10570;
        GNW_wcolor[1] = 15855;
        GNW_wcolor[2] = 8456;
        GNW_wcolor[3] = 21140;
        GNW_wcolor[4] = 32747;
        GNW_wcolor[5] = 31744;
    }
}

// 0x4C28D4
void win_set_bk_color(int color)
{
    if (GNW_win_init_flag) {
        bk_color = color;
        win_draw(0);
    }
}


// 0x4C2908
void win_print(int win, const char* str, int width, int x, int y, int color)
{
    if (!GNW_win_init_flag || str == NULL) {
        return;
    }
    Window* w = GNW_find(win);
    if (w == NULL || w->buffer == NULL || w->width <= 0 || w->height <= 0) {
        return;
    }
    if (x < 0 || y < 0 || x >= w->width || y >= w->height || width < 0) {
        return;
    }
    if (width == 0) {
        width = (color & 0x040000) ? text_mono_width(str) : text_width(str);
    }
    if (width <= 0) {
        return;
    }
    if ((long long)width + x > w->width) {
        if (!(color & 0x04000000)) {
            return;
        }
        width = w->width - x;
    }
    int height = text_height();
    if (height <= 0) {
        return;
    }
    // Shadow text writes one row below the glyph box.
    int neededHeight = height + ((color & FONT_SHADOW) ? 1 : 0);
    if ((long long)y + neededHeight > w->height) {
        return;
    }
    unsigned char* buf = w->buffer + (size_t)y * (size_t)w->width + x;
    if (!(color & 0x02000000)) {
        if (w->color == 256 && GNW_texture != NULL) {
            buf_texture(buf, width, height, w->width, GNW_texture, w->tx + x, w->ty + y);
        } else {
            buf_fill(buf, width, height, w->width, w->color & 0xFF);
        }
    }
    int textColor = gnw_resolve_color(color);
    text_to_buf(buf, str, width, w->width, textColor);
    if (color & 0x01000000) {
        Rect rect;
        rect.ulx = w->rect.ulx + x;
        rect.uly = w->rect.uly + y;
        rect.lrx = rect.ulx + width - 1;
        rect.lry = rect.uly + neededHeight - 1;
        GNW_win_refresh(w, &rect, NULL);
    }
}


// 0x4C2A98
void win_text(int win, char** fileNameList, int fileNameListLength, int maxWidth, int x, int y, int color)
{
    if (!GNW_win_init_flag || fileNameList == NULL || fileNameListLength <= 0) {
        return;
    }
    Window* w = GNW_find(win);
    if (w == NULL || w->buffer == NULL) {
        return;
    }
    if (fileNameListLength > 10000) fileNameListLength = 10000;
    int lineHeight = text_height();
    if (lineHeight <= 0 || x < 0 || y < 0 || maxWidth < 0) {
        return;
    }
    for (int index = 0; index < fileNameListLength; index++) {
        long long lineY = (long long)y + (long long)index * lineHeight;
        if (lineY + lineHeight > w->height) {
            break;
        }
        char* fileName = fileNameList[index];
        if (fileName == NULL) {
            continue;
        }
        if (*fileName != '\0') {
            win_print(win, fileName, maxWidth, x, (int)lineY, color);
        } else if (maxWidth > 0 && (long long)x + maxWidth <= w->width) {
            unsigned char* ptr = w->buffer + (size_t)lineY * (size_t)w->width + x;
            int v1 = lineHeight / 2;
            int v2 = v1 + 1;
            if (v2 < lineHeight) {
                draw_line(ptr, w->width, 0, v1, maxWidth - 1, v1, colorTable[GNW_wcolor[2] & 0x7FFF]);
                draw_line(ptr, w->width, 0, v2, maxWidth - 1, v2, colorTable[GNW_wcolor[1] & 0x7FFF]);
            }
        }
    }
}


// 0x4C2BE0
void win_line(int win, int left, int top, int right, int bottom, int color)
{
    if (!GNW_win_init_flag) return;
    Window* w = GNW_find(win);
    if (w == NULL || w->buffer == NULL || w->width <= 0 || w->height <= 0) return;
    color = gnw_resolve_color(color);
    // Reject lines entirely outside, clamp endpoints into the window.
    if ((left < 0 && right < 0) || (left >= w->width && right >= w->width)
        || (top < 0 && bottom < 0) || (top >= w->height && bottom >= w->height)) {
        return;
    }
    left = gnw_clamp_int(left, 0, w->width - 1);
    right = gnw_clamp_int(right, 0, w->width - 1);
    top = gnw_clamp_int(top, 0, w->height - 1);
    bottom = gnw_clamp_int(bottom, 0, w->height - 1);
    draw_line(w->buffer, w->width, left, top, right, bottom, color);
}


// 0x4C2C44
void win_box(int win, int left, int top, int right, int bottom, int color)
{
    if (!GNW_win_init_flag) return;
    Window* w = GNW_find(win);
    if (w == NULL || w->buffer == NULL || w->width <= 0 || w->height <= 0) return;
    color = gnw_resolve_color(color);
    if (right < left) { int tmp = left; left = right; right = tmp; }
    if (bottom < top) { int tmp = top; top = bottom; bottom = tmp; }
    if (right < 0 || bottom < 0 || left >= w->width || top >= w->height) return;
    left = gnw_clamp_int(left, 0, w->width - 1);
    right = gnw_clamp_int(right, 0, w->width - 1);
    top = gnw_clamp_int(top, 0, w->height - 1);
    bottom = gnw_clamp_int(bottom, 0, w->height - 1);
    draw_box(w->buffer, w->width, left, top, right, bottom, color);
}


// 0x4C2CD4
void win_shaded_box(int id, int ulx, int uly, int lrx, int lry, int color1, int color2)
{
    if (!GNW_win_init_flag) return;
    Window* w = GNW_find(id);
    if (w == NULL || w->buffer == NULL || w->width <= 0 || w->height <= 0) return;
    color1 = gnw_resolve_color(color1);
    color2 = gnw_resolve_color(color2);
    if (lrx < ulx) { int tmp = ulx; ulx = lrx; lrx = tmp; }
    if (lry < uly) { int tmp = uly; uly = lry; lry = tmp; }
    if (lrx < 0 || lry < 0 || ulx >= w->width || uly >= w->height) return;
    ulx = gnw_clamp_int(ulx, 0, w->width - 1);
    lrx = gnw_clamp_int(lrx, 0, w->width - 1);
    uly = gnw_clamp_int(uly, 0, w->height - 1);
    lry = gnw_clamp_int(lry, 0, w->height - 1);
    draw_shaded_box(w->buffer, w->width, ulx, uly, lrx, lry, color1, color2);
}


// 0x4C2D84
void win_fill(int win, int x, int y, int width, int height, int color)
{
    if (!GNW_win_init_flag) return;
    Window* w = GNW_find(win);
    if (w == NULL || w->buffer == NULL || w->width <= 0 || w->height <= 0) return;
    if (width <= 0 || height <= 0) return;
    // Clip the rectangle to the window.
    long long x1 = x, y1 = y;
    long long x2 = (long long)x + width, y2 = (long long)y + height;
    if (x2 <= 0 || y2 <= 0 || x1 >= w->width || y1 >= w->height) return;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > w->width) x2 = w->width;
    if (y2 > w->height) y2 = w->height;
    int clipWidth = (int)(x2 - x1);
    int clipHeight = (int)(y2 - y1);
    unsigned char* buf = w->buffer + (size_t)y1 * (size_t)w->width + (size_t)x1;
    if (color == 256) {
        if (GNW_texture != NULL) {
            buf_texture(buf, clipWidth, clipHeight, w->width, GNW_texture,
                (int)(x1 + w->tx), (int)(y1 + w->ty));
            return;
        }
        color = colorTable[GNW_wcolor[0] & 0x7FFF] & 0xFF;
    } else {
        color = gnw_resolve_color(color) & 0xFF;
    }
    buf_fill(buf, clipWidth, clipHeight, w->width, color);
}


// 0x4C2E68
void win_show(int win)
{
    if (!GNW_win_init_flag) return;
    Window* w = GNW_find(win);
    if (w == NULL) return;
    int v3 = window_index[w->id];
    if (v3 < 0 || v3 >= num_windows) return;

    if (w->flags & WINDOW_HIDDEN) {
        w->flags &= ~WINDOW_HIDDEN;
        if (v3 == num_windows - 1) {
            GNW_win_refresh(w, &(w->rect), NULL);
        }
    }

    int v5 = num_windows - 1;
    if (v3 < v5 && !(w->flags & WINDOW_DONT_MOVE_TOP)) {
        int v7 = v3;
        while (v3 < v5 && v7 + 1 < num_windows && window[v7 + 1] != NULL
            && ((w->flags & WINDOW_MOVE_ON_TOP) || !(window[v7 + 1]->flags & WINDOW_MOVE_ON_TOP))) {
            Window* v6 = window[v7 + 1];
            window[v7] = v6;
            v7++;
            if (v6->id >= 0 && v6->id < MAX_WINDOW_COUNT) {
                window_index[v6->id] = v3;
            }
            v3++;
        }
        window[v3] = w;
        window_index[w->id] = v3;
        GNW_win_refresh(w, &(w->rect), NULL);
    }
}

void win_hide(int win)
{
    if (!GNW_win_init_flag) {
        return;
    }

    Window* w = GNW_find(win);
    if (w == NULL) {
        return;
    }

    if ((w->flags & WINDOW_HIDDEN) == 0) {
        w->flags |= WINDOW_HIDDEN;
        refresh_all(&(w->rect), NULL);
    }
}

// 0x4C2F5C
void win_move(int win, int x, int y)
{
    Window* w = GNW_find(win);

    if (!GNW_win_init_flag) {
        return;
    }

    if (w == NULL) {
        return;
    }

    Rect rect;
    rectCopy(&rect, &(w->rect));

    long long lx = x;
    long long ly = y;
    if (lx < 0) lx = 0;
    if (ly < 0) ly = 0;
    if ((w->flags & WINDOW_MANAGED) != 0) {
        lx += 2;
    }
    long long maxX = (long long)scr_size.lrx - w->width + 1;
    long long maxY = (long long)scr_size.lry - w->height + 1;
    if (maxX < 0) maxX = 0;
    if (maxY < 0) maxY = 0;
    if (lx > maxX) lx = maxX;
    if (ly > maxY) ly = maxY;
    x = (int)lx;
    y = (int)ly;

    if ((w->flags & WINDOW_MANAGED) != 0) {
        // TODO: Not sure what this means.
        x &= ~0x03;
    }

    w->rect.ulx = x;
    w->rect.uly = y;
    w->rect.lrx = w->width + x - 1;
    w->rect.lry = w->height + y - 1;

    if ((w->flags & WINDOW_HIDDEN) == 0) {
        GNW_win_refresh(w, &(w->rect), NULL);

        if (GNW_win_init_flag) {
            refresh_all(&rect, NULL);
        }
    }
}

// 0x4C3018
void win_draw(int win)
{
    Window* w = GNW_find(win);

    if (!GNW_win_init_flag) {
        return;
    }

    if (w == NULL) {
        return;
    }

    GNW_win_refresh(w, &(w->rect), NULL);
}

// 0x4C303C
void win_draw_rect(int win, const Rect* rect)
{
    Window* w = GNW_find(win);

    if (!GNW_win_init_flag) {
        return;
    }

    if (w == NULL || rect == NULL) {
        return;
    }

    Rect newRect;
    rectCopy(&newRect, rect);
    rectOffset(&newRect, w->rect.ulx, w->rect.uly);

    GNW_win_refresh(w, &newRect, NULL);
}

// 0x4C3094
void GNW_win_refresh(Window* w, Rect* rect, unsigned char* a3)
{
    RectPtr v26, v20, v23, v24;
    int dest_pitch;

    dest_pitch = 0;

    if (w == NULL || rect == NULL) {
        return;
    }
    if ((w->flags & WINDOW_HIDDEN) != 0) {
        return;
    }

    if ((w->flags & WINDOW_TRANSPARENT) && buffering && !doing_refresh_all) {
        // TODO: Incomplete.
    } else {
        v26 = rect_malloc();
        if (v26 == NULL) {
            return;
        }

        v26->next = NULL;

        // Intersect with the window and the screen: screen-buffer and
        // scr_blit indexing below assumes on-screen coordinates.
        v26->rect.ulx = std::max(std::max(w->rect.ulx, rect->ulx), scr_size.ulx);
        v26->rect.uly = std::max(std::max(w->rect.uly, rect->uly), scr_size.uly);
        v26->rect.lrx = std::min(std::min(w->rect.lrx, rect->lrx), scr_size.lrx);
        v26->rect.lry = std::min(std::min(w->rect.lry, rect->lry), scr_size.lry);

        if (v26->rect.lrx >= v26->rect.ulx && v26->rect.lry >= v26->rect.uly) {
            if (a3) {
                long long pitch = (long long)rect->lrx - rect->ulx + 1;
                if (pitch <= 0 || pitch > 8192) {
                    rect_free(v26);
                    return;
                }
                dest_pitch = (int)pitch;
            }

            win_clip(w, &v26, a3);

            if (w->id) {
                v20 = v26;
                while (v20) {
                    GNW_button_refresh(w, &(v20->rect));

                    if (a3) {
                        if (buffering && (w->flags & WINDOW_TRANSPARENT) && w->blitProc != NULL) {
                            w->blitProc(w->buffer + v20->rect.ulx - w->rect.ulx + (v20->rect.uly - w->rect.uly) * w->width,
                                v20->rect.lrx - v20->rect.ulx + 1,
                                v20->rect.lry - v20->rect.uly + 1,
                                w->width,
                                a3 + dest_pitch * (v20->rect.uly - rect->uly) + v20->rect.ulx - rect->ulx,
                                dest_pitch);
                        } else {
                            buf_to_buf(
                                w->buffer + v20->rect.ulx - w->rect.ulx + (v20->rect.uly - w->rect.uly) * w->width,
                                v20->rect.lrx - v20->rect.ulx + 1,
                                v20->rect.lry - v20->rect.uly + 1,
                                w->width,
                                a3 + dest_pitch * (v20->rect.uly - rect->uly) + v20->rect.ulx - rect->ulx,
                                dest_pitch);
                        }
                    } else {
                        if (buffering) {
                            if ((w->flags & WINDOW_TRANSPARENT) && w->blitProc != NULL && screen_buffer != NULL) {
                                w->blitProc(
                                    w->buffer + v20->rect.ulx - w->rect.ulx + (v20->rect.uly - w->rect.uly) * w->width,
                                    v20->rect.lrx - v20->rect.ulx + 1,
                                    v20->rect.lry - v20->rect.uly + 1,
                                    w->width,
                                    screen_buffer + v20->rect.uly * (scr_size.lrx - scr_size.ulx + 1) + v20->rect.ulx,
                                    scr_size.lrx - scr_size.ulx + 1);
                            } else if (screen_buffer != NULL) {
                                buf_to_buf(
                                    w->buffer + v20->rect.ulx - w->rect.ulx + (v20->rect.uly - w->rect.uly) * w->width,
                                    v20->rect.lrx - v20->rect.ulx + 1,
                                    v20->rect.lry - v20->rect.uly + 1,
                                    w->width,
                                    screen_buffer + v20->rect.uly * (scr_size.lrx - scr_size.ulx + 1) + v20->rect.ulx,
                                    scr_size.lrx - scr_size.ulx + 1);
                            }
                        } else if (scr_blit != NULL && w->buffer != NULL) {
                            scr_blit(
                                w->buffer + v20->rect.ulx - w->rect.ulx + (v20->rect.uly - w->rect.uly) * w->width,
                                w->width,
                                v20->rect.lry - v20->rect.uly + 1,
                                0,
                                0,
                                v20->rect.lrx - v20->rect.ulx + 1,
                                v20->rect.lry - v20->rect.uly + 1,
                                v20->rect.ulx,
                                v20->rect.uly);
                        }
                    }

                    v20 = v20->next;
                }
            } else {
                rectdata* v16 = v26;
                while (v16 != NULL) {
                    int width = v16->rect.lrx - v16->rect.ulx + 1;
                    int height = v16->rect.lry - v16->rect.uly + 1;
                    unsigned char* buf = (width > 0 && height > 0)
                        ? (unsigned char*)mem_malloc((size_t)width * (size_t)height) : NULL;
                    if (buf != NULL) {
                        buf_fill(buf, width, height, width, bk_color & 0xFF);
                        if (dest_pitch != 0) {
                            buf_to_buf(
                                buf,
                                width,
                                height,
                                width,
                                a3 + dest_pitch * (v16->rect.uly - rect->uly) + v16->rect.ulx - rect->ulx,
                                dest_pitch);
                        } else {
                            if (buffering && screen_buffer != NULL) {
                                buf_to_buf(buf,
                                    width,
                                    height,
                                    width,
                                    screen_buffer + v16->rect.uly * (scr_size.lrx - scr_size.ulx + 1) + v16->rect.ulx,
                                    scr_size.lrx - scr_size.ulx + 1);
                            } else if (scr_blit != NULL) {
                                scr_blit(buf, width, height, 0, 0, width, height, v16->rect.ulx, v16->rect.uly);
                            }
                        }

                        mem_free(buf);
                    }
                    v16 = v16->next;
                }
            }

            v23 = v26;
            while (v23) {
                v24 = v23->next;

                if (buffering && !a3 && screen_buffer != NULL && scr_blit != NULL) {
                    scr_blit(
                        screen_buffer + v23->rect.ulx + (scr_size.lrx - scr_size.ulx + 1) * v23->rect.uly,
                        scr_size.lrx - scr_size.ulx + 1,
                        v23->rect.lry - v23->rect.uly + 1,
                        0,
                        0,
                        v23->rect.lrx - v23->rect.ulx + 1,
                        v23->rect.lry - v23->rect.uly + 1,
                        v23->rect.ulx,
                        v23->rect.uly);
                }

                rect_free(v23);

                v23 = v24;
            }

            if (!doing_refresh_all && a3 == NULL && mouse_hidden() == 0) {
                if (mouse_in(rect->ulx, rect->uly, rect->lrx, rect->lry)) {
                    mouse_show();
                }
            }
        } else {
            rect_free(v26);
        }
    }
}

// 0x4C3654
void win_refresh_all(Rect* rect)
{
    if (GNW_win_init_flag) {
        refresh_all(rect, NULL);
    }
}

// 0x4C3668
static void win_clip(Window* w, RectPtr* rectListNodePtr, unsigned char* a3)
{
    int win;

    if (w == NULL || rectListNodePtr == NULL
        || w->id < 0 || w->id >= MAX_WINDOW_COUNT) {
        return;
    }
    int startIndex = window_index[w->id];
    if (startIndex < 0) startIndex = 0;
    for (win = startIndex + 1; win < num_windows && win < MAX_WINDOW_COUNT; win++) {
        if (*rectListNodePtr == NULL) {
            break;
        }

        // TODO: Review.
        Window* w = window[win];
        if (w != NULL && !(w->flags & WINDOW_HIDDEN)) {
            if (!buffering || !(w->flags & WINDOW_TRANSPARENT)) {
                rect_clip_list(rectListNodePtr, &(w->rect));
            } else {
                if (!doing_refresh_all) {
                    GNW_win_refresh(w, &(w->rect), NULL);
                    rect_clip_list(rectListNodePtr, &(w->rect));
                }
            }
        }
    }

    if (a3 == screen_buffer || a3 == NULL) {
        if (mouse_hidden() == 0) {
            Rect rect;
            mouse_get_rect(&rect);
            rect_clip_list(rectListNodePtr, &rect);
        }
    }
}

// 0x4C3714
void win_drag(int win)
{
    Window* w = GNW_find(win);

    if (!GNW_win_init_flag) {
        return;
    }

    if (w == NULL) {
        return;
    }

    win_show(win);

    Rect rect;
    rectCopy(&rect, &(w->rect));

    GNW_do_bk_process();

    if (vcr_update() != 3) {
        mouse_info();
    }

    // Input processing above may have deleted this window.
    w = GNW_find(win);
    if (w != NULL && (w->flags & WINDOW_MANAGED) && (w->rect.ulx & 3)) {
        win_move(w->id, w->rect.ulx, w->rect.uly);
    }
}

// 0x4C38B0
void win_get_mouse_buf(unsigned char* a1)
{
    if (a1 == NULL) return;
    Rect rect;
    mouse_get_rect(&rect);
    refresh_all(&rect, a1);
}


// 0x4C38CC
static void refresh_all(Rect* rect, unsigned char* a2)
{
    if (rect == NULL) return;
    int previous = doing_refresh_all;
    doing_refresh_all = 1;
    int count = num_windows;
    if (count < 0) count = 0;
    if (count > MAX_WINDOW_COUNT) count = MAX_WINDOW_COUNT;
    for (int index = 0; index < count; index++) {
        if (window[index] != NULL) {
            GNW_win_refresh(window[index], rect, a2);
        }
    }
    doing_refresh_all = previous;
    if (a2 == NULL && !mouse_hidden()) {
        if (mouse_in(rect->ulx, rect->uly, rect->lrx, rect->lry)) {
            mouse_show();
        }
    }
}


// 0x4C3940
Window* GNW_find(int win)
{
    if (win < 0 || win >= MAX_WINDOW_COUNT) {
        return NULL;
    }
    int v0 = window_index[win];
    if (v0 < 0 || v0 >= num_windows || v0 >= MAX_WINDOW_COUNT) {
        return NULL;
    }
    Window* w = window[v0];
    if (w == NULL || w->id != win) {
        return NULL;
    }
    return w;
}

unsigned char* win_get_buf(int win)
{
    Window* w = GNW_find(win);

    if (!GNW_win_init_flag) {
        return NULL;
    }

    if (w == NULL) {
        return NULL;
    }

    return w->buffer;
}

// 0x4C3984
int win_get_top_win(int x, int y)
{
    int count = num_windows;
    if (count > MAX_WINDOW_COUNT) count = MAX_WINDOW_COUNT;
    for (int index = count - 1; index >= 0; index--) {
        Window* w = window[index];
        if (w != NULL && x >= w->rect.ulx && x <= w->rect.lrx
            && y >= w->rect.uly && y <= w->rect.lry) {
            return w->id;
        }
    }

    return -1;
}

// 0x4C39D0
int win_width(int win)
{
    Window* w = GNW_find(win);

    if (!GNW_win_init_flag) {
        return -1;
    }

    if (w == NULL) {
        return -1;
    }

    return w->width;
}

// 0x4C39EC
int win_height(int win)
{
    Window* w = GNW_find(win);

    if (!GNW_win_init_flag) {
        return -1;
    }

    if (w == NULL) {
        return -1;
    }

    return w->height;
}

// 0x4C3A08
int win_get_rect(int win, Rect* rect)
{
    Window* w = GNW_find(win);

    if (!GNW_win_init_flag) {
        return -1;
    }

    if (w == NULL) {
        return -1;
    }

    if (rect == NULL) return -1;
    rectCopy(rect, &(w->rect));

    return 0;
}

int win_top_menu_rect(int ignoreWin, Rect* rect)
{
    if (!GNW_win_init_flag || rect == NULL) {
        return 0;
    }

    for (int index = num_windows - 1; index >= 1; index--) {
        Window* w = window[index];
        if (w == NULL || w->id == ignoreWin) {
            continue;
        }
        if ((w->flags & WINDOW_HIDDEN) != 0) {
            continue;
        }
        rectCopy(rect, &(w->rect));
        return 1;
    }

    return 0;
}


// 0x4C3A34
int win_check_all_buttons()
{
    if (!GNW_win_init_flag) {
        return -1;
    }
    int v1 = -1;
    for (int index = num_windows - 1; index >= 1; index--) {
        if (index >= num_windows || index >= MAX_WINDOW_COUNT) continue;
        Window* w = window[index];
        if (w == NULL) continue;
        int id = w->id;
        bool modal = (w->flags & WINDOW_MODAL) != 0;
        int rc = GNW_check_buttons(w, &v1);
        // A button callback may have deleted the window.
        if (rc == 0 || modal || GNW_find(id) == NULL) {
            break;
        }
    }
    return v1;
}

Button* GNW_find_button(int btn, Window** windowPtr)
{
    int count = num_windows;
    if (count < 0) count = 0;
    if (count > MAX_WINDOW_COUNT) count = MAX_WINDOW_COUNT;
    for (int index = 0; index < count; index++) {
        Window* w = window[index];
        if (w == NULL) continue;
        Button* button = w->buttonListHead;
        while (button != NULL) {
            if (button->id == btn) {
                if (windowPtr != NULL) {
                    *windowPtr = w;
                }

                return button;
            }
            button = button->next;
        }
    }

    return NULL;
}

// 0x4C3AEC
int GNW_check_menu_bars(int a1)
{
    if (!GNW_win_init_flag) {
        return -1;
    }

    int v1 = a1;
    for (int index = num_windows - 1; index >= 1; index--) {
        if (index >= num_windows || index >= MAX_WINDOW_COUNT) continue;
        Window* w = window[index];
        if (w != NULL && w->menuBar != NULL) {
            int pulldownsLength = w->menuBar->pulldownsLength;
            if (pulldownsLength < 0) pulldownsLength = 0;
            if (pulldownsLength > 64) pulldownsLength = 64;
            for (int pulldownIndex = 0; pulldownIndex < pulldownsLength; pulldownIndex++) {
                if (v1 == w->menuBar->pulldowns[pulldownIndex].keyCode) {
                    v1 = GNW_process_menu(w->menuBar, pulldownIndex);
                    break;
                }
            }
        }

        if (w == NULL || (w->flags & 0x10) != 0) {
            break;
        }
    }

    return v1;
}

// 0x4C4190
void win_set_minimized_title(const char* title)
{
    if (title == NULL) {
        return;
    }

#ifdef _WIN32
    if (GNW95_title_mutex == INVALID_HANDLE_VALUE) {
        GNW95_title_mutex = CreateMutexA(NULL, TRUE, title);
        if (GetLastError() != ERROR_SUCCESS) {
            GNW95_already_running = true;
            return;
        }
    }
#endif

    strncpy(GNW95_title, title, 256);
    GNW95_title[256 - 1] = '\0';

    if (gSdlWindow != nullptr) {
        SDL_SetWindowTitle(gSdlWindow, GNW95_title);
    }
}

// 0x4C4204
void win_set_trans_b2b(int id, WindowBlitProc* trans_b2b)
{
    Window* w = GNW_find(id);

    if (!GNW_win_init_flag) {
        return;
    }

    if (w == NULL) {
        return;
    }

    if ((w->flags & WINDOW_TRANSPARENT) == 0) {
        return;
    }

    if (trans_b2b != NULL) {
        w->blitProc = trans_b2b;
    } else {
        w->blitProc = trans_buf_to_buf;
    }
}

// 0x4C422C
static void* colorOpen(const char* path)
{
    if (path == NULL) return NULL;
    return db_fopen(path, "rb");
}

// 0x4C4298
static int colorRead(void* handle, void* buf, size_t count)
{
    if (handle == NULL || buf == NULL) return -1;
    return db_fread(buf, 1, count, reinterpret_cast<DB_FILE*>(handle));
}

// 0x4C42A0
static int colorClose(void* handle)
{
    if (handle == NULL) return -1;
    return db_fclose(reinterpret_cast<DB_FILE*>(handle));
}

// 0x4C42B8
bool GNWSystemError(const char* text)
{
    if (text == NULL) text = "";
    SDL_Cursor* prev = SDL_GetCursor();
    SDL_Cursor* cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
    SDL_SetCursor(cursor);
    SDL_ShowCursor(SDL_ENABLE);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, NULL, text, NULL);
    SDL_ShowCursor(SDL_DISABLE);
    SDL_SetCursor(prev);
    SDL_FreeCursor(cursor);
    return true;
}

} // namespace fallout

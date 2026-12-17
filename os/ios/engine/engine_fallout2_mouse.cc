#include "mouse.h"

#include <stddef.h>
#include <string.h>

#include "color.h"
#include "dinput.h"
#include "engine_glue.h"
#include "game_mouse.h"
#include "input.h"
#include "kb.h"
#include "memory.h"
#include "svga.h"
#include "touch.h"

int ios_menu_panel_rect(int* x, int* y, int* width, int* height);

namespace fallout {

bool iosItemScreen();
bool iosMenuScreen();
bool iosDirectTouchScreen();
void touch_set_immediate_press(bool enabled);
// Defined in engine_fallout2_touch.cc; declared here because touch.h is an
// upstream header this layer does not own. A declaration there is an
// integration need if other files should call these.
void touch_reset_state();
void touch_flush_gestures();
// Window ids for the game view and interface bar, and the window-manager
// probe menu_rect uses. Declared here rather than guessing which upstream
// header carries them; identical redeclarations are harmless.
extern int gIsoWindow;
extern int gInterfaceBarWindow;
int windowGetAtPoint(int x, int y);
extern SDL_Window* gSdlWindow;

// Set by the INSPECT button: an item screen then takes a touch as a click
// instead of a drag, which is the press Fallout keeps as a look at the item.
bool iosInspect = false;

// The direct-touch press, in the order the game has to see it: the position
// goes in on one input update, the button on the next, and the touch is only a
// drag once the button is actually down.
enum IosDragState {
    IOS_DRAG_IDLE,
    IOS_DRAG_POSITIONED,
    IOS_DRAG_PRESSED,
    IOS_DRAG_CLICK_RELEASE,
    IOS_DRAG_DONE,
};

// The button layer only presses a button its window already counts as the
// hovered one, and only a pass with nothing held can make a button hovered. It
// can spend one pass letting go of the window it hovered last and another
// letting go of this one, so the cursor stands on the finger's point for three
// passes before the press goes in.
#define IOS_DRAG_HOVER_PASSES 3

static IosDragState iosDragState = IOS_DRAG_IDLE;
static bool iosWaitCursorWasUp = false;

// How many of those passes the cursor still has to stand through.
static int iosDragHoverPasses;

static int iosDoneFrames;

// A touch that clicks instead of dragging: INSPECT, and a tap, which has no
// finger left on the screen to drag with.
static bool iosDragClick;

// The finger that clicked has already lifted.
static bool iosDragClickEnds;

static void iosDragReset()
{
    iosDragState = IOS_DRAG_IDLE;
    iosDragHoverPasses = 0;
    iosDragClick = false;
    iosDragClickEnds = false;
    iosDoneFrames = 0;
}

static void iosDragBegin(bool click, bool clickEnds)
{
    iosDragClick = click;
    iosDragClickEnds = clickEnds;
    iosDragHoverPasses = IOS_DRAG_HOVER_PASSES;
    iosDragState = IOS_DRAG_POSITIONED;
}

static void mousePrepareDefaultCursor();
static void _mouse_anim();
static void _mouse_clip();

// The default mouse cursor buffer.
//
// Initially it contains color codes, which will be replaced at startup
// according to loaded palette.
//
// Available color codes:
// - 0: transparent
// - 1: white
// - 15: black
//
// 0x51E250
static const unsigned char gMouseDefaultCursorPristine[MOUSE_DEFAULT_CURSOR_SIZE] = {
    // clang-format off
    1,  1,  1,  1,  1,  1,  1, 0,
    1, 15, 15, 15, 15, 15,  1, 0,
    1, 15, 15, 15, 15,  1,  1, 0,
    1, 15, 15, 15, 15,  1,  1, 0,
    1, 15, 15, 15, 15, 15,  1, 1,
    1, 15,  1,  1, 15, 15, 15, 1,
    1,  1,  1,  1,  1, 15, 15, 1,
    0,  0,  0,  0,  1,  1,  1, 1,
    // clang-format on
};

// Working copy whose colour codes mousePrepareDefaultCursor replaces with
// palette indices. Kept separate from the pristine codes above so a second
// mouseInit in the same process (relaunch/game switch) starts from the codes
// again instead of reinterpreting already-replaced palette indices.
static unsigned char gMouseDefaultCursor[MOUSE_DEFAULT_CURSOR_SIZE];

// 0x51E290
static int _mouse_idling = 0;

// 0x51E294
static unsigned char* gMouseCursorData = nullptr;

// 0x51E298
static unsigned char* _mouse_shape = nullptr;

// 0x51E29C
static unsigned char* _mouse_fptr = nullptr;

// 0x51E2A0
static double gMouseSensitivity = 1.0;

// 0x51E2AC
static int last_buttons = 0;

// 0x6AC790
static bool gCursorIsHidden;

static int gIosClickButtons = 0;
static int gIosClickRelease = 0;
// When the queued overlay click was queued, so one that could not be
// consumed promptly (movie, transition, hidden cursor) expires instead of
// landing in whatever screen comes next.
static unsigned int gIosClickQueuedMs = 0;
#define IOS_CLICK_EXPIRY_MS 1000

// Previous gesture position for trackpad deltas; file scope so a reset can
// clear it instead of leaving a stale origin for the next session.
static int iosPrevGestureX = 0;
static int iosPrevGestureY = 0;

// Owned copy of the current cursor shape. _mouse_shape used to borrow the
// caller's buffer, so a caller freeing or reusing it left the cursor reading
// stale memory.
static unsigned char* gMouseShapeData = nullptr;
static size_t gMouseShapeDataSize = 0;

// 0x6AC794
static int _raw_x;

// 0x6AC798
static int gMouseCursorHeight;

// 0x6AC79C
static int _raw_y;

// 0x6AC7A0
static int _raw_buttons;

// 0x6AC7A4
static int gMouseCursorY;

// 0x6AC7A8
static int gMouseCursorX;

// 0x6AC7AC
static int _mouse_disabled;

// 0x6AC7B0
static int gMouseEvent;

// 0x6AC7B4
static unsigned int _mouse_speed;

// 0x6AC7B8
static int _mouse_curr_frame;

// 0x6AC7BC
static bool gMouseInitialized;

// 0x6AC7C0
static int gMouseCursorPitch;

// 0x6AC7C4
static int gMouseCursorWidth;

// 0x6AC7C8
static int _mouse_num_frames;

// 0x6AC7CC
static int _mouse_hoty;

// 0x6AC7D0
static int _mouse_hotx;

// 0x6AC7D4
static unsigned int _mouse_idle_start_time;

// 0x6AC7D8
WindowDrawingProc2* _mouse_blit_trans;

// 0x6AC7DC
WINDOWDRAWINGPROC _mouse_blit;

// 0x6AC7E0
static char _mouse_trans;

static int gMouseWheelX = 0;
static int gMouseWheelY = 0;

static void iosListReset();

// Force every held button up and drop drag/list/queued-click state. Used on
// hide, focus loss, screen change and start/stop: a release that happens
// while the cursor is hidden must not strand a drag, and a queued overlay
// click must not land in the next context. The button-up bits are left in
// gMouseEvent so the game observes the release.
static void mouseForceRelease()
{
    if ((last_buttons & MOUSE_STATE_LEFT_BUTTON_DOWN) != 0) {
        gMouseEvent |= MOUSE_EVENT_LEFT_BUTTON_UP;
    }
    if ((last_buttons & MOUSE_STATE_RIGHT_BUTTON_DOWN) != 0) {
        gMouseEvent |= MOUSE_EVENT_RIGHT_BUTTON_UP;
    }
    gMouseEvent &= ~MOUSE_EVENT_WHEEL;
    _raw_buttons = gMouseEvent;
    last_buttons = 0;
    gMouseWheelX = 0;
    gMouseWheelY = 0;
    gIosClickButtons = 0;
    gIosClickRelease = 0;
    gIosClickQueuedMs = 0;
    iosDragReset();
    iosListReset();
    iosPrevGestureX = 0;
    iosPrevGestureY = 0;
}

// Reset all transient mouse/touch input state. Called by the input layer on
// focus loss, quit, queue reset and engine start/stop. Declared locally
// there; a declaration in mouse.h is an integration need for other callers.
void mouseIosResetInputState()
{
    mouseForceRelease();
    touch_reset_state();
}

// 0x4C9F40
int mouseInit()
{
    // A relaunch in the same process must not inherit the previous
    // session's drag, buttons, queued clicks or cursor geometry.
    mouseForceRelease();
    touch_reset_state();
    iosInspect = false;
    iosWaitCursorWasUp = false;

    gMouseInitialized = false;
    _mouse_disabled = 0;
    _mouse_idling = 0;
    gMouseEvent = 0;
    _raw_buttons = 0;
    last_buttons = 0;
    _mouse_hotx = 0;
    _mouse_hoty = 0;
    _mouse_curr_frame = 0;
    _mouse_num_frames = 0;
    _mouse_speed = 0;
    _mouse_trans = 0;
    if (_mouse_fptr != nullptr) {
        tickersRemove(_mouse_anim);
        _mouse_fptr = nullptr;
    }
    _mouse_shape = nullptr;

    gCursorIsHidden = true;

    mousePrepareDefaultCursor();

    if (mouseSetFrame(nullptr, 0, 0, 0, 0, 0, 0) == -1) {
        return -1;
    }

    if (!mouseDeviceAcquire()) {
        return -1;
    }

    gMouseInitialized = true;
    gMouseCursorX = _scr_size.right / 2;
    gMouseCursorY = _scr_size.bottom / 2;
    _raw_x = _scr_size.right / 2;
    _raw_y = _scr_size.bottom / 2;
    _mouse_idle_start_time = getTicks();

    return 0;
}

// 0x4C9FD8
void mouseFree()
{
    mouseForceRelease();
    touch_reset_state();
    iosInspect = false;
    iosWaitCursorWasUp = false;

    mouseDeviceUnacquire();

    if (gMouseCursorData != nullptr) {
        internal_free(gMouseCursorData);
        gMouseCursorData = nullptr;
    }

    if (gMouseShapeData != nullptr) {
        internal_free(gMouseShapeData);
        gMouseShapeData = nullptr;
        gMouseShapeDataSize = 0;
    }

    if (_mouse_fptr != nullptr) {
        tickersRemove(_mouse_anim);
        _mouse_fptr = nullptr;
    }

    // Nothing may read as live after free: a stale shape/dimension pair was
    // drawn by the next session before its first mouseSetFrame.
    gMouseInitialized = false;
    gCursorIsHidden = true;
    _mouse_disabled = 0;
    _mouse_idling = 0;
    _mouse_shape = nullptr;
    gMouseCursorWidth = 0;
    gMouseCursorHeight = 0;
    gMouseCursorPitch = 0;
    _mouse_hotx = 0;
    _mouse_hoty = 0;
    _mouse_curr_frame = 0;
    _mouse_num_frames = 0;
    gMouseEvent = 0;
    _raw_buttons = 0;
    last_buttons = 0;
}

// 0x4CA01C
static void mousePrepareDefaultCursor()
{
    memcpy(gMouseDefaultCursor, gMouseDefaultCursorPristine,
        sizeof(gMouseDefaultCursor));
    for (int index = 0; index < MOUSE_DEFAULT_CURSOR_SIZE; index++) {
        switch (gMouseDefaultCursor[index]) {
        case 0:
            gMouseDefaultCursor[index] = _colorTable[0];
            break;
        case 1:
            gMouseDefaultCursor[index] = _colorTable[8456];
            break;
        case 15:
            gMouseDefaultCursor[index] = _colorTable[32767];
            break;
        }
    }
}

// 0x4CA0AC
int mouseSetFrame(unsigned char* a1, int width, int height, int pitch, int a5, int a6, char a7)
{
    if (a1 == nullptr) {
        // NOTE: Original code looks tail recursion optimization.
        return mouseSetFrame(gMouseDefaultCursor, MOUSE_DEFAULT_CURSOR_WIDTH, MOUSE_DEFAULT_CURSOR_HEIGHT, MOUSE_DEFAULT_CURSOR_WIDTH, 1, 1, _colorTable[0]);
    }

    // Validate geometry before mutating any state: a negative or overflowing
    // width * height used to size the cursor buffer, and a pitch narrower
    // than the width made mouseShowCursor read across rows.
    if (width <= 0 || height <= 0 || pitch < width
        || width > 4096 || height > 4096 || pitch > 65536
        || a5 < -width || a5 > width || a6 < -height || a6 > height) {
        return -1;
    }
    const size_t cursorSize = (size_t)width * (size_t)height;
    const size_t shapeSize = (size_t)pitch * (size_t)height;
    if (cursorSize > (size_t)4 * 1024 * 1024
        || shapeSize > (size_t)16 * 1024 * 1024) {
        return -1;
    }

    // Copy the shape: the caller's buffer is borrowed no longer.
    unsigned char* shapeCopy = (unsigned char*)internal_malloc(shapeSize);
    if (shapeCopy == nullptr) {
        return -1;
    }
    memcpy(shapeCopy, a1, shapeSize);

    Rect rect;
    bool cursorWasHidden = gCursorIsHidden;
    if (!gCursorIsHidden && gMouseInitialized) {
        gCursorIsHidden = true;
        mouseGetRect(&rect);
        windowRefreshAll(&rect);
    }

    if (width != gMouseCursorWidth || height != gMouseCursorHeight
        || gMouseCursorData == nullptr) {
        unsigned char* buf = (unsigned char*)internal_malloc(cursorSize);
        if (buf == nullptr) {
            internal_free(shapeCopy);
            if (!cursorWasHidden && gMouseInitialized) {
                mouseShowCursor();
            }
            return -1;
        }

        if (gMouseCursorData != nullptr) {
            internal_free(gMouseCursorData);
        }

        gMouseCursorData = buf;
    }

    if (gMouseShapeData != nullptr) {
        internal_free(gMouseShapeData);
    }
    gMouseShapeData = shapeCopy;
    gMouseShapeDataSize = shapeSize;

    gMouseCursorWidth = width;
    gMouseCursorHeight = height;
    gMouseCursorPitch = pitch;
    _mouse_shape = gMouseShapeData;
    _mouse_trans = a7;

    if (_mouse_fptr) {
        tickersRemove(_mouse_anim);
        _mouse_fptr = nullptr;
    }

    const int v11 = _mouse_hotx - a5;
    _mouse_hotx = a5;

    gMouseCursorX += v11;

    const int v12 = _mouse_hoty - a6;
    _mouse_hoty = a6;

    gMouseCursorY += v12;

    _mouse_clip();

    if (!cursorWasHidden) {
        mouseShowCursor();
    }

    _raw_x = gMouseCursorX;
    _raw_y = gMouseCursorY;

    return 0;
}

// NOTE: Looks like this code is not reachable.
//
// 0x4CA2D0
static void _mouse_anim()
{
    // 0x51E2A8
    static unsigned int ticker = 0;

    if (_mouse_fptr == nullptr || _mouse_num_frames <= 0
        || gMouseCursorWidth <= 0 || gMouseCursorHeight <= 0) {
        return;
    }

    if (getTicksSince(ticker) >= _mouse_speed) {
        ticker = getTicks();

        if (++_mouse_curr_frame >= _mouse_num_frames) {
            _mouse_curr_frame = 0;
        }

        _mouse_shape = _mouse_fptr
            + (size_t)gMouseCursorWidth * (size_t)_mouse_curr_frame
                * (size_t)gMouseCursorHeight;

        if (!gCursorIsHidden) {
            mouseShowCursor();
        }
    }
}

// Set while a list on screen is scrolling. The cursor is not drawn then: the
// finger is doing the scrolling, and a pointer standing on the list for the
// whole of it is in the way. Only the drawing stops - the pointer is still an
// input point - so the wheel keeps reaching the list it started on.
static bool iosListCursorHidden;

// 0x4CA34C
void mouseShowCursor()
{
    if (iosListCursorHidden) {
        return;
    }

    int i;
    unsigned char* v2;
    int v7, v8;
    int v9, v10;
    int v4;
    unsigned char v6;
    int v3;

    v2 = gMouseCursorData;

    if (gMouseCursorData == NULL || _mouse_shape == NULL
        || gMouseCursorWidth <= 0 || gMouseCursorHeight <= 0
        || gMouseCursorPitch < gMouseCursorWidth) {
        gCursorIsHidden = true;
        return;
    }

    if (gMouseInitialized) {
        if (!_mouse_blit_trans || !gCursorIsHidden) {
            _win_get_mouse_buf(gMouseCursorData);
            v2 = gMouseCursorData;
            v3 = 0;

            for (i = 0; i < gMouseCursorHeight; i++) {
                for (v4 = 0; v4 < gMouseCursorWidth; v4++) {
                    v6 = _mouse_shape[i * gMouseCursorPitch + v4];
                    if (v6 != _mouse_trans) {
                        v2[v3] = v6;
                    }
                    v3++;
                }
            }
        }

        if (gMouseCursorX >= _scr_size.left) {
            if (gMouseCursorWidth + gMouseCursorX - 1 <= _scr_size.right) {
                v8 = gMouseCursorWidth;
                v7 = 0;
            } else {
                v7 = 0;
                v8 = _scr_size.right - gMouseCursorX + 1;
            }
        } else {
            v7 = _scr_size.left - gMouseCursorX;
            v8 = gMouseCursorWidth - (_scr_size.left - gMouseCursorX);
        }

        if (gMouseCursorY >= _scr_size.top) {
            if (gMouseCursorHeight + gMouseCursorY - 1 <= _scr_size.bottom) {
                v9 = 0;
                v10 = gMouseCursorHeight;
            } else {
                v9 = 0;
                v10 = _scr_size.bottom - gMouseCursorY + 1;
            }
        } else {
            v9 = _scr_size.top - gMouseCursorY;
            v10 = gMouseCursorHeight - (_scr_size.top - gMouseCursorY);
        }

        // Fully off-screen (or degenerate screen rect): nothing to blit,
        // and a negative extent must never reach the blitters.
        if (v8 <= 0 || v10 <= 0 || v7 < 0 || v9 < 0
            || v7 >= gMouseCursorWidth || v9 >= gMouseCursorHeight) {
            gCursorIsHidden = true;
            return;
        }
        if (v8 > gMouseCursorWidth - v7) {
            v8 = gMouseCursorWidth - v7;
        }
        if (v10 > gMouseCursorHeight - v9) {
            v10 = gMouseCursorHeight - v9;
        }

        gMouseCursorData = v2;
        if (_mouse_blit_trans && gCursorIsHidden) {
            _mouse_blit_trans(_mouse_shape, gMouseCursorPitch, gMouseCursorHeight, v7, v9, v8, v10, v7 + gMouseCursorX, v9 + gMouseCursorY, _mouse_trans);
        } else if (_mouse_blit != nullptr) {
            _mouse_blit(gMouseCursorData, gMouseCursorWidth, gMouseCursorHeight, v7, v9, v8, v10, v7 + gMouseCursorX, v9 + gMouseCursorY);
        } else {
            gCursorIsHidden = true;
            return;
        }

        v2 = gMouseCursorData;
        gCursorIsHidden = false;
    }
    gMouseCursorData = v2;
}

// 0x4CA534
void mouseHideCursor()
{
    Rect rect;

    // Hiding ends the touch context (movie, loading, menu transition):
    // queued gestures are flushed and any held button/drag is released, so
    // neither replays when the cursor comes back. Internal redraw hides in
    // mouseSetFrame set gCursorIsHidden directly and do not pass through
    // here, so a cursor-shape change does not drop a drag.
    mouseForceRelease();
    touch_reset_state();

    if (gMouseInitialized) {
        if (!gCursorIsHidden) {
            rect.left = gMouseCursorX;
            rect.top = gMouseCursorY;
            rect.right = gMouseCursorX + gMouseCursorWidth - 1;
            rect.bottom = gMouseCursorY + gMouseCursorHeight - 1;

            gCursorIsHidden = true;
            windowRefreshAll(&rect);
        }
    } else {
        gCursorIsHidden = true;
    }
}

static void mouseIosMovePointer(int x, int y)
{
    Rect previousRect;
    mouseGetRect(&previousRect);
    _mouse_set_position(x, y);
    windowRefreshAll(&previousRect);
    mouseShowCursor();
}

static void iosListReset();

#define IOS_LIST_HOLD_MS 280
// The barter table is the one list the player reads while scrolling it, so a
// finger on a row waits longer there before the row is taken. Fallout 1 holds
// its own barter rows for the same 380 ms, so the two games feel alike.
#define IOS_LIST_HOLD_BARTER_MS 380
#define IOS_LIST_SLOP_POINTS 6
// A finger that has travelled further than this is scrolling the list, however
// slowly it goes. How far it has ended up from where it landed is not enough
// on its own: a slow scroll creeps along a point or two at a time and can stay
// inside the slop for the whole hold, which is how a slow scroll ended up
// picking up whatever the finger was lying on.
#define IOS_LIST_STILL_POINTS 4
#define IOS_LIST_SLOT_WIDTH 64
#define IOS_LIST_SLOT_HEIGHT 48

// The item grids Fallout 2 draws in its inventory, loot and barter windows, as
// offsets from the corner of the window that holds them, plus where the game
// puts those windows on a screen that is not the original 640x480.
//
// Fallout 2 gives no way to ask where a slot is - its layout lives in
// inventory.cc as private defines and struct fields - so the numbers are
// mirrored here under the names they have there: INVENTORY_WINDOW_WIDTH,
// INVENTORY_LOOT_*, INVENTORY_SCROLLER_*, INVENTORY_TRADE_* and
// INVENTORY_SLOT_*. A newer pin that moves a slot changes inventory.cc, and this
// list is what to compare it against.
#define IOS_ORIGINAL_SCREEN_WIDTH 640
#define IOS_ORIGINAL_SCREEN_HEIGHT 480
#define IOS_INVENTORY_WINDOW_WIDTH 499
#define IOS_INVENTORY_WINDOW_HEIGHT 377
#define IOS_INVENTORY_WINDOW_X 80
#define IOS_INVENTORY_WINDOW_Y 0
#define IOS_LOOT_WINDOW_WIDTH 537
#define IOS_LOOT_WINDOW_HEIGHT 376
#define IOS_INVENTORY_SCROLLER_X 46
#define IOS_INVENTORY_SCROLLER_Y 35
#define IOS_LOOT_LEFT_SCROLLER_X 180
#define IOS_LOOT_LEFT_SCROLLER_Y 37
#define IOS_LOOT_RIGHT_SCROLLER_X 297
#define IOS_LOOT_RIGHT_SCROLLER_Y 37
// The barter table is drawn inside the dialogue's background, which is the size
// of the original screen, so its own corner is offset from the middle of that.
#define IOS_TRADE_BACKGROUND_WIDTH IOS_ORIGINAL_SCREEN_WIDTH
#define IOS_TRADE_BACKGROUND_HEIGHT IOS_ORIGINAL_SCREEN_HEIGHT
#define IOS_TRADE_WINDOW_X 80
#define IOS_TRADE_WINDOW_Y 290
#define IOS_TRADE_SCROLLER_TRACKING_Y 10
#define IOS_TRADE_LEFT_SCROLLER_X 29
#define IOS_TRADE_INNER_LEFT_SCROLLER_X 165
#define IOS_TRADE_INNER_RIGHT_SCROLLER_X 250
#define IOS_TRADE_RIGHT_SCROLLER_X 388
// What a wheel is aimed at while a barter table scrolls: the pointer stands on
// the scroller itself, which is the one the game's own wheel handling reads.
#define IOS_TRADE_LEFT_WHEEL_X 32
#define IOS_TRADE_RIGHT_WHEEL_X 427
// gInventorySlotsCount: six rows in the inventory and a loot window, three in
// the barter table.
#define IOS_INVENTORY_LIST_ROWS 6
#define IOS_TRADE_LIST_ROWS 3

extern int iosScreenValue();
extern "C" void fallout_ios_pickup_feedback(void);

static bool iosListPending;
static bool iosListScrolled;
static bool iosListWheel;
static int iosListStartX;
static int iosListStartY;
static int iosListLastX;
static int iosListLastY;
static unsigned int iosListStartMs;
static int iosListStep;
static int iosListAccum;
// Every point the finger has travelled since it landed on the list, counted
// along the way rather than from where it started.
static int iosListPath;
static int iosListScrollX = -1;
static int iosListScreen = -1;

static void iosListReset()
{
    iosListPending = false;
    iosListScrolled = false;
    iosListAccum = 0;
    iosListPath = 0;
    iosListScrollX = -1;
    iosListCursorHidden = false;
}

static bool iosListHit(int x, int y, int left, int top, int rows, int scrollX, int* slotHeight)
{
    if (x < left || x >= left + IOS_LIST_SLOT_WIDTH) {
        return false;
    }

    if (y < top || y >= top + IOS_LIST_SLOT_HEIGHT * rows) {
        return false;
    }

    iosListScrollX = scrollX;
    *slotHeight = IOS_LIST_SLOT_HEIGHT;
    return true;
}

// The actual window under a point, if it is a panel rather than the game
// view or the interface bar. List geometry below is mirrored layout
// constants; where the real window can be asked, its origin wins over the
// computed one, so a layout/pin change that moves a window does not silently
// misalign hit-testing.
static Window* iosPanelWindowAt(int x, int y)
{
    const int id = windowGetAtPoint(x, y);
    if (id < 0 || id == gIsoWindow || id == gInterfaceBarWindow) {
        return nullptr;
    }
    Window* window = windowGetWindow(id);
    if (window == nullptr || window->width < 8 || window->height < 8) {
        return nullptr;
    }
    return window;
}

// Origin of the window of the expected size under/near the computed origin,
// falling back to the computed origin when no such window is found.
static void iosActualWindowOrigin(int expectedWidth, int expectedHeight,
    int fallbackLeft, int fallbackTop, int* left, int* top)
{
    *left = fallbackLeft;
    *top = fallbackTop;

    const int probes[3][2] = {
        { fallbackLeft + expectedWidth / 2, fallbackTop + expectedHeight / 2 },
        { fallbackLeft + 8, fallbackTop + 8 },
        { fallbackLeft + expectedWidth - 8, fallbackTop + expectedHeight - 8 },
    };
    for (int index = 0; index < 3; index++) {
        Window* window = iosPanelWindowAt(probes[index][0], probes[index][1]);
        if (window != nullptr
            && window->width == expectedWidth
            && window->height == expectedHeight) {
            *left = window->rect.left;
            *top = window->rect.top;
            return;
        }
    }
}

static bool iosListPoint(int x, int y, int* slotHeight)
{
    const int current = iosScreenValue();
    if (!iosDirectTouchScreen() || current == 7) {
        return false;
    }

    const int screenWidth = screenGetWidth();
    const int screenHeight = screenGetHeight();

    if (current == 3) {
        int backgroundLeft = (screenWidth - IOS_TRADE_BACKGROUND_WIDTH) / 2;
        int backgroundTop = (screenHeight - IOS_TRADE_BACKGROUND_HEIGHT) / 2;
        iosActualWindowOrigin(IOS_TRADE_BACKGROUND_WIDTH,
            IOS_TRADE_BACKGROUND_HEIGHT, backgroundLeft, backgroundTop,
            &backgroundLeft, &backgroundTop);
        const int left = backgroundLeft + IOS_TRADE_WINDOW_X;
        const int top = backgroundTop + IOS_TRADE_WINDOW_Y;

        return iosListHit(x, y, left + IOS_TRADE_LEFT_SCROLLER_X, top + IOS_TRADE_SCROLLER_TRACKING_Y, IOS_TRADE_LIST_ROWS, left + IOS_TRADE_LEFT_WHEEL_X, slotHeight)
            || iosListHit(x, y, left + IOS_TRADE_INNER_LEFT_SCROLLER_X, top + IOS_TRADE_SCROLLER_TRACKING_Y, IOS_TRADE_LIST_ROWS, -1, slotHeight)
            || iosListHit(x, y, left + IOS_TRADE_INNER_RIGHT_SCROLLER_X, top + IOS_TRADE_SCROLLER_TRACKING_Y, IOS_TRADE_LIST_ROWS, -1, slotHeight)
            || iosListHit(x, y, left + IOS_TRADE_RIGHT_SCROLLER_X, top + IOS_TRADE_SCROLLER_TRACKING_Y, IOS_TRADE_LIST_ROWS, left + IOS_TRADE_RIGHT_WHEEL_X, slotHeight);
    }

    if (current == 2) {
        // Loot keeps the game's own corner at the original resolution and is
        // centred on anything else.
        int left = screenWidth != IOS_ORIGINAL_SCREEN_WIDTH
            ? (screenWidth - IOS_LOOT_WINDOW_WIDTH) / 2
            : IOS_INVENTORY_WINDOW_X;
        int top = screenHeight != IOS_ORIGINAL_SCREEN_HEIGHT
            ? (screenHeight - IOS_LOOT_WINDOW_HEIGHT) / 2
            : IOS_INVENTORY_WINDOW_Y;
        iosActualWindowOrigin(IOS_LOOT_WINDOW_WIDTH, IOS_LOOT_WINDOW_HEIGHT,
            left, top, &left, &top);

        return iosListHit(x, y, left + IOS_LOOT_LEFT_SCROLLER_X, top + IOS_LOOT_LEFT_SCROLLER_Y, IOS_INVENTORY_LIST_ROWS, -1, slotHeight)
            || iosListHit(x, y, left + IOS_LOOT_RIGHT_SCROLLER_X, top + IOS_LOOT_RIGHT_SCROLLER_Y, IOS_INVENTORY_LIST_ROWS, -1, slotHeight);
    }

    if (current == 1) {
        int left = screenWidth != IOS_ORIGINAL_SCREEN_WIDTH
            ? (screenWidth - IOS_INVENTORY_WINDOW_WIDTH) / 2
            : IOS_INVENTORY_WINDOW_X;
        int top = screenHeight != IOS_ORIGINAL_SCREEN_HEIGHT
            ? (screenHeight - IOS_INVENTORY_WINDOW_HEIGHT) / 2
            : IOS_INVENTORY_WINDOW_Y;
        iosActualWindowOrigin(IOS_INVENTORY_WINDOW_WIDTH,
            IOS_INVENTORY_WINDOW_HEIGHT, left, top, &left, &top);

        return iosListHit(x, y, left + IOS_INVENTORY_SCROLLER_X, top + IOS_INVENTORY_SCROLLER_Y, IOS_INVENTORY_LIST_ROWS, -1, slotHeight);
    }

    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    if (ios_menu_panel_rect(&left, &top, &width, &height) == 0) {
        return false;
    }

    if (width <= 0 || height <= 0
        || x < left || x >= left + width || y < top || y >= top + height) {
        return false;
    }

    // Belt and braces with menu_rect's own interface-bar skip: a point whose
    // actual window is the bar (or the game view) is not on a list panel,
    // whatever rect was reported.
    const int id = windowGetAtPoint(x, y);
    if (id == gIsoWindow || id == gInterfaceBarWindow) {
        return false;
    }
    Window* bar = windowGetWindow(gInterfaceBarWindow);
    if (bar != nullptr && left == bar->rect.left && top == bar->rect.top
        && width == bar->width && height == bar->height) {
        return false;
    }

    iosListScrollX = -1;
    *slotHeight = IOS_LIST_SLOT_HEIGHT;
    return true;
}

static int iosListSlop()
{
    // The shared SDL window, whichever engine created it: a hard-coded ID 1
    // names the wrong (or no) window after a game switch.
    SDL_Window* window = SDL_GetKeyboardFocus();
    if (window == nullptr) {
        window = SDL_GetMouseFocus();
    }
    if (window == nullptr) {
        window = gSdlWindow;
    }
    int width = 0;
    int height = 0;
    if (window != NULL) {
        SDL_GetWindowSize(window, &width, &height);
    }

    const int screenWidth = screenGetWidth();
    if (width <= 0 || screenWidth <= 0) {
        return IOS_LIST_SLOP_POINTS;
    }

    const int slop = IOS_LIST_SLOP_POINTS * screenWidth / width;
    return slop < 1 ? 1 : slop;
}

static void iosListFollow(int x, int y)
{
    if (iosListPending && iosListScrollX >= 0) {
        x = iosListScrollX;
    }

    // The game scrolls the list the pointer is over, so a scroll stops dead
    // the moment the pointer leaves it. Once one has begun the pointer stays
    // where the finger landed on the list - a menu draws no cursor, so nothing
    // is seen standing still - and the wheel keeps reaching that list however
    // far the finger travels past it.
    if (iosListPending && iosListScrolled) {
        x = iosListStartX;
        y = iosListStartY;
    }

    mouseIosMovePointer(x, y);
}

// 0x4CA59C
void _mouse_info()
{
    // Menus take the finger as the pointer, so their touches are reported as
    // they land rather than after a move or a hold.
    touch_set_immediate_press(iosDirectTouchScreen());

    if (iosListScreen != iosScreenValue()) {
        iosListScreen = iosScreenValue();
        // A new screen is a new touch context: nothing queued or held in
        // the old one may land here.
        mouseForceRelease();
        touch_reset_state();
    }

    if (iosListWheel) {
        iosListWheel = false;
        gMouseEvent &= ~MOUSE_EVENT_WHEEL;
        _raw_buttons &= ~MOUSE_EVENT_WHEEL;
    }

    if (!gMouseInitialized || gCursorIsHidden || _mouse_disabled) {
        // Not consuming gestures here used to let them accumulate and
        // replay (in reverse) when the cursor came back. Flush them and
        // release anything held instead; the finger must land again in the
        // new context.
        mouseForceRelease();
        touch_reset_state();
        return;
    }

    // A queued overlay click that was not consumed promptly has missed its
    // context; expire it rather than playing it on the next screen.
    if (gIosClickButtons != 0
        && SDL_GetTicks() - gIosClickQueuedMs > IOS_CLICK_EXPIRY_MS) {
        gIosClickButtons = 0;
        gIosClickQueuedMs = 0;
    }

    if (iosDragState == IOS_DRAG_PRESSED) {
        // The finger owns the button. A click queued by another finger on one
        // of the overlay's buttons would otherwise be fed in on the next line,
        // and a right press while a left press is held releases the drag.
        gIosClickButtons = 0;
        gIosClickRelease = 0;
    }

    if (gIosClickButtons != 0) {
        gIosClickRelease = gIosClickButtons;
        gIosClickButtons = 0;
        gIosClickQueuedMs = 0;
        _mouse_simulate_input(0, 0, gIosClickRelease);
        return;
    }

    if (gIosClickRelease != 0) {
        gIosClickRelease = 0;
        _mouse_simulate_input(0, 0, 0);
        return;
    }

    // The globe is the game's loading cursor. Centring the pointer as it comes
    // up keeps the first click of a new map away from a corner, which the game
    // would otherwise read as "walk there" as soon as the world appears.
    const bool waitingCursorUp = gameMouseGetCursor() == MOUSE_CURSOR_WAIT_PLANET;
    if (waitingCursorUp != iosWaitCursorWasUp) {
        iosWaitCursorWasUp = waitingCursorUp;
        if (waitingCursorUp) {
            mouseIosMovePointer(screenGetWidth() / 2, screenGetHeight() / 2);
        }
    }

    Gesture gesture;
    bool handledGesture = false;

    // Every gesture queued this frame is applied, not one per frame: touches
    // arrive faster than frames, and leaving a backlog made the cursor follow
    // the finger late and an item land where the finger had been instead of
    // where it was let go.
    while (touch_get_gesture(&gesture)) {
        handledGesture = true;

        if (gesture.numberOfTouches != 1) {
            iosListReset();
        }

        switch (gesture.type) {
        case kTap:
            if (iosDragState == IOS_DRAG_PRESSED) {
                // A second finger tapped and lifted while the first is still
                // dragging. The tap belongs to the other finger, and clicking
                // here would end the drag.
                break;
            }

            if (!iosDirectTouchScreen()) {
                if (gesture.numberOfTouches == 1) {
                    _mouse_simulate_input(0, 0, MOUSE_STATE_LEFT_BUTTON_DOWN);
                } else if (gesture.numberOfTouches == 2) {
                    fallout_engine_note_mode_request();
                    _mouse_simulate_input(0, 0, MOUSE_STATE_RIGHT_BUTTON_DOWN);
                }
                break;
            }

            // A menu tap is the same click as a finger held down and lifted,
            // and it needs the same passes: pressing in the pass the cursor
            // arrives is what the button layer drops, which is why a quick tap
            // on an item moved the cursor there and picked nothing up.
            if (iosDragState != IOS_DRAG_IDLE) {
                break;
            }

            if (gesture.numberOfTouches == 1) {
                iosListReset();
                mouseIosMovePointer(gesture.x, gesture.y);
                iosDragBegin(true, true);
            } else if (gesture.numberOfTouches == 2) {
                mouseIosMovePointer(gesture.x, gesture.y);
                fallout_engine_note_mode_request();
                _mouse_simulate_input(0, 0, MOUSE_STATE_RIGHT_BUTTON_DOWN);
            }
            break;
        case kLongPress:
        case kPan:
            if (gesture.state == kEnded) {
                // The scroll ends the same way whether the finger stayed on the
                // list or went on to pick something up. Restore the pointer in
                // both cases, or it stays invisible after a scroll that turned
                // into a drag.
                iosListCursorHidden = false;

                // A dragged item is dropped where the finger is, so the cursor
                // is put there before the button comes up.
                if (iosDirectTouchScreen() && gesture.numberOfTouches == 1) {
                    mouseIosMovePointer(gesture.x, gesture.y);
                }

                if (iosListPending) {
                    const bool scrolled = iosListScrolled;
                    iosListReset();

                    if (!scrolled) {
                        mouseIosMovePointer(gesture.x, gesture.y);
                        iosDragBegin(true, true);
                        break;
                    }

                    // The pointer comes back at once where the finger is, now
                    // that the scrolling is done.
                    if (!gCursorIsHidden) {
                        mouseShowCursor();
                    }
                }

                // The finger came up before the press went in, so what it
                // touched is played out as the click it was meant to be.
                if (iosDragState == IOS_DRAG_POSITIONED) {
                    iosDragClick = true;
                    iosDragClickEnds = true;
                    break;
                }

                iosDragReset();
                _mouse_simulate_input(0, 0, 0);
                break;
            }

            if (iosDirectTouchScreen() && gesture.numberOfTouches == 1) {
                iosListFollow(gesture.x, gesture.y);
                iosPrevGestureX = gesture.x;
                iosPrevGestureY = gesture.y;

                if (iosDragState == IOS_DRAG_PRESSED) {
                    _mouse_simulate_input(0, 0, MOUSE_STATE_LEFT_BUTTON_DOWN);
                    break;
                }

                if (iosDragState != IOS_DRAG_IDLE) {
                    break;
                }

                if (iosListPending) {
                    const unsigned int now = SDL_GetTicks();
                    const int slop = iosListSlop();
                    const int movedX = abs(gesture.x - iosListStartX);
                    const int movedY = abs(gesture.y - iosListStartY);

                    // Everything the finger travels counts, however slowly it
                    // travels: a scroll is scrolling from the first point on,
                    // rather than waiting out the hold inside the slop and
                    // grabbing the item the finger was lying on.
                    iosListPath += abs(gesture.x - iosListLastX)
                        + abs(gesture.y - iosListLastY);
                    iosListLastX = gesture.x;

                    if (movedX > slop || movedY > slop || iosListPath > IOS_LIST_STILL_POINTS) {
                        iosListScrolled = true;
                        iosListCursorHidden = true;

                        if (iosListStep > 0 && !iosListWheel) {
                            iosListAccum += gesture.y - iosListLastY;

                            if (iosListAccum >= iosListStep || iosListAccum <= -iosListStep) {
                                const int direction = iosListAccum >= iosListStep ? 1 : -1;
                                gMouseWheelX = 0;
                                gMouseWheelY = direction;
                                gMouseEvent |= MOUSE_EVENT_WHEEL;
                                _raw_buttons |= MOUSE_EVENT_WHEEL;
                                iosListAccum -= direction * iosListStep;
                                iosListWheel = true;
                            }
                        }

                        iosListLastY = gesture.y;
                        break;
                    }

                    iosListLastY = gesture.y;

                    const unsigned int hold = iosListScreen == 3
                        ? IOS_LIST_HOLD_BARTER_MS
                        : IOS_LIST_HOLD_MS;
                    if (now - iosListStartMs >= hold) {
                        iosListPending = false;
                        fallout_ios_pickup_feedback();
                        iosDragBegin(iosInspect, false);
                    }
                    break;
                }

                int step = 0;
                if (iosListPoint(gesture.x, gesture.y, &step)) {
                    iosListPending = true;
                    iosListScrolled = false;
                    iosListAccum = 0;
                    iosListPath = 0;
                    iosListStep = step;
                    iosListStartX = gesture.x;
                    iosListStartY = gesture.y;
                    iosListLastX = gesture.x;
                    iosListLastY = gesture.y;
                    iosListStartMs = SDL_GetTicks();
                    break;
                }

                // The position goes in first, on this update; the button
                // follows once the cursor has stood there long enough for the
                // button layer to take it as the hovered one. Once it is down
                // the finger is the cursor: every event plants it there and
                // keeps the button down, which is what makes one touch a
                // continuous drag.
                iosDragBegin(iosInspect, false);
                break;
            }

            if (gesture.state == kBegan) {
                iosPrevGestureX = gesture.x;
                iosPrevGestureY = gesture.y;
            }

            if (gesture.type == kLongPress) {
                if (gesture.numberOfTouches == 1) {
                    _mouse_simulate_input(gesture.x - iosPrevGestureX, gesture.y - iosPrevGestureY, MOUSE_STATE_LEFT_BUTTON_DOWN);
                } else if (gesture.numberOfTouches == 2) {
                    _mouse_simulate_input(gesture.x - iosPrevGestureX, gesture.y - iosPrevGestureY, MOUSE_STATE_RIGHT_BUTTON_DOWN);
                }
            } else if (gesture.type == kPan) {
                if (gesture.numberOfTouches == 1) {
                    _mouse_simulate_input(gesture.x - iosPrevGestureX, gesture.y - iosPrevGestureY, 0);
                } else if (gesture.numberOfTouches == 2) {
                    gMouseWheelX = (iosPrevGestureX - gesture.x) / 2;
                    gMouseWheelY = (gesture.y - iosPrevGestureY) / 2;

                    if (gMouseWheelX != 0 || gMouseWheelY != 0) {
                        gMouseEvent |= MOUSE_EVENT_WHEEL;
                        _raw_buttons |= MOUSE_EVENT_WHEEL;
                    }
                }
            }

            iosPrevGestureX = gesture.x;
            iosPrevGestureY = gesture.y;
            break;
        }
    }

    if (iosDragState == IOS_DRAG_POSITIONED) {
        // A button is only pressed if its window already counts it as hovered,
        // and only a pass with nothing held can make it one. One pass is not
        // enough: the first can be spent letting go of the window or the item
        // the cursor stood on before, which is why a press on any item other
        // than the last one hovered was dropped. The cursor stands on the
        // finger's point for the passes it takes, and the press follows.
        if (iosDragHoverPasses > 0) {
            iosDragHoverPasses--;
            _mouse_simulate_input(0, 0, 0);
            return;
        }

        // The pass is also cleared of any leftover button. _mouse_simulate_input
        // derives the event from the previous value, so a press that followed a
        // still-held one would come out as a repeat - and the button layer only
        // reads MOUSE_STATE_LEFT_BUTTON_DOWN as a press. Clearing first makes
        // this press a genuine down every time, wherever the last one left off.
        _mouse_simulate_input(0, 0, 0);
        iosDragState = iosDragClick ? IOS_DRAG_CLICK_RELEASE : IOS_DRAG_PRESSED;
        _mouse_simulate_input(0, 0, MOUSE_STATE_LEFT_BUTTON_DOWN);
        return;
    }

    if (iosDragState == IOS_DRAG_CLICK_RELEASE) {
        // One click per touch: the rest of the touch is ignored until the
        // finger lifts, so a finger that drifts cannot click again. A tap has
        // no finger left, so its click frees the state straight away.
        if (iosDragClickEnds) {
            iosDragReset();
        } else {
            iosDragState = IOS_DRAG_DONE;
        }
        _mouse_simulate_input(0, 0, 0);
        iosDoneFrames = 0;
        return;
    }

    if (iosDragState == IOS_DRAG_DONE) {
        if (++iosDoneFrames >= 10) {
            iosDoneFrames = 0;
            iosDragState = IOS_DRAG_PRESSED;
            _mouse_simulate_input(0, 0, MOUSE_STATE_LEFT_BUTTON_DOWN);
        }
        return;
    }

    if (handledGesture) {
        return;
    }

    // A finger is holding the button. Calls of this function arrive without
    // anything queued too - a window draw asking the mouse where it is - and
    // the tail below would read that as "no button held" and release the drag
    // between frames. That is why a slow drag kept being dropped while a fast
    // one outran it. The press is put back instead, so the button stays down
    // until the finger lifts, however many of these calls arrive.
    if (iosDragState == IOS_DRAG_PRESSED) {
        _mouse_simulate_input(0, 0, MOUSE_STATE_LEFT_BUTTON_DOWN);
        return;
    }

    int x;
    int y;
    int buttons = 0;

    MouseData mouseData = {};
    const bool haveMouseData = mouseDeviceGetData(&mouseData);
    if (haveMouseData) {
        x = mouseData.x;
        y = mouseData.y;

        if (mouseData.buttons[0] == 1) {
            buttons |= MOUSE_STATE_LEFT_BUTTON_DOWN;
        }

        if (mouseData.buttons[1] == 1) {
            buttons |= MOUSE_STATE_RIGHT_BUTTON_DOWN;
        }
    } else {
        x = 0;
        y = 0;
    }

    // Adjust for mouse senstivity.
    x = (int)(x * gMouseSensitivity);
    y = (int)(y * gMouseSensitivity);

    _mouse_simulate_input(x, y, buttons);

    // Wheel state is only meaningful when device data was actually read;
    // on the failure path it used to be read uninitialised.
    gMouseWheelX = haveMouseData ? mouseData.wheelX : 0;
    gMouseWheelY = haveMouseData ? mouseData.wheelY : 0;

    if (gMouseWheelX != 0 || gMouseWheelY != 0) {
        gMouseEvent |= MOUSE_EVENT_WHEEL;
        _raw_buttons |= MOUSE_EVENT_WHEEL;
    }
}

void mouseIosClick(int state)
{
    if (state == 0) {
        return;
    }
    if (gIosClickButtons == 0) {
        gIosClickQueuedMs = SDL_GetTicks();
    }
    gIosClickButtons |= state;
}

// Drops a click the overlay queued while the game was not taking input, so it
// is not played as an action when the game next reads the mouse.
void mouseIosDiscardClicks()
{
    gIosClickButtons = 0;
    gIosClickRelease = 0;
    gIosClickQueuedMs = 0;
}

// 0x4CA698
void _mouse_simulate_input(int delta_x, int delta_y, int buttons)
{
    // 0x6AC7E4
    static unsigned int previousRightButtonTimestamp;

    // 0x6AC7E8
    static unsigned int previousLeftButtonTimestamp;

    // 0x6AC7EC
    static int previousEvent;

    if (!gMouseInitialized) {
        last_buttons = 0;
        _raw_buttons = 0;
        gMouseEvent = 0;
        iosDragReset();
        return;
    }

    if (gCursorIsHidden || _mouse_disabled) {
        // Update/release button state even while hidden: dropping the call
        // used to lose a release and replay stale buttons when shown. A
        // press while hidden is not recorded as held, so it cannot strand.
        mouseForceRelease();
        return;
    }

    if (delta_x == 0 && delta_y == 0 && buttons == last_buttons) {
        if (last_buttons == 0) {
            if (!_mouse_idling) {
                _mouse_idle_start_time = getTicks();
                _mouse_idling = 1;
            }

            last_buttons = 0;
            _raw_buttons = 0;
            gMouseEvent = 0;

            return;
        }
    }

    _mouse_idling = 0;
    last_buttons = buttons;
    previousEvent = gMouseEvent;
    gMouseEvent = 0;

    if ((previousEvent & MOUSE_EVENT_LEFT_BUTTON_DOWN_REPEAT) != 0) {
        if ((buttons & 0x01) != 0) {
            gMouseEvent |= MOUSE_EVENT_LEFT_BUTTON_REPEAT;

            if (getTicksSince(previousLeftButtonTimestamp) > BUTTON_REPEAT_TIME) {
                gMouseEvent |= MOUSE_EVENT_LEFT_BUTTON_DOWN;
                previousLeftButtonTimestamp = getTicks();
            }
        } else {
            gMouseEvent |= MOUSE_EVENT_LEFT_BUTTON_UP;
        }
    } else {
        if ((buttons & 0x01) != 0) {
            gMouseEvent |= MOUSE_EVENT_LEFT_BUTTON_DOWN;
            previousLeftButtonTimestamp = getTicks();
        }
    }

    if ((previousEvent & MOUSE_EVENT_RIGHT_BUTTON_DOWN_REPEAT) != 0) {
        if ((buttons & 0x02) != 0) {
            gMouseEvent |= MOUSE_EVENT_RIGHT_BUTTON_REPEAT;
            if (getTicksSince(previousRightButtonTimestamp) > BUTTON_REPEAT_TIME) {
                gMouseEvent |= MOUSE_EVENT_RIGHT_BUTTON_DOWN;
                previousRightButtonTimestamp = getTicks();
            }
        } else {
            gMouseEvent |= MOUSE_EVENT_RIGHT_BUTTON_UP;
        }
    } else {
        if (buttons & 0x02) {
            gMouseEvent |= MOUSE_EVENT_RIGHT_BUTTON_DOWN;
            previousRightButtonTimestamp = getTicks();
        }
    }

    _raw_buttons = gMouseEvent;

    if (delta_x != 0 || delta_y != 0) {
        Rect mouseRect;
        mouseRect.left = gMouseCursorX;
        mouseRect.top = gMouseCursorY;
        mouseRect.right = gMouseCursorWidth + gMouseCursorX - 1;
        mouseRect.bottom = gMouseCursorHeight + gMouseCursorY - 1;

        gMouseCursorX += delta_x;
        gMouseCursorY += delta_y;
        _mouse_clip();

        windowRefreshAll(&mouseRect);

        mouseShowCursor();

        _raw_x = gMouseCursorX;
        _raw_y = gMouseCursorY;
    }
}

// 0x4CA8C8
bool _mouse_in(int left, int top, int right, int bottom)
{
    if (!gMouseInitialized) {
        return false;
    }

    return gMouseCursorHeight + gMouseCursorY > top
        && right >= gMouseCursorX
        && gMouseCursorWidth + gMouseCursorX > left
        && bottom >= gMouseCursorY;
}

// 0x4CA934
bool _mouse_click_in(int left, int top, int right, int bottom)
{
    if (!gMouseInitialized) {
        return false;
    }

    return _mouse_hoty + gMouseCursorY >= top
        && _mouse_hotx + gMouseCursorX <= right
        && _mouse_hotx + gMouseCursorX >= left
        && _mouse_hoty + gMouseCursorY <= bottom;
}

// 0x4CA9A0
void mouseGetRect(Rect* rect)
{
    if (rect == nullptr) {
        return;
    }
    rect->left = gMouseCursorX;
    rect->top = gMouseCursorY;
    rect->right = gMouseCursorWidth + gMouseCursorX - 1;
    rect->bottom = gMouseCursorHeight + gMouseCursorY - 1;
}

// 0x4CA9DC
void mouseGetPosition(int* xPtr, int* yPtr)
{
    if (xPtr == nullptr || yPtr == nullptr) {
        return;
    }
    *xPtr = _mouse_hotx + gMouseCursorX;
    *yPtr = _mouse_hoty + gMouseCursorY;
}

// 0x4CAA04
void _mouse_set_position(int x, int y)
{
    gMouseCursorX = x - _mouse_hotx;
    gMouseCursorY = y - _mouse_hoty;
    _raw_y = y - _mouse_hoty;
    _raw_x = x - _mouse_hotx;
    _mouse_clip();
}

// 0x4CAA38
static void _mouse_clip()
{
    if (_scr_size.right < _scr_size.left
        || _scr_size.bottom < _scr_size.top) {
        return;
    }

    if (_mouse_hotx + gMouseCursorX < _scr_size.left) {
        gMouseCursorX = _scr_size.left - _mouse_hotx;
    } else if (_mouse_hotx + gMouseCursorX > _scr_size.right) {
        gMouseCursorX = _scr_size.right - _mouse_hotx;
    }

    if (_mouse_hoty + gMouseCursorY < _scr_size.top) {
        gMouseCursorY = _scr_size.top - _mouse_hoty;
    } else if (_mouse_hoty + gMouseCursorY > _scr_size.bottom) {
        gMouseCursorY = _scr_size.bottom - _mouse_hoty;
    }
}

// 0x4CAAA0
int mouseGetEvent()
{
    return gMouseEvent;
}

// 0x4CAAA8
bool cursorIsHidden()
{
    return gCursorIsHidden;
}

// 0x4CAB5C
void _mouse_get_raw_state(int* out_x, int* out_y, int* out_buttons)
{
    if (out_x == nullptr || out_y == nullptr || out_buttons == nullptr) {
        return;
    }

    MouseData mouseData = {};
    if (!mouseDeviceGetData(&mouseData)) {
        mouseData.x = 0;
        mouseData.y = 0;
        mouseData.buttons[0] = (gMouseEvent & MOUSE_EVENT_LEFT_BUTTON_DOWN) != 0;
        mouseData.buttons[1] = (gMouseEvent & MOUSE_EVENT_RIGHT_BUTTON_DOWN) != 0;
    }

    _raw_buttons = 0;
    _raw_x += mouseData.x;
    _raw_y += mouseData.y;

    if (mouseData.buttons[0] != 0) {
        _raw_buttons |= MOUSE_EVENT_LEFT_BUTTON_DOWN;
    }

    if (mouseData.buttons[1] != 0) {
        _raw_buttons |= MOUSE_EVENT_RIGHT_BUTTON_DOWN;
    }

    *out_x = _raw_x;
    *out_y = _raw_y;
    *out_buttons = _raw_buttons;
}

// 0x4CAC3C
void mouseSetSensitivity(double value)
{
    if (value >= 1.0 && value <= 2.5) {
        gMouseSensitivity = value;
    }
}

void mouseGetPositionInWindow(int win, int* x, int* y)
{
    if (x == nullptr || y == nullptr) {
        return;
    }

    mouseGetPosition(x, y);

    Window* window = windowGetWindow(win);
    if (window != nullptr) {
        *x -= window->rect.left;
        *y -= window->rect.top;
    }
}

bool mouseHitTestInWindow(int win, int left, int top, int right, int bottom)
{
    Window* window = windowGetWindow(win);
    if (window != nullptr) {
        left += window->rect.left;
        top += window->rect.top;
        right += window->rect.left;
        bottom += window->rect.top;
    }

    return _mouse_click_in(left, top, right, bottom);
}

void mouseGetWheel(int* x, int* y)
{
    if (x == nullptr || y == nullptr) {
        return;
    }
    *x = gMouseWheelX;
    *y = gMouseWheelY;
}

void convertMouseWheelToArrowKey(int* keyCodePtr)
{
    if (keyCodePtr == nullptr) {
        return;
    }

    if (*keyCodePtr == -1) {
        if ((mouseGetEvent() & MOUSE_EVENT_WHEEL) != 0) {
            int wheelX;
            int wheelY;
            mouseGetWheel(&wheelX, &wheelY);

            if (wheelY > 0) {
                *keyCodePtr = KEY_ARROW_UP;
            } else if (wheelY < 0) {
                *keyCodePtr = KEY_ARROW_DOWN;
            }
        }
    }
}

int mouse_get_last_buttons()
{
    return last_buttons;
}

} // namespace fallout

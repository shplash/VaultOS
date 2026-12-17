#include "plib/gnw/mouse.h"

#include <math.h>
#include <string.h>

#include "game/inventry.h"
#include "game/ios_screen.h"
#include "plib/color/color.h"
#include "plib/gnw/dxinput.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/input.h"
#include "plib/gnw/memory.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/touch.h"
#include "plib/gnw/vcr.h"

namespace fallout {

static void mouse_colorize();
static void mouse_anim();
static void mouse_clip();

// The default mouse cursor buffer.
//
// Initially it contains color codes, which will be replaced at startup
// according to loaded palette.
//
// Available color codes:
// - 0: transparent
// - 1: white
// - 15:  black
//
// 0x539D80
static unsigned char or_mask[MOUSE_DEFAULT_CURSOR_SIZE] = {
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

// 0x539DC0
static int mouse_idling = 0;

// 0x539DC4
static unsigned char* mouse_buf = NULL;

// 0x539DC8
static unsigned char* mouse_shape = NULL;

// 0x539DCC
static unsigned char* mouse_fptr = NULL;

// Owned copies of the current shape / animation frames. Callers pass
// pointers into FRM/art data they may free while the cursor is active, so
// the shape is copied here instead of borrowed.
static unsigned char* mouse_shape_owned = NULL;
static size_t mouse_shape_owned_size = 0;

static bool mouse_shape_geometry_valid(int width, int length, int full, int hotx, int hoty)
{
    return width > 0 && length > 0 && width <= 1024 && length <= 1024
        && full >= width && full <= 4096
        && hotx >= 0 && hotx < width && hoty >= 0 && hoty < length;
}

// 0x539DD0
static double mouse_sensitivity = 1.0;

// 0x539DDC
static int last_buttons = 0;

// 0x671F18
static bool mouse_is_hidden;

// A right click requested by the on-screen LOOT/RMB button. It is delivered
// as a normal press followed by a release from the input loop.
static bool mouse_ios_right_click_pending = false;
static bool mouse_ios_left_click_pending = false;

static int mouse_ios_pending_tap_release;

// Trackpad-style one-finger movement multiplier set by the on-screen slider.
static double mouse_ios_touch_sensitivity = 1.0;

// 0x671F1C
static int raw_x;

// 0x671F20
static int mouse_length;

// 0x671F24
static int raw_y;

// 0x671F28
static int raw_buttons;

// 0x671F2C
static int mouse_y;

// 0x671F30
static int mouse_x;

// 0x671F34
static bool mouse_disabled;

// 0x671F38
static int mouse_buttons;

// 0x671F10
static unsigned int mouse_speed;

// 0x671F3C
static int mouse_curr_frame;

// 0x671F40
static bool have_mouse;

// 0x671F44
static int mouse_full;

// 0x671F48
static int mouse_width;

// 0x671F4C
static int mouse_num_frames;

// 0x671F50
static int mouse_hoty;

// 0x671F54
static int mouse_hotx;

// 0x671F14
static unsigned int mouse_idle_start_time;

// 0x671F58
ScreenTransBlitFunc* mouse_blit_trans;

// 0x671F5C
ScreenBlitFunc* mouse_blit;

// 0x671F60
static char mouse_trans;

static int gMouseWheelX = 0;
static int gMouseWheelY = 0;

// 0x4B4780
int GNW_mouse_init()
{
    have_mouse = false;
    mouse_disabled = false;

    mouse_is_hidden = true;

    mouse_colorize();

    if (mouse_set_shape(NULL, 0, 0, 0, 0, 0, 0) == -1) {
        return -1;
    }

    if (!dxinput_acquire_mouse()) {
        return -1;
    }

    have_mouse = true;
    mouse_x = scr_size.lrx / 2;
    mouse_y = scr_size.lry / 2;
    raw_x = scr_size.lrx / 2;
    raw_y = scr_size.lry / 2;
    mouse_idle_start_time = get_time();

    return 0;
}


// 0x4B4818
void GNW_mouse_exit()
{
    dxinput_unacquire_mouse();
    if (mouse_fptr != NULL) {
        remove_bk_process(mouse_anim);
        mem_free(mouse_fptr);
        mouse_fptr = NULL;
    }
    mouse_shape = NULL;
    if (mouse_shape_owned != NULL) {
        mem_free(mouse_shape_owned);
        mouse_shape_owned = NULL;
        mouse_shape_owned_size = 0;
    }
    if (mouse_buf != NULL) {
        mem_free(mouse_buf);
        mouse_buf = NULL;
    }
    mouse_num_frames = 0;
    mouse_curr_frame = 0;
    have_mouse = false;
    mouse_is_hidden = true;
}

static void mouse_colorize()
{
    for (int index = 0; index < 64; index++) {
        switch (or_mask[index]) {
        case 0:
            or_mask[index] = colorTable[0];
            break;
        case 1:
            or_mask[index] = colorTable[8456];
            break;
        case 15:
            or_mask[index] = colorTable[32767];
            break;
        }
    }
}


// 0x4B48A4
void mouse_get_shape(unsigned char** buf, int* width, int* length, int* full, int* hotx, int* hoty, char* trans)
{
    if (buf != NULL) *buf = mouse_shape;
    if (width != NULL) *width = mouse_width;
    if (length != NULL) *length = mouse_length;
    if (full != NULL) *full = mouse_full;
    if (hotx != NULL) *hotx = mouse_hotx;
    if (hoty != NULL) *hoty = mouse_hoty;
    if (trans != NULL) *trans = mouse_trans;
}


// 0x4B48EC
int mouse_set_shape(unsigned char* buf, int width, int length, int full, int hotx, int hoty, char trans)
{
    if (buf == NULL) {
        return mouse_set_shape(or_mask, MOUSE_DEFAULT_CURSOR_WIDTH, MOUSE_DEFAULT_CURSOR_HEIGHT, MOUSE_DEFAULT_CURSOR_WIDTH, 1, 1, colorTable[0]);
    }
    if (!mouse_shape_geometry_valid(width, length, full, hotx, hoty)) {
        return -1;
    }
    size_t shapeSize = (size_t)full * (size_t)length;
    unsigned char* owned = (unsigned char*)mem_malloc(shapeSize);
    if (owned == NULL) return -1;
    memcpy(owned, buf, shapeSize);

    unsigned char* newBuf = NULL;
    if (width != mouse_width || length != mouse_length || mouse_buf == NULL) {
        newBuf = (unsigned char*)mem_malloc((size_t)width * (size_t)length);
        if (newBuf == NULL) {
            mem_free(owned);
            return -1;
        }
    }

    bool cursorWasHidden = mouse_is_hidden;
    if (!mouse_is_hidden && have_mouse) {
        Rect rect;
        mouse_is_hidden = true;
        mouse_get_rect(&rect);
        win_refresh_all(&rect);
    }

    if (newBuf != NULL) {
        if (mouse_buf != NULL) mem_free(mouse_buf);
        mouse_buf = newBuf;
    }
    if (mouse_fptr != NULL) {
        remove_bk_process(mouse_anim);
        mem_free(mouse_fptr);
        mouse_fptr = NULL;
        mouse_num_frames = 0;
        mouse_curr_frame = 0;
    }
    if (mouse_shape_owned != NULL) mem_free(mouse_shape_owned);
    mouse_shape_owned = owned;
    mouse_shape_owned_size = shapeSize;
    mouse_shape = owned;
    mouse_width = width;
    mouse_length = length;
    mouse_full = full;
    mouse_trans = trans;

    mouse_x += mouse_hotx - hotx;
    mouse_hotx = hotx;
    mouse_y += mouse_hoty - hoty;
    mouse_hoty = hoty;
    mouse_clip();

    if (!cursorWasHidden) {
        mouse_show();
    }
    raw_x = mouse_x;
    raw_y = mouse_y;
    return 0;
}


// 0x4B4A4C
int mouse_get_anim(unsigned char** frames, int* num_frames, int* width, int* length, int* hotx, int* hoty, char* trans, int* speed)
{
    if (mouse_fptr == NULL) return -1;
    if (frames != NULL) *frames = mouse_fptr;
    if (num_frames != NULL) *num_frames = mouse_num_frames;
    if (width != NULL) *width = mouse_width;
    if (length != NULL) *length = mouse_length;
    if (hotx != NULL) *hotx = mouse_hotx;
    if (hoty != NULL) *hoty = mouse_hoty;
    if (trans != NULL) *trans = mouse_trans;
    if (speed != NULL) *speed = (int)mouse_speed;
    return 0;
}


// 0x4B4AAC
int mouse_set_anim_frames(unsigned char* frames, int num_frames, int start_frame, int width, int length, int hotx, int hoty, char trans, int speed)
{
    if (frames == NULL || num_frames <= 0 || num_frames > 1024
        || start_frame < 0 || start_frame >= num_frames
        || !mouse_shape_geometry_valid(width, length, width, hotx, hoty)
        || speed < 0) {
        return -1;
    }
    size_t frameSize = (size_t)width * (size_t)length;
    if (frameSize > (size_t)-1 / (size_t)num_frames) return -1;
    size_t totalSize = frameSize * (size_t)num_frames;
    unsigned char* ownedFrames = (unsigned char*)mem_malloc(totalSize);
    if (ownedFrames == NULL) return -1;
    memcpy(ownedFrames, frames, totalSize);

    if (mouse_set_shape(ownedFrames + (size_t)start_frame * frameSize, width, length, width, hotx, hoty, trans) == -1) {
        mem_free(ownedFrames);
        return -1;
    }
    mouse_fptr = ownedFrames;
    mouse_num_frames = num_frames;
    mouse_curr_frame = start_frame;
    mouse_speed = (unsigned int)speed;
    mouse_shape = ownedFrames + (size_t)start_frame * frameSize;
    add_bk_process(mouse_anim);
    return 0;
}


// 0x4B4B10
static void mouse_anim()
{
    static unsigned int ticker = 0;
    if (mouse_fptr == NULL || mouse_num_frames <= 0
        || mouse_width <= 0 || mouse_length <= 0) {
        return;
    }
    if (elapsed_time(ticker) >= mouse_speed) {
        ticker = get_time();
        mouse_curr_frame++;
        if (mouse_curr_frame >= mouse_num_frames || mouse_curr_frame < 0) {
            mouse_curr_frame = 0;
        }
        mouse_shape = mouse_fptr + (size_t)mouse_width * (size_t)mouse_curr_frame * (size_t)mouse_length;
        if (!mouse_is_hidden) {
            mouse_show();
        }
    }
}

// Set while a list on screen is scrolling. The cursor is not drawn then: the
// finger is doing the scrolling, and a pointer standing on the list for the
// whole of it is in the way. Only the drawing stops - the pointer is still an
// input point - so the wheel keeps reaching the list it started on.
static bool ios_list_cursor_hidden;

// 0x4B4B88

void mouse_show()
{
    if (ios_list_cursor_hidden) {
        return;
    }

    int i;
    unsigned char* v2;
    int v7, v8;
    int v9, v10;
    int v4;
    unsigned char v6;
    int v3;

    v2 = mouse_buf;

    if (mouse_buf == NULL || mouse_shape == NULL
        || mouse_width <= 0 || mouse_length <= 0 || mouse_full < mouse_width) {
        mouse_is_hidden = true;
        return;
    }

    if (have_mouse) {
        if (!mouse_blit_trans || !mouse_is_hidden) {
            win_get_mouse_buf(mouse_buf);
            v2 = mouse_buf;
            v3 = 0;

            for (i = 0; i < mouse_length; i++) {
                for (v4 = 0; v4 < mouse_width; v4++) {
                    v6 = mouse_shape[i * mouse_full + v4];
                    if (v6 != mouse_trans) {
                        v2[v3] = v6;
                    }
                    v3++;
                }
            }
        }

        if (mouse_x >= scr_size.ulx) {
            if (mouse_width + mouse_x - 1 <= scr_size.lrx) {
                v8 = mouse_width;
                v7 = 0;
            } else {
                v7 = 0;
                v8 = scr_size.lrx - mouse_x + 1;
            }
        } else {
            v7 = scr_size.ulx - mouse_x;
            v8 = mouse_width - (scr_size.ulx - mouse_x);
        }

        if (mouse_y >= scr_size.uly) {
            if (mouse_length + mouse_y - 1 <= scr_size.lry) {
                v9 = 0;
                v10 = mouse_length;
            } else {
                v9 = 0;
                v10 = scr_size.lry - mouse_y + 1;
            }
        } else {
            v9 = scr_size.uly - mouse_y;
            v10 = mouse_length - (scr_size.uly - mouse_y);
        }

        if (v8 <= 0 || v10 <= 0 || v7 < 0 || v9 < 0
            || v7 >= mouse_width || v9 >= mouse_length) {
            mouse_is_hidden = true;
            return;
        }
        if (v8 > mouse_width - v7) v8 = mouse_width - v7;
        if (v10 > mouse_length - v9) v10 = mouse_length - v9;
        mouse_buf = v2;
        if (mouse_blit_trans && mouse_is_hidden) {
            mouse_blit_trans(mouse_shape, mouse_full, mouse_length, v7, v9, v8, v10, v7 + mouse_x, v9 + mouse_y, mouse_trans);
        } else {
            if (mouse_blit != NULL) {
                mouse_blit(mouse_buf, mouse_width, mouse_length, v7, v9, v8, v10, v7 + mouse_x, v9 + mouse_y);
            }
        }

        v2 = mouse_buf;
        mouse_is_hidden = false;
    }
    mouse_buf = v2;
}

static void ios_list_reset();

// 0x4B4D70
void mouse_hide()
{
    Rect rect;

    mouse_ios_right_click_pending = false;
    mouse_ios_left_click_pending = false;
    mouse_ios_pending_tap_release = 0;
    ios_list_reset();

    if (have_mouse) {
        if (!mouse_is_hidden) {
            rect.ulx = mouse_x;
            rect.uly = mouse_y;
            rect.lrx = mouse_x + mouse_width - 1;
            rect.lry = mouse_y + mouse_length - 1;

            mouse_is_hidden = true;
            win_refresh_all(&rect);
        }
    }
}

static bool ios_direct_touch_active()
{
    // Only the screens that are grids of items take the finger as the pointer.
    // Everything else keeps the trackpad the engine ships with - a tap clicks
    // at the cursor, a drag moves it - because those screens are laid out for a
    // cursor and their own buttons are what the player aims at.
    return ios_screen == IOS_SCREEN_INVENTORY
        || ios_screen == IOS_SCREEN_LOOT
        || ios_screen == IOS_SCREEN_BARTER
        || ios_screen == IOS_SCREEN_SKILLDEX;
}

#define IOS_LIST_HOLD_MS 280
// The barter table is the one list the player reads while scrolling it, so a
// finger on a row waits longer there before the row is taken. Fallout 2 holds
// its own barter rows for the same 380 ms, so the two games feel alike.
#define IOS_LIST_HOLD_BARTER_MS 380
#define IOS_LIST_SLOP_POINTS 6
// A finger that has travelled further than this is scrolling the list, however
// slowly it goes. How far it has ended up from where it landed is not enough
// on its own: a slow scroll creeps along a point or two at a time and can stay
// inside the slop for the whole hold, which is how a slow scroll ended up
// picking up whatever the finger was lying on.
#define IOS_LIST_STILL_POINTS 4

extern "C" void fallout_ios_pickup_feedback(void);

static bool ios_list_pending;
static bool ios_list_scrolled;
static bool ios_list_wheel;
static int ios_list_start_x;
static int ios_list_start_y;
static int ios_list_last_x;
static int ios_list_last_y;
static unsigned int ios_list_start_ms;
static int ios_list_step;
static int ios_list_accum;
// Every point the finger has travelled since it landed on the list, counted
// along the way rather than from where it started.
static int ios_list_path;
static int ios_list_screen = -1;

static void ios_list_reset()
{
    ios_list_pending = false;
    ios_list_scrolled = false;
    ios_list_accum = 0;
    ios_list_path = 0;
    ios_list_cursor_hidden = false;
}

static bool ios_list_point(int x, int y, int* slotHeight)
{
    if (!ios_direct_touch_active() || ios_screen == IOS_SCREEN_SKILLDEX) {
        return false;
    }

    IosListRect rects[4];
    const int count = ios_list_rects(rects, 4);
    for (int index = 0; index < count; index++) {
        if (x >= rects[index].x && x < rects[index].x + rects[index].width
            && y >= rects[index].y && y < rects[index].y + rects[index].height) {
            *slotHeight = ios_list_slot_height();
            return true;
        }
    }

    return false;
}

static int ios_list_slop()
{
    SDL_Window* window = SDL_GetWindowFromID(1);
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

// The game scrolls the list the pointer is over, so a scroll stops dead the
// moment the pointer leaves it. Once one has begun the pointer stays where the
// finger landed on the list - a menu draws no cursor, so nothing is seen
// standing still - and the wheel keeps reaching that list until the finger
// lifts, however far it travels past it.
static void ios_list_follow(int x, int y)
{
    if (ios_list_pending && ios_list_scrolled) {
        x = ios_list_start_x;
        y = ios_list_start_y;
    }

    mouse_set_position(x, y);
}

// The direct-touch press, in the order the game has to see it: the position
// goes in on one input update, the button a couple of updates later once the
// cursor has settled, and the touch is only a drag once the button is down.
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

static IosDragState ios_drag_state = IOS_DRAG_IDLE;

// Updates spent in IOS_DRAG_DONE before the press is made again, so a held
// finger opens the item's extra actions instead of doing nothing.
static int ios_done_frames;

// How many of those passes the cursor still has to stand through.
static int ios_drag_hover_passes;

// A touch that clicks instead of dragging: INSPECT, and a tap, which has no
// finger left on the screen to drag with.
static bool ios_drag_click;

// The finger that clicked has already lifted.
static bool ios_drag_click_ends;

static void ios_drag_reset()
{
    ios_drag_state = IOS_DRAG_IDLE;
    ios_drag_hover_passes = 0;
    ios_drag_click = false;
    ios_drag_click_ends = false;
}

static void ios_drag_start(bool click, bool clickEnds)
{
    ios_drag_click = click;
    ios_drag_click_ends = clickEnds;
    ios_drag_hover_passes = IOS_DRAG_HOVER_PASSES;
    ios_drag_state = IOS_DRAG_POSITIONED;
}

// 0x4B4DD8
void mouse_info()
{
    // Menus take the finger as the pointer, so their touches are reported as
    // they land rather than after a move or a hold.
    touch_set_immediate_press(ios_direct_touch_active());

    if (ios_list_screen != ios_screen) {
        ios_list_screen = ios_screen;
        ios_list_reset();

        if (ios_drag_state != IOS_DRAG_IDLE) {
            ios_drag_reset();
            mouse_simulate_input(0, 0, 0);
        }
    }

    if (ios_list_wheel) {
        ios_list_wheel = false;
        mouse_buttons &= ~MOUSE_EVENT_WHEEL;
        raw_buttons &= ~MOUSE_EVENT_WHEEL;
    }

    if (!have_mouse) {
        return;
    }

    if (mouse_is_hidden) {
        return;
    }

    if (mouse_disabled) {
        return;
    }

    // Taps are reported when the finger lifts, so send the press now and the
    // matching release on the next frame. Without this the button can remain
    // held down while the camera joystick moves the cursor, making the player
    // walk toward it on their own.
    if (mouse_ios_pending_tap_release != 0) {
        mouse_ios_pending_tap_release = 0;
        mouse_simulate_input(0, 0, 0);
        return;
    }

    if (ios_drag_state == IOS_DRAG_PRESSED) {
        // The finger owns the button. A click queued by another finger on one
        // of the overlay's buttons would otherwise be fed in here, and feeding
        // a right press while a left press is held turns the drag into its
        // release.
        mouse_ios_left_click_pending = false;
        mouse_ios_right_click_pending = false;
    }

    if (mouse_ios_left_click_pending) {
        mouse_ios_left_click_pending = false;
        mouse_simulate_input(0, 0, MOUSE_STATE_LEFT_BUTTON_DOWN);
        mouse_ios_pending_tap_release = MOUSE_STATE_LEFT_BUTTON_DOWN;
        return;
    }

    if (mouse_ios_right_click_pending) {
        mouse_ios_right_click_pending = false;
        mouse_simulate_input(0, 0, MOUSE_STATE_RIGHT_BUTTON_DOWN);
        mouse_ios_pending_tap_release = MOUSE_STATE_RIGHT_BUTTON_DOWN;
        return;
    }

    Gesture gesture;
    bool handledGesture = false;
    static int prevx;
    static int prevy;

    // Every gesture queued this frame is applied, not one per frame: touches
    // arrive faster than frames, and leaving a backlog made the cursor follow
    // the finger late and an item land where the finger had been instead of
    // where it was let go.
    while (touch_get_gesture(&gesture)) {
        handledGesture = true;

        if (gesture.numberOfTouches != 1) {
            ios_list_reset();
        }

        const int primaryButton = MOUSE_STATE_LEFT_BUTTON_DOWN;

        switch (gesture.type) {
        case kTap:
            if (ios_drag_state == IOS_DRAG_PRESSED) {
                // A second finger tapped and lifted while the first is still
                // dragging. The tap belongs to the other finger, and clicking
                // here would end the drag.
                break;
            }

            // Trackpad behavior in the game: a tap clicks at the current
            // cursor instead of teleporting it to the finger. A menu is a grid
            // of buttons rather than a world to steer, so a tap there clicks
            // the point it landed on.
            if (!ios_direct_touch_active()) {
                if (gesture.numberOfTouches == 1) {
                    mouse_simulate_input(0, 0, primaryButton);
                    mouse_ios_pending_tap_release = primaryButton;
                } else if (gesture.numberOfTouches == 2) {
                    mouse_simulate_input(0, 0, MOUSE_STATE_RIGHT_BUTTON_DOWN);
                    mouse_ios_pending_tap_release = MOUSE_STATE_RIGHT_BUTTON_DOWN;
                }
                break;
            }

            // A menu tap is the same click as a finger held down and lifted,
            // and it needs the same passes: pressing in the pass the cursor
            // arrives is what the button layer drops, which is why a quick tap
            // on an item moved the cursor there and picked nothing up.
            if (ios_drag_state != IOS_DRAG_IDLE) {
                break;
            }

            if (gesture.numberOfTouches == 1) {
                ios_list_reset();
                mouse_set_position(gesture.x, gesture.y);
                ios_drag_start(true, true);
            } else if (gesture.numberOfTouches == 2) {
                mouse_set_position(gesture.x, gesture.y);
                mouse_simulate_input(0, 0, MOUSE_STATE_RIGHT_BUTTON_DOWN);
                mouse_ios_pending_tap_release = MOUSE_STATE_RIGHT_BUTTON_DOWN;
            }
            break;
        case kLongPress:
        case kPan:
            if (gesture.state == kEnded) {
                // The scroll ends the same way whether the finger stayed on the
                // list or went on to pick something up. Restore the pointer in
                // both cases, or it stays invisible after a scroll that turned
                // into a drag.
                ios_list_cursor_hidden = false;

                // A dragged item is dropped where the finger is, so the cursor
                // is put there before the button comes up.
                if (ios_direct_touch_active() && gesture.numberOfTouches == 1) {
                    mouse_set_position(gesture.x, gesture.y);
                }

                if (ios_list_pending) {
                    const bool scrolled = ios_list_scrolled;
                    ios_list_reset();

                    if (!scrolled) {
                        mouse_set_position(gesture.x, gesture.y);
                        ios_drag_start(true, true);
                        break;
                    }

                    // The pointer comes back at once where the finger is, now
                    // that the scrolling is done.
                    if (!mouse_is_hidden) {
                        mouse_show();
                    }
                }

                // The finger came up before the press went in, so what it
                // touched is played out as the click it was meant to be.
                if (ios_drag_state == IOS_DRAG_POSITIONED) {
                    ios_drag_click = true;
                    ios_drag_click_ends = true;
                    break;
                }

                // A long press holds the button down; always release it when
                // the finger lifts, otherwise Fallout keeps walking.
                ios_drag_reset();
                mouse_simulate_input(0, 0, 0);
                break;
            }

            if (ios_direct_touch_active() && gesture.numberOfTouches == 1) {
                ios_list_follow(gesture.x, gesture.y);
                prevx = gesture.x;
                prevy = gesture.y;

                if (ios_drag_state == IOS_DRAG_PRESSED) {
                    mouse_simulate_input(0, 0, primaryButton);
                    break;
                }

                if (ios_drag_state != IOS_DRAG_IDLE) {
                    break;
                }

                if (ios_list_pending) {
                    const unsigned int now = SDL_GetTicks();
                    const int slop = ios_list_slop();
                    const int movedX = abs(gesture.x - ios_list_start_x);
                    const int movedY = abs(gesture.y - ios_list_start_y);

                    // Everything the finger travels counts, however slowly it
                    // travels: a scroll is scrolling from the first point on,
                    // rather than waiting out the hold inside the slop and
                    // grabbing the item the finger was lying on.
                    ios_list_path += abs(gesture.x - ios_list_last_x)
                        + abs(gesture.y - ios_list_last_y);
                    ios_list_last_x = gesture.x;

                    if (movedX > slop || movedY > slop || ios_list_path > IOS_LIST_STILL_POINTS) {
                        ios_list_scrolled = true;
                        ios_list_cursor_hidden = true;

                        if (ios_list_step > 0 && !ios_list_wheel) {
                            ios_list_accum += gesture.y - ios_list_last_y;

                            if (ios_list_accum >= ios_list_step || ios_list_accum <= -ios_list_step) {
                                const int direction = ios_list_accum >= ios_list_step ? 1 : -1;
                                gMouseWheelX = 0;
                                gMouseWheelY = direction;
                                mouse_buttons |= MOUSE_EVENT_WHEEL;
                                raw_buttons |= MOUSE_EVENT_WHEEL;
                                ios_list_accum -= direction * ios_list_step;
                                ios_list_wheel = true;
                            }
                        }

                        ios_list_last_y = gesture.y;
                        break;
                    }

                    ios_list_last_y = gesture.y;

                    const unsigned int hold = ios_list_screen == IOS_SCREEN_BARTER
                        ? IOS_LIST_HOLD_BARTER_MS
                        : IOS_LIST_HOLD_MS;
                    if (now - ios_list_start_ms >= hold) {
                        ios_list_pending = false;
                        fallout_ios_pickup_feedback();
                        ios_drag_start(ios_inspect, false);
                    }
                    break;
                }

                int step = 0;
                if (ios_list_point(gesture.x, gesture.y, &step)) {
                    ios_list_pending = true;
                    ios_list_scrolled = false;
                    ios_list_accum = 0;
                    ios_list_path = 0;
                    ios_list_step = step;
                    ios_list_start_x = gesture.x;
                    ios_list_start_y = gesture.y;
                    ios_list_last_x = gesture.x;
                    ios_list_last_y = gesture.y;
                    ios_list_start_ms = SDL_GetTicks();
                    break;
                }

                // The position goes in first, on this update; the button
                // follows once the cursor has stood there long enough for the
                // button layer to take it as the hovered one. Once it is down
                // the finger is the cursor: every event plants it there and
                // keeps the button down, which is what makes one touch a
                // continuous drag.
                ios_drag_start(ios_inspect, false);
                break;
            }

            if (gesture.state == kBegan) {
                prevx = gesture.x;
                prevy = gesture.y;
            }

            const int moveX = static_cast<int>((gesture.x - prevx) * mouse_ios_touch_sensitivity);
            const int moveY = static_cast<int>((gesture.y - prevy) * mouse_ios_touch_sensitivity);

            if (gesture.type == kLongPress) {
                if (gesture.numberOfTouches == 1) {
                    mouse_simulate_input(moveX, moveY, primaryButton);
                } else if (gesture.numberOfTouches == 2) {
                    mouse_simulate_input(moveX, moveY, MOUSE_STATE_RIGHT_BUTTON_DOWN);
                }
            } else if (gesture.type == kPan) {
                if (gesture.numberOfTouches == 1) {
                    mouse_simulate_input(moveX, moveY, ios_direct_touch_active() ? primaryButton : 0);
                } else if (gesture.numberOfTouches == 2) {
                    gMouseWheelX = (prevx - gesture.x) / 2;
                    gMouseWheelY = (gesture.y - prevy) / 2;

                    if (gMouseWheelX != 0 || gMouseWheelY != 0) {
                        mouse_buttons |= MOUSE_EVENT_WHEEL;
                        raw_buttons |= MOUSE_EVENT_WHEEL;
                    }
                }
            }

            prevx = gesture.x;
            prevy = gesture.y;
            break;
        }
    }

    if (ios_drag_state == IOS_DRAG_POSITIONED) {
        // A button is only pressed if its window already counts it as hovered,
        // and only a pass with nothing held can make it one. One pass is not
        // enough: the first can be spent letting go of the window or the item
        // the cursor stood on before, which is why a press on any item other
        // than the last one hovered was dropped. The cursor stands on the
        // finger's point for the passes it takes, and the press follows.
        if (ios_drag_hover_passes > 0) {
            ios_drag_hover_passes--;
            mouse_simulate_input(0, 0, 0);
            return;
        }

        // The pass is also cleared of any leftover button. mouse_simulate_input
        // derives the event from the previous value, so a press that followed a
        // still-held one would come out as a repeat - and the button layer only
        // reads MOUSE_EVENT_LEFT_BUTTON_DOWN as a press. Clearing first makes
        // this press a genuine down every time, wherever the last one left off.
        mouse_simulate_input(0, 0, 0);
        ios_drag_state = ios_drag_click ? IOS_DRAG_CLICK_RELEASE : IOS_DRAG_PRESSED;
        mouse_simulate_input(0, 0, MOUSE_STATE_LEFT_BUTTON_DOWN);
        return;
    }

    if (ios_drag_state == IOS_DRAG_CLICK_RELEASE) {
        // One click per touch: the rest of the touch is ignored until the
        // finger lifts, so a finger that drifts cannot click again. A tap has
        // no finger left, so its click frees the state straight away.
        if (ios_drag_click_ends) {
            ios_drag_reset();
        } else {
            ios_drag_state = IOS_DRAG_DONE;
        }
        mouse_simulate_input(0, 0, 0);
        ios_done_frames = 0;
        return;
    }

    if (ios_drag_state == IOS_DRAG_DONE) {
        // A finger still down after the click is asking for the item's extra
        // actions: press again and keep holding, and the game opens its menu
        // (use, look, unload, drop) the way a long click does.
        if (++ios_done_frames >= 10) {
            ios_done_frames = 0;
            ios_drag_state = IOS_DRAG_PRESSED;
            mouse_simulate_input(0, 0, MOUSE_STATE_LEFT_BUTTON_DOWN);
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
    if (ios_drag_state == IOS_DRAG_PRESSED) {
        mouse_simulate_input(0, 0, MOUSE_STATE_LEFT_BUTTON_DOWN);
        return;
    }

    int x;
    int y;
    int buttons = 0;

    // Zeroed: dxinput has nothing to say on a device without a hardware mouse,
    // and the wheel values at the end of this function used to be read from
    // whatever happened to be on the stack.
    MouseData mouseData = {};
    if (dxinput_get_mouse_state(&mouseData)) {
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
    x = (int)(x * mouse_sensitivity);
    y = (int)(y * mouse_sensitivity);

    if (vcr_state == VCR_STATE_PLAYING) {
        if (((vcr_terminate_flags & VCR_TERMINATE_ON_MOUSE_PRESS) != 0 && buttons != 0)
            || ((vcr_terminate_flags & VCR_TERMINATE_ON_MOUSE_MOVE) != 0 && (x != 0 || y != 0))) {
            vcr_terminated_condition = VCR_PLAYBACK_COMPLETION_REASON_TERMINATED;
            vcr_stop();
            return;
        }
        x = 0;
        y = 0;
        buttons = last_buttons;
    }

    mouse_simulate_input(x, y, buttons);

    // TODO: Move to `_mouse_simulate_input`.
    // TODO: Record wheel event in VCR.
    gMouseWheelX = mouseData.wheelX;
    gMouseWheelY = mouseData.wheelY;

    if (gMouseWheelX != 0 || gMouseWheelY != 0) {
        mouse_buttons |= MOUSE_EVENT_WHEEL;
        raw_buttons |= MOUSE_EVENT_WHEEL;
    }
}

// 0x4B4ECC
void mouse_simulate_input(int delta_x, int delta_y, int buttons)
{
    // 0x671F64
    static unsigned int right_time;

    // 0x671F68
    static unsigned int left_time;

    // 0x671F6C
    static int old;

    if (!have_mouse || mouse_is_hidden) {
        return;
    }

    if (delta_x > 10000) delta_x = 10000;
    if (delta_x < -10000) delta_x = -10000;
    if (delta_y > 10000) delta_y = 10000;
    if (delta_y < -10000) delta_y = -10000;
    buttons &= 0x03;
    if (delta_x || delta_y || buttons != last_buttons) {
        if (vcr_state == VCR_STATE_RECORDING && vcr_buffer != NULL) {
            if (vcr_buffer_index >= VCR_BUFFER_CAPACITY - 1) {
                if (!vcr_dump_buffer()) {
                    goto skip_record;
                }
            }
            if (vcr_buffer_index < 0 || vcr_buffer_index >= VCR_BUFFER_CAPACITY) {
                goto skip_record;
            }
            {
            VcrEntry* vcrEntry = &(vcr_buffer[vcr_buffer_index]);
            vcrEntry->type = VCR_ENTRY_TYPE_MOUSE_EVENT;
            vcrEntry->time = vcr_time;
            vcrEntry->counter = vcr_counter;
            vcrEntry->mouseEvent.dx = delta_x;
            vcrEntry->mouseEvent.dy = delta_y;
            vcrEntry->mouseEvent.buttons = buttons;

            vcr_buffer_index++;
            }
        }
    skip_record:;
    } else {
        if (last_buttons == 0) {
            if (!mouse_idling) {
                mouse_idle_start_time = get_time();
                mouse_idling = 1;
            }

            last_buttons = 0;
            raw_buttons = 0;
            mouse_buttons = 0;

            return;
        }
    }

    mouse_idling = 0;
    last_buttons = buttons;
    old = mouse_buttons;
    mouse_buttons = 0;

    if ((old & MOUSE_EVENT_LEFT_BUTTON_DOWN_REPEAT) != 0) {
        if ((buttons & 0x01) != 0) {
            mouse_buttons |= MOUSE_EVENT_LEFT_BUTTON_REPEAT;

            if (elapsed_time(left_time) > BUTTON_REPEAT_TIME) {
                mouse_buttons |= MOUSE_EVENT_LEFT_BUTTON_DOWN;
                left_time = get_time();
            }
        } else {
            mouse_buttons |= MOUSE_EVENT_LEFT_BUTTON_UP;
        }
    } else {
        if ((buttons & 0x01) != 0) {
            mouse_buttons |= MOUSE_EVENT_LEFT_BUTTON_DOWN;
            left_time = get_time();
        }
    }

    if ((old & MOUSE_EVENT_RIGHT_BUTTON_DOWN_REPEAT) != 0) {
        if ((buttons & 0x02) != 0) {
            mouse_buttons |= MOUSE_EVENT_RIGHT_BUTTON_REPEAT;
            if (elapsed_time(right_time) > BUTTON_REPEAT_TIME) {
                mouse_buttons |= MOUSE_EVENT_RIGHT_BUTTON_DOWN;
                right_time = get_time();
            }
        } else {
            mouse_buttons |= MOUSE_EVENT_RIGHT_BUTTON_UP;
        }
    } else {
        if (buttons & 0x02) {
            mouse_buttons |= MOUSE_EVENT_RIGHT_BUTTON_DOWN;
            right_time = get_time();
        }
    }

    raw_buttons = mouse_buttons;

    if (delta_x != 0 || delta_y != 0) {
        Rect mouseRect;
        mouseRect.ulx = mouse_x;
        mouseRect.uly = mouse_y;
        mouseRect.lrx = mouse_width + mouse_x - 1;
        mouseRect.lry = mouse_length + mouse_y - 1;

        mouse_x += delta_x;
        mouse_y += delta_y;
        mouse_clip();

        win_refresh_all(&mouseRect);

        mouse_show();

        raw_x = mouse_x;
        raw_y = mouse_y;
    }
}

// 0x4B5154
bool mouse_in(int left, int top, int right, int bottom)
{
    if (!have_mouse) {
        return false;
    }

    return mouse_length + mouse_y > top
        && right >= mouse_x
        && mouse_width + mouse_x > left
        && bottom >= mouse_y;
}

// 0x4B51C0
bool mouse_click_in(int left, int top, int right, int bottom)
{
    if (!have_mouse) {
        return false;
    }

    return mouse_hoty + mouse_y >= top
        && mouse_hotx + mouse_x <= right
        && mouse_hotx + mouse_x >= left
        && mouse_hoty + mouse_y <= bottom;
}

// 0x4B522C
void mouse_get_rect(Rect* rect)
{
    if (rect == NULL) return;
    rect->ulx = mouse_x;
    rect->uly = mouse_y;
    rect->lrx = mouse_width + mouse_x - 1;
    rect->lry = mouse_length + mouse_y - 1;
}

// 0x4B5268
void mouse_get_position(int* x, int* y)
{
    if (x != NULL) *x = mouse_hotx + mouse_x;
    if (y != NULL) *y = mouse_hoty + mouse_y;
}

// 0x4B528C
void mouse_set_position(int x, int y)
{
    Rect previousRect;
    mouse_get_rect(&previousRect);

    const int previousX = mouse_x;
    const int previousY = mouse_y;

    if (x < -10000) x = -10000;
    if (x > 10000) x = 10000;
    if (y < -10000) y = -10000;
    if (y > 10000) y = 10000;
    mouse_x = x - mouse_hotx;
    mouse_y = y - mouse_hoty;
    mouse_clip();

    raw_x = mouse_x;
    raw_y = mouse_y;

    // Moving the cursor from outside the normal input path has to restore the
    // old cursor area and draw the cursor at its new position, or the sprite
    // stays behind while the engine acts on the new coordinates.
    if (have_mouse && !mouse_is_hidden
        && (mouse_x != previousX || mouse_y != previousY)) {
        win_refresh_all(&previousRect);
        mouse_show();
    }
}

// 0x4B52C0
static void mouse_clip()
{
    if (mouse_hotx + mouse_x < scr_size.ulx) {
        mouse_x = scr_size.ulx - mouse_hotx;
    } else if (mouse_hotx + mouse_x > scr_size.lrx) {
        mouse_x = scr_size.lrx - mouse_hotx;
    }

    if (mouse_hoty + mouse_y < scr_size.uly) {
        mouse_y = scr_size.uly - mouse_hoty;
    } else if (mouse_hoty + mouse_y > scr_size.lry) {
        mouse_y = scr_size.lry - mouse_hoty;
    }
}

// 0x4B5328
int mouse_get_buttons()
{
    return mouse_buttons;
}

// Drops a click the overlay queued while the game was not taking input, so it
// is not played as an action when the game next reads the mouse.
void mouse_ios_discard_clicks()
{
    mouse_ios_left_click_pending = false;
    mouse_ios_right_click_pending = false;
    mouse_ios_pending_tap_release = 0;
}

// 0x4B5330
bool mouse_hidden()
{
    return mouse_is_hidden;
}

// 0x4B5338
void mouse_get_hotspot(int* hotx, int* hoty)
{
    if (hotx != NULL) *hotx = mouse_hotx;
    if (hoty != NULL) *hoty = mouse_hoty;
}


// 0x4B534C
void mouse_set_hotspot(int hotx, int hoty)
{
    if (mouse_width > 0) {
        if (hotx < 0) hotx = 0;
        if (hotx >= mouse_width) hotx = mouse_width - 1;
    } else {
        hotx = 0;
    }
    if (mouse_length > 0) {
        if (hoty < 0) hoty = 0;
        if (hoty >= mouse_length) hoty = mouse_length - 1;
    } else {
        hoty = 0;
    }
    bool wasHidden = mouse_is_hidden;
    if (!wasHidden) {
        mouse_hide();
    }
    mouse_x += mouse_hotx - hotx;
    mouse_y += mouse_hoty - hoty;
    mouse_hotx = hotx;
    mouse_hoty = hoty;
    mouse_clip();
    if (!wasHidden) {
        mouse_show();
    }
}

bool mouse_query_exist()
{
    return have_mouse;
}

// 0x4B53E4
void mouse_get_raw_state(int* x, int* y, int* buttons)
{
    MouseData mouseData;
    if (!dxinput_get_mouse_state(&mouseData)) {
        mouseData.x = 0;
        mouseData.y = 0;
        mouseData.buttons[0] = (mouse_buttons & MOUSE_EVENT_LEFT_BUTTON_DOWN) != 0;
        mouseData.buttons[1] = (mouse_buttons & MOUSE_EVENT_RIGHT_BUTTON_DOWN) != 0;
    }

    raw_buttons = 0;
    long long nextRawX = (long long)raw_x + mouseData.x;
    long long nextRawY = (long long)raw_y + mouseData.y;
    if (nextRawX > 100000) nextRawX = 100000;
    if (nextRawX < -100000) nextRawX = -100000;
    if (nextRawY > 100000) nextRawY = 100000;
    if (nextRawY < -100000) nextRawY = -100000;
    raw_x = (int)nextRawX;
    raw_y = (int)nextRawY;

    if (mouseData.buttons[0] != 0) {
        raw_buttons |= MOUSE_EVENT_LEFT_BUTTON_DOWN;
    }

    if (mouseData.buttons[1] != 0) {
        raw_buttons |= MOUSE_EVENT_RIGHT_BUTTON_DOWN;
    }

    if (x != NULL) *x = raw_x;
    if (y != NULL) *y = raw_y;
    if (buttons != NULL) *buttons = raw_buttons;
}

// 0x4B54A4
void mouse_disable()
{
    mouse_disabled = true;
}

// 0x4B54B0
void mouse_enable()
{
    mouse_disabled = false;
}

// 0x4B54BC
bool mouse_is_disabled()
{
    return mouse_disabled;
}

// 0x4B54C4
void mouse_set_sensitivity(double value)
{
    if (isfinite(value) && value > 0 && value < 2.0) {
        mouse_sensitivity = value;
    }
}

// 0x4B54F4
double mouse_get_sensitivity()
{
    return mouse_sensitivity;
}

void mouse_ios_right_click()
{
    mouse_ios_right_click_pending = true;
}

void mouse_ios_left_click()
{
    mouse_ios_left_click_pending = true;
}

void mouse_set_ios_touch_sensitivity(double value)
{
    if (!isfinite(value)) return;
    if (value < 0.35) {
        value = 0.35;
    } else if (value > 2.5) {
        value = 2.5;
    }
    mouse_ios_touch_sensitivity = value;
}

// 0x4B54FC
unsigned int mouse_elapsed_time()
{
    if (mouse_idling) {
        if (have_mouse && !mouse_is_hidden && !mouse_disabled) {
            return elapsed_time(mouse_idle_start_time);
        }
        mouse_idling = false;
    }
    return 0;
}

// 0x4B553C
void mouse_reset_elapsed_time()
{
    if (mouse_idling) {
        mouse_idling = false;
    }
}

void mouseGetPositionInWindow(int win, int* x, int* y)
{
    if (x == NULL || y == NULL) return;
    mouse_get_position(x, y);
    Window* window = GNW_find(win);
    if (window != NULL) {
        *x -= window->rect.ulx;
        *y -= window->rect.uly;
    }
}

bool mouseHitTestInWindow(int win, int left, int top, int right, int bottom)
{
    Window* window = GNW_find(win);
    if (window != NULL) {
        left += window->rect.ulx;
        top += window->rect.uly;
        right += window->rect.ulx;
        bottom += window->rect.uly;
    }

    return mouse_click_in(left, top, right, bottom);
}

void mouseGetWheel(int* x, int* y)
{
    if (x != NULL) *x = gMouseWheelX;
    if (y != NULL) *y = gMouseWheelY;
}

void convertMouseWheelToArrowKey(int* keyCodePtr)
{
    if (keyCodePtr == NULL) return;
    if (*keyCodePtr == -1) {
        if ((mouse_get_buttons() & MOUSE_EVENT_WHEEL) != 0) {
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

} // namespace fallout

#include "input.h"

#include <SDL.h>

#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <vector>

#include "animation.h"
#include "audio_engine.h"
#include "color.h"
#include "critter.h"
#include "delay.h"
#include "dinput.h"
#include "draw.h"
#include "engine_glue.h"
#include "game_mouse.h"
#include "kb.h"
#include "memory.h"
#include "mouse.h"
#include "object.h"
#include "proto.h"
#include "svga.h"
#include "text_font.h"
#include "tile.h"
#include "touch.h"
#include "win32.h"

namespace fallout {

typedef struct InputEvent {
    // This is either logical key or input event id, which can be either
    // character code pressed or some other numbers used throughout the
    // game interface.
    int logicalKey;
    int mouseX;
    int mouseY;
} InputEvent;

typedef struct RepeatInfo {
    // Unsigned tick when the key was pressed down; `down` says whether it
    // is held. A signed tick broke repeat timing after ~24.8 days, and a
    // -1 sentinel cannot be told apart from a wrapped tick value.
    unsigned int tick;
    int repeatCount;
    bool down;
} RepeatInfo;

typedef struct TickerListNode {
    int flags;
    TickerProc* proc;
    struct TickerListNode* next;
} TickerListNode;

// Defined in the touch/mouse layers; declared here because touch.h/mouse.h
// are upstream headers this layer does not own.
void touch_reset_state();
void touch_flush_gestures();
void mouseIosResetInputState();
int iosScreenValue();
// Normal engine shutdown flag (main loop exits when non-zero; 2 ends the
// session). SDL_QUIT routes through it instead of exit().
extern int _game_user_wants_to_quit;

static int dequeueInputEvent();
static void screenshotBlitter(unsigned char* src, int src_pitch, int a3, int x, int y, int width, int height, int dest_x, int dest_y);
static void buildNormalizedQwertyKeys();
static void _GNW95_process_key(KeyboardData* data);
static void dispatchSdlEvent(SDL_Event* event);
static void glowNearbyItems();

// 0x51E23C
static int gKeyboardKeyRepeatRate = 80;

// 0x51E240
static int gKeyboardKeyRepeatDelay = 500;

// A map of SDL_SCANCODE_* constants normalized for QWERTY keyboard.
//
// 0x6ABC70
static int gNormalizedQwertyKeys[SDL_NUM_SCANCODES];

// Ring buffer of input events.
//
// Drop policy (deliberate): when the ring is full the newest event is
// dropped and queued events are preserved in order. Overwriting the oldest
// could silently discard an escape/quit-adjacent key already accepted;
// dropping the newest bounds a burst (including overlay-injected keys) to
// the first 40 events, and the drop count below makes the loss observable
// in a debugger. Key-repeat state does not live in this ring, so a dropped
// event cannot strand repeat; timestamps are cleared on focus loss,
// keyboard disable and queue reset.
//
// 0x6ABD70
static InputEvent gInputEventQueue[40];

// 0x6ABF50
static RepeatInfo _GNW95_key_time_stamps[SDL_NUM_SCANCODES];

// 0x6AC750
static int _input_mx;

// 0x6AC754
static int _input_my;

// 0x6AC760
static int gScreenshotKeyCode;

// 0x6AC764
static int _using_msec_timer;

// 0x6AC76C
static ScreenshotHandler* gScreenshotHandler;

// 0x6AC770
static int gInputEventQueueReadIndex;

// 0x6AC774
static unsigned char* gScreenshotBuffer;

// 0x6AC77C
static int gInputEventQueueWriteIndex;

// 0x6AC780
static bool gRunLoopDisabled;

// 0x6AC784
static TickerListNode* gTickerListHead;

// 0x6AC788
static unsigned int gTickerLastTimestamp;

// Glow state, file scope so start/stop and screen changes can reset it
// instead of leaking a forced palette entry/outlines into the next session.
static unsigned int gGlowLastTime = 0;
static bool gGlowPaletteForced = false;
static int gGlowPaletteSaved = 0;
static bool gGlowOutlinesActive = false;
static bool gScreenshotInProgress = false;
static bool gKeyboardWasDisabled = false;
static unsigned int gInputEventsDropped = 0;

static void freeTickerList()
{
    TickerListNode* curr = gTickerListHead;
    gTickerListHead = nullptr;
    while (curr != nullptr) {
        TickerListNode* next = curr->next;
        internal_free(curr);
        curr = next;
    }
}

// 0x4C8A70
int inputInit(int a1)
{
    // Same-process relaunch: no queue, key, touch, drag or glow state from
    // the previous session may survive into this one.
    gInputEventQueueWriteIndex = 0;
    gInputEventQueueReadIndex = -1;
    gInputEventsDropped = 0;
    _GNW95_clear_time_stamps();
    gKeyboardWasDisabled = false;
    gGlowLastTime = 0;
    gGlowPaletteForced = false;
    gGlowOutlinesActive = false;
    gScreenshotInProgress = false;
    gScreenshotBuffer = nullptr;
    freeTickerList();
    touch_reset_state();

    if (!directInputInit()) {
        return -1;
    }

    if (keyboardInit() == -1) {
        return -1;
    }

    if (mouseInit() == -1) {
        return -1;
    }

    if (_GNW95_input_init() == -1) {
        return -1;
    }

    buildNormalizedQwertyKeys();
    _GNW95_clear_time_stamps();
    mouseIosResetInputState();

    _using_msec_timer = a1;
    gInputEventQueueWriteIndex = 0;
    gInputEventQueueReadIndex = -1;
    _input_mx = -1;
    _input_my = -1;
    gRunLoopDisabled = false;
    gScreenshotHandler = screenshotHandlerDefaultImpl;
    gScreenshotKeyCode = KEY_ALT_C;

    return 0;
}

// 0x4C8B40
void inputExit()
{
    // Release held buttons/drag and forget fingers/keys before teardown, so
    // nothing is stranded for a relaunch in the same process.
    mouseIosResetInputState();
    _GNW95_clear_time_stamps();
    gInputEventQueueReadIndex = -1;
    gInputEventQueueWriteIndex = 0;
    gGlowPaletteForced = false;
    gGlowOutlinesActive = false;
    gScreenshotInProgress = false;
    gScreenshotBuffer = nullptr;
    gRunLoopDisabled = true;

    _GNW95_input_init();
    mouseFree();
    keyboardFree();
    directInputFree();

    freeTickerList();
}

// 0x4C8B78
int inputGetInput()
{
    int v3;

    _GNW95_process_message();

    if (!gProgramIsActive) {
        _GNW95_lost_focus();
    }

    if (!gProgramIsActive) {
        // Return promptly (bounded 10 ms poll so tight caller loops do not
        // spin) and let the lifecycle layer drive background save/shutdown.
        // A queued quit escape is still delivered.
        int queued = dequeueInputEvent();
        if (queued != -1) {
            return _GNW_check_menu_bars(queued);
        }
        SDL_Delay(10);
        return -1;
    }

    _process_bk();

    v3 = dequeueInputEvent();
    if (v3 == -1 && mouseGetEvent() & 0x33) {
        mouseGetPosition(&_input_mx, &_input_my);
        return -2;
    } else {
        return _GNW_check_menu_bars(v3);
    }

    return -1;
}

// 0x4C8BC8
void get_input_position(int* x, int* y)
{
    if (x == nullptr || y == nullptr) {
        return;
    }
    *x = _input_mx;
    *y = _input_my;
}

static bool glowWants(Object* object)
{
    if (object == nullptr || object == gDude || object->tile < 0) {
        return false;
    }

    // Never what the game is hiding: map script holders, spatial triggers,
    // undetected traps and mines, and every object flagged invisible.
    if ((object->flags & OBJECT_HIDDEN) != 0) {
        return false;
    }

    // An outline the game set is left alone: a combat outline says the critter
    // is in the fight. The glow's own white outline is not a game outline, so
    // it is allowed - rejecting it made the glow add and remove the same outline
    // every refresh, which looked like a flicker.
    const int existingOutline = object->outline & OUTLINE_TYPE_MASK;
    if (existingOutline != 0 && existingOutline != OUTLINE_TYPE_ITEM) {
        return false;
    }

    switch (FID_TYPE(object->fid)) {
    case OBJ_TYPE_ITEM:
        // Loose items on the ground and containers, which the game itself
        // offers when the pointer is over them.
        return true;
    case OBJ_TYPE_CRITTER:
        return critterIsDead(object);
    case OBJ_TYPE_SCENERY:
        // Every piece of scenery the game itself offers a use action on: doors,
        // levers and switches, stairs, elevators and ladder hatches.
        return _obj_action_can_use(object);
    default:
        return false;
    }
}

#define GLOW_ITEM_MAX 6
#define GLOW_ITEM_PERIOD 120

static const int gGlowTypes[] = { OBJ_TYPE_ITEM, OBJ_TYPE_CRITTER, OBJ_TYPE_SCENERY };

// Restore the palette entry the glow forced, if it still holds our value.
// If the palette was reloaded underneath us the entry is the new palette's
// own value and is left alone (and re-saved on the next glow pass).
static void glowRestorePalette()
{
    if (gGlowPaletteForced
        && _colorTable[30632] == _colorTable[32767]) {
        _colorTable[30632] = gGlowPaletteSaved;
    }
    gGlowPaletteForced = false;
}

// Clear glow outlines, keeping the hovered object's. An object whose
// outline was forced (corpse/container) may refuse objectClearOutline; its
// prior outline was none, so restoring none directly is the undo.
static void glowClearOutlines(Object* hovered)
{
    if (gDude == nullptr) {
        gGlowOutlinesActive = false;
        return;
    }

    for (int typeIndex = 0; typeIndex < 3; typeIndex++) {
        Object** objects = nullptr;
        int objectsCount = objectListCreate(-1, gDude->elevation, gGlowTypes[typeIndex], &objects);
        if (objectsCount < 0) {
            objectsCount = 0;
        }

        for (int index = 0; index < objectsCount; index++) {
            Object* object = objects != nullptr ? objects[index] : nullptr;
            if (object == nullptr || object == hovered
                || (object->outline & OUTLINE_TYPE_ITEM) == 0) {
                continue;
            }

            Rect rect;
            if (objectClearOutline(object, &rect) == 0) {
                tileWindowRefreshRect(&rect, object->elevation);
            } else if ((object->outline & OUTLINE_TYPE_MASK) == OUTLINE_TYPE_ITEM) {
                object->outline &= ~OUTLINE_TYPE_MASK;
                Rect forcedRect;
                objectGetRect(object, &forcedRect);
                tileWindowRefreshRect(&forcedRect, object->elevation);
            }
        }

        // Free even an empty list: whether objectListCreate allocates for
        // zero objects is its own contract, and skipping the free leaked
        // whenever it did.
        if (objects != nullptr) {
            objectListFree(objects);
        }
    }

    gGlowOutlinesActive = false;
}

static void glowNearbyItems()
{
    // Glow belongs to the game view only. On any other screen (menu,
    // dialogue, movie, inventory) it used to keep pathfinding, forcing
    // outlines and mutating the palette; now it clears and restores.
    if (gDude == nullptr || !gameMouseObjectsIsVisible()
        || iosScreenValue() != 0) {
        if (gGlowOutlinesActive) {
            glowClearOutlines(gDude != nullptr
                ? gmouse_get_outlined_object() : nullptr);
        }
        glowRestorePalette();
        return;
    }

    unsigned int now = SDL_GetTicks();
    if (now - gGlowLastTime < GLOW_ITEM_PERIOD) {
        return;
    }
    gGlowLastTime = now;

    // Save the palette entry before forcing it to white, unless it already
    // holds our forced value. A palette reload changes the entry, which is
    // how a stale save is detected and refreshed.
    if (!gGlowPaletteForced
        || _colorTable[30632] != _colorTable[32767]) {
        gGlowPaletteSaved = _colorTable[30632];
        gGlowPaletteForced = true;
    }
    _colorTable[30632] = _colorTable[32767];

    Object* hovered = gmouse_get_outlined_object();

    Object* wanted[GLOW_ITEM_MAX];
    int wantedDistance[GLOW_ITEM_MAX];
    int wantedCount = 0;

    // How far the glow reaches, in hexes, from the launcher's settings. Zero
    // collects nothing, and the pass below still clears what is lit already.
    const int radius = fallout_engine_glow_distance();

    for (int typeIndex = 0; radius > 0 && typeIndex < 3; typeIndex++) {
        Object** objects = nullptr;
        int objectsCount = objectListCreate(-1, gDude->elevation, gGlowTypes[typeIndex], &objects);
        if (objectsCount < 0 || objects == nullptr) {
            objectsCount = 0;
        }

        for (int index = 0; index < objectsCount; index++) {
            Object* object = objects[index];
            if (object == nullptr || object == hovered || !glowWants(object)) {
                continue;
            }

            int distance = objectGetDistanceBetween(object, gDude);
            if (distance < 0 || distance > radius) {
                continue;
            }

            // Not through a wall: the game's own sight blocking, from the
            // player's tile to the object's.
            if (pathfinderFindPath(gDude, gDude->tile, object->tile, nullptr, 0, _obj_sight_blocking_at) == 0) {
                continue;
            }
            if (wantedCount == GLOW_ITEM_MAX && distance >= wantedDistance[GLOW_ITEM_MAX - 1]) {
                continue;
            }

            int slot = wantedCount < GLOW_ITEM_MAX ? wantedCount : GLOW_ITEM_MAX - 1;
            while (slot > 0 && wantedDistance[slot - 1] > distance) {
                wanted[slot] = wanted[slot - 1];
                wantedDistance[slot] = wantedDistance[slot - 1];
                slot--;
            }
            wanted[slot] = object;
            wantedDistance[slot] = distance;
            if (wantedCount < GLOW_ITEM_MAX) {
                wantedCount++;
            }
        }

        if (objects != nullptr) {
            objectListFree(objects);
        }
    }

    if (radius <= 0) {
        glowClearOutlines(hovered);
        glowRestorePalette();
        return;
    }

    // Clear outlines the glow no longer wants, keeping the wanted set.
    for (int typeIndex = 0; typeIndex < 3; typeIndex++) {
        Object** objects = nullptr;
        int objectsCount = objectListCreate(-1, gDude->elevation, gGlowTypes[typeIndex], &objects);
        if (objectsCount < 0 || objects == nullptr) {
            objectsCount = 0;
        }

        for (int index = 0; index < objectsCount; index++) {
            Object* object = objects[index];
            if (object == nullptr || object == hovered
                || (object->outline & OUTLINE_TYPE_ITEM) == 0) {
                continue;
            }

            bool keep = false;
            for (int other = 0; other < wantedCount; other++) {
                if (wanted[other] == object) {
                    keep = true;
                    break;
                }
            }
            if (keep) {
                continue;
            }

            Rect rect;
            if (objectClearOutline(object, &rect) == 0) {
                tileWindowRefreshRect(&rect, object->elevation);
            } else if ((object->outline & OUTLINE_TYPE_MASK) == OUTLINE_TYPE_ITEM) {
                object->outline &= ~OUTLINE_TYPE_MASK;
                Rect forcedRect;
                objectGetRect(object, &forcedRect);
                tileWindowRefreshRect(&forcedRect, object->elevation);
            }
        }

        if (objects != nullptr) {
            objectListFree(objects);
        }
    }

    for (int index = 0; index < wantedCount; index++) {
        Object* object = wanted[index];
        // Refresh the candidates that carry the glow's outline: it is not a
        // game outline, so it is deliberately allowed through the whitelist.
        if ((object->outline & OUTLINE_TYPE_MASK) != 0) {
            continue;
        }

        Rect rect;
        if (objectSetOutline(object, OUTLINE_TYPE_ITEM, &rect) == 0) {
            tileWindowRefreshRect(&rect, object->elevation);
            continue;
        }

        // An object the game overrides for its own reasons is left alone, but a
        // corpse or a container merely inherits OBJECT_NO_HIGHLIGHT from its
        // prototype and would otherwise never glow. Only that default is
        // overruled, and only for a visible one that has no outline of its own.
        if ((object->flags & OBJECT_HIDDEN) != 0) {
            continue;
        }

        bool forces;
        switch (FID_TYPE(object->fid)) {
        case OBJ_TYPE_CRITTER:
            forces = critterIsDead(object);
            break;
        case OBJ_TYPE_ITEM: {
            Proto* proto;
            forces = protoGetProto(object->pid, &proto) == 0
                && proto != nullptr
                && proto->item.type == ITEM_TYPE_CONTAINER;
            break;
        }
        default:
            forces = false;
            break;
        }
        if (!forces) {
            continue;
        }

        object->outline = (object->outline & ~OUTLINE_TYPE_MASK) | OUTLINE_TYPE_ITEM;

        Rect forcedRect;
        objectGetRect(object, &forcedRect);
        tileWindowRefreshRect(&forcedRect, object->elevation);
    }

    gGlowOutlinesActive = wantedCount > 0;
}

// 0x4C8BDC
void _process_bk()
{
    int v1;

    if (!gProgramIsActive) {
        return;
    }

    tickersExecute();

    _mouse_info();

    glowNearbyItems();

    v1 = _win_check_all_buttons();
    if (v1 != -1) {
        enqueueInputEvent(v1);
        return;
    }

    v1 = _kb_getch();
    if (v1 != -1) {
        enqueueInputEvent(v1);
        return;
    }
}

// 0x4C8C04
void enqueueInputEvent(int a1)
{
    if (a1 == -1) {
        return;
    }

    if (a1 == gScreenshotKeyCode) {
        takeScreenshot();
        return;
    }

    // Recover from any stale index state rather than indexing out of range.
    if (gInputEventQueueWriteIndex < 0 || gInputEventQueueWriteIndex >= 40
        || gInputEventQueueReadIndex < -1 || gInputEventQueueReadIndex >= 40) {
        gInputEventQueueWriteIndex = 0;
        gInputEventQueueReadIndex = -1;
    }

    if (gInputEventQueueWriteIndex == gInputEventQueueReadIndex) {
        gInputEventsDropped++;
        return;
    }

    InputEvent* inputEvent = &(gInputEventQueue[gInputEventQueueWriteIndex]);
    inputEvent->logicalKey = a1;

    mouseGetPosition(&(inputEvent->mouseX), &(inputEvent->mouseY));

    gInputEventQueueWriteIndex++;
    if (gInputEventQueueWriteIndex == 40) {
        gInputEventQueueWriteIndex = 0;
    }

    if (gInputEventQueueReadIndex == -1) {
        gInputEventQueueReadIndex = 0;
    }
}

// 0x4C8C9C
static int dequeueInputEvent()
{
    if (gInputEventQueueReadIndex == -1) {
        return -1;
    }
    if (gInputEventQueueReadIndex < 0 || gInputEventQueueReadIndex >= 40
        || gInputEventQueueWriteIndex < 0 || gInputEventQueueWriteIndex >= 40) {
        gInputEventQueueReadIndex = -1;
        gInputEventQueueWriteIndex = 0;
        return -1;
    }

    InputEvent* inputEvent = &(gInputEventQueue[gInputEventQueueReadIndex]);
    int eventCode = inputEvent->logicalKey;
    _input_mx = inputEvent->mouseX;
    _input_my = inputEvent->mouseY;

    gInputEventQueueReadIndex++;

    if (gInputEventQueueReadIndex == 40) {
        gInputEventQueueReadIndex = 0;
    }

    if (gInputEventQueueReadIndex == gInputEventQueueWriteIndex) {
        gInputEventQueueReadIndex = -1;
        gInputEventQueueWriteIndex = 0;
    }

    return eventCode;
}

// 0x4C8D04
void inputEventQueueReset()
{
    gInputEventQueueReadIndex = -1;
    gInputEventQueueWriteIndex = 0;
    _GNW95_clear_time_stamps();

    // Flush only queued key/text events. Finger, mouse, focus, window and
    // quit events are dispatched, not discarded: draining everything used
    // to lose finger-up (stranded touch/drag), key-up (stuck repeat),
    // focus-gained (lost-focus wait) and SDL_QUIT (swallowed shutdown).
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_KEYDOWN:
        case SDL_KEYUP:
        case SDL_TEXTINPUT:
        case SDL_TEXTEDITING:
            break;
        default:
            dispatchSdlEvent(&e);
            break;
        }
    }

    // Whatever the dispatched events set up, the reset point itself is a
    // clean slate: no held keys, fingers, drag or queued overlay clicks
    // carry past it. A dispatched quit/focus state is preserved in its
    // flag (mouseIosResetInputState does not touch either).
    _GNW95_clear_time_stamps();
    mouseIosResetInputState();
}

// 0x4C8D1C
void tickersExecute()
{
    if (gRunLoopDisabled) {
        return;
    }

    // A ticker proc that pumps input must not re-enter and run the list a
    // second time underneath itself.
    static bool executing = false;
    if (executing) {
        return;
    }
    executing = true;

    gTickerLastTimestamp = SDL_GetTicks();

    // Sweep removed tickers first, then snapshot the survivors. A proc may
    // add tickers (prepended; they run next pass) or remove tickers (flagged;
    // skipped below and swept next pass) during iteration, so neither the
    // list links nor a saved predecessor pointer can be trusted mid-pass.
    TickerListNode** link = &(gTickerListHead);
    while (*link != nullptr) {
        TickerListNode* curr = *link;
        if ((curr->flags & 1) != 0) {
            *link = curr->next;
            internal_free(curr);
        } else {
            link = &(curr->next);
        }
    }

    std::vector<TickerListNode*> snapshot;
    for (TickerListNode* curr = gTickerListHead; curr != nullptr; curr = curr->next) {
        snapshot.push_back(curr);
    }

    for (size_t index = 0; index < snapshot.size(); index++) {
        TickerListNode* node = snapshot[index];

        // The node may have been flagged for removal by an earlier proc.
        // It cannot have been freed: only this function and inputExit free
        // nodes, and re-entry/exit during a proc is outside the contract.
        bool stillLinked = false;
        for (TickerListNode* curr = gTickerListHead; curr != nullptr; curr = curr->next) {
            if (curr == node) {
                stillLinked = true;
                break;
            }
        }
        if (!stillLinked || (node->flags & 1) != 0 || node->proc == nullptr) {
            continue;
        }

        node->proc();

        if (gRunLoopDisabled) {
            break;
        }
    }

    executing = false;
}

// 0x4C8D74
void tickersAdd(TickerProc* proc)
{
    if (proc == nullptr) {
        return;
    }

    TickerListNode* curr = gTickerListHead;
    while (curr != nullptr) {
        if (curr->proc == proc) {
            if ((curr->flags & 0x01) != 0) {
                curr->flags &= ~0x01;
                return;
            }
        }
        curr = curr->next;
    }

    curr = (TickerListNode*)internal_malloc(sizeof(*curr));
    if (curr == nullptr) {
        return;
    }
    curr->flags = 0;
    curr->proc = proc;
    curr->next = gTickerListHead;
    gTickerListHead = curr;
}

// 0x4C8DC4
void tickersRemove(TickerProc* proc)
{
    if (proc == nullptr) {
        return;
    }

    TickerListNode* curr = gTickerListHead;
    while (curr != nullptr) {
        if (curr->proc == proc) {
            curr->flags |= 0x01;
            return;
        }
        curr = curr->next;
    }
}

// 0x4C8DE4
void tickersEnable()
{
    gRunLoopDisabled = false;
}

// 0x4C8DF0
void tickersDisable()
{
    gRunLoopDisabled = true;
}

// 0x4C8F4C
void takeScreenshot()
{
    // The buffer and blit pointers are globals: a screenshot triggered from
    // inside the refresh of another must not swap them underneath it.
    if (gScreenshotInProgress || gScreenshotHandler == nullptr) {
        return;
    }

    const long long widthValue = (long long)_scr_size.right - _scr_size.left + 1;
    const long long heightValue = (long long)_scr_size.bottom - _scr_size.top + 1;
    if (widthValue <= 0 || heightValue <= 0
        || widthValue > 16384 || heightValue > 16384) {
        return;
    }
    const int width = (int)widthValue;
    const int height = (int)heightValue;
    const size_t bufferSize = (size_t)width * (size_t)height;
    if (bufferSize > (size_t)64 * 1024 * 1024) {
        return;
    }

    gScreenshotInProgress = true;
    gScreenshotBuffer = (unsigned char*)internal_malloc(bufferSize);
    if (gScreenshotBuffer == nullptr) {
        gScreenshotInProgress = false;
        return;
    }
    memset(gScreenshotBuffer, 0, bufferSize);

    WINDOWDRAWINGPROC v0 = _scr_blit;
    _scr_blit = screenshotBlitter;

    WINDOWDRAWINGPROC v2 = _mouse_blit;
    _mouse_blit = screenshotBlitter;

    WindowDrawingProc2* v1 = _mouse_blit_trans;
    _mouse_blit_trans = nullptr;

    windowRefreshAll(&_scr_size);

    _mouse_blit_trans = v1;
    _mouse_blit = v2;
    _scr_blit = v0;

    unsigned char* palette = _getSystemPalette();
    if (palette != nullptr) {
        gScreenshotHandler(width, height, gScreenshotBuffer, palette);
    }
    internal_free(gScreenshotBuffer);
    gScreenshotBuffer = nullptr;
    gScreenshotInProgress = false;
}

// 0x4C8FF0
static void screenshotBlitter(unsigned char* src, int srcPitch, int a3, int srcX, int srcY, int width, int height, int destX, int destY)
{
    (void)a3;

    if (src == nullptr || gScreenshotBuffer == nullptr || srcPitch <= 0
        || width <= 0 || height <= 0) {
        return;
    }

    const long long destWidthValue = (long long)_scr_size.right - _scr_size.left + 1;
    const long long destHeightValue = (long long)_scr_size.bottom - _scr_size.top + 1;
    if (destWidthValue <= 0 || destHeightValue <= 0
        || destWidthValue > 16384 || destHeightValue > 16384) {
        return;
    }
    const int destWidth = (int)destWidthValue;
    const int destHeight = (int)destHeightValue;

    // Clip the source and destination rects together: a blit partially
    // off-screen used to write outside the screenshot buffer.
    if (srcX < 0) {
        width += srcX;
        destX -= srcX;
        srcX = 0;
    }
    if (srcY < 0) {
        height += srcY;
        destY -= srcY;
        srcY = 0;
    }
    if (destX < 0) {
        width += destX;
        srcX -= destX;
        destX = 0;
    }
    if (destY < 0) {
        height += destY;
        srcY -= destY;
        destY = 0;
    }
    if (width <= 0 || height <= 0 || destX >= destWidth || destY >= destHeight) {
        return;
    }
    if (width > destWidth - destX) {
        width = destWidth - destX;
    }
    if (height > destHeight - destY) {
        height = destHeight - destY;
    }
    if (srcX >= srcPitch) {
        return;
    }
    if (width > srcPitch - srcX) {
        width = srcPitch - srcX;
    }
    if (width <= 0 || height <= 0) {
        return;
    }

    blitBufferToBuffer(src + (size_t)srcPitch * srcY + srcX, width, height,
        srcPitch, gScreenshotBuffer + (size_t)destWidth * destY + destX,
        destWidth);
}

static bool screenshotWrite(FILE* stream, const void* data, size_t size)
{
    return size == 0 || fwrite(data, 1, size, stream) == size;
}

// 0x4C9048
int screenshotHandlerDefaultImpl(int width, int height, unsigned char* data, unsigned char* palette)
{
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384
        || data == nullptr || palette == nullptr) {
        return -1;
    }
    const size_t pixelCount = (size_t)width * (size_t)height;
    if (pixelCount > (size_t)64 * 1024 * 1024
        || pixelCount + 14 + 40 + 1024 > 0xFFFFFFFFu) {
        return -1;
    }

    char fileName[16];
    FILE* stream = nullptr;
    int index;

    for (index = 0; index < 100000; index++) {
        snprintf(fileName, sizeof(fileName), "scr%.5d.bmp", index);

        stream = compat_fopen(fileName, "rb");
        if (stream == nullptr) {
            break;
        }

        fclose(stream);
        stream = nullptr;
    }

    if (index == 100000) {
        return -1;
    }

    stream = compat_fopen(fileName, "wb");
    if (stream == nullptr) {
        return -1;
    }

    bool ok = true;
    unsigned int intValue;
    unsigned short shortValue;

    // bfType
    shortValue = 0x4D42;
    ok = screenshotWrite(stream, &shortValue, sizeof(shortValue)) && ok;

    // bfSize
    // 14 - sizeof(BITMAPFILEHEADER)
    // 40 - sizeof(BITMAPINFOHEADER)
    // 1024 - sizeof(RGBQUAD) * 256
    intValue = (unsigned int)(pixelCount + 14 + 40 + 1024);
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // bfReserved1
    shortValue = 0;
    ok = screenshotWrite(stream, &shortValue, sizeof(shortValue)) && ok;

    // bfReserved2
    shortValue = 0;
    ok = screenshotWrite(stream, &shortValue, sizeof(shortValue)) && ok;

    // bfOffBits
    intValue = 14 + 40 + 1024;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // biSize
    intValue = 40;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // biWidth
    intValue = (unsigned int)width;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // biHeight
    intValue = (unsigned int)height;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // biPlanes
    shortValue = 1;
    ok = screenshotWrite(stream, &shortValue, sizeof(shortValue)) && ok;

    // biBitCount
    shortValue = 8;
    ok = screenshotWrite(stream, &shortValue, sizeof(shortValue)) && ok;

    // biCompression
    intValue = 0;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // biSizeImage
    intValue = 0;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // biXPelsPerMeter
    intValue = 0;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // biYPelsPerMeter
    intValue = 0;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // biClrUsed
    intValue = 0;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    // biClrImportant
    intValue = 0;
    ok = screenshotWrite(stream, &intValue, sizeof(intValue)) && ok;

    for (int paletteIndex = 0; ok && paletteIndex < 256; paletteIndex++) {
        unsigned char rgbReserved = 0;
        unsigned char rgbRed = palette[paletteIndex * 3] << 2;
        unsigned char rgbGreen = palette[paletteIndex * 3 + 1] << 2;
        unsigned char rgbBlue = palette[paletteIndex * 3 + 2] << 2;

        ok = screenshotWrite(stream, &rgbBlue, sizeof(rgbBlue)) && ok;
        ok = screenshotWrite(stream, &rgbGreen, sizeof(rgbGreen)) && ok;
        ok = screenshotWrite(stream, &rgbRed, sizeof(rgbRed)) && ok;
        ok = screenshotWrite(stream, &rgbReserved, sizeof(rgbReserved)) && ok;
    }

    for (int y = height - 1; ok && y >= 0; y--) {
        unsigned char* dataPtr = data + (size_t)y * width;
        ok = screenshotWrite(stream, dataPtr, (size_t)width) && ok;
    }

    if (fflush(stream) != 0) {
        ok = false;
    }
    if (fclose(stream) != 0) {
        ok = false;
    }

    return ok ? 0 : -1;
}

// 0x4C9358
void screenshotHandlerConfigure(int keyCode, ScreenshotHandler* handler)
{
    gScreenshotKeyCode = keyCode;

    if (handler == nullptr) {
        handler = screenshotHandlerDefaultImpl;
    }

    gScreenshotHandler = handler;
}

// 0x4C9370
unsigned int getTicks()
{
    return SDL_GetTicks();
}

// 0x4C937C
void inputPauseForTocks(unsigned int delay)
{
    // NOTE: Uninline.
    unsigned int start = getTicks();
    unsigned int end = getTicks();

    // NOTE: Uninline.
    unsigned int diff = getTicksBetween(end, start);
    while (diff < delay) {
        _process_bk();

        end = getTicks();

        // NOTE: Uninline.
        diff = getTicksBetween(end, start);
    }
}

// 0x4C93B8
void inputBlockForTocks(unsigned int ms)
{
    delay_ms(ms);
}

// 0x4C93E0
unsigned int getTicksSince(unsigned int start)
{
    unsigned int end = SDL_GetTicks();

    // NOTE: Uninline.
    return getTicksBetween(end, start);
}

// 0x4C9400
unsigned int getTicksBetween(unsigned int end, unsigned int start)
{
    // Unsigned subtraction is wrap-correct for intervals under ~49.7 days;
    // returning INT_MAX when the tick counter wrapped made every elapsed
    // check fire at once.
    return end - start;
}

// 0x4C9410
unsigned int _get_bk_time()
{
    return gTickerLastTimestamp;
}

// 0x4C9490
static void buildNormalizedQwertyKeys()
{
    int* keys = gNormalizedQwertyKeys;
    int k;

    // Unmapped scancodes are ignored (-1), not whatever a previous layout
    // or session left in the table.
    for (int index = 0; index < SDL_NUM_SCANCODES; index++) {
        keys[index] = -1;
    }

    keys[SDL_SCANCODE_ESCAPE] = SDL_SCANCODE_ESCAPE;
    keys[SDL_SCANCODE_1] = SDL_SCANCODE_1;
    keys[SDL_SCANCODE_2] = SDL_SCANCODE_2;
    keys[SDL_SCANCODE_3] = SDL_SCANCODE_3;
    keys[SDL_SCANCODE_4] = SDL_SCANCODE_4;
    keys[SDL_SCANCODE_5] = SDL_SCANCODE_5;
    keys[SDL_SCANCODE_6] = SDL_SCANCODE_6;
    keys[SDL_SCANCODE_7] = SDL_SCANCODE_7;
    keys[SDL_SCANCODE_8] = SDL_SCANCODE_8;
    keys[SDL_SCANCODE_9] = SDL_SCANCODE_9;
    keys[SDL_SCANCODE_0] = SDL_SCANCODE_0;

    switch (gKeyboardLayout) {
    case 0:
        k = SDL_SCANCODE_MINUS;
        break;
    case 1:
        k = SDL_SCANCODE_6;
        break;
    default:
        k = SDL_SCANCODE_SLASH;
        break;
    }
    keys[SDL_SCANCODE_MINUS] = k;

    switch (gKeyboardLayout) {
    case 1:
        k = SDL_SCANCODE_0;
        break;
    default:
        k = SDL_SCANCODE_EQUALS;
        break;
    }
    keys[SDL_SCANCODE_EQUALS] = k;

    keys[SDL_SCANCODE_BACKSPACE] = SDL_SCANCODE_BACKSPACE;
    keys[SDL_SCANCODE_TAB] = SDL_SCANCODE_TAB;

    switch (gKeyboardLayout) {
    case 1:
        k = SDL_SCANCODE_A;
        break;
    default:
        k = SDL_SCANCODE_Q;
        break;
    }
    keys[SDL_SCANCODE_Q] = k;

    switch (gKeyboardLayout) {
    case 1:
        k = SDL_SCANCODE_Z;
        break;
    default:
        k = SDL_SCANCODE_W;
        break;
    }
    keys[SDL_SCANCODE_W] = k;

    keys[SDL_SCANCODE_E] = SDL_SCANCODE_E;
    keys[SDL_SCANCODE_R] = SDL_SCANCODE_R;
    keys[SDL_SCANCODE_T] = SDL_SCANCODE_T;

    switch (gKeyboardLayout) {
    case 0:
    case 1:
    case 3:
    case 4:
        k = SDL_SCANCODE_Y;
        break;
    default:
        k = SDL_SCANCODE_Z;
        break;
    }
    keys[SDL_SCANCODE_Y] = k;

    keys[SDL_SCANCODE_U] = SDL_SCANCODE_U;
    keys[SDL_SCANCODE_I] = SDL_SCANCODE_I;
    keys[SDL_SCANCODE_O] = SDL_SCANCODE_O;
    keys[SDL_SCANCODE_P] = SDL_SCANCODE_P;

    switch (gKeyboardLayout) {
    case 0:
    case 3:
    case 4:
        k = SDL_SCANCODE_LEFTBRACKET;
        break;
    case 1:
        k = SDL_SCANCODE_5;
        break;
    default:
        k = SDL_SCANCODE_8;
        break;
    }
    keys[SDL_SCANCODE_LEFTBRACKET] = k;

    switch (gKeyboardLayout) {
    case 0:
    case 3:
    case 4:
        k = SDL_SCANCODE_RIGHTBRACKET;
        break;
    case 1:
        k = SDL_SCANCODE_MINUS;
        break;
    default:
        k = SDL_SCANCODE_9;
        break;
    }
    keys[SDL_SCANCODE_RIGHTBRACKET] = k;

    keys[SDL_SCANCODE_RETURN] = SDL_SCANCODE_RETURN;
    keys[SDL_SCANCODE_LCTRL] = SDL_SCANCODE_LCTRL;

    switch (gKeyboardLayout) {
    case 1:
        k = SDL_SCANCODE_Q;
        break;
    default:
        k = SDL_SCANCODE_A;
        break;
    }
    keys[SDL_SCANCODE_A] = k;

    keys[SDL_SCANCODE_S] = SDL_SCANCODE_S;
    keys[SDL_SCANCODE_D] = SDL_SCANCODE_D;
    keys[SDL_SCANCODE_F] = SDL_SCANCODE_F;
    keys[SDL_SCANCODE_G] = SDL_SCANCODE_G;
    keys[SDL_SCANCODE_H] = SDL_SCANCODE_H;
    keys[SDL_SCANCODE_J] = SDL_SCANCODE_J;
    keys[SDL_SCANCODE_K] = SDL_SCANCODE_K;
    keys[SDL_SCANCODE_L] = SDL_SCANCODE_L;

    switch (gKeyboardLayout) {
    case 0:
        k = SDL_SCANCODE_SEMICOLON;
        break;
    default:
        k = SDL_SCANCODE_COMMA;
        break;
    }
    keys[SDL_SCANCODE_SEMICOLON] = k;

    switch (gKeyboardLayout) {
    case 0:
        k = SDL_SCANCODE_APOSTROPHE;
        break;
    case 1:
        k = SDL_SCANCODE_4;
        break;
    default:
        k = SDL_SCANCODE_MINUS;
        break;
    }
    keys[SDL_SCANCODE_APOSTROPHE] = k;

    switch (gKeyboardLayout) {
    case 0:
        k = SDL_SCANCODE_GRAVE;
        break;
    case 1:
        k = SDL_SCANCODE_2;
        break;
    case 3:
    case 4:
        k = 0;
        break;
    default:
        k = SDL_SCANCODE_RIGHTBRACKET;
        break;
    }
    keys[SDL_SCANCODE_GRAVE] = k;

    keys[SDL_SCANCODE_LSHIFT] = SDL_SCANCODE_LSHIFT;

    switch (gKeyboardLayout) {
    case 0:
        k = SDL_SCANCODE_BACKSLASH;
        break;
    case 1:
        k = SDL_SCANCODE_8;
        break;
    case 3:
    case 4:
        k = SDL_SCANCODE_GRAVE;
        break;
    default:
        k = SDL_SCANCODE_Y;
        break;
    }
    keys[SDL_SCANCODE_BACKSLASH] = k;

    switch (gKeyboardLayout) {
    case 0:
    case 3:
    case 4:
        k = SDL_SCANCODE_Z;
        break;
    case 1:
        k = SDL_SCANCODE_W;
        break;
    default:
        k = SDL_SCANCODE_Y;
        break;
    }
    keys[SDL_SCANCODE_Z] = k;

    keys[SDL_SCANCODE_X] = SDL_SCANCODE_X;
    keys[SDL_SCANCODE_C] = SDL_SCANCODE_C;
    keys[SDL_SCANCODE_V] = SDL_SCANCODE_V;
    keys[SDL_SCANCODE_B] = SDL_SCANCODE_B;
    keys[SDL_SCANCODE_N] = SDL_SCANCODE_N;

    switch (gKeyboardLayout) {
    case 1:
        k = SDL_SCANCODE_SEMICOLON;
        break;
    default:
        k = SDL_SCANCODE_M;
        break;
    }
    keys[SDL_SCANCODE_M] = k;

    switch (gKeyboardLayout) {
    case 1:
        k = SDL_SCANCODE_M;
        break;
    default:
        k = SDL_SCANCODE_COMMA;
        break;
    }
    keys[SDL_SCANCODE_COMMA] = k;

    switch (gKeyboardLayout) {
    case 1:
        k = SDL_SCANCODE_COMMA;
        break;
    default:
        k = SDL_SCANCODE_PERIOD;
        break;
    }
    keys[SDL_SCANCODE_PERIOD] = k;

    switch (gKeyboardLayout) {
    case 0:
        k = SDL_SCANCODE_SLASH;
        break;
    case 1:
        k = SDL_SCANCODE_PERIOD;
        break;
    default:
        k = SDL_SCANCODE_7;
        break;
    }
    keys[SDL_SCANCODE_SLASH] = k;

    keys[SDL_SCANCODE_RSHIFT] = SDL_SCANCODE_RSHIFT;
    keys[SDL_SCANCODE_KP_MULTIPLY] = SDL_SCANCODE_KP_MULTIPLY;
    keys[SDL_SCANCODE_SPACE] = SDL_SCANCODE_SPACE;
    keys[SDL_SCANCODE_LALT] = SDL_SCANCODE_LALT;
    keys[SDL_SCANCODE_CAPSLOCK] = SDL_SCANCODE_CAPSLOCK;
    keys[SDL_SCANCODE_F1] = SDL_SCANCODE_F1;
    keys[SDL_SCANCODE_F2] = SDL_SCANCODE_F2;
    keys[SDL_SCANCODE_F3] = SDL_SCANCODE_F3;
    keys[SDL_SCANCODE_F4] = SDL_SCANCODE_F4;
    keys[SDL_SCANCODE_F5] = SDL_SCANCODE_F5;
    keys[SDL_SCANCODE_F6] = SDL_SCANCODE_F6;
    keys[SDL_SCANCODE_F7] = SDL_SCANCODE_F7;
    keys[SDL_SCANCODE_F8] = SDL_SCANCODE_F8;
    keys[SDL_SCANCODE_F9] = SDL_SCANCODE_F9;
    keys[SDL_SCANCODE_F10] = SDL_SCANCODE_F10;
    keys[SDL_SCANCODE_NUMLOCKCLEAR] = SDL_SCANCODE_NUMLOCKCLEAR;
    keys[SDL_SCANCODE_SCROLLLOCK] = SDL_SCANCODE_SCROLLLOCK;
    keys[SDL_SCANCODE_KP_7] = SDL_SCANCODE_KP_7;
    keys[SDL_SCANCODE_KP_9] = SDL_SCANCODE_KP_9;
    keys[SDL_SCANCODE_KP_8] = SDL_SCANCODE_KP_8;
    keys[SDL_SCANCODE_KP_MINUS] = SDL_SCANCODE_KP_MINUS;
    keys[SDL_SCANCODE_KP_4] = SDL_SCANCODE_KP_4;
    keys[SDL_SCANCODE_KP_5] = SDL_SCANCODE_KP_5;
    keys[SDL_SCANCODE_KP_6] = SDL_SCANCODE_KP_6;
    keys[SDL_SCANCODE_KP_PLUS] = SDL_SCANCODE_KP_PLUS;
    keys[SDL_SCANCODE_KP_1] = SDL_SCANCODE_KP_1;
    keys[SDL_SCANCODE_KP_2] = SDL_SCANCODE_KP_2;
    keys[SDL_SCANCODE_KP_3] = SDL_SCANCODE_KP_3;
    keys[SDL_SCANCODE_KP_0] = SDL_SCANCODE_KP_0;
    keys[SDL_SCANCODE_KP_DECIMAL] = SDL_SCANCODE_KP_DECIMAL;
    keys[SDL_SCANCODE_F11] = SDL_SCANCODE_F11;
    keys[SDL_SCANCODE_F12] = SDL_SCANCODE_F12;
    keys[SDL_SCANCODE_F13] = -1;
    keys[SDL_SCANCODE_F14] = -1;
    keys[SDL_SCANCODE_F15] = -1;
    // keys[DIK_KANA] = -1;
    // keys[DIK_CONVERT] = -1;
    // keys[DIK_NOCONVERT] = -1;
    // keys[DIK_YEN] = -1;
    keys[SDL_SCANCODE_KP_EQUALS] = -1;
    // keys[DIK_PREVTRACK] = -1;
    // keys[DIK_AT] = -1;
    // keys[DIK_COLON] = -1;
    // keys[DIK_UNDERLINE] = -1;
    // keys[DIK_KANJI] = -1;
    keys[SDL_SCANCODE_STOP] = -1;
    // keys[DIK_AX] = -1;
    // keys[DIK_UNLABELED] = -1;
    keys[SDL_SCANCODE_KP_ENTER] = SDL_SCANCODE_KP_ENTER;
    keys[SDL_SCANCODE_RCTRL] = SDL_SCANCODE_RCTRL;
    keys[SDL_SCANCODE_KP_COMMA] = -1;
    keys[SDL_SCANCODE_KP_DIVIDE] = SDL_SCANCODE_KP_DIVIDE;
    // keys[DIK_SYSRQ] = 84;
    keys[SDL_SCANCODE_RALT] = SDL_SCANCODE_RALT;
    keys[SDL_SCANCODE_HOME] = SDL_SCANCODE_HOME;
    keys[SDL_SCANCODE_UP] = SDL_SCANCODE_UP;
    keys[SDL_SCANCODE_PRIOR] = SDL_SCANCODE_PRIOR;
    keys[SDL_SCANCODE_LEFT] = SDL_SCANCODE_LEFT;
    keys[SDL_SCANCODE_RIGHT] = SDL_SCANCODE_RIGHT;
    keys[SDL_SCANCODE_END] = SDL_SCANCODE_END;
    keys[SDL_SCANCODE_DOWN] = SDL_SCANCODE_DOWN;
    keys[SDL_SCANCODE_PAGEDOWN] = SDL_SCANCODE_PAGEDOWN;
    keys[SDL_SCANCODE_INSERT] = SDL_SCANCODE_INSERT;
    keys[SDL_SCANCODE_DELETE] = SDL_SCANCODE_DELETE;
    keys[SDL_SCANCODE_LGUI] = -1;
    keys[SDL_SCANCODE_RGUI] = -1;
    keys[SDL_SCANCODE_APPLICATION] = -1;
}

// 0x4C9C20
int _GNW95_input_init()
{
    return 0;
}

// Focus/background transitions end the input context: held keys, fingers,
// drag and queued clicks from before must not repeat or land afterwards.
static void inputFocusLost()
{
    const bool wasActive = gProgramIsActive;
    gProgramIsActive = false;
    _GNW95_clear_time_stamps();
    mouseIosResetInputState();
    if (wasActive) {
        audioEnginePause();
    }
}

static void inputFocusGained()
{
    const bool wasActive = gProgramIsActive;
    if (!wasActive) {
        // Only an actual inactive -> active transition ends the old input
        // context; duplicate focus/foreground events must not drop a drag.
        _GNW95_clear_time_stamps();
        mouseIosResetInputState();
    }
    gProgramIsActive = true;
    windowRefreshAll(&_scr_size);
    if (!wasActive) {
        audioEngineResume();
    }
}

// Route quit through normal engine shutdown instead of exit(): the main
// loop and modal loops observe _game_user_wants_to_quit and run cleanup
// (and any save the lifecycle layer performs) on the way out. An escape is
// queued to nudge loops that only watch key codes.
static void inputRequestQuit()
{
    _GNW95_clear_time_stamps();
    mouseIosResetInputState();
    if (_game_user_wants_to_quit == 0) {
        _game_user_wants_to_quit = 2;
    }
    enqueueInputEvent(KEY_ESCAPE);
}

static void dispatchSdlEvent(SDL_Event* event)
{
    switch (event->type) {
    case SDL_MOUSEMOTION:
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
    case SDL_MOUSEWHEEL:
        handleMouseEvent(event);
        break;
    case SDL_FINGERDOWN:
        touch_handle_start(&(event->tfinger));
        break;
    case SDL_FINGERMOTION:
        touch_handle_move(&(event->tfinger));
        break;
    case SDL_FINGERUP:
        touch_handle_end(&(event->tfinger));
        break;
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
        if (event->type == SDL_KEYDOWN
            && (event->key.keysym.scancode == SDL_SCANCODE_RETURN
                || event->key.keysym.scancode == SDL_SCANCODE_KP_ENTER)) {
            fallout_engine_hide_keyboard();
        }

        const int scanCode = event->key.keysym.scancode;
        if (keyboardIsDisabled()) {
            // A key-up while disabled still ends repeat tracking; dropping
            // it left the key repeating every 80 ms indefinitely.
            if (event->type == SDL_KEYUP
                && scanCode >= 0 && scanCode < SDL_NUM_SCANCODES) {
                _GNW95_key_time_stamps[scanCode].down = false;
                _GNW95_key_time_stamps[scanCode].repeatCount = 0;
            }
            break;
        }

        KeyboardData keyboardData;
        keyboardData.key = scanCode;
        keyboardData.down = (event->key.state & SDL_PRESSED) != 0;
        _GNW95_process_key(&keyboardData);
        break;
    }
    case SDL_WINDOWEVENT:
        switch (event->window.event) {
        case SDL_WINDOWEVENT_EXPOSED:
            windowRefreshAll(&_scr_size);
            break;
        case SDL_WINDOWEVENT_SIZE_CHANGED:
            // Geometry changed under any held touch/drag.
            mouseIosResetInputState();
            handleWindowSizeChanged();
            windowRefreshAll(&_scr_size);
            break;
        case SDL_WINDOWEVENT_FOCUS_GAINED:
            inputFocusGained();
            break;
        case SDL_WINDOWEVENT_FOCUS_LOST:
            inputFocusLost();
            break;
        }
        break;
    case SDL_APP_WILLENTERBACKGROUND:
    case SDL_APP_DIDENTERBACKGROUND:
        inputFocusLost();
        break;
    case SDL_APP_WILLENTERFOREGROUND:
    case SDL_APP_DIDENTERFOREGROUND:
        inputFocusGained();
        break;
    case SDL_APP_TERMINATING:
    case SDL_QUIT:
        inputRequestQuit();
        break;
    default:
        break;
    }
}

// 0x4C9CF0
void _GNW95_process_message()
{
    // We need to process event loop even if program is not active or keyboard
    // is disabled, because if we ignore it, we'll never be able to reactivate
    // it again.

    fallout_engine_refresh_controls();
    fallout_engine_auto_save();

    // Keyboard-disable transition: keys held across it must not repeat.
    const bool keyboardDisabled = keyboardIsDisabled();
    if (keyboardDisabled && !gKeyboardWasDisabled) {
        _GNW95_clear_time_stamps();
    }
    gKeyboardWasDisabled = keyboardDisabled;

    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        dispatchSdlEvent(&e);
    }

    // Gestures are only produced while active; while inactive the touch
    // state was already reset on focus loss, and producing changed reports
    // here only accumulated them for replay.
    if (gProgramIsActive) {
        touch_process_gesture();
    }

    if (gProgramIsActive && !keyboardIsDisabled()) {
        const unsigned int tick = getTicks();

        for (int key = 0; key < SDL_NUM_SCANCODES; key++) {
            RepeatInfo* ptr = &(_GNW95_key_time_stamps[key]);
            if (ptr->down) {
                const unsigned int elapsedTime = tick - ptr->tick;
                const int delay = ptr->repeatCount == 0 ? gKeyboardKeyRepeatDelay : gKeyboardKeyRepeatRate;
                if (delay >= 0 && elapsedTime > (unsigned int)delay) {
                    KeyboardData keyboardData;
                    keyboardData.key = key;
                    keyboardData.down = 1;
                    _GNW95_process_key(&keyboardData);

                    // _GNW95_process_key restamps the key; keep the repeat
                    // count advancing across repeats.
                    ptr->tick = tick;
                    ptr->down = true;
                    ptr->repeatCount++;
                }
            }
        }
    }
}

// 0x4C9DF0
void _GNW95_clear_time_stamps()
{
    for (int index = 0; index < SDL_NUM_SCANCODES; index++) {
        _GNW95_key_time_stamps[index].tick = 0;
        _GNW95_key_time_stamps[index].repeatCount = 0;
        _GNW95_key_time_stamps[index].down = false;
    }
}

// 0x4C9E14
static void _GNW95_process_key(KeyboardData* data)
{
    if (data == nullptr) {
        return;
    }

    // Use originally pressed scancode, not qwerty-remapped one, for tracking
    // timestamps, see usage from |_GNW95_process_message|.
    const int scanCode = data->key;
    if (scanCode < 0 || scanCode >= SDL_NUM_SCANCODES) {
        return;
    }

    data->key = gNormalizedQwertyKeys[scanCode];
    if (data->key < -1 || data->key >= SDL_NUM_SCANCODES) {
        data->key = -1;
    }

    RepeatInfo* ptr = &(_GNW95_key_time_stamps[scanCode]);
    if (data->down == 1) {
        // A synthetic repeat re-enters here with the key already down; only
        // a fresh press restarts the repeat count.
        if (!ptr->down) {
            ptr->repeatCount = 0;
        }
        ptr->tick = getTicks();
        ptr->down = true;
    } else {
        ptr->down = false;
        ptr->repeatCount = 0;
    }

    // Ignore keys which were remapped to -1.
    if (data->key == -1) {
        return;
    }

    _kb_simulate_key(data);
}

// 0x4C9EEC
void _GNW95_lost_focus()
{
    // Non-blocking: poll once so a focus-gained/quit event is not missed,
    // clear held input, and return. The old loop waited here until focus
    // returned, blocking background save/shutdown on the engine thread;
    // the lifecycle layer drives those now, and callers re-poll.
    if (!gProgramIsActive) {
        _GNW95_process_message();
    }
    if (!gProgramIsActive) {
        _GNW95_clear_time_stamps();
        mouseIosResetInputState();
    }
}

void beginTextInput()
{
    SDL_StartTextInput();
}

void endTextInput()
{
    SDL_StopTextInput();
}

} // namespace fallout

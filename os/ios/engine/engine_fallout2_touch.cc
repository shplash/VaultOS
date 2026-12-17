// Fallout 2 CE touch input, with the menus taking the finger as the pointer.
//
// A copy of upstream's src/touch.cc (pinned revision e97087b) plus one change:
// when immediate press is on, a one-finger touch is reported the moment it
// lands instead of after a move or a hold. The engine's own gesture rules are
// a trackpad's, and the item screens cannot use them - a still finger did
// nothing for half a second, so an item had to be tapped before it could be
// grabbed. The game view leaves the flag off and keeps the trackpad behaviour.
//
// Audit fixes diverge from upstream: gestures are queued FIFO in a bounded,
// coalescing queue, coordinates are clamped through the presenter's
// aspect-fit (letterbox) rect, and touch state can be flushed/reset when the
// cursor hides, focus is lost, or the engine starts/stops, so a stranded
// finger cannot replay into the next screen or session.

#include "touch.h"

#include <algorithm>
#include <cmath>
#include <deque>

#include "engine_present.h"
#include "svga.h"

namespace fallout {

#define TOUCH_PHASE_BEGAN 0
#define TOUCH_PHASE_MOVED 1
#define TOUCH_PHASE_ENDED 2

#define MAX_TOUCHES 10

#define TAP_MAXIMUM_DURATION 75
#define PAN_MINIMUM_MOVEMENT 4
#define LONG_PRESS_MINIMUM_DURATION 500

struct TouchLocation {
    int x;
    int y;
};

struct Touch {
    bool used;
    SDL_FingerID fingerId;
    TouchLocation startLocation;
    Uint32 startTimestamp;
    TouchLocation currentLocation;
    Uint32 currentTimestamp;
    int phase;
};

static Touch touches[MAX_TOUCHES];
static Gesture currentGesture;

// Bounded FIFO. A pan/long-press reports kChanged on every poll while the
// finger is down; if the mouse layer is not consuming (cursor hidden, movie,
// focus lost) those reports must neither accumulate without bound nor replay
// in reverse. Consecutive kChanged reports for the same gesture coalesce
// into the newest position, and overflow evicts the oldest kChanged (then
// the oldest tap) before any began/ended report is dropped.
#define GESTURE_QUEUE_MAX 64
static std::deque<Gesture> gestureEventsQueue;

static void queueGesture(const Gesture& gesture)
{
    if (gesture.state == kChanged && !gestureEventsQueue.empty()) {
        Gesture& back = gestureEventsQueue.back();
        if (back.type == gesture.type && back.state == kChanged
            && back.numberOfTouches == gesture.numberOfTouches) {
            back.x = gesture.x;
            back.y = gesture.y;
            return;
        }
    }

    if (gestureEventsQueue.size() >= GESTURE_QUEUE_MAX) {
        bool evicted = false;
        for (int pass = 0; pass < 2 && !evicted; pass++) {
            for (std::deque<Gesture>::iterator it = gestureEventsQueue.begin();
                 it != gestureEventsQueue.end(); ++it) {
                const bool candidate = pass == 0
                    ? it->state == kChanged
                    : it->type == kTap;
                if (candidate) {
                    gestureEventsQueue.erase(it);
                    evicted = true;
                    break;
                }
            }
        }
        if (!evicted) {
            // Nothing expendable queued: a changed report is superseded by
            // the next poll, so drop it rather than a began/ended report.
            if (gesture.state == kChanged) {
                return;
            }
            gestureEventsQueue.pop_front();
        }
    }

    gestureEventsQueue.push_back(gesture);
}

// Set by the input layer while a menu is on screen.
static bool immediatePress = false;

void touch_set_immediate_press(bool enabled)
{
    immediatePress = enabled;
}

// Drop every queued gesture and forget every finger. Called when the cursor
// hides, focus is lost, the screen changes, and on engine start/stop, so a
// touch that began in one context cannot land in another. The mouse layer
// force-releases any held button itself; an ended gesture is not owed here.
// NOTE: declared locally by the input/mouse layers; a declaration in touch.h
// is an integration need if other files should call this.
void touch_reset_state()
{
    for (int index = 0; index < MAX_TOUCHES; index++) {
        touches[index].used = false;
        touches[index].fingerId = 0;
        touches[index].phase = TOUCH_PHASE_ENDED;
    }
    currentGesture.type = kUnrecognized;
    currentGesture.state = kPossible;
    currentGesture.numberOfTouches = 0;
    currentGesture.x = 0;
    currentGesture.y = 0;
    gestureEventsQueue.clear();
    immediatePress = false;
}

// Flush only queued gestures, keeping finger tracking. Used where the
// consumer was away but the fingers themselves are still meaningful.
void touch_flush_gestures()
{
    gestureEventsQueue.clear();
    if (currentGesture.state == kEnded) {
        currentGesture.type = kUnrecognized;
    }
}

static int find_touch(SDL_FingerID fingerId)
{
    for (int index = 0; index < MAX_TOUCHES; index++) {
        if (touches[index].used && touches[index].fingerId == fingerId) {
            return index;
        }
    }
    return -1;
}

static int find_unused_touch_index()
{
    for (int index = 0; index < MAX_TOUCHES; index++) {
        if (!touches[index].used) {
            return index;
        }
    }
    return -1;
}

static TouchLocation touch_get_start_location_centroid(int* indexes, int length)
{
    TouchLocation centroid;
    centroid.x = 0;
    centroid.y = 0;
    if (length <= 0) {
        return centroid;
    }
    for (int index = 0; index < length; index++) {
        centroid.x += touches[indexes[index]].startLocation.x;
        centroid.y += touches[indexes[index]].startLocation.y;
    }
    centroid.x /= length;
    centroid.y /= length;
    return centroid;
}

static TouchLocation touch_get_current_location_centroid(int* indexes, int length)
{
    TouchLocation centroid;
    centroid.x = 0;
    centroid.y = 0;
    if (length <= 0) {
        return centroid;
    }
    for (int index = 0; index < length; index++) {
        centroid.x += touches[indexes[index]].currentLocation.x;
        centroid.y += touches[indexes[index]].currentLocation.y;
    }
    centroid.x /= length;
    centroid.y /= length;
    return centroid;
}

// The SDL window the finger event belongs to. The window is shared between
// the two engines in one process, so neither a hard-coded window ID nor this
// image's own gSdlWindow copy can be trusted to name it; the event can.
extern SDL_Window* gSdlWindow;

static SDL_Window* touchWindow(SDL_TouchFingerEvent* event)
{
    if (event->windowID != 0) {
        SDL_Window* window = SDL_GetWindowFromID(event->windowID);
        if (window != nullptr) {
            return window;
        }
    }
    if (gSdlWindow != nullptr) {
        return gSdlWindow;
    }
    SDL_Window* window = SDL_GetKeyboardFocus();
    return window != nullptr ? window : SDL_GetMouseFocus();
}

// Convert a finger position (normalised to the whole window) to game pixels.
// The presenter aspect-fits the game frame centred in the window, so the
// finger must be mapped through that same fit rect, not over the whole
// window, or taps land offset whenever the aspects differ. Touches in the
// letterbox bars clamp to the nearest edge pixel. The presenter's own fit
// rect (engine_present.h) is preferred when a frame has been presented;
// before that, the same centred aspect-fit is computed from the window and
// screen sizes. (If the presenter's keyboard shift is not reflected in its
// fit rect, that residue belongs to the presenter.)
static bool touchLocation(SDL_TouchFingerEvent* event, TouchLocation* location)
{
    const int screenWidth = screenGetWidth();
    const int screenHeight = screenGetHeight();
    if (screenWidth <= 0 || screenHeight <= 0
        || !std::isfinite(event->x) || !std::isfinite(event->y)) {
        return false;
    }

    double fitX = 0.0;
    double fitY = 0.0;
    double fitWidth = 1.0;
    double fitHeight = 1.0;

    SDL_Window* window = touchWindow(event);
    int windowWidth = 0;
    int windowHeight = 0;
    if (window != nullptr) {
        SDL_GetWindowSize(window, &windowWidth, &windowHeight);
    }

    double presentX = 0.0;
    double presentY = 0.0;
    double presentWidth = 0.0;
    double presentHeight = 0.0;
    if (windowWidth > 0 && windowHeight > 0
        && fallout_engine_present_fit_rect(&presentX, &presentY,
               &presentWidth, &presentHeight) != 0
        && presentWidth > 0.0 && presentHeight > 0.0
        && std::isfinite(presentX) && std::isfinite(presentY)
        && std::isfinite(presentWidth) && std::isfinite(presentHeight)) {
        fitX = presentX / windowWidth;
        fitY = presentY / windowHeight;
        fitWidth = presentWidth / windowWidth;
        fitHeight = presentHeight / windowHeight;
    } else if (windowWidth > 0 && windowHeight > 0) {
        const double gameAspect = (double)screenWidth / (double)screenHeight;
        const double windowAspect = (double)windowWidth / (double)windowHeight;
        if (windowAspect > gameAspect) {
            fitWidth = gameAspect / windowAspect;
            fitX = (1.0 - fitWidth) * 0.5;
        } else {
            fitHeight = windowAspect / gameAspect;
            fitY = (1.0 - fitHeight) * 0.5;
        }
    }

    double x = ((double)event->x - fitX) / fitWidth;
    double y = ((double)event->y - fitY) / fitHeight;
    x = std::min(1.0, std::max(0.0, x));
    y = std::min(1.0, std::max(0.0, y));

    location->x = std::min(screenWidth - 1, (int)(x * screenWidth));
    location->y = std::min(screenHeight - 1, (int)(y * screenHeight));
    return true;
}

void touch_handle_start(SDL_TouchFingerEvent* event)
{
    if (event == nullptr) {
        return;
    }

    TouchLocation location;
    if (!touchLocation(event, &location)) {
        return;
    }

    // On iOS `fingerId` is an address of underlying `UITouch` object. When
    // `touchesBegan` is called this object might be reused, but with
    // incresed `tapCount` (which is ignored in this implementation).
    int index = find_touch(event->fingerId);
    if (index == -1) {
        index = find_unused_touch_index();
    }

    if (index != -1) {
        Touch* touch = &(touches[index]);
        touch->used = true;
        touch->fingerId = event->fingerId;
        touch->startTimestamp = event->timestamp;
        touch->startLocation = location;
        touch->currentTimestamp = touch->startTimestamp;
        touch->currentLocation = touch->startLocation;
        touch->phase = TOUCH_PHASE_BEGAN;
    }
}

void touch_handle_move(SDL_TouchFingerEvent* event)
{
    if (event == nullptr) {
        return;
    }

    int index = find_touch(event->fingerId);
    if (index != -1) {
        TouchLocation location;
        if (!touchLocation(event, &location)) {
            return;
        }
        Touch* touch = &(touches[index]);
        touch->currentTimestamp = event->timestamp;
        touch->currentLocation = location;
        touch->phase = TOUCH_PHASE_MOVED;
    }
}

void touch_handle_end(SDL_TouchFingerEvent* event)
{
    if (event == nullptr) {
        return;
    }

    int index = find_touch(event->fingerId);
    if (index != -1) {
        Touch* touch = &(touches[index]);
        touch->currentTimestamp = event->timestamp;
        // A malformed final position must not strand the finger: end the
        // touch at its last known location.
        TouchLocation location;
        if (touchLocation(event, &location)) {
            touch->currentLocation = location;
        }
        touch->phase = TOUCH_PHASE_ENDED;
    }
}

void touch_process_gesture()
{
    Uint32 sequenceStartTimestamp = 0xFFFFFFFFu;
    int sequenceStartIndex = -1;

    // Find start of sequence (earliest touch).
    for (int index = 0; index < MAX_TOUCHES; index++) {
        if (touches[index].used) {
            if (sequenceStartTimestamp > touches[index].startTimestamp) {
                sequenceStartTimestamp = touches[index].startTimestamp;
                sequenceStartIndex = index;
            }
        }
    }

    if (sequenceStartIndex == -1) {
        return;
    }

    Uint32 sequenceEndTimestamp = 0xFFFFFFFFu;
    if (touches[sequenceStartIndex].phase == TOUCH_PHASE_ENDED) {
        sequenceEndTimestamp = touches[sequenceStartIndex].currentTimestamp;

        // Find end timestamp of sequence.
        for (int index = 0; index < MAX_TOUCHES; index++) {
            if (touches[index].used
                && touches[index].startTimestamp >= sequenceStartTimestamp
                && touches[index].startTimestamp <= sequenceEndTimestamp) {
                if (touches[index].phase == TOUCH_PHASE_ENDED) {
                    if (sequenceEndTimestamp < touches[index].currentTimestamp) {
                        sequenceEndTimestamp = touches[index].currentTimestamp;

                        // Start over since we can have fingers missed.
                        index = -1;
                    }
                } else {
                    // Sequence is current.
                    sequenceEndTimestamp = 0xFFFFFFFFu;
                    break;
                }
            }
        }
    }

    int active[MAX_TOUCHES];
    int activeCount = 0;

    int ended[MAX_TOUCHES];
    int endedCount = 0;

    // Split participating fingers into two buckets - active fingers (currently
    // on screen) and ended (lifted up).
    for (int index = 0; index < MAX_TOUCHES; index++) {
        if (touches[index].used
            && touches[index].currentTimestamp >= sequenceStartTimestamp
            && touches[index].currentTimestamp <= sequenceEndTimestamp) {
            if (touches[index].phase == TOUCH_PHASE_ENDED) {
                ended[endedCount++] = index;
            } else {
                active[activeCount++] = index;
            }

            // If this sequence is over, unmark participating finger as used.
            if (sequenceEndTimestamp != 0xFFFFFFFFu) {
                touches[index].used = false;
            }
        }
    }

    if (currentGesture.type == kPan || currentGesture.type == kLongPress) {
        if (currentGesture.state != kEnded) {
            // For continuous gestures we want number of fingers to remain the
            // same as it was when gesture was recognized.
            if (activeCount == currentGesture.numberOfTouches && endedCount == 0) {
                TouchLocation centroid = touch_get_current_location_centroid(active, activeCount);
                currentGesture.state = kChanged;
                currentGesture.x = centroid.x;
                currentGesture.y = centroid.y;
                queueGesture(currentGesture);
            } else {
                currentGesture.state = kEnded;
                queueGesture(currentGesture);
            }
        }

        // Reset continuous gesture if when current sequence is over.
        if (currentGesture.state == kEnded && sequenceEndTimestamp != 0xFFFFFFFFu) {
            currentGesture.type = kUnrecognized;
        }
    } else {
        if (activeCount == 0 && endedCount != 0) {
            // For taps we need all participating fingers to be both started
            // and ended simultaneously (within predefined threshold).
            Uint32 startEarliestTimestamp = 0xFFFFFFFFu;
            Uint32 startLatestTimestamp = 0;
            Uint32 endEarliestTimestamp = 0xFFFFFFFFu;
            Uint32 endLatestTimestamp = 0;

            for (int index = 0; index < endedCount; index++) {
                startEarliestTimestamp = std::min(startEarliestTimestamp, touches[ended[index]].startTimestamp);
                startLatestTimestamp = std::max(startLatestTimestamp, touches[ended[index]].startTimestamp);
                endEarliestTimestamp = std::min(endEarliestTimestamp, touches[ended[index]].currentTimestamp);
                endLatestTimestamp = std::max(endLatestTimestamp, touches[ended[index]].currentTimestamp);
            }

            if (startLatestTimestamp - startEarliestTimestamp <= TAP_MAXIMUM_DURATION
                && endLatestTimestamp - endEarliestTimestamp <= TAP_MAXIMUM_DURATION) {
                TouchLocation currentCentroid = touch_get_current_location_centroid(ended, endedCount);

                currentGesture.type = kTap;
                currentGesture.state = kEnded;
                currentGesture.numberOfTouches = endedCount;
                currentGesture.x = currentCentroid.x;
                currentGesture.y = currentCentroid.y;
                queueGesture(currentGesture);

                // Reset tap gesture immediately.
                currentGesture.type = kUnrecognized;
            }
        } else if (activeCount != 0 && endedCount == 0) {
            TouchLocation startCentroid = touch_get_start_location_centroid(active, activeCount);
            TouchLocation currentCentroid = touch_get_current_location_centroid(active, activeCount);

            // Disambiguate between pan and long press.
            if (immediatePress && activeCount == 1) {
                // A menu takes the finger as the pointer: report the touch now,
                // at the point it landed on. Waiting for four pixels of travel
                // or half a second of holding is what left a still finger doing
                // nothing, and what made an item need to be tapped before it
                // could be grabbed.
                currentGesture.type = kPan;
                currentGesture.state = kBegan;
                currentGesture.numberOfTouches = 1;
                currentGesture.x = startCentroid.x;
                currentGesture.y = startCentroid.y;
                queueGesture(currentGesture);
            } else if (abs(currentCentroid.x - startCentroid.x) >= PAN_MINIMUM_MOVEMENT
                || abs(currentCentroid.y - startCentroid.y) >= PAN_MINIMUM_MOVEMENT) {
                currentGesture.type = kPan;
                currentGesture.state = kBegan;
                currentGesture.numberOfTouches = activeCount;
                currentGesture.x = currentCentroid.x;
                currentGesture.y = currentCentroid.y;
                queueGesture(currentGesture);
            } else if (SDL_GetTicks() - touches[active[0]].startTimestamp >= LONG_PRESS_MINIMUM_DURATION) {
                currentGesture.type = kLongPress;
                currentGesture.state = kBegan;
                currentGesture.numberOfTouches = activeCount;
                currentGesture.x = currentCentroid.x;
                currentGesture.y = currentCentroid.y;
                queueGesture(currentGesture);
            }
        }
    }
}

bool touch_get_gesture(Gesture* gesture)
{
    if (gestureEventsQueue.empty()) {
        return false;
    }

    if (gesture == nullptr) {
        return false;
    }

    *gesture = gestureEventsQueue.front();
    gestureEventsQueue.pop_front();

    return true;
}

} // namespace fallout

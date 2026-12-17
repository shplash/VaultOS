// Fallout 2 CE engine adapter.
//
// Compiled into Fallout2Engine.framework only. It provides the entry point that
// src/win32.cc normally provides, plus the in-game touch controls, without
// modifying the upstream engine sources.
//
// DIVERGENCE CHECKLIST (keep in step with engine_fallout1.cc; drift between
// the adapters caused real bugs): run() reset/chdir/report behaviour, camera
// pan hide-move-show and stop restore, auto-save timing statics and reset,
// quick-save serial, action mapping including amount picker 28-31 and its
// screen-13 availability, reload guards and fire-mode restore, right-click
// mode request, inspect flag reset. When changing one adapter, check the
// other against this list.

#include <SDL.h>

#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "audio_engine.h"
#include "combat.h"
#include "debug.h"
#include "engine_glue.h"
#if defined(__APPLE__) && TARGET_OS_IOS
#include "engine_present.h"
#endif
#include "fallout_engine.h"
#include "game.h"
#include "game_movie.h"
#include "game_mouse.h"
#include "game_sound.h"
#include "interface.h"
#include "input.h"
#include "item.h"
#include "loadsave.h"

// The launcher's entry points into Fallout 2's saves, which upstream's own
// loadsave header does not carry.
#include "engine_fallout2_saves.h"
#include "main.h"
#include "map.h"
#include "mouse.h"
#include "movie.h"
#include "object.h"
#include "proto_types.h"
#include "svga.h"
#include "win32.h"
#include "window_manager.h"
#include "worldmap.h"

namespace fallout {
extern int gMovieCurrent;
extern bool iosInspect;
extern bool iosCalledShotOpen;
void mouseIosClick(int state);
bool iosCombatCanEnd();
bool iosCombatCanSkipTurn();
int iosQuickSaveAuto();
int iosAimChance(int slot);
int iosAimRowRect(int slot, int* x, int* y, int* width, int* height);
void iosAimSelect(int slot);
}

extern "C" void fallout_ios_report_engine_failure(const char* message);

namespace {

// Per-session adapter state. The host loop relaunches engines in the same
// process, so every static here is reset on run() entry and exit.
bool cameraIsPanning = false;
int cameraX = 0;
int cameraY = 0;
const int cameraSafeMargin = 5;
int g_quick_save_serial = 0;
int g_auto_save_last_minutes = -1;
Uint32 g_auto_save_last_save = 0;
Uint32 g_auto_save_last_check = 0;
bool g_atexit_registered = false;

void reset_adapter_state()
{
    cameraIsPanning = false;
    cameraX = 0;
    cameraY = 0;
    g_quick_save_serial = 0;
    g_auto_save_last_minutes = -1;
    g_auto_save_last_save = 0;
    g_auto_save_last_check = 0;
    fallout::iosInspect = false;
    fallout_engine_reset_state();
#if defined(__APPLE__) && TARGET_OS_IOS
    fallout_engine_present_reset();
#endif
}

// Discard queued input so taps/keys from this session (or the launcher)
// cannot land in the next engine. Window/app/quit events are left alone.
void drain_input_events()
{
    SDL_PumpEvents();
    const SDL_EventType types[] = {
        SDL_KEYDOWN, SDL_KEYUP, SDL_TEXTEDITING, SDL_TEXTINPUT,
        SDL_MOUSEMOTION, SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP, SDL_MOUSEWHEEL,
        SDL_FINGERDOWN, SDL_FINGERUP, SDL_FINGERMOTION,
    };
    for (SDL_EventType type : types) {
        SDL_FlushEvent(type);
    }
}

void set_host(const FalloutEngineHost* host)
{
    fallout_engine_set_host(host);
}

void set_install_dir(const char* path)
{
    fallout_engine_set_install_dir(path);
}

int run(int argc, char** argv)
{
    reset_adapter_state();

    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");

    char previousCwd[4096];
    const bool havePreviousCwd = getcwd(previousCwd, sizeof(previousCwd)) != nullptr;

    const char* installDir = fallout_engine_install_dir();
    if (installDir[0] == '\0' || chdir(installDir) != 0) {
        fallout_ios_report_engine_failure(
            "The game could not open its installation folder. Import the game "
            "ZIP again from the launcher's HOME page.");
        reset_adapter_state();
        return EXIT_FAILURE;
    }

    if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fallout_ios_report_engine_failure(
            "The game could not start its display and sound. A log naming the "
            "step that failed is in the VaultOS folder, as fallout2-log.txt.");
        if (havePreviousCwd) {
            chdir(previousCwd);
        }
        reset_adapter_state();
        return EXIT_FAILURE;
    }

    // Fallout 2's own log, in the launcher's folder beside the installations,
    // so a crash or a failed start leaves a trail the player can read.
    char logPath[4096];
    if (fallout_engine_support_file_into("fallout2-log.txt", logPath, sizeof(logPath)) == 0) {
        fallout::_debug_register_log(logPath, "wt");
    }

    if (!g_atexit_registered) {
        atexit(SDL_Quit);
        g_atexit_registered = true;
    }

    drain_input_events();
    SDL_ShowCursor(SDL_DISABLE);

    // Fallout 2 draws leather side panels beside the interface bar whenever the
    // bar is narrower than the screen. A panel image id of zero makes
    // sidePanelsInit skip them, so the gaps stay the game's own black the way
    // Fallout 1 looks; the bar itself is untouched.
    fallout::gInterfaceSidePanelsImageId = 0;

    fallout::gProgramIsActive = true;
    const int result = fallout::falloutMain(argc, argv);
    fallout::gProgramIsActive = false;

    if (result != 0) {
        // Surface start failures the way Fallout 1 does instead of silently
        // returning to the launcher.
        fallout_ios_report_engine_failure(
            "The game stopped while starting up. The files it needs may be "
            "missing or damaged, or the game data left over from an earlier "
            "import may be in the way. Import the game ZIP again from the "
            "launcher's HOME page. A log naming the step that failed is in "
            "the VaultOS folder, as fallout2-log.txt.");
    }

    drain_input_events();
    SDL_ShowCursor(SDL_ENABLE);
    if (havePreviousCwd) {
        chdir(previousCwd);
    }
    reset_adapter_state();

    return result;
}

// Fallout 2 CE reads input from SDL's event queue, so the touch controls are
// translated into ordinary SDL events. This needs no engine-specific input
// hooks and behaves exactly like a hardware keyboard or mouse.
void send_key(SDL_Scancode scanCode)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_KEYDOWN;
    event.key.state = SDL_PRESSED;
    event.key.repeat = 0;
    event.key.keysym.scancode = scanCode;
    event.key.keysym.sym = SDL_GetKeyFromScancode(scanCode);
    SDL_PushEvent(&event);

    SDL_zero(event);
    event.type = SDL_KEYUP;
    event.key.state = SDL_RELEASED;
    event.key.repeat = 0;
    event.key.keysym.scancode = scanCode;
    event.key.keysym.sym = SDL_GetKeyFromScancode(scanCode);
    SDL_PushEvent(&event);
}

// Reload and fire mode only make sense with a weapon in hand; reloading also
// needs a weapon that takes ammunition (melee weapons have no ammo capacity).
// The interface seeds both hands with (Object*)-1 until its first
// interfaceUpdateItems call. That sentinel is not a valid object, so it must
// never be dereferenced by the touch controls (which poll while the HUD is
// still initializing).
fallout::Object* active_item()
{
    fallout::Object* item = nullptr;
    if (fallout::interfaceGetActiveItem(&item) != 0) {
        return nullptr;
    }

    if (item == nullptr || item == reinterpret_cast<fallout::Object*>(-1)) {
        return nullptr;
    }

    return item;
}

int has_weapon_in_hand()
{
    fallout::Object* item = active_item();
    if (item == nullptr) {
        return 0;
    }

    return fallout::itemGetType(item) == fallout::ITEM_TYPE_WEAPON ? 1 : 0;
}

int has_firearm_in_hand()
{
    fallout::Object* item = active_item();
    if (item == nullptr) {
        return 0;
    }

    return fallout::itemGetType(item) == fallout::ITEM_TYPE_WEAPON
            && fallout::ammoGetCapacity(item) > 0
        ? 1
        : 0;
}

int can_reload_active_weapon()
{
    fallout::Object* item = active_item();
    if (item == nullptr) {
        return 0;
    }

    return fallout::itemGetType(item) == fallout::ITEM_TYPE_WEAPON
            && fallout::ammoGetCapacity(item) > fallout::ammoGetQuantity(item)
        ? 1
        : 0;
}

// 0 is HAND_LEFT, 1 is HAND_RIGHT in the engine.
int active_item_action()
{
    int left = -1;
    int right = -1;
    if (fallout::interfaceGetItemActions(&left, &right) != 0) {
        return -1;
    }

    return fallout::interfaceGetCurrentHand() == 0 ? left : right;
}

int fire_mode()
{
    return active_item_action();
}

void fire_mode_next()
{
    // The game's own cycle includes the reload mode, which the overlay's reload
    // button already covers, so a press that lands there steps once more.
    fallout::soundPlayFile("ib1p1xx1");
    fallout::interfaceCycleItemAction();
    if (fire_mode() == fallout::INTERFACE_ITEM_ACTION_RELOAD) {
        fallout::interfaceCycleItemAction();
    }
}

void center_cursor()
{
    fallout::_mouse_set_position(fallout::screenGetWidth() / 2, fallout::screenGetHeight() / 2);
}

void map_view_toggle()
{
    fallout::enqueueInputEvent(512);
}

int in_game()
{
    if (fallout::_moviePlaying()) {
        return 0;
    }

    if (fallout::gDude == nullptr) {
        return 0;
    }

    if (fallout::isInCombat()) {
        return 1;
    }

    fallout::Window* window = fallout::windowGetWindow(fallout::gIsoWindow);
    if (window == nullptr || (window->flags & fallout::WINDOW_HIDDEN) != 0) {
        return 0;
    }

    fallout::Window* bar = fallout::windowGetWindow(fallout::gInterfaceBarWindow);
    if (bar == nullptr || (bar->flags & fallout::WINDOW_HIDDEN) != 0) {
        return 0;
    }

    return 1;
}

int movie_state()
{
    const int movie = fallout::gMovieCurrent;
    if (movie < 0) {
        return 0;
    }

    if (movie == fallout::MOVIE_IPLOGO
        || movie == fallout::MOVIE_INTRO) {
        return 1;
    }

    if (movie == fallout::MOVIE_CREDITS) {
        // The credits hold like the rest: one press length everywhere.
        return 2;
    }

    return 2;
}

int screen()
{
    if (fallout::iosCalledShotOpen) {
        return 14;
    }

    const int mode = fallout::GameMode::getCurrentGameMode();

    // The menu, which is also what the death scene reports: showDeath runs from
    // main.cc after the map is unloaded, so no game view is left by then and
    // the launcher takes its controls away as it does for the menu.
    if (mode == 0 && !in_game()) {
        return 16;
    }

    if ((mode & fallout::GameMode::kCounter) != 0) {
        return 13;
    }

    if ((mode & fallout::GameMode::kLoot) != 0) {
        return 2;
    }

    if ((mode & fallout::GameMode::kBarter) != 0) {
        return 3;
    }

    if ((mode & fallout::GameMode::kDialog) != 0) {
        return 4;
    }

    // The dialogue review screen is a dialogue screen, and the character editor
    // and the character sheet are both the character screen - the editor is a
    // page of it, not a separate mode.
    if ((mode & fallout::GameMode::kDialogReview) != 0) {
        return 4;
    }

    if ((mode & fallout::GameMode::kEditor) != 0) {
        return 5;
    }

    if ((mode & fallout::GameMode::kInventory) != 0) {
        return 1;
    }

    if ((mode & fallout::GameMode::kUseOn) != 0) {
        return 12;
    }

    if ((mode & fallout::GameMode::kPipboy) != 0) {
        return 6;
    }

    if ((mode & fallout::GameMode::kSkilldex) != 0) {
        return 7;
    }

    if ((mode & fallout::GameMode::kAutomap) != 0) {
        return 8;
    }

    if ((mode & fallout::GameMode::kWorldmap) != 0) {
        return 9;
    }

    if ((mode & fallout::GameMode::kSaveGame) != 0
        || (mode & fallout::GameMode::kLoadGame) != 0) {
        return 11;
    }

    if ((mode & fallout::GameMode::kOptions) != 0
        || (mode & fallout::GameMode::kPreferences) != 0
        || (mode & fallout::GameMode::kHelp) != 0) {
        return 10;
    }

    if ((mode & fallout::GameMode::kHero) != 0) {
        return 5;
    }

    return 0;
}

// In Fallout 2 reloading is one of the attack modes cycled with N. Walk to the
// RELOAD mode and use the active item so the game applies its own AP cost,
// animation and sound.
void reload_active_weapon()
{
    fallout::Object* item = active_item();
    if (item == nullptr) {
        return;
    }

    const int capacity = fallout::ammoGetCapacity(item);
    if (capacity <= 0 || fallout::ammoGetQuantity(item) >= capacity) {
        return;
    }

    const int actionBefore = active_item_action();
    int action = actionBefore;
    bool reloaded = false;
    for (int attempt = 0; attempt <= fallout::INTERFACE_ITEM_ACTION_COUNT; attempt++) {
        if (action == fallout::INTERFACE_ITEM_ACTION_RELOAD) {
            fallout::_intface_use_item();
            reloaded = true;
            break;
        }

        fallout::interfaceCycleItemAction();
        action = active_item_action();
    }

    // Only walk the mode back when a reload actually happened; otherwise
    // cycling further would leave a different mode selected than the player
    // started with for no benefit.
    if (!reloaded || actionBefore < 0) {
        return;
    }

    for (int attempt = 0; attempt <= fallout::INTERFACE_ITEM_ACTION_COUNT; attempt++) {
        if (active_item_action() == actionBefore) {
            break;
        }

        fallout::interfaceCycleItemAction();
    }
}

bool dialogue_buttons_shown()
{
    if (screen() != 4) {
        return false;
    }

    return (fallout::GameMode::getCurrentGameMode() & fallout::GameMode::kDialogReview) == 0;
}

int action_available(int action)
{
    switch (action) {
    case 5:
        return fallout::iosCombatCanEnd() ? 1 : 0;
    case 6:
        return fallout::iosCombatCanSkipTurn() ? 1 : 0;
    case 25:
        return fallout::isInCombat() ? 1 : 0;
    case 26:
        return has_firearm_in_hand() ? 1 : 0;
    case 21:
        return screen() == 4 ? 0 : 1;
    case 28:
    case 29:
    case 30:
    case 31:
        // ALL, DONE and the two quantity steps on the amount picker, which
        // the game drives itself: they exist only while it is on screen.
        return screen() == 13 ? 1 : 0;
    default:
        break;
    }

    if (!fallout::interfaceBarEnabled()) {
        return 0;
    }

    switch (action) {
    case 3:
        // The pip-boy is unavailable in combat, and Fallout 2 only carries it
        // once the map says it has been picked up.
        if (fallout::isInCombat()) {
            return 0;
        }
        return fallout::wmMapPipboyActive() ? 1 : 0;
    case 8:
        // Reload: a firearm with room for more ammunition.
        return can_reload_active_weapon();
    case 9:
        // Fire mode: any weapon has attack modes to cycle.
        return has_weapon_in_hand();
    case 25:
        return fallout::isInCombat() ? 1 : 0;
    case 20:
        return dialogue_buttons_shown() ? 1 : 0;
    case 22:
        return 0;
    case 23:
    case 24:
        return screen() == 3 ? 1 : 0;
    case 27:
        return screen() == 0 && !fallout::isInCombat() ? 1 : 0;
    default:
        return 1;
    }
}

void press_action(int action)
{
    switch (action) {
    case 0:
        send_key(SDL_SCANCODE_I);
        break;
    case 1:
        // The map is the TAB key, the shortcut the interface bar's own map
        // button uses. M cycles the mouse mode (move/action/target) instead.
        send_key(SDL_SCANCODE_TAB);
        break;
    case 2:
        send_key(SDL_SCANCODE_C);
        break;
    case 3:
        send_key(SDL_SCANCODE_P);
        break;
    case 4:
        send_key(SDL_SCANCODE_S);
        break;
    case 5:
        send_key(SDL_SCANCODE_RETURN);
        break;
    case 6:
        send_key(SDL_SCANCODE_SPACE);
        break;
    case 7:
        send_key(SDL_SCANCODE_B);
        break;
    case 8:
        reload_active_weapon();
        break;
    case 9:
        // N cycles the attack/fire mode in Fallout 2.
        send_key(SDL_SCANCODE_N);
        break;
    case 10:
        // SAVES: F4 is the save screen, the key the game's own key handler
        // binds to lsgSaveGame(1).
        send_key(SDL_SCANCODE_F4);
        break;
    case 11:
        send_key(SDL_SCANCODE_F5);
        break;
    case 12:
        fallout::gameMouseSetCursor(fallout::MOUSE_CURSOR_CROSSHAIR);
        fallout::gameMouseSetMode(fallout::GAME_MOUSE_MODE_CROSSHAIR);
        break;
    case 13:
        fallout::gameMouseSetCursor(fallout::MOUSE_CURSOR_ARROW);
        fallout::gameMouseSetMode(fallout::GAME_MOUSE_MODE_MOVE);
        break;
    case 14:
        fallout::mouseIosClick(MOUSE_STATE_LEFT_BUTTON_DOWN);
        break;
    case 16:
        fallout::mouseIosClick(MOUSE_STATE_RIGHT_BUTTON_DOWN);
        break;
    case 17:
        // INSPECT switched on: an item screen takes a touch as a click.
        fallout::iosInspect = true;
        break;
    case 18:
        fallout::iosInspect = false;
        break;
    case 19:
        // QUICK SAVE: the engine's own quick save into its own quick slot.
        send_key(SDL_SCANCODE_F6);
        break;
    case 20:
        send_key(SDL_SCANCODE_B);
        break;
    case 23:
        send_key(SDL_SCANCODE_M);
        break;
    case 24:
        send_key(SDL_SCANCODE_T);
        break;
    case 27:
        send_key(SDL_SCANCODE_A);
        break;
    case 28:
        // ALL on the amount picker: the counter window's own button codes,
        // the same ones Fallout 1's picker loop reads (5000 all, 6000 one
        // more, 7000 one less), queued as input events for its loop.
        if (screen() == 13) {
            fallout::enqueueInputEvent(5000);
        }
        break;
    case 29:
        if (screen() == 13) {
            send_key(SDL_SCANCODE_RETURN);
        }
        break;
    case 30:
        if (screen() == 13) {
            fallout::enqueueInputEvent(6000);
        }
        break;
    case 31:
        if (screen() == 13) {
            fallout::enqueueInputEvent(7000);
        }
        break;
    default:
        break;
    }
}

void camera_pan(double x, double y)
{
    const int width = fallout::screenGetWidth();
    const int height = fallout::screenGetHeight();
    if (width <= 1 || height <= 1) {
        return;
    }

    int targetX = 0;
    int targetY = 0;
    fallout::mouseGetPosition(&targetX, &targetY);

    if (!cameraIsPanning) {
        cameraIsPanning = true;
        cameraX = targetX;
        cameraY = targetY;
    }

    // The stick is a position, not one of eight directions: the cursor is put
    // where the stick points, so every angle between the axes works. The aim is
    // the screen edge, which is where the engine starts scrolling, so the edge
    // is reached at 0.16 of the deflection and any real push pans.
    const double deadzone = 0.08;
    const double travel = 0.08;

    auto place = [deadzone, travel](double value, int extent, int& target) {
        const int last = extent - 1;
        const double middle = last * 0.5;

        if (std::fabs(value) <= deadzone) {
            target = static_cast<int>(middle);
            return;
        }

        double reach = (std::fabs(value) - deadzone) / travel;
        if (reach > 1.0) {
            reach = 1.0;
        }

        const double offset = reach * middle;
        const double placed = value < 0 ? middle - offset : middle + offset;

        target = static_cast<int>(std::lround(placed));
        if (target < 0) {
            target = 0;
        } else if (target > last) {
            target = last;
        }
    };

    place(x, width, targetX);
    place(y, height, targetY);

    // The cursor is saved and restored as a pair: hiding it puts the pixels it
    // covered back before it moves, or the sprite it drew at every step stays
    // behind as a trail along the way it went.
    fallout::mouseHideCursor();
    fallout::_mouse_set_position(targetX, targetY);
    fallout::mouseShowCursor();
}

void camera_stop()
{
    if (!cameraIsPanning) {
        return;
    }

    cameraIsPanning = false;

    const int width = fallout::screenGetWidth();
    const int height = fallout::screenGetHeight();

    int x = cameraX;
    int y = cameraY;

    if (width > cameraSafeMargin * 2) {
        if (x < cameraSafeMargin) {
            x = cameraSafeMargin;
        } else if (x > width - 1 - cameraSafeMargin) {
            x = width - 1 - cameraSafeMargin;
        }
    }

    if (height > cameraSafeMargin * 2) {
        if (y < cameraSafeMargin) {
            y = cameraSafeMargin;
        } else if (y > height - 1 - cameraSafeMargin) {
            y = height - 1 - cameraSafeMargin;
        }
    }

    fallout::mouseHideCursor();
    fallout::_mouse_set_position(x, y);
    fallout::mouseShowCursor();
}

// A right click is what cycles move/action/target in the game view. The
// engine's own handler for it is gameMouseCycleMode; injecting SDL button
// events does not reach the game's mouse state, so call the cycle directly.
void right_click()
{
    fallout_engine_note_mode_request();
    fallout::gameMouseCycleMode();
}

void back()
{
    send_key(SDL_SCANCODE_ESCAPE);
}

int cursor_mode()
{
    const int mode = fallout::gameMouseGetMode();
    if (mode == fallout::GAME_MOUSE_MODE_MOVE) {
        return 0;
    }
    if (mode == fallout::GAME_MOUSE_MODE_CROSSHAIR) {
        return 2;
    }
    // The skill modes all draw the yellow use crosshair, whether they were
    // picked in the skilldex or from an object's action menu.
    if (mode >= fallout::GAME_MOUSE_MODE_USE_CROSSHAIR) {
        return 3;
    }
    return 1;
}

void screen_size(int* width, int* height)
{
    if (width != NULL) {
        *width = fallout::screenGetWidth();
    }
    if (height != NULL) {
        *height = fallout::screenGetHeight();
    }
}

void set_cursor_speed(double value)
{
    fallout::mouseSetSensitivity(value);
}

void pause_audio()
{
    fallout::audioEnginePause();
}

void resume_audio()
{
    fallout::audioEngineResume();
}

int quick_save()
{
    const int result = fallout::iosQuickSaveAuto();
    if (result == 1 && g_quick_save_serial < INT_MAX) {
        g_quick_save_serial++;
    }

    return result;
}

int quick_save_serial()
{
    return g_quick_save_serial;
}

int auto_save_ready()
{
    // The venue has to be one the player could save in: the game view, nothing
    // playing over it, no combat, and a bar a script has not locked (as a
    // cutscene does). Fallout 1 asks the same of intface_is_enabled.
    return in_game() != 0
            && screen() == 0
            && !fallout::isInCombat()
            && fallout::interfaceBarEnabled()
        ? 1
        : 0;
}

void auto_save()
{
    const Uint32 now = SDL_GetTicks();

    if (g_auto_save_last_check != 0 && now - g_auto_save_last_check < 1000) {
        return;
    }
    g_auto_save_last_check = now;

    const int minutes = fallout_engine_auto_save_minutes();

    if (minutes != g_auto_save_last_minutes) {
        g_auto_save_last_minutes = minutes;
        g_auto_save_last_save = now;
        return;
    }

    if (minutes <= 0 || g_auto_save_last_save == 0) {
        g_auto_save_last_save = now;
        return;
    }

    if (now - g_auto_save_last_save < static_cast<Uint32>(minutes) * 60000u) {
        return;
    }

    if (auto_save_ready() == 0) {
        return;
    }

    const int saved = fallout::iosAutoSave();
    g_auto_save_last_save = now;

    if (saved == 1) {
        if (g_quick_save_serial < INT_MAX) {
            g_quick_save_serial++;
        }
    } else {
        fallout_engine_auto_save_failed();
    }
}

int window_rect_of(fallout::Window* window, int* x, int* y, int* width, int* height)
{
    if (window == nullptr || (window->flags & fallout::WINDOW_HIDDEN) != 0) {
        return 0;
    }

    if (window->width < 8 || window->height < 8) {
        return 0;
    }

    if (x != NULL) *x = window->rect.left;
    if (y != NULL) *y = window->rect.top;
    if (width != NULL) *width = window->width;
    if (height != NULL) *height = window->height;
    return 1;
}

int dialogue_window_rect(int* x, int* y, int* width, int* height)
{
    const int screenWidth = fallout::screenGetWidth();
    const int screenHeight = fallout::screenGetHeight();
    if (screenWidth < 40 || screenHeight < 40) {
        return 0;
    }

    const int id = fallout::windowGetAtPoint((screenWidth + 640) / 2 - 10,
        (screenHeight + 480) / 2 - 5);
    if (id < 0 || id == fallout::gIsoWindow || id == fallout::gInterfaceBarWindow) {
        return 0;
    }

    return window_rect_of(fallout::windowGetWindow(id), x, y, width, height);
}

// The window the player is looking at, in game pixels. Fallout 2 will not hand
// out its window list, so the manager is asked which window is under a few points
// in the game view, the first that is not the game view itself: middle, lower
// half, upper half and both sides, so an off-centre panel (the barter table, the
// dialogue reply) is found too.
int menu_rect(int* x, int* y, int* width, int* height)
{
    const int current = screen();
    if (current == 0) {
        return 0;
    }

    if (current == 4 && dialogue_window_rect(x, y, width, height)) {
        return 1;
    }

    const int screenWidth = fallout::screenGetWidth();
    const int screenHeight = fallout::screenGetHeight();
    if (screenWidth < 8 || screenHeight < 8) {
        return 0;
    }

    const int probes[7][2] = {
        { screenWidth / 2, screenHeight / 2 },
        { screenWidth / 2, (screenHeight * 3) / 4 },
        { screenWidth / 2, screenHeight / 4 },
        { screenWidth / 4, (screenHeight * 3) / 4 },
        { (screenWidth * 3) / 4, (screenHeight * 3) / 4 },
        { screenWidth / 4, screenHeight / 2 },
        { (screenWidth * 3) / 4, screenHeight / 2 },
    };

    for (int index = 0; index < 7; index++) {
        const int id = fallout::windowGetAtPoint(probes[index][0], probes[index][1]);
        if (id < 0 || id == fallout::gIsoWindow || id == fallout::gInterfaceBarWindow) {
            continue;
        }

        fallout::Window* window = fallout::windowGetWindow(id);
        if (window == nullptr) {
            continue;
        }
        if ((window->flags & fallout::WINDOW_HIDDEN) != 0) {
            continue;
        }
        if (window->width < 8 || window->height < 8) {
            continue;
        }

        if (x != NULL) *x = window->rect.left;
        if (y != NULL) *y = window->rect.top;
        if (width != NULL) *width = window->width;
        if (height != NULL) *height = window->height;
        return 1;
    }

    return 0;
}

int action_button_rect(int action, int* x, int* y, int* width, int* height)
{
    if (action != 20) {
        return 0;
    }

    if (!dialogue_buttons_shown()) {
        return 0;
    }

    int windowX = 0;
    int windowY = 0;
    if (dialogue_window_rect(&windowX, &windowY, NULL, NULL) == 0) {
        return 0;
    }

    if (x != NULL) *x = windowX + 593;
    if (y != NULL) *y = windowY + 41;
    if (width != NULL) *width = 14;
    if (height != NULL) *height = 14;
    return 1;
}

int aim_chance(int slot)
{
    return fallout::iosAimChance(slot);
}

int aim_row_rect(int slot, int* x, int* y, int* width, int* height)
{
    return fallout::iosAimRowRect(slot, x, y, width, height);
}

void aim_press(int slot)
{
    fallout::iosAimSelect(slot);
}

int cursor_mode_requests()
{
    return fallout_engine_mode_requests();
}

void request_load_slot(int slot)
{
    fallout::loadsave_request_slot(slot);
}

// The recovery save the launcher asks for when the app leaves the foreground,
// and the note that the app is back, so a later one is written again.
int background_save()
{
    if (auto_save_ready() == 0) {
        return 0;
    }

    return fallout::loadsave_save_background();
}

void background_return()
{
    fallout::loadsave_background_return();
}

const FalloutEngineAPI g_api = {
    FALLOUT_ENGINE_ABI_VERSION,
    "fallout2",
    set_host,
    set_install_dir,
    run,
    action_available,
    press_action,
    camera_pan,
    camera_stop,
    right_click,
    back,
    cursor_mode,
    screen_size,
    set_cursor_speed,
    pause_audio,
    resume_audio,
    fire_mode,
    fire_mode_next,
    center_cursor,
    map_view_toggle,
    in_game,
    movie_state,
    screen,
    quick_save,
    menu_rect,
    quick_save_serial,
    action_button_rect,
    aim_chance,
    aim_row_rect,
    aim_press,
    cursor_mode_requests,
    request_load_slot,
    background_save,
    background_return,
};

} // namespace

int ios_menu_panel_rect(int* x, int* y, int* width, int* height)
{
    return menu_rect(x, y, width, height);
}

namespace fallout {

bool iosItemScreen()
{
    const int current = screen();
    return current == 1 || current == 2 || current == 3;
}

// Only the screens that are grids of items take the finger as the pointer;
// everything else keeps the engine's trackpad behaviour.
bool iosDirectTouchScreen()
{
    const int current = screen();
    return current == 1 || current == 2 || current == 3 || current == 7;
}

int iosScreenValue()
{
    return screen();
}

// Every screen except the game view is a mouse UI: grids, lists and buttons,
// where the finger is expected to be the pointer.
bool iosMenuScreen()
{
    return screen() != 0;
}

} // namespace fallout

void fallout_engine_auto_save(void)
{
    auto_save();
}

extern "C" const FalloutEngineAPI* fallout_engine_api(void)
{
    return &g_api;
}

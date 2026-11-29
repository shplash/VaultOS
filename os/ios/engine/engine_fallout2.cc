// Fallout 2 CE engine adapter.
//
// Compiled into Fallout2Engine.framework only. It provides the entry point that
// src/win32.cc normally provides, plus the in-game touch controls, without
// modifying the upstream engine sources.

#include <SDL.h>

#include <cmath>
#include <cstdlib>
#include <unistd.h>

#include "audio_engine.h"
#include "combat.h"
#include "debug.h"
#include "engine_glue.h"
#include "fallout_engine.h"
#include "game.h"
#include "game_movie.h"
#include "game_mouse.h"
#include "interface.h"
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

namespace {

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
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");

    const char* installDir = fallout_engine_install_dir();
    if (installDir[0] != '\0') {
        chdir(installDir);
    }

    if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        return EXIT_FAILURE;
    }

    // Fallout 2's own log, in the launcher's folder beside the installations,
    // so a crash or a failed start leaves a trail the player can read.
    fallout::_debug_register_log(fallout_engine_support_file("fallout2-log.txt"), "wt");

    atexit(SDL_Quit);

    SDL_ShowCursor(SDL_DISABLE);

    // Fallout 2 draws leather side panels beside the interface bar whenever the
    // bar is narrower than the screen. A panel image id of zero makes
    // sidePanelsInit skip them, so the gaps stay the game's own black the way
    // Fallout 1 looks; the bar itself is untouched.
    fallout::gInterfaceSidePanelsImageId = 0;

    fallout::gProgramIsActive = true;
    return fallout::falloutMain(argc, argv);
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
    for (int attempt = 0; attempt < fallout::INTERFACE_ITEM_ACTION_COUNT; attempt++) {
        if (action == fallout::INTERFACE_ITEM_ACTION_RELOAD) {
            fallout::_intface_use_item();
            break;
        }

        fallout::interfaceCycleItemAction();
        action = active_item_action();
    }

    if (actionBefore < 0) {
        return;
    }

    for (int attempt = 0; attempt < fallout::INTERFACE_ITEM_ACTION_COUNT; attempt++) {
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
    default:
        break;
    }
}

bool cameraIsPanning = false;
int cameraX = 0;
int cameraY = 0;
const int cameraSafeMargin = 5;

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

    fallout::_mouse_set_position(targetX, targetY);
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

    fallout::_mouse_set_position(x, y);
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

int g_quick_save_serial = 0;

int quick_save()
{
    const int result = fallout::iosQuickSaveAuto();
    if (result == 1) {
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
    static int lastMinutes = -1;
    static Uint32 lastSave = 0;
    static Uint32 lastCheck = 0;
    const Uint32 now = SDL_GetTicks();

    if (lastCheck != 0 && now - lastCheck < 1000) {
        return;
    }
    lastCheck = now;

    const int minutes = fallout_engine_auto_save_minutes();

    if (minutes != lastMinutes) {
        lastMinutes = minutes;
        lastSave = now;
        return;
    }

    if (minutes <= 0 || lastSave == 0) {
        lastSave = now;
        return;
    }

    if (now - lastSave < static_cast<Uint32>(minutes) * 60000u) {
        return;
    }

    if (auto_save_ready() == 0) {
        return;
    }

    const int saved = fallout::iosAutoSave();
    lastSave = now;

    if (saved == 1) {
        g_quick_save_serial++;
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
        if (id < 0 || id == fallout::gIsoWindow) {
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

// Fallout 2 keeps its dialogue options window to its own file. The window sits
// at the middle of the dialogue screen, so the manager is asked for it there and
// its rows are the buttons carrying the 1200-series code the game uses for them.
fallout::Window* dialogue_options_window()
{
    const int x = (fallout::screenGetWidth() - 640) / 2 + 127;
    const int y = (fallout::screenGetHeight() - 480) / 2 + 335;

    const int id = fallout::windowGetAtPoint(x + 2, y + 2);
    if (id < 0) {
        return nullptr;
    }

    fallout::Window* window = fallout::windowGetWindow(id);
    if (window == nullptr || window->width != 393 || window->height != 117) {
        return nullptr;
    }

    return window;
}

int dialogue_option_count()
{
    fallout::Window* window = dialogue_options_window();
    if (window == nullptr) {
        return 0;
    }

    int count = 0;
    for (fallout::Button* button = window->buttonListHead; button != nullptr; button = button->next) {
        const int index = button->mouseEnterEventCode - 1200;
        if (index >= 0 && index < 9 && index + 1 > count) {
            count = index + 1;
        }
    }

    return count;
}

int dialogue_option_rect(int index, int* x, int* y, int* width, int* height)
{
    if (index < 0 || index > 8) {
        return 0;
    }

    fallout::Window* window = dialogue_options_window();
    if (window == nullptr) {
        return 0;
    }

    for (fallout::Button* button = window->buttonListHead; button != nullptr; button = button->next) {
        if (button->mouseEnterEventCode != 1200 + index) {
            continue;
        }

        if (x != NULL) *x = window->rect.left + button->rect.left;
        if (y != NULL) *y = window->rect.top + button->rect.top;
        if (width != NULL) *width = button->rect.right - button->rect.left + 1;
        if (height != NULL) *height = button->rect.bottom - button->rect.top + 1;
        return 1;
    }

    return 0;
}

void dialogue_option_press(int index)
{
    if (index < 0 || index > 8) {
        return;
    }

    send_key(static_cast<SDL_Scancode>(SDL_SCANCODE_1 + index));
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
    dialogue_option_count,
    dialogue_option_rect,
    dialogue_option_press,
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

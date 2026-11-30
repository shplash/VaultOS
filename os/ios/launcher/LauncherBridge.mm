// Launcher side of the dual-engine app.
//
// The executable owns the launcher UI, the installation core, the in-game
// overlay and the Fallout 1 engine. Fallout 2 lives in Fallout2Engine.framework
// and is loaded with dlopen only when the player picks it, so the two codebases
// never become one image and never share engine globals. Only one engine is
// started per process: switching games restarts the application.
//
// The application's SDL is the only SDL in the process: the framework resolves
// its SDL symbols from the executable (see CMakeLists.txt), so the launcher's
// UIKit setup, event pump and video subsystem are reused by either engine.

#include <CoreFoundation/CoreFoundation.h>
#include <Foundation/Foundation.h>
#include <UIKit/UIKit.h>
#include <dlfcn.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>

#include "fallout_engine.h"
#include "host/host.h"
#include "launcher/launcher.h"

// Set by the Swift launcher when Play is tapped. `SDL_main` checks it after the
// launcher closes, so keeping it false lets the app return without booting.
static bool g_should_launch_game = false;

// Set only by fallout_launcher_finish: the one way the launcher hands control
// back to the engine, with or without a game to start.
static bool g_launcher_finished = false;

// The engine selected for this run. Null until Play is tapped.
static const FalloutEngineAPI* g_engine = NULL;

// The save the launcher picked, kept until the engine that opens it is loaded. A
// request made before any engine existed is dropped, and the game then starts on
// its own with its intros and menu.
static int g_requested_slot;

// The crash handler runs with the engine's locks possibly held, so it only reads
// this path; the launcher fills it before the engine starts.
static char g_crash_path[4096] = "crash.txt";

extern "C" const char* fallout_ios_crash_path(void)
{
    return g_crash_path;
}

// MARK: - Launcher run loop

extern "C" void fallout_ios_run_launcher_loop(void)
{
    // A launcher session starts undecided: a Play from an earlier session must
    // never leave the engine booting behind a launcher that is still on screen.
    g_launcher_finished = false;
    g_should_launch_game = false;

    // CFRunLoopRun returns for reasons of its own - a nested UIKit loop can
    // leave a stop behind - and the engine takes that as the handover and boots
    // behind the visible launcher. Only the launcher itself ends this wait, so
    // a touch in a settings sheet can never start the game.
    while (!g_launcher_finished) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, true);
    }
}

extern "C" void fallout_launcher_finish(int launch_game)
{
    g_should_launch_game = launch_game != 0;
    g_launcher_finished = true;
    CFRunLoopStop(CFRunLoopGetMain());
}

extern "C" int fallout_ios_should_launch_game(void)
{
    return g_should_launch_game ? 1 : 0;
}

// MARK: - Host callbacks handed to the engine

static void host_install_controls(void)
{
    fallout_ios_install_game_controls();
}

static void host_menu_music_start(void)
{
    fallout_ios_menu_music_start();
}

static void host_menu_music_stop(void)
{
    fallout_ios_menu_music_stop();
}

static void host_refresh_controls(void)
{
    fallout_ios_refresh_game_controls();
}

static void host_hide_keyboard(void)
{
    fallout_ios_hide_keyboard();
}

// How often the game writes its own quick save, in minutes, read from the
// launcher's settings for the game that is running. Zero is off.
static int32_t host_auto_save_minutes(void)
{
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    NSString* game = [defaults stringForKey:@"launcher.game"];
    if (![game isEqualToString:@"fallout2"]) {
        game = @"fallout1";
    }

    NSString* key = [NSString stringWithFormat:@"launcher.%@.autoSaveMinutes", game];
    if ([defaults objectForKey:key] == nil) {
        return 5;
    }

    NSInteger minutes = [defaults integerForKey:key];
    if (minutes < 0) {
        minutes = 0;
    } else if (minutes > 10) {
        minutes = 10;
    }

    return (int32_t)minutes;
}

static void host_auto_save_failed(void)
{
    fallout_ios_auto_save_failed();
}

// How far around the player the white item glow reaches, in hexes, read from the
// launcher's settings for the game that is running. Zero is off.
static int32_t host_glow_distance(void)
{
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    NSString* game = [defaults stringForKey:@"launcher.game"];
    if (![game isEqualToString:@"fallout2"]) {
        game = @"fallout1";
    }

    NSString* key = [NSString stringWithFormat:@"launcher.%@.glowDistance", game];
    if ([defaults objectForKey:key] == nil) {
        return 4;
    }

    NSInteger distance = [defaults integerForKey:key];
    if (distance < 0) {
        distance = 0;
    } else if (distance > 6) {
        distance = 6;
    }

    return (int32_t)distance;
}

static const FalloutEngineHost g_host = {
    FALLOUT_ENGINE_ABI_VERSION,
    host_install_controls,
    host_menu_music_start,
    host_menu_music_stop,
    host_refresh_controls,
    host_hide_keyboard,
    host_auto_save_minutes,
    host_auto_save_failed,
    host_glow_distance,
};

void fallout_ios_hide_keyboard(void)
{
    [[UIApplication sharedApplication] sendAction:@selector(resignFirstResponder)
                                               to:nil
                                             from:nil
                                         forEvent:nil];
}

// MARK: - Engine loading

static NSString* documentsDirectory(void)
{
    NSArray* paths = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    return [paths count] > 0 ? [paths objectAtIndex:0] : NSTemporaryDirectory();
}

// Fallout 1 keeps the Documents folder it has always used, so existing
// installations and saves stay put. Fallout 2 gets its own folder, which gives it
// a separate working directory, configuration, install data and SAVEGAME.
static NSString* installDirectoryForGame(NSString* identifier)
{
    NSString* documents = documentsDirectory();
    if ([identifier isEqualToString:@"fallout2"]) {
        return [documents stringByAppendingPathComponent:@"Fallout2"];
    }
    return documents;
}

static NSString* fallout2FrameworkPath(void)
{
    NSString* frameworks = [[NSBundle mainBundle] privateFrameworksPath];
    return [frameworks stringByAppendingPathComponent:@"Fallout2Engine.framework/Fallout2Engine"];
}

// Fallout 1 is part of this executable. Fallout 2 is loaded from the app
// bundle; RTLD_LOCAL keeps its symbols out of the global namespace.
static const FalloutEngineAPI* load_engine(NSString* identifier, NSString** failure)
{
    if ([identifier isEqualToString:@"fallout1"]) {
        const FalloutEngineAPI* engine = fallout_engine_api();
        if (engine == NULL) {
            *failure = @"The Fallout engine is missing from this build.";
            return NULL;
        }
        return engine;
    }

    NSString* path = fallout2FrameworkPath();
    if (![[NSFileManager defaultManager] fileExistsAtPath:path]) {
        NSLog(@"Fallout 2 engine not found at %@", path);
        *failure = @"This build does not contain the Fallout 2 engine.";
        return NULL;
    }

    void* handle = dlopen([path fileSystemRepresentation], RTLD_NOW | RTLD_LOCAL);
    if (handle == NULL) {
        const char* error = dlerror();
        NSString* reason = error != NULL ? [NSString stringWithUTF8String:error] : @"unknown error";
        NSLog(@"Cannot load %@: %@", path, reason);
        *failure = [NSString stringWithFormat:@"The Fallout 2 engine could not be loaded: %@", reason];
        return NULL;
    }

    typedef const FalloutEngineAPI* (*EngineApiFunction)(void);
    EngineApiFunction getApi = (EngineApiFunction)dlsym(handle, "fallout_engine_api");
    if (getApi == NULL) {
        const char* error = dlerror();
        NSString* reason = error != NULL ? [NSString stringWithUTF8String:error] : @"unknown error";
        NSLog(@"%@ does not export fallout_engine_api: %@", path, reason);
        *failure = @"The Fallout 2 engine in this build is not usable.";
        return NULL;
    }

    return getApi();
}

// Shows a blocking alert when no engine can be started. The launcher window is
// already gone at this point, so without this the app would sit on a black
// screen with only a log message.
static void present_engine_failure(NSString* message)
{
    if (![NSThread isMainThread]) {
        return;
    }

    UIWindow* window = [[UIWindow alloc] initWithFrame:[UIScreen mainScreen].bounds];
    window.windowLevel = UIWindowLevelAlert + 1;

    UIViewController* controller = [[UIViewController alloc] init];
    controller.view.backgroundColor = [UIColor blackColor];
    window.rootViewController = controller;
    [window makeKeyAndVisible];

    UIAlertController* alert = [UIAlertController alertControllerWithTitle:@"Cannot start the game"
                                                                   message:message
                                                            preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"Close"
                                              style:UIAlertActionStyleDefault
                                            handler:^(UIAlertAction* action) {
                                                [window setHidden:YES];
                                                CFRunLoopStop(CFRunLoopGetMain());
                                            }]];
    [controller presentViewController:alert animated:NO completion:nil];

    // The launch path runs on the main thread inside SDL's run loop; run it
    // until the alert is dismissed.
    CFRunLoopRun();

    exit(EXIT_FAILURE);
}

// Called by an engine adapter whose start-up failed. The launcher window is
// already gone at this point, so without this the app would simply close with
// no explanation.
extern "C" void fallout_ios_report_engine_failure(const char* message)
{
    NSString* text = message != NULL
        ? [NSString stringWithUTF8String:message]
        : @"The game could not start.";
    present_engine_failure(text);
}

int fallout_ios_launch_selected_engine(int argc, char** argv)
{
    NSString* identifier = [[NSUserDefaults standardUserDefaults] stringForKey:@"launcher.game"];
    if (![identifier isEqualToString:@"fallout2"]) {
        identifier = @"fallout1";
    }

    NSString* failure = nil;
    const FalloutEngineAPI* engine = load_engine(identifier, &failure);
    if (engine == NULL
        || engine->abi_version != FALLOUT_ENGINE_ABI_VERSION
        || engine->identifier == NULL
        || engine->run == NULL
        || engine->set_install_dir == NULL
        || engine->set_host == NULL
        || strcmp(engine->identifier, [identifier UTF8String]) != 0) {
        NSLog(@"The %@ engine does not match the launcher's engine ABI", identifier);
        present_engine_failure(failure != nil
                ? failure
                : @"The selected engine does not match this launcher version.");
        return 1;
    }

    g_engine = engine;

    // The save the launcher picked, given to the engine now that it exists.
    if (g_requested_slot > 0 && engine->request_load_slot != NULL) {
        engine->request_load_slot(g_requested_slot);
        g_requested_slot = 0;
    }

    NSString* installDirectory = installDirectoryForGame(identifier);
    NSString* supportDirectory = [[documentsDirectory() stringByAppendingPathComponent:@"VaultOS"] stringByStandardizingPath];
    [[NSFileManager defaultManager] createDirectoryAtPath:supportDirectory
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:NULL];
    snprintf(g_crash_path, sizeof(g_crash_path), "%s/crash.txt", [supportDirectory fileSystemRepresentation]);
    [[NSFileManager defaultManager] createDirectoryAtPath:installDirectory
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:NULL];

    engine->set_host(&g_host);
    engine->set_install_dir([installDirectory fileSystemRepresentation]);

    // Fallout 1 installs the overlay itself from svga_init, once its window
    // exists. Installing it earlier attached UIKit views to SDL's window while
    // SDL was still creating it, which is the re-entrancy that crashed with a
    // log stopping wherever it happened to be. Fallout 2 never calls back after
    // creating its window, so it is set up from here.
    if (![identifier isEqualToString:@"fallout1"]) {
        host_install_controls();
    }

    const int result = engine->run(argc, argv);

    // The engine has shut itself down, so the bridge stops handing anything to
    // it: the controls keep running until Swift is told the game has ended.
    g_engine = NULL;
    g_requested_slot = 0;

    return result;
}

// MARK: - In-game controls

// These are called by the Swift overlay. They forward to the loaded engine and
// stay harmless before the engine starts.

extern "C" void fallout_ios_camera_pan(double x, double y)
{
    if (g_engine != NULL && g_engine->camera_pan != NULL) {
        g_engine->camera_pan(x, y);
    }
}

extern "C" void fallout_ios_camera_stop(void)
{
    if (g_engine != NULL && g_engine->camera_stop != NULL) {
        g_engine->camera_stop();
    }
}

extern "C" void fallout_ios_request_load_slot(int slot)
{
    g_requested_slot = slot;

    if (g_engine != NULL && g_engine->request_load_slot != NULL) {
        g_engine->request_load_slot(slot);
    }
}

extern "C" void fallout_ios_right_click(void)
{
    if (g_engine != NULL && g_engine->right_click != NULL) {
        g_engine->right_click();
    }
}

extern "C" void fallout_ios_back(void)
{
    if (g_engine != NULL && g_engine->back != NULL) {
        g_engine->back();
    }
}

extern "C" void fallout_ios_set_cursor_speed(double value)
{
    if (g_engine != NULL && g_engine->set_cursor_speed != NULL) {
        g_engine->set_cursor_speed(value);
    }
}

extern "C" int fallout_ios_cursor_mode(void)
{
    return g_engine != NULL && g_engine->cursor_mode != NULL
        ? g_engine->cursor_mode()
        : 0;
}

extern "C" void fallout_ios_screen_size(int* width, int* height)
{
    if (g_engine != NULL && g_engine->screen_size != NULL) {
        g_engine->screen_size(width, height);
        return;
    }
    if (width != NULL) {
        *width = 0;
    }
    if (height != NULL) {
        *height = 0;
    }
}

// 0 inventory, 1 map, 2 character, 3 pip-boy, 4 skilldex, 5 end combat,
// 6 skip turn, 7 swap the active hand/weapon, 8 reload, 9 fire mode.
extern "C" int fallout_ios_action_available(int action)
{
    return g_engine != NULL && g_engine->action_available != NULL
        ? g_engine->action_available(action)
        : 0;
}

extern "C" void fallout_ios_press_action(int action)
{
    if (g_engine != NULL && g_engine->press_action != NULL) {
        g_engine->press_action(action);
    }
}

extern "C" int fallout_ios_fire_mode(void)
{
    return g_engine != NULL && g_engine->fire_mode != NULL
        ? g_engine->fire_mode()
        : -1;
}

extern "C" void fallout_ios_fire_mode_next(void)
{
    if (g_engine != NULL && g_engine->fire_mode_next != NULL) {
        g_engine->fire_mode_next();
    }
}

extern "C" void fallout_ios_center_cursor(void)
{
    if (g_engine != NULL && g_engine->center_cursor != NULL) {
        g_engine->center_cursor();
    }
}

extern "C" void fallout_ios_map_view(void)
{
    if (g_engine != NULL && g_engine->map_view_toggle != NULL) {
        g_engine->map_view_toggle();
    }
}

extern "C" int fallout_ios_in_game(void)
{
    return g_engine != NULL && g_engine->in_game != NULL
        ? g_engine->in_game()
        : 0;
}

extern "C" int fallout_ios_movie_state(void)
{
    return g_engine != NULL && g_engine->movie_state != NULL
        ? g_engine->movie_state()
        : 0;
}

extern "C" void fallout_ios_pickup_feedback(void)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        UIImpactFeedbackGenerator* generator = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
        [generator prepare];
        [generator impactOccurred];
    });
}

extern "C" int fallout_ios_screen(void)
{
    return g_engine != NULL && g_engine->screen != NULL
        ? g_engine->screen()
        : 0;
}

extern "C" int fallout_ios_quick_save(void)
{
    return g_engine != NULL && g_engine->quick_save != NULL
        ? g_engine->quick_save()
        : -2;
}

// The recovery save when the app leaves the foreground, and the note that it is
// back. The engine writes one save per background session, so the notifications
// iOS sends in a row do not write the same game several times.
extern "C" int fallout_ios_background_save(void)
{
    return g_engine != NULL && g_engine->background_save != NULL
        ? g_engine->background_save()
        : 0;
}

extern "C" void fallout_ios_background_return(void)
{
    if (g_engine != NULL && g_engine->background_return != NULL) {
        g_engine->background_return();
    }
}

extern "C" int fallout_ios_menu_rect(int* x, int* y, int* width, int* height)
{
    if (x != NULL) *x = 0;
    if (y != NULL) *y = 0;
    if (width != NULL) *width = 0;
    if (height != NULL) *height = 0;

    return g_engine != NULL && g_engine->menu_rect != NULL
        ? g_engine->menu_rect(x, y, width, height)
        : 0;
}

extern "C" int fallout_ios_quick_save_serial(void)
{
    return g_engine != NULL && g_engine->quick_save_serial != NULL
        ? g_engine->quick_save_serial()
        : 0;
}

extern "C" int fallout_ios_action_button_rect(int action, int* x, int* y, int* width, int* height)
{
    if (x != NULL) *x = 0;
    if (y != NULL) *y = 0;
    if (width != NULL) *width = 0;
    if (height != NULL) *height = 0;

    return g_engine != NULL && g_engine->action_button_rect != NULL
        ? g_engine->action_button_rect(action, x, y, width, height)
        : 0;
}

extern "C" int fallout_ios_aim_chance(int slot)
{
    return g_engine != NULL && g_engine->aim_chance != NULL
        ? g_engine->aim_chance(slot)
        : -1;
}

extern "C" int fallout_ios_aim_row_rect(int slot, int* x, int* y, int* width, int* height)
{
    if (x != NULL) *x = 0;
    if (y != NULL) *y = 0;
    if (width != NULL) *width = 0;
    if (height != NULL) *height = 0;

    return g_engine != NULL && g_engine->aim_row_rect != NULL
        ? g_engine->aim_row_rect(slot, x, y, width, height)
        : 0;
}

extern "C" void fallout_ios_aim_press(int slot)
{
    if (g_engine != NULL && g_engine->aim_press != NULL) {
        g_engine->aim_press(slot);
    }
}

extern "C" int fallout_ios_cursor_mode_requests(void)
{
    return g_engine != NULL && g_engine->cursor_mode_requests != NULL
        ? g_engine->cursor_mode_requests()
        : 0;
}

// Pause the game's SDL audio stream when the app leaves the foreground. SDL's
// device is shared by music and sound effects, so this silences both without
// closing the device or losing playback positions.
extern "C" void fallout_ios_pause_game_audio(void)
{
    if (g_engine != NULL && g_engine->pause_audio != NULL) {
        g_engine->pause_audio();
    }
}

extern "C" void fallout_ios_resume_game_audio(void)
{
    if (g_engine != NULL && g_engine->resume_audio != NULL) {
        g_engine->resume_audio();
    }
}

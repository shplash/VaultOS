// Launcher side of the dual-engine app.
//
// The executable owns the launcher UI, the installation core, the in-game
// overlay and the Fallout 1 engine. Fallout 2 lives in Fallout2Engine.framework
// and is loaded with dlopen only when the player picks it, so the two codebases
// never become one image and never share engine globals.
//
// Only one engine run is allowed per process. The engines keep process-global
// state (their own, SDL's, the overlay's) that is not proven safe to tear down
// and re-enter, and the two codebases share global symbol names, so a second
// run - same game or the other one - is refused here with an explanation
// asking the player to close and reopen the app, rather than booting into
// stale state. The launcher itself stays usable after a game ends or fails:
// installs, settings and save management all keep working, only Play is
// refused until the next process.
//
// The application's SDL is the only SDL in the process: the framework resolves
// its SDL symbols from the executable (see CMakeLists.txt), so the launcher's
// UIKit setup, event pump and video subsystem are reused by either engine.
//
// Threading: engine entry points and overlay forwarders are main-thread only,
// matching SDL/UIKit. Void forwarders called off the main thread are bounced
// to the main queue (and re-checked against the engine lifecycle there);
// queries called off the main thread return their "unavailable" value rather
// than touching the engine. Shared state below is atomic or mutex-guarded so
// those checks are race-free from any thread.

#include <CoreFoundation/CoreFoundation.h>
#include <Foundation/Foundation.h>
#include <UIKit/UIKit.h>
#include <dlfcn.h>
#include <os/log.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <mutex>

#include "fallout_engine.h"
#include "host/host.h"
#include "launcher/launcher.h"

namespace {

// MARK: - Shared state

enum class Game : int {
    None = -1,
    Fallout1 = 0,
    Fallout2 = 1,
};

// Engine lifecycle. The engine pointer is published at Loaded, but the
// overlay/lifecycle forwarders only reach the engine while Running: before
// that it has not finished set_host/set_install_dir, and from Stopping on it
// is tearing its globals down. One pointer used to mean all of these, which
// let background-save/pause/overlay calls reach a half-started or
// half-stopped engine.
enum class EngineState : int {
    Idle = 0,
    Loaded,
    Ready,
    Running,
    Stopping,
};

std::atomic<const FalloutEngineAPI*> g_engine{nullptr};
std::atomic<EngineState> g_engine_state{EngineState::Idle};

// The game whose engine image this process has claimed: Fallout 2 as soon as
// its framework is dlopen'ed, Fallout 1 once its API validates. Claiming a
// different game afterwards is refused even if the first never ran, because
// the loaded image's constructors have already run.
std::atomic<Game> g_claimed_game{Game::None};

// Set the moment an engine's run() is entered. From then on no engine may
// run again in this process.
std::atomic<bool> g_engine_has_run{false};

// The game of the current launch attempt, captured at launch so host
// callbacks key per-game settings off the running engine instead of
// re-reading the mutable launcher.game default on every call.
std::atomic<Game> g_active_game{Game::None};

// The save the launcher picked, kept until the engine that opens it is ready.
// 0 means none; valid slots are 1..10. Cleared when consumed, when a launch
// fails, and when the engine stops, so a stale slot never leaks into a later
// attempt.
std::atomic<int> g_requested_slot{0};

// Whether the current launch attempt already showed the player a failure
// explanation (through fallout_ios_report_engine_failure), so the bridge does
// not stack a second, generic alert on top of the engine's own message.
std::atomic<bool> g_failure_reported{false};

bool is_main_thread()
{
    return pthread_main_np() != 0;
}

const FalloutEngineAPI* running_engine()
{
    if (g_engine_state.load(std::memory_order_acquire) != EngineState::Running) {
        return nullptr;
    }
    return g_engine.load(std::memory_order_acquire);
}

bool valid_slot(int slot)
{
    return slot >= 1 && slot <= 10;
}

// Overlay actions 0..31 (see the engine adapters' action_available switches;
// the Swift overlay uses up to 28 today, the pick-amount window adds 29..31).
bool valid_action(int action)
{
    return action >= 0 && action <= 31;
}

// Called-shot panel rows.
bool valid_aim_slot(int slot)
{
    return slot >= 0 && slot < 8;
}

void dispatch_to_main_async(void (^block)(void))
{
    dispatch_async(dispatch_get_main_queue(), block);
}

// MARK: - Crash path
//
// The crash handler may run with malloc/dyld locks held, so it only reads an
// already-published absolute path. The path is prepared once, before the
// handler is installed (see fallout_ios_prepare_crash_path), and published by
// swapping an atomic pointer between two buffers, so a reader can never see
// a torn, half-rewritten path. It is never rewritten at engine launch.

char g_crash_path_buffers[2][4096];
std::atomic<const char*> g_crash_path{nullptr};
std::atomic<int> g_crash_path_buffer_index{0};

NSString* documents_directory()
{
    NSArray* paths = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    if ([paths count] == 0) {
        return nil;
    }
    NSString* documents = [paths objectAtIndex:0];
    return [documents length] > 0 ? documents : nil;
}

// Creates `path` if needed and verifies it ends up a writable directory.
// A symlink as the final component is refused when `refuse_symlink` is set:
// the support/install folders sit in user-visible Documents, and following a
// planted link would move saves/config/crash reports somewhere else in the
// sandbox. On failure returns NO and, when `failure` is non-null, a
// player-facing explanation; the underlying error is logged privately.
bool ensure_directory(NSString* path, bool refuse_symlink, NSString** failure)
{
    NSString* __autoreleasing dummy = nil;
    if (failure == nullptr) {
        failure = &dummy;
    }
    *failure = nil;

    if (path == nil || [path length] == 0) {
        *failure = @"VaultOS could not find its Documents folder, so the game cannot start. "
            "Close and reopen VaultOS; if this keeps happening, reinstall the app.";
        return false;
    }

    const char* fs_path = [path fileSystemRepresentation];
    struct stat info;
    if (lstat(fs_path, &info) == 0) {
        if (refuse_symlink && S_ISLNK(info.st_mode)) {
            NSLog(@"Refusing to use a symlinked folder VaultOS needs");
            *failure = @"A folder VaultOS needs has been replaced by a link, so the game cannot "
                "start safely. Remove the link from the VaultOS folders in the Files app and try again.";
            return false;
        }
        if (!S_ISDIR(info.st_mode)) {
            *failure = @"A file is sitting where a folder VaultOS needs should be, so the game "
                "cannot start. Move that file out of the way in the Files app and try again.";
            return false;
        }
    } else {
        NSError* error = nil;
        if (![[NSFileManager defaultManager] createDirectoryAtPath:path
                                       withIntermediateDirectories:YES
                                                        attributes:nil
                                                             error:&error]) {
            // Another path may have created it concurrently; only a real
            // directory afterwards counts as success.
            BOOL is_directory = NO;
            if (![[NSFileManager defaultManager] fileExistsAtPath:path isDirectory:&is_directory]
                || !is_directory) {
                NSLog(@"Cannot create a folder VaultOS needs (error %ld)", (long)[error code]);
                *failure = @"VaultOS could not create a folder it needs, so the game cannot start. "
                    "Check that the device has free storage, then try again.";
                return false;
            }
        }
        if (lstat(fs_path, &info) != 0 || !S_ISDIR(info.st_mode)
            || (refuse_symlink && S_ISLNK(info.st_mode))) {
            *failure = @"VaultOS could not create a folder it needs, so the game cannot start. "
                "Check that the device has free storage, then try again.";
            return false;
        }
    }

    if (access(fs_path, W_OK | X_OK) != 0) {
        *failure = @"A folder VaultOS needs is not writable, so the game cannot start. "
            "Check the VaultOS folders in the Files app and try again.";
        return false;
    }

    return true;
}

} // namespace

extern "C" const char* fallout_ios_crash_path(void)
{
    const char* path = g_crash_path.load(std::memory_order_acquire);
    // Before preparation (or if Documents was missing) there is no absolute
    // path to publish; the relative fallback at least lands beside the
    // working directory instead of dereferencing nothing in the handler.
    return path != nullptr ? path : "crash.txt";
}

extern "C" int fallout_ios_prepare_crash_path(void)
{
    @autoreleasepool {
        NSString* documents = documents_directory();
        if (documents == nil) {
            NSLog(@"Documents folder not found; crash reports have nowhere to go");
            return 0;
        }

        NSString* support = [[documents stringByAppendingPathComponent:@"VaultOS"]
            stringByStandardizingPath];
        NSString* failure = nil;
        const bool support_ready = ensure_directory(support, true, &failure);
        if (!support_ready) {
            // Do not publish a path through a missing or symlinked support
            // folder; the relative fallback in Documents is safer, and
            // engine launch surfaces the folder problem visibly.
            NSLog(@"Crash-report folder is not usable"); (void)failure;
            return 0;
        }

        NSString* crash_file = [support stringByAppendingPathComponent:@"crash.txt"];
        const char* fs_path = [crash_file fileSystemRepresentation];

        // A planted crash.txt symlink would let the handler truncate another
        // in-sandbox file. The handler opens with O_NOFOLLOW, but removing
        // the link here (never its target) also restores reporting.
        struct stat info;
        if (lstat(fs_path, &info) == 0 && S_ISLNK(info.st_mode)) {
            NSLog(@"Removing symlinked crash report path");
            unlink(fs_path);
        }

        const char* published = g_crash_path.load(std::memory_order_acquire);
        if (published != nullptr && std::strcmp(published, fs_path) == 0) {
            return 1;
        }

        const int next = 1 - g_crash_path_buffer_index.load(std::memory_order_relaxed);
        const int written = std::snprintf(g_crash_path_buffers[next],
            sizeof(g_crash_path_buffers[next]), "%s", fs_path);
        if (written < 0 || (size_t)written >= sizeof(g_crash_path_buffers[next])) {
            NSLog(@"Crash report path is too long to publish");
            return 0;
        }
        g_crash_path_buffer_index.store(next, std::memory_order_relaxed);
        g_crash_path.store(g_crash_path_buffers[next], std::memory_order_release);
        return 1;
    }
}

// MARK: - Blocking alerts
//
// Engine/startup failures are shown in a scene-attached alert window and the
// caller returns to the launcher afterwards; nothing here exits the process.
// Alerts are queued if one is already up (the nested run loop can deliver a
// second failure while the first is on screen) and bounced to the main queue
// when reported off the main thread, instead of being dropped.

namespace {

// Main-thread only.
bool g_alert_presenting = false;
NSMutableArray* g_alert_queue = nil; // of [title, message] pairs
UIWindow* g_alert_window = nil;

NSString* sanitized_message(NSString* message, NSString* fallback)
{
    if (message == nil || [message length] == 0) {
        return fallback;
    }
    return message;
}

UIWindowScene* foreground_scene()
{
    UIWindowScene* fallback = nil;
    for (UIScene* scene in [UIApplication sharedApplication].connectedScenes) {
        if (![scene isKindOfClass:[UIWindowScene class]]) {
            continue;
        }
        UIWindowScene* window_scene = (UIWindowScene*)scene;
        if (window_scene.activationState == UISceneActivationStateForegroundActive) {
            return window_scene;
        }
        if (fallback == nil
            || window_scene.activationState == UISceneActivationStateForegroundInactive) {
            fallback = window_scene;
        }
    }
    return fallback;
}

void present_alert_now(NSString* title, NSString* message)
{
    UIWindowScene* scene = foreground_scene();
    UIWindow* window = nil;
    if (scene != nil) {
        window = [[UIWindow alloc] initWithWindowScene:scene];
        window.frame = scene.coordinateSpace.bounds;
    } else {
        window = [[UIWindow alloc] initWithFrame:[UIScreen mainScreen].bounds];
    }
    // Kept in a static so the window outlives the nested run loop below under
    // both ARC and manual reference counting; replaced on the next alert.
    g_alert_window = window;
    window.windowLevel = UIWindowLevelAlert + 1;

    UIViewController* controller = [[UIViewController alloc] init];
    controller.view.backgroundColor = [UIColor blackColor];
    window.rootViewController = controller;
    [window makeKeyAndVisible];

    __block bool dismissed = false;
    UIAlertController* alert = [UIAlertController alertControllerWithTitle:title
                                                                   message:message
                                                            preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"Close"
                                              style:UIAlertActionStyleDefault
                                            handler:^(UIAlertAction* action) {
                                                dismissed = true;
                                                [window setHidden:YES];
                                                CFRunLoopStop(CFRunLoopGetMain());
                                            }]];
    [controller presentViewController:alert animated:NO completion:nil];

    // The caller runs on the main thread inside SDL's run loop; run it until
    // the alert is dismissed. Loop on the dismissed flag so a stale stop left
    // behind by a nested UIKit loop cannot cut the alert short.
    while (!dismissed) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 60.0, false);
    }

    [window setHidden:YES];
    window.rootViewController = nil;
}

void present_alert(NSString* title, NSString* message)
{
    title = sanitized_message(title, @"Cannot start the game");
    message = sanitized_message(message, @"The game could not start.");

    if (!is_main_thread()) {
        // Capture copies: the caller's autorelease pool may drain first.
        NSString* queued_title = [title copy];
        NSString* queued_message = [message copy];
        dispatch_to_main_async(^{
            @autoreleasepool {
                present_alert(queued_title, queued_message);
            }
        });
        return;
    }

    @autoreleasepool {
        if (g_alert_presenting) {
            if (g_alert_queue == nil) {
                g_alert_queue = [[NSMutableArray alloc] init];
            }
            [g_alert_queue addObject:@[title, message]];
            return;
        }

        g_alert_presenting = true;
        NSString* next_title = title;
        NSString* next_message = message;
        while (next_message != nil) {
            present_alert_now(next_title, next_message);
            next_title = nil;
            next_message = nil;
            if ([g_alert_queue count] > 0) {
                NSArray* pair = [g_alert_queue objectAtIndex:0];
                [g_alert_queue removeObjectAtIndex:0];
                next_title = [pair objectAtIndex:0];
                next_message = [pair objectAtIndex:1];
            }
        }
        g_alert_presenting = false;
    }
}

NSString* string_from_c(const char* text, NSString* fallback)
{
    if (text == nullptr || text[0] == '\0') {
        return fallback;
    }
    // Invalid UTF-8 converts to nil; never present a nil message.
    NSString* converted = [NSString stringWithUTF8String:text];
    return converted != nil && [converted length] > 0 ? converted : fallback;
}

} // namespace

extern "C" void fallout_ios_show_blocking_message(const char* title, const char* message)
{
    @autoreleasepool {
        present_alert(string_from_c(title, @"Cannot start the game"),
            string_from_c(message, @"The game could not start."));
    }
}

// Called by an engine adapter whose start-up failed. The launcher window is
// already gone at this point, so without this the app would simply close with
// no explanation. Returns after dismissal; the host then re-presents the
// launcher instead of the process exiting.
extern "C" void fallout_ios_report_engine_failure(const char* message)
{
    g_failure_reported.store(true, std::memory_order_release);
    if (g_engine_state.load(std::memory_order_acquire) == EngineState::Running) {
        // The engine is failing: stop forwarding overlay/lifecycle calls to
        // it while the alert's nested run loop is up.
        g_engine_state.store(EngineState::Stopping, std::memory_order_release);
    }
    @autoreleasepool {
        NSString* text = string_from_c(message, @"The game could not start.");
        if (g_engine_has_run.load(std::memory_order_acquire)
            || g_engine_state.load(std::memory_order_acquire) == EngineState::Running) {
            text = [text stringByAppendingString:
                @"\n\nClose VaultOS completely and reopen it before playing again."];
        }
        present_alert(@"Cannot start the game", text);
    }
}

// MARK: - Launcher run loop
//
// Each launcher session gets a generation number. fallout_launcher_finish
// finishes only the current generation and only once, so a duplicate or stale
// finish cannot stop a later session (or an unrelated nested loop), and the
// wait is woken through a run-loop source instead of polling at 10 Hz.
// Swift sequencing (finish is only sent from a Play tap while the loop is
// running) means a finish cannot legitimately arrive before its session
// starts; one that does is indistinguishable from a stale duplicate and is
// ignored - a session token in launcher.h would be needed to tell them apart.

namespace {

std::mutex g_launcher_mutex;
uint64_t g_launcher_generation = 0;
uint64_t g_launcher_finished_generation = 0;
bool g_should_launch_game = false;
std::atomic<CFRunLoopSourceRef> g_launcher_wake_source{nullptr};

void launcher_wake_perform(void* info)
{
    (void)info;
}

CFRunLoopSourceRef launcher_wake_source()
{
    CFRunLoopSourceRef source = g_launcher_wake_source.load(std::memory_order_acquire);
    if (source != nullptr) {
        return source;
    }
    CFRunLoopSourceContext context = {};
    context.perform = launcher_wake_perform;
    source = CFRunLoopSourceCreate(kCFAllocatorDefault, 0, &context);
    if (source != nullptr) {
        CFRunLoopAddSource(CFRunLoopGetMain(), source, kCFRunLoopDefaultMode);
        g_launcher_wake_source.store(source, std::memory_order_release);
    }
    return source;
}

} // namespace

extern "C" void fallout_ios_run_launcher_loop(void)
{
    if (!is_main_thread()) {
        // The launcher is UIKit; its wait belongs on the main run loop.
        dispatch_sync(dispatch_get_main_queue(), ^{
            fallout_ios_run_launcher_loop();
        });
        return;
    }

    uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(g_launcher_mutex);
        // A launcher session starts undecided: a Play from an earlier session
        // must never leave the engine booting behind a launcher that is still
        // on screen.
        generation = ++g_launcher_generation;
        g_should_launch_game = false;
    }
    launcher_wake_source();

    // CFRunLoopRunInMode returns for reasons of its own - a nested UIKit loop
    // can leave a stop behind - and the engine would take that as the
    // handover and boot behind the visible launcher. Only a finish for this
    // generation ends the wait, so a touch in a settings sheet can never
    // start the game. The timeout is only a safety net; finish signals the
    // wake source, so this does not poll.
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(g_launcher_mutex);
            if (g_launcher_finished_generation == generation) {
                return;
            }
        }
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 3600.0, true);
    }
}

extern "C" void fallout_launcher_finish(int launch_game)
{
    {
        std::lock_guard<std::mutex> lock(g_launcher_mutex);
        if (g_launcher_finished_generation == g_launcher_generation) {
            // Already finished this session (or no session has started): a
            // duplicate/stale finish must not decide the next session.
            return;
        }
        g_launcher_finished_generation = g_launcher_generation;
        g_should_launch_game = launch_game != 0;
    }

    CFRunLoopSourceRef source = g_launcher_wake_source.load(std::memory_order_acquire);
    if (source != nullptr) {
        CFRunLoopSourceSignal(source);
    }
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

extern "C" int fallout_ios_should_launch_game(void)
{
    std::lock_guard<std::mutex> lock(g_launcher_mutex);
    return g_should_launch_game ? 1 : 0;
}

// MARK: - Host callbacks handed to the engine
//
// Each callback installs its own autorelease pool: they are called from the
// engine's loop, which may run for hours without returning to a pool drain.
// UIKit/AVAudioPlayer-touching callbacks bounce to the main queue when called
// off it; on the main thread they run synchronously, preserving the overlay
// refresh semantics the engine expects between frames.

namespace {

void call_swift_on_main(void (*function)(void))
{
    if (is_main_thread()) {
        @autoreleasepool {
            function();
        }
    } else {
        dispatch_to_main_async(^{
            @autoreleasepool {
                function();
            }
        });
    }
}

void host_install_controls(void)
{
    call_swift_on_main(fallout_ios_install_game_controls);
}

void host_menu_music_start(void)
{
    call_swift_on_main(fallout_ios_menu_music_start);
}

void host_menu_music_stop(void)
{
    call_swift_on_main(fallout_ios_menu_music_stop);
}

void host_refresh_controls(void)
{
    call_swift_on_main(fallout_ios_refresh_game_controls);
}

void host_auto_save_failed(void)
{
    call_swift_on_main(fallout_ios_auto_save_failed);
}

// Per-game launcher setting for the game captured at launch. A missing or
// wrong-typed value falls back to the default instead of being coerced.
int32_t host_setting(NSString* suffix, int32_t fallback, int32_t minimum, int32_t maximum)
{
    @autoreleasepool {
        Game game = g_active_game.load(std::memory_order_acquire);
        if (game == Game::None) {
            return fallback;
        }
        NSString* identifier = game == Game::Fallout2 ? @"fallout2" : @"fallout1";
        NSString* key = [NSString stringWithFormat:@"launcher.%@.%@", identifier, suffix];
        id value = [[NSUserDefaults standardUserDefaults] objectForKey:key];
        if (![value isKindOfClass:[NSNumber class]]) {
            return fallback;
        }
        NSInteger number = [(NSNumber*)value integerValue];
        if (number < minimum) {
            number = minimum;
        } else if (number > maximum) {
            number = maximum;
        }
        return (int32_t)number;
    }
}

// How often the game writes its own quick save, in minutes, read from the
// launcher's settings for the game that is running. Zero is off.
int32_t host_auto_save_minutes(void)
{
    return host_setting(@"autoSaveMinutes", 5, 0, 10);
}

// How far around the player the white item glow reaches, in hexes, read from
// the launcher's settings for the game that is running. Zero is off.
int32_t host_glow_distance(void)
{
    return host_setting(@"glowDistance", 4, 0, 6);
}

} // namespace

extern "C" void fallout_ios_hide_keyboard(void)
{
    if (!is_main_thread()) {
        dispatch_to_main_async(^{
            fallout_ios_hide_keyboard();
        });
        return;
    }
    @autoreleasepool {
        [[UIApplication sharedApplication] sendAction:@selector(resignFirstResponder)
                                                   to:nil
                                                 from:nil
                                             forEvent:nil];
    }
}

namespace {

void host_hide_keyboard(void)
{
    fallout_ios_hide_keyboard();
}

// The host table handed to the engine, in fallout_engine.h field order.
const FalloutEngineHost* engine_host()
{
    static const FalloutEngineHost host = {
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
    return &host;
}

// MARK: - Engine loading

// Fallout 1 keeps the Documents folder it has always used, so existing
// installations and saves stay put. Fallout 2 gets its own folder, which
// gives it a separate working directory, configuration, install data and
// SAVEGAME. Returns nil when Documents is missing: persistent install/save
// data must never silently land in purgeable temporary storage.
NSString* install_directory_for_game(Game game, NSString* documents)
{
    if (documents == nil) {
        return nil;
    }
    if (game == Game::Fallout2) {
        return [documents stringByAppendingPathComponent:@"Fallout2"];
    }
    return documents;
}

NSString* fallout2_framework_path()
{
    NSString* frameworks = [[NSBundle mainBundle] privateFrameworksPath];
    if (frameworks == nil) {
        return nil;
    }
    return [frameworks stringByAppendingPathComponent:@"Fallout2Engine.framework/Fallout2Engine"];
}

// The dlopen handle is cached for the life of the process: re-dlopen'ing on
// every launch leaked a handle reference each time, and dlclose'ing an engine
// framework whose Objective-C classes/constructors have run is not safe.
void* g_fallout2_handle = nullptr;
const FalloutEngineAPI* g_fallout2_api = nullptr;
bool g_fallout2_api_unusable = false;

NSString* dlerror_reason()
{
    const char* error = dlerror();
    if (error == nullptr) {
        return @"unknown error";
    }
    NSString* reason = [NSString stringWithUTF8String:error];
    return reason != nil && [reason length] > 0 ? reason : @"unknown error";
}

// Fallout 1 is part of this executable. Fallout 2 is loaded from the app
// bundle; RTLD_LOCAL keeps its symbols out of the global namespace. Loader
// detail (which contains full bundle/container paths) is logged with
// os_log privacy redaction
// and never put in the player-facing message.
const FalloutEngineAPI* load_engine(Game game, NSString** failure)
{
    NSString* __autoreleasing dummy = nil;
    if (failure == nullptr) {
        failure = &dummy;
    }
    *failure = nil;

    if (game == Game::Fallout1) {
        const FalloutEngineAPI* engine = fallout_engine_api();
        if (engine == nullptr) {
            *failure = @"The Fallout engine is missing from this build.";
            return nullptr;
        }
        return engine;
    }

    if (g_fallout2_api != nullptr) {
        return g_fallout2_api;
    }
    if (g_fallout2_api_unusable) {
        *failure = @"The Fallout 2 engine in this build is not usable.";
        return nullptr;
    }

    if (g_fallout2_handle == nullptr) {
        NSString* path = fallout2_framework_path();
        if (path == nil || ![[NSFileManager defaultManager] fileExistsAtPath:path]) {
            NSLog(@"Fallout 2 engine framework is missing from the bundle");
            *failure = @"This build does not contain the Fallout 2 engine.";
            return nullptr;
        }

        dlerror(); // Clear any stale error before the call.
        void* handle = dlopen([path fileSystemRepresentation], RTLD_NOW | RTLD_LOCAL);
        if (handle == nullptr) {
            os_log_error(OS_LOG_DEFAULT, "Cannot load Fallout 2 engine: %{private}@", dlerror_reason());
            *failure = @"The Fallout 2 engine could not be loaded. "
                "Close and reopen VaultOS; if this keeps happening, reinstall the app.";
            return nullptr;
        }
        g_fallout2_handle = handle;
        // The image is in the process now, constructors and all: this process
        // is claimed for Fallout 2 even if the API check below fails.
        g_claimed_game.store(Game::Fallout2, std::memory_order_release);
    }

    dlerror();
    typedef const FalloutEngineAPI* (*EngineApiFunction)(void);
    EngineApiFunction get_api = (EngineApiFunction)dlsym(g_fallout2_handle, "fallout_engine_api");
    if (get_api == nullptr) {
        os_log_error(OS_LOG_DEFAULT, "Fallout 2 engine does not export fallout_engine_api: %{private}@", dlerror_reason());
        g_fallout2_api_unusable = true;
        *failure = @"The Fallout 2 engine in this build is not usable.";
        return nullptr;
    }

    const FalloutEngineAPI* engine = get_api();
    if (engine == nullptr) {
        NSLog(@"Fallout 2 engine returned no API table");
        g_fallout2_api_unusable = true;
        *failure = @"The Fallout 2 engine in this build is not usable.";
        return nullptr;
    }

    g_fallout2_api = engine;
    return engine;
}

bool engine_api_is_usable(const FalloutEngineAPI* engine, Game game)
{
    if (engine == nullptr
        || engine->abi_version != FALLOUT_ENGINE_ABI_VERSION
        || engine->identifier == nullptr
        || engine->run == nullptr
        || engine->set_install_dir == nullptr
        || engine->set_host == nullptr) {
        return false;
    }
    const char* expected = game == Game::Fallout2 ? "fallout2" : "fallout1";
    return std::strcmp(engine->identifier, expected) == 0;
}

void clear_launch_attempt()
{
    g_engine.store(nullptr, std::memory_order_release);
    g_engine_state.store(EngineState::Idle, std::memory_order_release);
    g_active_game.store(Game::None, std::memory_order_release);
    g_requested_slot.store(0, std::memory_order_release);
}

void consume_requested_slot(const FalloutEngineAPI* engine)
{
    const int slot = g_requested_slot.exchange(0, std::memory_order_acq_rel);
    if (slot == 0) {
        return;
    }
    if (!valid_slot(slot)) {
        NSLog(@"Ignoring out-of-range requested save slot %d", slot);
        return;
    }
    if (engine != nullptr && engine->request_load_slot != nullptr) {
        engine->request_load_slot(slot);
    } else {
        NSLog(@"Engine cannot take a requested save slot; starting at its menu");
    }
}

} // namespace

extern "C" int fallout_ios_launch_selected_engine(int argc, char** argv)
{
    if (!is_main_thread()) {
        NSLog(@"Engine launch attempted off the main thread; refusing");
        g_requested_slot.store(0, std::memory_order_release);
        present_alert(@"Cannot start the game",
            @"The game could not start. Close and reopen VaultOS and try again.");
        return 1;
    }
    if (argc < 0 || (argc > 0 && argv == nullptr)) {
        NSLog(@"Engine launch attempted with invalid arguments; refusing");
        g_requested_slot.store(0, std::memory_order_release);
        present_alert(@"Cannot start the game",
            @"The game could not start. Close and reopen VaultOS and try again.");
        return 1;
    }

    if (g_engine_state.load(std::memory_order_acquire) != EngineState::Idle) {
        // Re-entrant launch while an engine is loaded/running/stopping:
        // refuse without touching the live engine's published state.
        NSLog(@"Engine launch attempted while another launch is in progress; refusing");
        g_requested_slot.store(0, std::memory_order_release);
        present_alert(@"Cannot start the game",
            @"The game is already starting. Close and reopen VaultOS if it does not appear.");
        return 1;
    }

    g_failure_reported.store(false, std::memory_order_release);

    const FalloutEngineAPI* engine = nullptr;
    Game game = Game::None;
    char saved_cwd[4096] = {0};
    bool have_saved_cwd = false;
    bool changed_cwd = false;

    // Setup runs in its own pool, drained before the engine starts: no
    // autorelease pool wraps the engine run itself.
    @autoreleasepool {
        // Which game the launcher selected. A missing value is a fresh
        // install (Fallout 1); a present but wrong-typed/unknown value is
        // corruption and fails visibly instead of silently booting Fallout 1.
        id stored = [[NSUserDefaults standardUserDefaults] objectForKey:@"launcher.game"];
        if (stored == nil || [stored isEqual:@"fallout1"]) {
            game = Game::Fallout1;
        } else if ([stored isEqual:@"fallout2"]) {
            game = Game::Fallout2;
        } else {
            NSLog(@"Stored game selection is not a known game; refusing to guess");
            clear_launch_attempt();
            present_alert(@"Cannot start the game",
                @"VaultOS could not tell which game was selected. Pick the game again "
                "in the launcher, then tap Play.");
            return 1;
        }

        // One engine run per process, and one claimed engine image per
        // process. Refuse before loading or touching anything else.
        const Game claimed = g_claimed_game.load(std::memory_order_acquire);
        if (g_engine_has_run.load(std::memory_order_acquire)
            || (claimed != Game::None && claimed != game)) {
            clear_launch_attempt();
            present_alert(@"Close and reopen VaultOS",
                @"VaultOS can only start the game once each time it is opened, so the "
                "previous game cannot leak into the next one. Close VaultOS completely "
                "and reopen it to play again. Your saves and settings are kept, and "
                "installs and settings still work here.");
            return 1;
        }
        NSString* failure = nil;
        engine = load_engine(game, &failure);
        if (!engine_api_is_usable(engine, game)) {
            NSLog(@"The selected engine does not match the launcher's engine ABI");
            clear_launch_attempt();
            present_alert(@"Cannot start the game",
                failure != nil ? failure
                               : @"The selected engine does not match this launcher version.");
            return 1;
        }

        // Claim this process for the validated engine and publish it as
        // Loaded. Forwarders stay gated until Running.
        g_claimed_game.store(game, std::memory_order_release);
        g_active_game.store(game, std::memory_order_release);
        g_engine.store(engine, std::memory_order_release);
        g_engine_state.store(EngineState::Loaded, std::memory_order_release);

        // Persistent data needs real Documents; never fall back to temporary
        // storage for installs/saves.
        NSString* documents = documents_directory();
        if (documents == nil) {
            NSLog(@"Documents folder not found; refusing to start the engine");
            clear_launch_attempt();
            present_alert(@"Cannot start the game",
                @"VaultOS could not find its Documents folder, so the game cannot start. "
                "Close and reopen VaultOS; if this keeps happening, reinstall the app.");
            return 1;
        }

        // Support folder + crash path first, checked: the engine must not
        // start with its log/crash reporting pointing at a folder that could
        // not be created, or at a truncated path.
        if (fallout_ios_prepare_crash_path() == 0) {
            clear_launch_attempt();
            present_alert(@"Cannot start the game",
                @"VaultOS could not prepare its support folder, so the game cannot start. "
                "Check that the device has free storage and that no file or link is "
                "sitting where the VaultOS folder should be, then try again.");
            return 1;
        }

        NSString* install_directory = install_directory_for_game(game, documents);
        NSString* directory_failure = nil;
        if (!ensure_directory(install_directory, game == Game::Fallout2, &directory_failure)) {
            clear_launch_attempt();
            present_alert(@"Cannot start the game", directory_failure);
            return 1;
        }

        const char* install_path = [install_directory fileSystemRepresentation];
        if (install_path == nullptr || std::strlen(install_path) >= 4096) {
            NSLog(@"Install folder path is too long for the engine");
            clear_launch_attempt();
            present_alert(@"Cannot start the game",
                @"The game's folder path is too long for the engine to use, so the game "
                "cannot start. Close and reopen VaultOS; if this keeps happening, "
                "reinstall the app.");
            return 1;
        }

        // Save the working directory so it can be restored after the run:
        // the engine changes into its install folder, and relative-path code
        // in the next launcher session must not resolve inside the previous
        // game's folder.
        have_saved_cwd = getcwd(saved_cwd, sizeof(saved_cwd)) != nullptr;
        if (!have_saved_cwd) {
            // Fall back to restoring Documents, the host's working directory.
            const int written = std::snprintf(saved_cwd, sizeof(saved_cwd), "%s",
                [documents fileSystemRepresentation]);
            have_saved_cwd = written >= 0 && (size_t)written < sizeof(saved_cwd);
        }

        engine->set_host(engine_host());
        engine->set_install_dir(install_path);

        // The save the launcher picked, given to the engine only now that it
        // knows its host and install folder.
        consume_requested_slot(engine);
        g_engine_state.store(EngineState::Ready, std::memory_order_release);

        // Change into the install folder ourselves, checked, so the engine
        // cannot silently run in the previous working directory if its own
        // chdir fails. The engine's chdir to the same folder then succeeds.
        if (chdir(install_path) != 0) {
NSLog(@"Cannot change into the install folder: %s", std::strerror(errno));
            clear_launch_attempt();
            present_alert(@"Cannot start the game",
                @"VaultOS could not open the game's folder, so the game cannot start. "
                "Check the game's folder in the Files app and try again.");
            return 1;
        }
        changed_cwd = true;

        // Fallout 1 installs the overlay itself from svga_init, once its
        // window exists. Installing it earlier attached UIKit views to SDL's
        // window while SDL was still creating it, which is the re-entrancy
        // that crashed with a log stopping wherever it happened to be.
        // Fallout 2 never calls back after creating its window, so it is set
        // up from here. Forwarders are still gated (Ready, not Running), so
        // overlay queries during setup get "unavailable" defaults.
        if (game != Game::Fallout1) {
            host_install_controls();
            // A slot requested re-entrantly during overlay setup is still
            // delivered before the engine starts.
            consume_requested_slot(engine);
        }
    }

    g_engine_has_run.store(true, std::memory_order_release);
    g_engine_state.store(EngineState::Running, std::memory_order_release);
    const int result = engine->run(argc, argv);

    // The engine has shut itself down (or failed): stop forwarding to it
    // before anything else, restore the working directory, then surface a
    // failure the engine did not already explain. The host re-presents the
    // launcher afterwards; a further Play is refused by the guard above.
    g_engine_state.store(EngineState::Stopping, std::memory_order_release);

    @autoreleasepool {
        if (changed_cwd && have_saved_cwd && chdir(saved_cwd) != 0) {
NSLog(@"Cannot restore the working directory after the engine run: %s", std::strerror(errno));
            NSString* documents = documents_directory();
            if (documents == nil
                || chdir([documents fileSystemRepresentation]) != 0) {
                NSLog(@"Working directory could not be restored to Documents either");
            }
        }

        if (result != 0 && !g_failure_reported.load(std::memory_order_acquire)) {
            NSLog(@"Engine exited with status %d without reporting a failure", result);
            present_alert(@"The game stopped",
                @"The game stopped while starting up or running. Its files may be "
                "missing or damaged; importing the game again from the launcher's "
                "HOME page can repair them. Close VaultOS completely and reopen it "
                "before playing again.");
        }
    }

    clear_launch_attempt();
    return result;
}

// MARK: - In-game controls
//
// These are called by the Swift overlay. They forward to the running engine
// and stay harmless before it starts and after it stops. See the threading
// note at the top of the file: void forwarders bounce off-main calls to the
// main queue, queries return their unavailable value off-main.

namespace {

// Runs `body` against the running engine on the main thread, now if already
// there, otherwise queued (where the lifecycle is re-checked).
template <typename Body>
void forward_void(Body body)
{
    if (!is_main_thread()) {
        dispatch_to_main_async(^{
            forward_void(body);
        });
        return;
    }
    const FalloutEngineAPI* engine = running_engine();
    if (engine != nullptr) {
        body(engine);
    }
}

template <typename Body>
int forward_query(int unavailable, Body body)
{
    if (!is_main_thread()) {
        return unavailable;
    }
    const FalloutEngineAPI* engine = running_engine();
    return engine != nullptr ? body(engine) : unavailable;
}

} // namespace

extern "C" void fallout_ios_camera_pan(double x, double y)
{
    if (!std::isfinite(x) || !std::isfinite(y)) {
        return;
    }
    forward_void([x, y](const FalloutEngineAPI* engine) {
        if (engine->camera_pan != nullptr) {
            engine->camera_pan(x, y);
        }
    });
}

extern "C" void fallout_ios_camera_stop(void)
{
    forward_void([](const FalloutEngineAPI* engine) {
        if (engine->camera_stop != nullptr) {
            engine->camera_stop();
        }
    });
}

extern "C" void fallout_ios_request_load_slot(int slot)
{
    if (!valid_slot(slot)) {
        // An invalid request clears any pending one instead of lingering.
        g_requested_slot.store(0, std::memory_order_release);
        NSLog(@"Ignoring out-of-range requested save slot %d", slot);
        return;
    }

    if (g_engine_state.load(std::memory_order_acquire) == EngineState::Running) {
        forward_void([slot](const FalloutEngineAPI* engine) {
            if (engine->request_load_slot != nullptr) {
                engine->request_load_slot(slot);
            }
        });
        return;
    }
    if (g_engine_state.load(std::memory_order_acquire) == EngineState::Stopping) {
        NSLog(@"Ignoring save slot request while the engine is stopping");
        return;
    }
    // Before the engine exists (the launcher's Play path): kept until the
    // engine is ready, then consumed by the launch path.
    g_requested_slot.store(slot, std::memory_order_release);
}

extern "C" void fallout_ios_right_click(void)
{
    forward_void([](const FalloutEngineAPI* engine) {
        if (engine->right_click != nullptr) {
            engine->right_click();
        }
    });
}

extern "C" void fallout_ios_back(void)
{
    forward_void([](const FalloutEngineAPI* engine) {
        if (engine->back != nullptr) {
            engine->back();
        }
    });
}

extern "C" void fallout_ios_set_cursor_speed(double value)
{
    if (!std::isfinite(value)) {
        return;
    }
    forward_void([value](const FalloutEngineAPI* engine) {
        if (engine->set_cursor_speed != nullptr) {
            engine->set_cursor_speed(value);
        }
    });
}

extern "C" int fallout_ios_cursor_mode(void)
{
    return forward_query(0, [](const FalloutEngineAPI* engine) {
        return engine->cursor_mode != nullptr ? engine->cursor_mode() : 0;
    });
}

extern "C" void fallout_ios_screen_size(int* width, int* height)
{
    // Null outputs are replaced with dummies before forwarding: the engine
    // is not required to null-check them.
    int dummy_width = 0;
    int dummy_height = 0;
    int* out_width = width != nullptr ? width : &dummy_width;
    int* out_height = height != nullptr ? height : &dummy_height;
    *out_width = 0;
    *out_height = 0;

    if (!is_main_thread()) {
        return;
    }
    const FalloutEngineAPI* engine = running_engine();
    if (engine != nullptr && engine->screen_size != nullptr) {
        engine->screen_size(out_width, out_height);
    }
}

// Actions 0..31: 0 inventory, 1 map, 2 character, 3 pip-boy, 4 skilldex,
// 5 end combat, 6 skip turn, 7 swap the active hand/weapon, 8 reload,
// 9 fire mode, and the dialogue/barter/combat/pick-amount actions above 9
// that the overlay and engine adapters define. Out-of-range actions are
// refused here instead of reaching engine logic.
extern "C" int fallout_ios_action_available(int action)
{
    if (!valid_action(action)) {
        return 0;
    }
    return forward_query(0, [action](const FalloutEngineAPI* engine) {
        return engine->action_available != nullptr ? engine->action_available(action) : 0;
    });
}

extern "C" void fallout_ios_press_action(int action)
{
    if (!valid_action(action)) {
        return;
    }
    forward_void([action](const FalloutEngineAPI* engine) {
        if (engine->press_action != nullptr) {
            engine->press_action(action);
        }
    });
}

extern "C" int fallout_ios_fire_mode(void)
{
    return forward_query(-1, [](const FalloutEngineAPI* engine) {
        return engine->fire_mode != nullptr ? engine->fire_mode() : -1;
    });
}

extern "C" void fallout_ios_fire_mode_next(void)
{
    forward_void([](const FalloutEngineAPI* engine) {
        if (engine->fire_mode_next != nullptr) {
            engine->fire_mode_next();
        }
    });
}

extern "C" void fallout_ios_center_cursor(void)
{
    forward_void([](const FalloutEngineAPI* engine) {
        if (engine->center_cursor != nullptr) {
            engine->center_cursor();
        }
    });
}

extern "C" void fallout_ios_map_view(void)
{
    forward_void([](const FalloutEngineAPI* engine) {
        if (engine->map_view_toggle != nullptr) {
            engine->map_view_toggle();
        }
    });
}

extern "C" int fallout_ios_in_game(void)
{
    return forward_query(0, [](const FalloutEngineAPI* engine) {
        return engine->in_game != nullptr ? engine->in_game() : 0;
    });
}

extern "C" int fallout_ios_movie_state(void)
{
    return forward_query(0, [](const FalloutEngineAPI* engine) {
        return engine->movie_state != nullptr ? engine->movie_state() : 0;
    });
}

extern "C" void fallout_ios_pickup_feedback(void)
{
    // Coalesced: at most one impact per 80 ms, from one reused generator
    // kept prepared, instead of a fresh generator and a queued block per
    // pickup event arriving late and bunched.
    static std::atomic<bool> pending{false};
    if (pending.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    dispatch_to_main_async(^{
        pending.store(false, std::memory_order_release);
        @autoreleasepool {
            static UIImpactFeedbackGenerator* generator = nil;
            static NSTimeInterval last_impact = 0;
            const NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
            if (now - last_impact < 0.08) {
                return;
            }
            last_impact = now;
            if (generator == nil) {
                generator = [[UIImpactFeedbackGenerator alloc]
                    initWithStyle:UIImpactFeedbackStyleLight];
            }
            [generator impactOccurred];
            [generator prepare];
        }
    });
}

extern "C" int fallout_ios_screen(void)
{
    return forward_query(0, [](const FalloutEngineAPI* engine) {
        return engine->screen != nullptr ? engine->screen() : 0;
    });
}

extern "C" int fallout_ios_quick_save(void)
{
    return forward_query(-2, [](const FalloutEngineAPI* engine) {
        return engine->quick_save != nullptr ? engine->quick_save() : -2;
    });
}

// The recovery save when the app leaves the foreground, and the note that it
// is back. The engine writes one save per background session, so the
// notifications iOS sends in a row do not write the same game several times.
extern "C" int fallout_ios_background_save(void)
{
    if (!is_main_thread()) {
        // A lifecycle save must not be dropped or reordered behind other
        // main-queue work, so wait for the main thread to run it. Traced
        // callers already deliver this on the main queue.
        __block int result = 0;
        dispatch_sync(dispatch_get_main_queue(), ^{
            result = fallout_ios_background_save();
        });
        return result;
    }
    const FalloutEngineAPI* engine = running_engine();
    return engine != nullptr && engine->background_save != nullptr
        ? engine->background_save()
        : 0;
}

extern "C" void fallout_ios_background_return(void)
{
    forward_void([](const FalloutEngineAPI* engine) {
        if (engine->background_return != nullptr) {
            engine->background_return();
        }
    });
}

namespace {

int forward_rect(int* x, int* y, int* width, int* height,
    int (*FalloutEngineAPI::*member)(int*, int*, int*, int*))
{
    int dummy_x = 0;
    int dummy_y = 0;
    int dummy_width = 0;
    int dummy_height = 0;
    int* out_x = x != nullptr ? x : &dummy_x;
    int* out_y = y != nullptr ? y : &dummy_y;
    int* out_width = width != nullptr ? width : &dummy_width;
    int* out_height = height != nullptr ? height : &dummy_height;
    *out_x = 0;
    *out_y = 0;
    *out_width = 0;
    *out_height = 0;

    if (!is_main_thread()) {
        return 0;
    }
    const FalloutEngineAPI* engine = running_engine();
    if (engine == nullptr || engine->*member == nullptr) {
        return 0;
    }
    return (engine->*member)(out_x, out_y, out_width, out_height);
}

} // namespace

extern "C" int fallout_ios_menu_rect(int* x, int* y, int* width, int* height)
{
    return forward_rect(x, y, width, height, &FalloutEngineAPI::menu_rect);
}

extern "C" int fallout_ios_quick_save_serial(void)
{
    return forward_query(0, [](const FalloutEngineAPI* engine) {
        return engine->quick_save_serial != nullptr ? engine->quick_save_serial() : 0;
    });
}

extern "C" int fallout_ios_action_button_rect(int action, int* x, int* y, int* width, int* height)
{
    int dummy_x = 0;
    int dummy_y = 0;
    int dummy_width = 0;
    int dummy_height = 0;
    int* out_x = x != nullptr ? x : &dummy_x;
    int* out_y = y != nullptr ? y : &dummy_y;
    int* out_width = width != nullptr ? width : &dummy_width;
    int* out_height = height != nullptr ? height : &dummy_height;
    *out_x = 0;
    *out_y = 0;
    *out_width = 0;
    *out_height = 0;

    if (!valid_action(action) || !is_main_thread()) {
        return 0;
    }
    const FalloutEngineAPI* engine = running_engine();
    if (engine == nullptr || engine->action_button_rect == nullptr) {
        return 0;
    }
    return engine->action_button_rect(action, out_x, out_y, out_width, out_height);
}

extern "C" int fallout_ios_aim_chance(int slot)
{
    if (!valid_aim_slot(slot)) {
        return -1;
    }
    return forward_query(-1, [slot](const FalloutEngineAPI* engine) {
        return engine->aim_chance != nullptr ? engine->aim_chance(slot) : -1;
    });
}

extern "C" int fallout_ios_aim_row_rect(int slot, int* x, int* y, int* width, int* height)
{
    int dummy_x = 0;
    int dummy_y = 0;
    int dummy_width = 0;
    int dummy_height = 0;
    int* out_x = x != nullptr ? x : &dummy_x;
    int* out_y = y != nullptr ? y : &dummy_y;
    int* out_width = width != nullptr ? width : &dummy_width;
    int* out_height = height != nullptr ? height : &dummy_height;
    *out_x = 0;
    *out_y = 0;
    *out_width = 0;
    *out_height = 0;

    if (!valid_aim_slot(slot) || !is_main_thread()) {
        return 0;
    }
    const FalloutEngineAPI* engine = running_engine();
    if (engine == nullptr || engine->aim_row_rect == nullptr) {
        return 0;
    }
    return engine->aim_row_rect(slot, out_x, out_y, out_width, out_height);
}

extern "C" void fallout_ios_aim_press(int slot)
{
    if (!valid_aim_slot(slot)) {
        return;
    }
    forward_void([slot](const FalloutEngineAPI* engine) {
        if (engine->aim_press != nullptr) {
            engine->aim_press(slot);
        }
    });
}

extern "C" int fallout_ios_cursor_mode_requests(void)
{
    return forward_query(0, [](const FalloutEngineAPI* engine) {
        return engine->cursor_mode_requests != nullptr ? engine->cursor_mode_requests() : 0;
    });
}

// Pause the game's SDL audio stream when the app leaves the foreground. SDL's
// device is shared by music and sound effects, so this silences both without
// closing the device or losing playback positions.
extern "C" void fallout_ios_pause_game_audio(void)
{
    forward_void([](const FalloutEngineAPI* engine) {
        if (engine->pause_audio != nullptr) {
            engine->pause_audio();
        }
    });
}

extern "C" void fallout_ios_resume_game_audio(void)
{
    forward_void([](const FalloutEngineAPI* engine) {
        if (engine->resume_audio != nullptr) {
            engine->resume_audio();
        }
    });
}

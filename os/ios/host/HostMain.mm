// The application's SDL entry point.
//
// SDL2main (linked into the app) calls SDL_UIKitRunApp, which sets up the
// UIKit application and calls SDL_main on the main thread. This replaces the
// Fallout 1 engine's own main from winmain.cc: the launcher runs first, then
// the engine selected in the launcher is started - Fallout 1 from this
// executable, Fallout 2 from the embedded framework.
//
// SDL_main is provided here and winmain.cc is not compiled on iOS, so exactly
// one entry point exists in the application.
//
// The launcher/game loop below returns to the launcher after a game ends or
// fails, so installs and settings stay reachable. Starting a game again is
// refused by the bridge (one engine run per process, see LauncherBridge.mm)
// with an explanation asking the player to close and reopen the app, rather
// than re-entering engine globals that were never proven re-entrant.

#include <SDL.h>

#import <Foundation/Foundation.h>

#include <cerrno>
#include <cstdlib>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include "host/host.h"
#include "launcher/launcher.h"

// Implemented in Swift (LauncherHost.swift). Declared here rather than in the
// Swift bridging header because it is only needed by this entry point.
extern "C" void fallout_ios_present_launcher(void);

// Also implemented in Swift: the game has ended, so its controls are taken down
// and the launcher comes back.
extern "C" void fallout_ios_game_ended(void);

// A crash leaves nothing behind that can be read back on the device, and the
// report iOS keeps for Analytics cannot be opened here. This writes the signal,
// the address that faulted and the call stack into the VaultOS folder beside the
// engine's own log, so the failing function is named in a log the player can
// send with the others. The absolute path is published by the bridge before
// this handler is installed, so launcher crashes are reported too and the
// handler never reads a relative or half-rewritten path.
namespace {

const int kHandledSignals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
const int kHandledSignalCount = (int)(sizeof(kHandledSignals) / sizeof(kHandledSignals[0]));

// Previous dispositions, so a handler installed before ours (if any) is
// chained after our report is written instead of silently discarded.
struct sigaction g_previous_handlers[kHandledSignalCount];
volatile sig_atomic_t g_handling_crash = 0;

int handled_signal_index(int signal)
{
    for (int i = 0; i < kHandledSignalCount; i++) {
        if (kHandledSignals[i] == signal) {
            return i;
        }
    }
    return -1;
}

// write() to completion: a partial write must not truncate the report header.
void write_all(int fd, const char* data, size_t length)
{
    while (length > 0) {
        const ssize_t written = write(fd, data, length);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        if (written == 0) {
            return;
        }
        data += written;
        length -= (size_t)written;
    }
}

} // namespace

static void ios_crash_handler(int signal, siginfo_t* info, void* context)
{
    // SA_RESETHAND has already restored the default disposition for this
    // signal and the mask blocks the rest, so a fault inside the handler
    // kills the process instead of re-entering. This flag is a second guard.
    if (g_handling_crash != 0) {
        _exit(128 + signal);
    }
    g_handling_crash = 1;

    // O_NOFOLLOW: a planted crash.txt symlink in user-visible Documents must
    // not let the handler truncate another in-sandbox file (the bridge also
    // removes such a link at startup). 0600: the report names addresses and
    // symbols, so it is not world-readable inside the sandbox.
    const int fd = open(fallout_ios_crash_path(),
        O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd != -1) {
        // The signal and the address are written with async-signal-safe calls
        // only; the walk below is best effort, since backtrace and
        // backtrace_symbols_fd are not async-signal-safe and can fail or stall
        // on a process that is already damaged.
        char line[128];
        char* cursor = line;
        static const char prefix[] = "signal ";
        for (const char* p = prefix; *p != '\0'; p++) {
            *cursor++ = *p;
        }

        int value = signal;
        char digits[16];
        char* end = digits + sizeof(digits);
        char* start = end;
        do {
            *--start = (char)('0' + value % 10);
            value /= 10;
        } while (value != 0);
        for (; start != end; start++) {
            *cursor++ = *start;
        }

        static const char middle[] = ", faulting address ";
        for (const char* p = middle; *p != '\0'; p++) {
            *cursor++ = *p;
        }

        static const char hex[] = "0123456789abcdef";
        uintptr_t address = info != NULL ? (uintptr_t)info->si_addr : 0;
        *cursor++ = '0';
        *cursor++ = 'x';
        bool leading = true;
        for (int shift = (int)(sizeof(uintptr_t) * 8) - 4; shift >= 0; shift -= 4) {
            int nibble = (int)((address >> shift) & 0xF);
            if (nibble != 0 || !leading) {
                *cursor++ = hex[nibble];
                leading = false;
            }
        }
        if (leading) {
            *cursor++ = '0';
        }
        *cursor++ = '\n';

        write_all(fd, line, (size_t)(cursor - line));

        // The signal and the address are on disk before the stack is unwound,
        // so a report survives even if the walk itself fails or hangs.
        fsync(fd);

        void* frames[64];
        const int count = backtrace(frames, 64);
        if (count > 0) {
            backtrace_symbols_fd(frames, count, fd);
        }
        close(fd);
    }

    // Chain a previous custom handler, if there was one, then re-raise with
    // the default disposition so the system still produces its own report
    // and the process dies by the signal instead of a plain _exit.
    const int index = handled_signal_index(signal);
    if (index >= 0) {
        const struct sigaction* previous = &g_previous_handlers[index];
        if ((previous->sa_flags & SA_SIGINFO) != 0 && previous->sa_sigaction != NULL
            && previous->sa_sigaction != ios_crash_handler) {
            previous->sa_sigaction(signal, info, context);
        } else if (previous->sa_handler != NULL
            && previous->sa_handler != SIG_DFL
            && previous->sa_handler != SIG_IGN) {
            previous->sa_handler(signal);
        }
    }

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    sigaction(signal, &action, NULL);

    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, signal);
    sigprocmask(SIG_UNBLOCK, &unblock, NULL);

    raise(signal);
    _exit(128 + signal);
}

static void ios_install_crash_handler(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = ios_crash_handler;
    // SA_RESETHAND: a second fault (including one inside the handler) takes
    // the default action instead of re-entering. The mask blocks every
    // handled signal for the duration, not just the one delivered.
    action.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigfillset(&action.sa_mask);

    for (int i = 0; i < kHandledSignalCount; i++) {
        if (sigaction(kHandledSignals[i], &action, &g_previous_handlers[i]) != 0) {
            NSLog(@"Cannot install crash handler for signal %d: %s",
                kHandledSignals[i], strerror(errno));
            memset(&g_previous_handlers[i], 0, sizeof(g_previous_handlers[i]));
            g_previous_handlers[i].sa_handler = SIG_DFL;
        }
    }
}

extern "C" int SDL_main(int argc, char** argv)
{
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");

    // Startup only: this pool must not wrap the launcher/game loop or an
    // engine run, or autoreleased objects would accumulate for the life of
    // the process. Each loop iteration and bridge callback drains its own.
    @autoreleasepool {
        NSArray* paths = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        NSString* documents = [paths count] > 0 ? [paths objectAtIndex:0] : nil;
        if (documents == nil || [documents length] == 0) {
            // Persistent installs/saves have nowhere safe to live; fail
            // visibly instead of drifting into temporary storage.
            NSLog(@"Documents folder not found at startup");
            fallout_ios_show_blocking_message("Cannot start VaultOS",
                "VaultOS could not find its Documents folder. Close and reopen "
                "VaultOS; if this keeps happening, reinstall the app.");
            return EXIT_FAILURE;
        }

        if (chdir([documents fileSystemRepresentation]) != 0) {
NSLog(@"Cannot change into Documents at startup: %s", strerror(errno));
            fallout_ios_show_blocking_message("Cannot start VaultOS",
                "VaultOS could not open its Documents folder. Close and reopen "
                "VaultOS; if this keeps happening, reinstall the app.");
            return EXIT_FAILURE;
        }

        // Publish the absolute crash path before installing the handler, so
        // even a launcher crash reports to Documents/VaultOS/crash.txt. A
        // failure here is logged and retried (and surfaced) at engine launch;
        // the launcher itself can still open so the player can fix the folder.
        if (fallout_ios_prepare_crash_path() == 0) {
            NSLog(@"Crash report path is not ready; engine launch will surface this");
        }

        ios_install_crash_handler();
    }

    for (;;) {
        @autoreleasepool {
            // Blocks until the player taps Play, then hides the launcher window.
            fallout_ios_present_launcher();
        }

        if (!fallout_ios_should_launch_game()) {
            return 0;
        }

        // Not wrapped in a pool: the bridge drains its own setup/teardown
        // pools and per-callback pools, and no pool may outlive the run.
        const int result = fallout_ios_launch_selected_engine(argc, argv);

        @autoreleasepool {
            if (result != 0) {
                // The bridge has already shown the player why (its own alert
                // or the engine's); record the code here so a silent bounce
                // back to the launcher is never the only trace.
                NSLog(@"Engine launch/run finished with status %d; returning to the launcher",
                    result);
            }

            // The game has ended (or could not start): its controls are taken
            // down and the launcher comes back. A further Play is refused by
            // the bridge's one-engine-per-process guard with an explanation.
            fallout_ios_game_ended();
        }
    }
}

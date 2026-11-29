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

#include <SDL.h>

#import <Foundation/Foundation.h>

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
// and the launcher comes back for the next Play.
extern "C" void fallout_ios_game_ended(void);

// A crash leaves nothing behind that can be read back on the device, and the
// report iOS keeps for Analytics cannot be opened here. This writes the signal,
// the address that faulted and the call stack into the VaultOS folder beside the
// engine's own log, so the failing function is named in a log the player can
// send with the others.
static void ios_crash_handler(int signal, siginfo_t* info, void* context)
{
    const int fd = open(fallout_ios_crash_path(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd != -1) {
        // The path was prepared by the launcher before the engine started. The
        // signal and the address are written with async-signal-safe calls only;
        // the walk below is best effort, since backtrace and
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

        write(fd, line, (size_t)(cursor - line));

        // The signal and the address are on disk before the stack is unwound, so
        // a report survives even if the walk itself fails.
        void* frames[64];
        const int count = backtrace(frames, 64);
        backtrace_symbols_fd(frames, count, fd);
        close(fd);
    }

    _exit(128 + signal);
}

static void ios_install_crash_handler(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = ios_crash_handler;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);

    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    sigaction(SIGILL, &action, NULL);
    sigaction(SIGFPE, &action, NULL);
    sigaction(SIGABRT, &action, NULL);
}

extern "C" int SDL_main(int argc, char** argv)
{
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");

    @autoreleasepool {
        NSArray* paths = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        if ([paths count] > 0) {
            chdir([[paths objectAtIndex:0] fileSystemRepresentation]);
        }

        ios_install_crash_handler();

        // The launcher comes first, then the game it starts. When the game ends
        // its engine has already shut itself down, so the launcher is shown
        // again rather than leaving the app on a dead screen: without this the
        // controls kept reading an engine that no longer existed, which is the
        // crash the launcher logged from a timer.
        for (;;) {
            // Blocks until the player taps Play, then hides the launcher window.
            fallout_ios_present_launcher();

            if (!fallout_ios_should_launch_game()) {
                return 0;
            }

            fallout_ios_launch_selected_engine(argc, argv);

            fallout_ios_game_ended();
        }
    }
}


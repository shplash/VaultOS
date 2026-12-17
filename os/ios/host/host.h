#ifndef FALLOUT_IOS_HOST_H_
#define FALLOUT_IOS_HOST_H_

// Internal contract between the iOS host entry point (HostMain.mm) and the
// launcher bridge (LauncherBridge.mm). Plain C linkage throughout, so this
// header is safe to include from C, C++, Objective-C++ and a Swift bridging
// header. The public launcher/overlay entry points live in
// src/launcher/launcher.h; only host/bridge-private helpers belong here.

#if defined(__cplusplus)
extern "C" {
#endif

// Implemented in LauncherBridge.mm. Loads the engine selected in the launcher
// and runs it on the main thread. Returns the engine's exit code, or 1 when
// the engine could not be started (the reason has already been shown to the
// player). Only one engine run is allowed per process; a later attempt is
// refused with an explanation instead of re-entering engine globals.
int fallout_ios_launch_selected_engine(int argc, char** argv);

// Resolves and publishes the absolute crash-report path
// (Documents/VaultOS/crash.txt), creating the support folder if needed.
// The host calls this once, before installing the crash handler, so a crash
// in the launcher itself is reported to the same place as an engine crash.
// The report lives in the user-visible VaultOS folder so the player can send
// it with the other logs; it contains the signal, faulting address and stack
// symbols, and is written owner-only (0600) without following symlinks.
// Returns 1 when the absolute path is ready, 0 when Documents is missing,
// the support folder cannot be created, or the path would be truncated.
// Safe to call again; an already-published path is left untouched.
int fallout_ios_prepare_crash_path(void);

// Shows a blocking alert with the given title and message and returns once
// the player dismisses it. NULL or non-UTF-8 strings fall back to a generic
// message. Callable from any thread: off the main thread the alert is queued
// onto the main queue instead of being dropped.
void fallout_ios_show_blocking_message(const char* title, const char* message);

// Short haptic tick when the player picks something up. Implemented in
// LauncherBridge.mm; declared here so engine code does not need a private
// redeclaration. Callable from any thread; rapid calls are coalesced.
void fallout_ios_pickup_feedback(void);

#if defined(__cplusplus)
}
#endif

#endif /* FALLOUT_IOS_HOST_H_ */

#ifndef FALLOUT_IOS_ENGINE_GLUE_H_
#define FALLOUT_IOS_ENGINE_GLUE_H_

// Helpers shared by both engine adapters. Compiled once into the app's engine and
// once into Fallout2Engine.framework, so each image has its own install path and
// host callbacks.

#include <cstddef>

#include "fallout_engine.h"

// Stores the install directory the launcher selected for this engine.
// Returns 0 on success. On truncation the stored directory is cleared and -1
// is returned, so the engine fails to start instead of running in a wrong
// (truncated) directory. A null or empty path clears it and returns 0.
int fallout_engine_set_install_dir(const char* path);

// The install directory, always with a trailing slash, or an empty string.
const char* fallout_engine_install_dir();

// A file in the launcher's own folder beside the installations, created on first
// use. Every log the app leaves for the player lives there. `name` must be a
// single path component (no separators, not "." or "..").
//
// Preferred form: writes the path into the caller's buffer, returning 0, or
// -1 (buffer cleared) for an invalid name or a path that would truncate.
int fallout_engine_support_file_into(const char* name, char* buffer, std::size_t capacity);

// Legacy form returning a pointer to one static buffer: the next call
// overwrites the previous path, so copy it or use it immediately and never
// hold two at once. Returns an empty string on error instead of a truncated
// path. New callers should use fallout_engine_support_file_into.
const char* fallout_engine_support_file(const char* name);

// Stores the host callbacks. Returns 0 on success (a null host clears them);
// a host whose abi_version does not match FALLOUT_ENGINE_ABI_VERSION is
// rejected with -1 and the previous host is kept.
int fallout_engine_set_host(const FalloutEngineHost* host);
const FalloutEngineHost* fallout_engine_host();

// Forwards to the host. Safe to call when no host is attached.
void fallout_engine_install_controls();
void fallout_engine_menu_music_start();
void fallout_engine_menu_music_stop();

// Asks the host to refresh the touch controls, at most a few times a second.
// Called from the engine's own input loop: the main thread, between frames, never
// from a timer.
void fallout_engine_refresh_controls(void);

// The same refresh without the rate limit, for the moment a movie ends: the skip
// button has to go before the engine blocks on the loading screen, and the movie's
// last frames have used up the limited call.
void fallout_engine_refresh_controls_now(void);

void fallout_engine_hide_keyboard(void);

int fallout_engine_auto_save_minutes(void);
void fallout_engine_auto_save(void);

// Hexes around the player the white item glow reaches, 0 for off. Four when no
// host is attached, which is what both engines used to keep.
int fallout_engine_glow_distance(void);

void fallout_engine_note_mode_request(void);
int fallout_engine_mode_requests(void);

void fallout_engine_auto_save_failed(void);

// Clears per-session glue state (mode-request count, refresh rate limit,
// cached support-file path) for the host's same-process relaunch loop. The
// host callbacks and install directory are deliberately kept: the launcher
// sets both before every run, after any reset the adapter does on exit.
void fallout_engine_reset_state(void);

#endif /* FALLOUT_IOS_ENGINE_GLUE_H_ */

#ifndef FALLOUT_LAUNCHER_LAUNCHER_H_
#define FALLOUT_LAUNCHER_LAUNCHER_H_

// Launcher support.
//
// The launcher accepts an archive with a Fallout installation (master.dat,
// critter.dat and the data folder, optionally nested in a top level folder),
// extracts it into an install directory and generates the configuration files
// the engine needs - `fallout.cfg` and `f1_res.ini`.
//
// This API is plain C so it can be consumed from Swift through a bridging
// header. Installation is synchronous and may take a while for a full game
// installation; call it from a background thread and poll
// `launcher_progress`/`launcher_status` for UI updates.

#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

// Games supported by the launcher.
enum {
    LAUNCHER_GAME_FALLOUT1 = 1,
    LAUNCHER_GAME_FALLOUT2 = 2,
};

// Languages supported by the engine.
enum {
    LAUNCHER_LANGUAGE_ENGLISH = 0,
    LAUNCHER_LANGUAGE_FRENCH = 1,
    LAUNCHER_LANGUAGE_GERMAN = 2,
    LAUNCHER_LANGUAGE_ITALIAN = 3,
    LAUNCHER_LANGUAGE_SPANISH = 4,
};

// Result codes.
enum {
    LAUNCHER_OK = 0,
    LAUNCHER_ERROR = -1,
};

typedef struct LauncherOptions {
    // Internal render resolution. The engine clamps these to 640x480.
    int32_t width;
    int32_t height;

    // Render at half resolution and scale up (chunky pixels).
    int32_t scale_2x;

    // Audio toggles.
    int32_t sound;
    int32_t music;
    int32_t speech;

    // Audio volumes, 0-100.
    int32_t master_volume;
    int32_t music_volume;
    int32_t sfx_volume;
    int32_t speech_volume;

    // Gameplay preferences.
    int32_t subtitles;
    int32_t always_run;

    // 0 never outlines a creature, 1 always while the cursor is a crosshair,
    // 2 only while targeting.
    int32_t target_highlight;

    // The two preferences a new game asks for, 0 easy/wimpy, 1 normal,
    // 2 hard/rough.
    int32_t game_difficulty;
    int32_t combat_difficulty;

    // One of LAUNCHER_LANGUAGE_*.
    int32_t language;

    // One of LAUNCHER_GAME_*. Selects the config filenames and the game name
    // used in diagnostics.
    int32_t game;
} LauncherOptions;

typedef struct LauncherInstallInfo {
    // Set when master.dat, critter.dat and the data folder are all present.
    int32_t installed;
    int32_t has_master_dat;
    int32_t has_critter_dat;
    int32_t has_data_folder;
    int32_t has_patch_dat;
    int32_t has_ce_dat;
    int32_t has_music;
    // Set when a SAVEGAME folder exists (saves are never touched).
    int32_t has_saves;
    // Combined size of master.dat and critter.dat, in bytes.
    int64_t data_bytes;
} LauncherInstallInfo;

// Fills `options` with the defaults used by the launcher.
void launcher_default_options(LauncherOptions* options);

// Inspects `install_dir` for game data. `info` is always fully initialized.
// `game` is one of LAUNCHER_GAME_*.
void launcher_scan(const char* install_dir, int32_t game, LauncherInstallInfo* info);

// The launcher's own saves, which have the first three slots: a manual save
// never writes them, and none of the three is written by another.
enum {
    LAUNCHER_SAVE_MANUAL = 0,
    LAUNCHER_SAVE_QUICK = 1,
    LAUNCHER_SAVE_AUTO = 2,
    LAUNCHER_SAVE_BACKGROUND = 3,
};

// Which of those saves a save is: by the slot it is in, and by the name it
// carries, since an older build's quick save can sit in another slot.
int32_t launcher_save_slot_kind(int32_t slot);
int32_t launcher_save_kind(const char* name);

// Extracts the game data from `zip_path` into `install_dir` and writes the
// configuration files. The container is read from the file rather than asked
// for: a ZIP, a 7z or RAR archive, or a game CD as an ISO, IMG, BIN or CUE,
// and an archive that holds one of those. Existing files are overwritten;
// savegames are left alone. Returns LAUNCHER_OK on success, LAUNCHER_ERROR
// otherwise.
int launcher_install_zip(const char* zip_path, const char* install_dir, const LauncherOptions* options);

// Finishes or rolls back an installation the app stopped before it completed.
// Safe to call when there is nothing to recover. Returns LAUNCHER_OK when the
// installation is usable and LAUNCHER_ERROR when it could not be repaired.
int launcher_recover_install(const char* install_dir);

// Rewrites `fallout.cfg` and `f1_res.ini` for an existing installation.
int launcher_write_options(const char* install_dir, const LauncherOptions* options);

// Adds a language pack to `install_dir/data`, where the engine looks for
// `text/<language>/...` before the archive, so a player can add a language the
// installation does not carry. The pack is the game's `text` tree, zipped at the
// root, inside one wrapper folder or inside a `data` folder; anything else it
// holds is ignored. A pack that names its folders in its own language
// (`text/FRANCAIS`, `text/DEUTSCH`) is stored under the name the engine asks
// for. `out_languages` receives one bit per LAUNCHER_LANGUAGE_* the pack carried,
// so the launcher can select one; it may be NULL. Returns LAUNCHER_OK on success.
int launcher_install_language_pack(const char* zip_path, const char* install_dir, int32_t* out_languages);

int64_t launcher_language_pack_bytes(int32_t language);
int64_t launcher_language_pack_largest(void);

// Zips the installation's SAVEGAME folder into a new archive in the game's
// Backups folder and writes its full path into `out_path`, NUL terminated.
// `game` is one of LAUNCHER_GAME_* and names the backup
// (d(day)-m(month)-(time)-fo(1/2)-bkup-(year)-#(number).zip). A backup that
// is already there is never replaced: a new one takes the next number. Returns
// LAUNCHER_ERROR when there is nothing to back up or the file cannot be
// written.
int launcher_backup_saves(const char* install_dir, int32_t game, char* out_path, int32_t out_size);

// Replaces the installation's SAVEGAME folder with the one in an archive made by
// launcher_backup_saves. Everything in the archive outside that folder is
// ignored; the caller is expected to have warned about the replacement.
int launcher_import_saves(const char* zip_path, const char* install_dir);

// The size every log the app leaves for the player is kept within: once one
// grows past the limit it is cut back to the last KEEP bytes.
enum {
    LAUNCHER_LOG_LIMIT_BYTES = 128 * 1024,
    LAUNCHER_LOG_KEEP_BYTES = 32 * 1024,
};

// Keeps a log the app leaves for the player from growing without limit: past
// `limit` bytes it is cut back to its newest `keep` bytes, from the start of a
// line, so what is left is whole and recent entries. A missing, unreadable or
// already short file is left alone.
void launcher_trim_log(const char* path, int32_t limit, int32_t keep);

// iOS game controls (implemented in Swift, input helpers in Objective-C++).
void fallout_ios_install_game_controls(void);
void fallout_ios_camera_pan(double x, double y);
void fallout_ios_camera_stop(void);
void fallout_ios_right_click(void);
void fallout_ios_back(void);
void fallout_ios_set_cursor_speed(double value);
int fallout_ios_cursor_mode(void);
void fallout_ios_screen_size(int* width, int* height);
int fallout_ios_action_available(int action);
void fallout_ios_press_action(int action);
int fallout_ios_fire_mode(void);
// Steps the attack mode on, past the reload mode the reload button covers, and
// puts the pointer in the middle of the game screen. The map's own TOWN/WORLD
// button is taken too, for the button that replaces BACK on the map.
void fallout_ios_fire_mode_next(void);
void fallout_ios_center_cursor(void);
void fallout_ios_map_view(void);
int fallout_ios_in_game(void);
int fallout_ios_movie_state(void);
int fallout_ios_screen(void);

// The engine's own quick save: 1 saved, 0 nothing to save, -1 failed, and -2
// when the running engine cannot report it.
int fallout_ios_quick_save(void);

// Tells the engine which save slot to load as the game starts, so a save picked
// in the launcher opens without going through the game's load screen.
void fallout_ios_request_load_slot(int slot);

// The rectangle, in game screen pixels, of the menu panel on screen. Returns 0
// when the game view is up, or when the engine cannot say.
int fallout_ios_menu_rect(int* x, int* y, int* width, int* height);
int fallout_ios_quick_save_serial(void);
int fallout_ios_action_button_rect(int action, int* x, int* y, int* width, int* height);

// The called shot panel: the chance printed for one of its eight slots, -1 when
// the panel is not on screen, the slot's line in game screen pixels, and the
// press that takes it.
int fallout_ios_aim_chance(int slot);
int fallout_ios_aim_row_rect(int slot, int* x, int* y, int* width, int* height);
void fallout_ios_aim_press(int slot);

int fallout_ios_cursor_mode_requests(void);
void fallout_ios_auto_save_failed(void);
void fallout_ios_menu_music_start(void);
void fallout_ios_menu_music_stop(void);
// Called from the engine's input loop, through the host callbacks, to refresh
// the on-screen controls.
void fallout_ios_refresh_game_controls(void);
// Dismisses the iOS keyboard without interrupting the engine, so a window whose
// own buttons the keyboard covers can still be closed.
void fallout_ios_hide_keyboard(void);
// Moves the game's presented frame up the given number of points, away from
// the keyboard, and back down at zero.
void fallout_ios_present_shift(double points);
void fallout_ios_pause_game_audio(void);
void fallout_ios_resume_game_audio(void);

// iOS only: writes the game's recovery save when the app leaves the foreground,
// once per background session: 1 saved, 0 nothing to save, -1 failed.
// `fallout_ios_background_return` is called when the app comes back, so the next
// background save is a new session's.
int fallout_ios_background_save(void);
void fallout_ios_background_return(void);

// Installation progress, 0..1. Only meaningful while an install is running.
double launcher_progress(void);

// Human readable status of the last/current operation.
const char* launcher_status(void);

// Human readable error of the last failed operation.
const char* launcher_last_error(void);

// iOS only: runs the main run loop until fallout_launcher_finish stops it.
// Implemented in Objective-C++.
void fallout_ios_run_launcher_loop(void);

// iOS only: called by the launcher when the user is done configuring. Implemented
// in Objective-C++. This header is also the Swift bridging header, so the entry
// point (`fallout_ios_present_launcher`, implemented in Swift) is declared by
// os/ios/host/HostMain.mm instead to avoid a duplicate declaration.
void fallout_launcher_finish(int launch_game);

// iOS only: whether the engine should boot after the launcher closed.
int fallout_ios_should_launch_game(void);

// iOS only: shows why an engine could not start, instead of letting the app
// close itself with no explanation. Implemented in Objective-C++.
void fallout_ios_report_engine_failure(const char* message);

// iOS only: the path of the crash report, filled in before the engine starts.
// The signal handler reads it without calling any C or Foundation function.
const char* fallout_ios_crash_path(void);

#if defined(__cplusplus)
}
#endif

#endif /* FALLOUT_LAUNCHER_LAUNCHER_H_ */

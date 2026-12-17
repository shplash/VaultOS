#include "loadsave.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <ctype.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <zlib.h>

#include <algorithm>
#include <string>
#include <vector>

#include "engine_fallout2_saves.h"

// The three slots the launcher's own saves live in, shared with Fallout 1's copy
// of the same rule.
#include "game/loadsave_slots.h"

#include "art.h"
#include "automap.h"
#include "character_editor.h"
#include "color.h"
#include "combat.h"
#include "combat_ai.h"
#include "critter.h"
#include "cycle.h"
#include "db.h"
#include "dbox.h"
#include "debug.h"
#include "delay.h"
#include "display_monitor.h"
#include "draw.h"
#include "engine_glue.h"
#include "file_utils.h"
#include "game.h"
#include "game_mouse.h"
#include "game_movie.h"
#include "game_sound.h"
#include "geometry.h"
#include "input.h"
#include "interface.h"
#include "item.h"
#include "kb.h"
#include "map.h"
#include "memory.h"
#include "message.h"
#include "mouse.h"
#include "object.h"
#include "party_member.h"
#include "perk.h"
#include "pipboy.h"
#include "platform_compat.h"
#include "preferences.h"
#include "proto.h"
#include "queue.h"
#include "random.h"
#include "scripts.h"
#include "settings.h"
#include "sfall_config.h"
#include "sfall_global_scripts.h"
#include "sfall_global_vars.h"
#include "skill.h"
#include "stat.h"
#include "svga.h"
#include "text_font.h"
#include "tile.h"
#include "trait.h"
#include "version.h"
#include "window_manager.h"
#include "win32.h"
#include "word_wrap.h"

// The launcher's saves live beside the game's own files, so the notes they
// leave are written there, cut back to the size the launcher keeps them within.
#include "launcher/launcher.h"
#include "platform/ios/paths.h"
#include "worldmap.h"

namespace fallout {

#define LOAD_SAVE_SIGNATURE "FALLOUT SAVE FILE"
#define LOAD_SAVE_DESCRIPTION_LENGTH 30
#define LOAD_SAVE_HANDLER_COUNT 27

#define LSGAME_MSG_NAME "LSGAME.MSG"

#define LS_WINDOW_WIDTH 640
#define LS_WINDOW_HEIGHT 480

#define LS_PREVIEW_WIDTH 224
#define LS_PREVIEW_HEIGHT 133
#define LS_PREVIEW_SIZE ((LS_PREVIEW_WIDTH) * (LS_PREVIEW_HEIGHT))

#define LS_COMMENT_WINDOW_X 169
#define LS_COMMENT_WINDOW_Y 116

// NOTE: The following are "normalized" path components for "proto/critters" and
// "proto/items". The original code does not use uniform case for them (as
// opposed to other path components like MAPS, SAVE.DAT, etc). It does not have
// effect on Windows, but it's important on Linux and Mac, where filesystem is
// case-sensitive. Lowercase is preferred as it is used in other parts of the
// codebase (see `protoInit`, `gArtListDescriptions`).

#define PROTO_DIR_NAME "proto"
#define CRITTERS_DIR_NAME "critters"
#define ITEMS_DIR_NAME "items"
#define PROTO_FILE_EXT "pro"

typedef int LoadGameHandler(File* stream);
typedef int SaveGameHandler(File* stream);

typedef enum LoadSaveWindowType {
    LOAD_SAVE_WINDOW_TYPE_SAVE_GAME,
    LOAD_SAVE_WINDOW_TYPE_PICK_QUICK_SAVE_SLOT,
    LOAD_SAVE_WINDOW_TYPE_LOAD_GAME,
    LOAD_SAVE_WINDOW_TYPE_LOAD_GAME_FROM_MAIN_MENU,
    LOAD_SAVE_WINDOW_TYPE_PICK_QUICK_LOAD_SLOT,
} LoadSaveWindowType;

typedef enum LoadSaveSlotState {
    SLOT_STATE_EMPTY,
    SLOT_STATE_OCCUPIED,
    SLOT_STATE_ERROR,
    SLOT_STATE_UNSUPPORTED_VERSION,
} LoadSaveSlotState;

typedef enum LoadSaveScrollDirection {
    LOAD_SAVE_SCROLL_DIRECTION_NONE,
    LOAD_SAVE_SCROLL_DIRECTION_UP,
    LOAD_SAVE_SCROLL_DIRECTION_DOWN,
} LoadSaveScrollDirection;

typedef struct LoadSaveSlotData {
    char signature[24];
    short versionMinor;
    short versionMajor;
    // TODO: The type is probably char, but it's read with the same function as
    // reading unsigned chars, which in turn probably result of collapsing
    // reading functions.
    unsigned char versionRelease;
    char characterName[32];
    char description[LOAD_SAVE_DESCRIPTION_LENGTH];
    short fileMonth;
    short fileDay;
    short fileYear;
    int fileTime;
    short gameMonth;
    short gameDay;
    short gameYear;
    unsigned int gameTime;
    short elevation;
    short map;
    char fileName[16];
} LoadSaveSlotData;

typedef enum LoadSaveFrm {
    LOAD_SAVE_FRM_BACKGROUND,
    LOAD_SAVE_FRM_BOX,
    LOAD_SAVE_FRM_PREVIEW_COVER,
    LOAD_SAVE_FRM_RED_BUTTON_PRESSED,
    LOAD_SAVE_FRM_RED_BUTTON_NORMAL,
    LOAD_SAVE_FRM_ARROW_DOWN_NORMAL,
    LOAD_SAVE_FRM_ARROW_DOWN_PRESSED,
    LOAD_SAVE_FRM_ARROW_UP_NORMAL,
    LOAD_SAVE_FRM_ARROW_UP_PRESSED,
    LOAD_SAVE_FRM_COUNT,
} LoadSaveFrm;

static int _QuickSnapShot();
static int lsgWindowInit(int windowType);
static int lsgWindowFree(int windowType);
static int lsgPerformSaveGame();
static int lsgLoadGameInSlot(int slot);
static int lsgSaveHeaderInSlot(int slot);
static int lsgLoadHeaderInSlot(int slot);
static int _GetSlotList();
static void _ShowSlotList(int windowType);
static void _DrawInfoBox(int slot);
static int _LoadTumbSlot(int slot);
static int _GetComment(int slot);
static int _get_input_str2(int win, int doneKeyCode, int cancelKeyCode, char* description, int maxLength, int x, int y, int textColor, int backgroundColor, int flags);
static int _DummyFunc(File* stream);
static int _PrepLoad(File* stream);
static int _EndLoad(File* stream);
static int _GameMap2Slot(File* stream);
static int _SlotMap2Game(File* stream);
static int _mygets(char* dest, File* stream);
static int _copy_file(const char* existingFileName, const char* newFileName);
static void saves_log(const char* format, ...);
static int _LoadObjDudeCid(File* stream);
static int _SaveObjDudeCid(File* stream);

// 0x47B7C0
static const int gLoadSaveFrmIds[LOAD_SAVE_FRM_COUNT] = {
    237, // lsgame.frm - load/save game
    238, // lsgbox.frm - load/save game
    239, // lscover.frm - load/save game
    9, // lilreddn.frm - little red button down
    8, // lilredup.frm - little red button up
    181, // dnarwoff.frm - character editor
    182, // dnarwon.frm - character editor
    199, // uparwoff.frm - character editor
    200, // uparwon.frm - character editor
};

// 0x5193B8
static int _slot_cursor = 0;

// 0x5193BC
static bool _quick_done = false;

// Whether the save being written is one of the three automatic ones: the save
// window never writes them, and their own saves do.
static bool savingAutomatic = false;

// Set once the recovery save has been written for this background session, so
// the notifications iOS sends in a row write one save rather than several.
static bool backgroundSaved = false;

// The automatic save a new game still has to write: 0-2 in turn, -1 when the
// three are on disk.
static int initialSavesNext = -1;

// One automatic save, written with no screen. The slot is the one the save lives
// in and the name is the one it carries; a failure is only shown when the player
// asked for the save.
static int saveAutomatic(int slot, bool quiet);

// Whether a slot holds a save: the launcher can delete one of the three
// automatic saves, so the game writes a missing one again.
static bool saveInSlot(int slot);

// 0x5193C0
static bool gLoadSaveWindowIsoWasEnabled = false;

// 0x5193CC
static const char* _patches = nullptr;

// 0x5193EC
static SaveGameHandler* _master_save_list[LOAD_SAVE_HANDLER_COUNT] = {
    _DummyFunc,
    _SaveObjDudeCid,
    scriptsSaveGameGlobalVars,
    _GameMap2Slot,
    scriptsSaveGameGlobalVars,
    _obj_save_dude,
    critterSave,
    killsSave,
    skillsSave,
    randomSave,
    perksSave,
    combatSave,
    aiSave,
    statsSave,
    itemsSave,
    traitsSave,
    automapSave,
    preferencesSave,
    characterEditorSave,
    wmWorldMap_save,
    pipboySave,
    gameMoviesSave,
    skillsUsageSave,
    partyMembersSave,
    queueSave,
    interfaceSave,
    _DummyFunc,
};

// 0x519458
static LoadGameHandler* _master_load_list[LOAD_SAVE_HANDLER_COUNT] = {
    _PrepLoad,
    _LoadObjDudeCid,
    scriptsLoadGameGlobalVars,
    _SlotMap2Game,
    scriptsSkipGameGlobalVars,
    _obj_load_dude,
    critterLoad,
    killsLoad,
    skillsLoad,
    randomLoad,
    perksLoad,
    combatLoad,
    aiLoad,
    statsLoad,
    itemsLoad,
    traitsLoad,
    automapLoad,
    preferencesLoad,
    characterEditorLoad,
    wmWorldMap_load,
    pipboyLoad,
    gameMoviesLoad,
    skillsUsageLoad,
    partyMembersLoad,
    queueLoad,
    interfaceLoad,
    _EndLoad,
};

// 0x5194C4
static bool _loadingGame = false;

// lsgame.msg
//
// 0x613D28
static MessageList gLoadSaveMessageList;

// 0x613D30
static LoadSaveSlotData _LSData[10];

// 0x614280
static int _LSstatus[10];

// 0x6142A8
static unsigned char* _thumbnail_image;

// 0x6142AC
static unsigned char* _snapshotBuf;

// 0x6142B0
static MessageListItem gLoadSaveMessageListItem;

// 0x6142C0
static int _dbleclkcntr;

// 0x6142C4
static int gLoadSaveWindow;

// 0x6142EC
static unsigned char* _snapshot;

// 0x6142F0
static char _str2[COMPAT_MAX_PATH];

// 0x6143F4
static char _str0[COMPAT_MAX_PATH];

// 0x6144F8
static char _str1[COMPAT_MAX_PATH];

// 0x6145FC
static char _str[COMPAT_MAX_PATH];

// 0x614700
static unsigned char* gLoadSaveWindowBuffer;

// 0x614704
static char _gmpath[COMPAT_MAX_PATH];

// 0x614808
static File* _flptr;

// 0x61480C
static int _ls_error_code;

// 0x614810
static int gLoadSaveWindowOldFont;


// MARK: - Transactional save/load helpers
//
// A save is staged beside the slot it will replace (SAVE.DAT.VTM, the map
// .SAV.VTM files, sfallgv.sav.VTM, the sidecars) and only renamed into
// place once every part is written, closed and fsynced. Before the renames
// the files being replaced are copied to .VBK; a marker file records that
// the commit has begun, so a crash mid-commit is rolled back from the .VBK
// copies on the next save/load instead of leaving a mixed slot. A failed
// save therefore never erases the previous one: at worst the .VBK copies
// are left in place, logged, for recovery. The same staging is used when a
// load replaces MAPS/proto, after every referenced file has been validated
// and decompressed to its .VTM staging file.

static const char* kStagedSuffix = ".VTM";
static const char* kBackupSuffix = ".VBK";
static const char* kCommitMarker = "VAULTOS.MRK";

// Re-entrancy: one load/save screen or automatic save at a time. Input
// pumping during a save must not start another save on the shared statics.
static int _loadSaveBusy = 0;
static bool _performingSave = false;
static bool _messageListActive = false;
static int _quickLoadSlot = LOADSAVE_SLOT_QUICK;

// The slot the launcher asked for, numbered as the launcher numbers it, and
// -1 for none: the game indexes its slots from zero, so SLOT01 is the first.
static int _requestedSlot = -1;

// Real time played in this stretch, plus the total the stretch started from
// (the loaded save's own sidecar, or zero for a new game), so time is
// credited to the game it was played on even when it is saved to a slot that
// held a different character.
static unsigned int _playTimeMs = 0;
static unsigned int _playTimeBaseSeconds = 0;
static bool _playTimeBaseKnown = false;
static unsigned int _playTimeLastTick = 0;
static bool _playTimeTickStarted = false;
static unsigned int _autoSaveLastCheck = 0;
static unsigned int _initialSaveNextAttempt = 0;
static unsigned int _initialSavesDue = 0;

static unsigned char _previewPalette[768];
static bool _previewPaletteLoaded = false;
static bool lsgDirectStarted = false;

// Absolute target paths staged by _GameMap2Slot during the current save, so
// the commit does not depend on listing the staged files back.
static std::vector<std::string> _stagedSaveTargets;

struct LoadSaveBusyGuard {
    LoadSaveBusyGuard() { _loadSaveBusy += 1; }
    ~LoadSaveBusyGuard() { _loadSaveBusy -= 1; }
};

static bool validSlot(int slot)
{
    return slot >= 0 && slot < LOADSAVE_SLOT_COUNT;
}

// Bounded formatting that reports truncation instead of silently producing
// a path to the wrong place (or, with strcat, past the buffer).
static bool formatPath(char* out, size_t size, const char* format, ...)
{
    if (out == nullptr || size == 0 || format == nullptr) {
        return false;
    }
    va_list args;
    va_start(args, format);
    const int written = vsnprintf(out, size, format, args);
    va_end(args);
    return written >= 0 && (size_t)written < size;
}

static void copyBounded(char* out, size_t size, const char* text)
{
    if (out == nullptr || size == 0) {
        return;
    }
    if (text == nullptr) {
        out[0] = '\0';
        return;
    }
    snprintf(out, size, "%s", text);
}

// A save-supplied file name must be one plain component: no separators, no
// parent references, no drive/colon tricks, printable ASCII only.
static bool validSimpleFileName(const char* name)
{
    if (name == nullptr || name[0] == '\0' || strlen(name) >= COMPAT_MAX_PATH) {
        return false;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return false;
    }
    for (const char* p = name; *p != '\0'; p++) {
        const unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c >= 0x7F || c == '/' || c == '\\' || c == ':') {
            return false;
        }
    }
    return true;
}

static bool hasExtension(const char* name, const char* extension)
{
    if (name == nullptr || extension == nullptr) {
        return false;
    }
    const size_t nameLength = strlen(name);
    const size_t extensionLength = strlen(extension);
    return nameLength > extensionLength
        && compat_stricmp(name + nameLength - extensionLength, extension) == 0;
}

static bool validSaveMapName(const char* name)
{
    return validSimpleFileName(name) && hasExtension(name, ".SAV");
}

static void terminateHeaderStrings(LoadSaveSlotData* ptr)
{
    ptr->signature[sizeof(ptr->signature) - 1] = '\0';
    ptr->characterName[sizeof(ptr->characterName) - 1] = '\0';
    ptr->description[sizeof(ptr->description) - 1] = '\0';
    ptr->fileName[sizeof(ptr->fileName) - 1] = '\0';
}

static bool pathExists(const char* path)
{
    if (path == nullptr || strlen(path) >= COMPAT_MAX_PATH) {
        return false;
    }
    FILE* fp = compat_fopen(path, "rb");
    if (fp == nullptr) {
        return false;
    }
    fclose(fp);
    return true;
}

static bool isDirectoryPath(const char* path)
{
    if (path == nullptr || strlen(path) >= COMPAT_MAX_PATH) {
        return false;
    }
    char nativePath[COMPAT_MAX_PATH];
    copyBounded(nativePath, sizeof(nativePath), path);
    compat_windows_path_to_native(nativePath);
    compat_resolve_path(nativePath);
    struct stat st;
    return ::stat(nativePath, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool ensureDirectory(const char* path)
{
    if (isDirectoryPath(path)) {
        return true;
    }
    compat_mkdir(path);
    return isDirectoryPath(path);
}

static bool fsyncPath(const char* path)
{
    if (path == nullptr || strlen(path) >= COMPAT_MAX_PATH) {
        return false;
    }
    FILE* fp = compat_fopen(path, "rb");
    if (fp == nullptr) {
        return false;
    }
    const int fd = fileno(fp);
    const bool ok = fd >= 0 && ::fsync(fd) == 0;
    fclose(fp);
    return ok;
}

static void fsyncDirectory(const char* path)
{
    if (path == nullptr || strlen(path) >= COMPAT_MAX_PATH) {
        return;
    }
    char nativePath[COMPAT_MAX_PATH];
    copyBounded(nativePath, sizeof(nativePath), path);
    compat_windows_path_to_native(nativePath);
    compat_resolve_path(nativePath);
    const int fd = ::open(nativePath, O_RDONLY);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
}

// Lists plain file names matching a relative pattern such as
// "SAVEGAME\\SLOT01\\*.SAV". Names with separators are refused.
static bool listFileNames(const char* pattern, std::vector<std::string>* names)
{
    names->clear();
    if (pattern == nullptr || strlen(pattern) >= COMPAT_MAX_PATH) {
        return false;
    }
    char patternCopy[COMPAT_MAX_PATH];
    copyBounded(patternCopy, sizeof(patternCopy), pattern);
    char** fileList = nullptr;
    const int count = fileNameListInit(patternCopy, &fileList, 0, 0);
    if (count < 0) {
        return false;
    }
    bool ok = true;
    for (int index = 0; index < count; index++) {
        if (fileList[index] == nullptr || !validSimpleFileName(fileList[index])) {
            ok = false;
            continue;
        }
        names->push_back(fileList[index]);
    }
    fileNameListFree(&fileList, 0);
    return ok;
}

static bool slotRelativeDir(int slot, char* out, size_t size)
{
    return validSlot(slot) && formatPath(out, size, "SAVEGAME\\SLOT%.2d\\", slot + 1);
}

static bool slotAbsoluteDir(int slot, char* out, size_t size)
{
    return validSlot(slot) && _patches != nullptr
        && formatPath(out, size, "%s\\SAVEGAME\\SLOT%.2d\\", _patches, slot + 1);
}

// One file taking part in a commit: |staged| (empty when the old file is
// simply being retired) is renamed over |target|.
struct CommitItem {
    std::string target;
    std::string staged;
    bool existed = false;
    bool backedUp = false;
    bool committed = false;
};

static std::string withSuffix(const std::string& path, const char* suffix)
{
    return path + suffix;
}

static bool writeCommitMarker(const std::string& directory)
{
    char marker[COMPAT_MAX_PATH];
    if (!formatPath(marker, sizeof(marker), "%s%s", directory.c_str(), kCommitMarker)) {
        return false;
    }
    FILE* fp = compat_fopen(marker, "wb");
    if (fp == nullptr) {
        return false;
    }
    const bool ok = fwrite("commit\n", 1, 7, fp) == 7 && fclose(fp) == 0;
    return ok && fsyncPath(marker);
}

static void removeCommitMarker(const std::string& directory)
{
    char marker[COMPAT_MAX_PATH];
    if (formatPath(marker, sizeof(marker), "%s%s", directory.c_str(), kCommitMarker)) {
        compat_remove(marker);
    }
}

// Rolls back or tidies one directory after an interrupted commit. With a
// marker, the commit had begun: .VBK copies are the previous good files
// and go back over whatever is there. Without one, the targets are
// authoritative and the copies are stale. Staged files are always removed.
// Nothing is erased when a restore rename fails; the .VBK is left and
// logged for manual recovery.
static void recoverDirectory(const char* relativeDir)
{
    if (_patches == nullptr || relativeDir == nullptr) {
        return;
    }
    char absoluteDir[COMPAT_MAX_PATH];
    if (!formatPath(absoluteDir, sizeof(absoluteDir), "%s\\%s", _patches, relativeDir)) {
        return;
    }
    char marker[COMPAT_MAX_PATH];
    const bool interrupted = formatPath(marker, sizeof(marker), "%s%s", absoluteDir, kCommitMarker)
        && pathExists(marker);

    char pattern[COMPAT_MAX_PATH];
    std::vector<std::string> backups;
    if (formatPath(pattern, sizeof(pattern), "%s*%s", relativeDir, kBackupSuffix)
        && listFileNames(pattern, &backups)) {
        for (const std::string& backup : backups) {
            std::string targetName = backup.substr(0, backup.size() - strlen(kBackupSuffix));
            if (!validSimpleFileName(targetName.c_str())) {
                continue;
            }
            char target[COMPAT_MAX_PATH];
            char backupPath[COMPAT_MAX_PATH];
            if (!formatPath(target, sizeof(target), "%s%s", absoluteDir, targetName.c_str())
                || !formatPath(backupPath, sizeof(backupPath), "%s%s", absoluteDir, backup.c_str())) {
                continue;
            }
            if (interrupted || !pathExists(target)) {
                if (compat_rename(backupPath, target) != 0) {
                    saves_log("recover: could not restore %s; backup kept at %s", target, backupPath);
                }
            } else {
                compat_remove(backupPath);
            }
        }
    }

    std::vector<std::string> staged;
    if (formatPath(pattern, sizeof(pattern), "%s*%s", relativeDir, kStagedSuffix)
        && listFileNames(pattern, &staged)) {
        for (const std::string& name : staged) {
            char path[COMPAT_MAX_PATH];
            if (formatPath(path, sizeof(path), "%s%s", absoluteDir, name.c_str())) {
                compat_remove(path);
            }
        }
    }

    if (interrupted) {
        removeCommitMarker(absoluteDir);
        saves_log("recover: rolled back interrupted commit in %s", absoluteDir);
    }
    fsyncDirectory(absoluteDir);
}

// Commits staged files over their targets. Every replaced or retired file
// is first copied to .VBK; if backing up fails, nothing has been touched.
// If a rename fails, committed files are rolled back from their copies and
// copies that cannot be restored are kept, never erased.
static bool commitStagedFiles(std::vector<CommitItem>* items, const std::vector<std::string>& directories)
{
    for (const std::string& directory : directories) {
        if (directory.size() + strlen(kCommitMarker) >= COMPAT_MAX_PATH) {
            saves_log("commit: directory path too long: %s", directory.c_str());
            return false;
        }
    }
    for (CommitItem& item : *items) {
        if (item.target.size() + strlen(kBackupSuffix) >= COMPAT_MAX_PATH
            || item.staged.size() >= COMPAT_MAX_PATH) {
            saves_log("commit: path too long: %s", item.target.c_str());
            return false;
        }
        item.existed = pathExists(item.target.c_str());
        if (!item.staged.empty() && !pathExists(item.staged.c_str())) {
            saves_log("commit: staged file missing: %s", item.staged.c_str());
            return false;
        }
        if (!item.staged.empty() && !fsyncPath(item.staged.c_str())) {
            saves_log("commit: could not fsync %s", item.staged.c_str());
            return false;
        }
    }

    for (CommitItem& item : *items) {
        if (!item.existed) {
            continue;
        }
        const std::string backup = withSuffix(item.target, kBackupSuffix);
        compat_remove(backup.c_str());
        if (_copy_file(item.target.c_str(), backup.c_str()) != 0 || !fsyncPath(backup.c_str())) {
            saves_log("commit: backup of %s failed; nothing overwritten", item.target.c_str());
            for (CommitItem& done : *items) {
                if (done.backedUp) {
                    compat_remove(withSuffix(done.target, kBackupSuffix).c_str());
                    done.backedUp = false;
                }
            }
            compat_remove(backup.c_str());
            return false;
        }
        item.backedUp = true;
    }

    for (const std::string& directory : directories) {
        if (!writeCommitMarker(directory)) {
            saves_log("commit: could not write marker in %s; nothing overwritten", directory.c_str());
            for (CommitItem& item : *items) {
                if (item.backedUp) {
                    compat_remove(withSuffix(item.target, kBackupSuffix).c_str());
                    item.backedUp = false;
                }
            }
            for (const std::string& dir : directories) {
                removeCommitMarker(dir);
            }
            return false;
        }
    }

    bool ok = true;
    for (CommitItem& item : *items) {
        if (item.staged.empty()) {
            continue;
        }
        if (compat_rename(item.staged.c_str(), item.target.c_str()) != 0) {
            saves_log("commit: rename %s -> %s failed", item.staged.c_str(), item.target.c_str());
            ok = false;
            break;
        }
        item.committed = true;
    }

    if (!ok) {
        for (CommitItem& item : *items) {
            if (!item.committed) {
                continue;
            }
            if (item.backedUp) {
                const std::string backup = withSuffix(item.target, kBackupSuffix);
                if (compat_rename(backup.c_str(), item.target.c_str()) == 0) {
                    item.backedUp = false;
                } else {
                    saves_log("commit: rollback of %s failed; previous copy kept at %s",
                        item.target.c_str(), backup.c_str());
                }
            } else if (compat_remove(item.target.c_str()) != 0) {
                saves_log("commit: could not remove failed new file %s", item.target.c_str());
            }
            item.committed = false;
        }
        for (const std::string& directory : directories) {
            removeCommitMarker(directory);
            fsyncDirectory(directory.c_str());
        }
        return false;
    }

    // Retire files the new save/load no longer references (stale maps,
    // protos, an old preview). Their .VBK copies are removed below; a
    // failure here only leaves a stale file, so it is logged, not fatal.
    for (CommitItem& item : *items) {
        if (item.staged.empty() && item.existed && compat_remove(item.target.c_str()) != 0) {
            saves_log("commit: could not retire stale file %s", item.target.c_str());
        }
    }

    for (const std::string& directory : directories) {
        fsyncDirectory(directory.c_str());
        removeCommitMarker(directory);
    }

    for (CommitItem& item : *items) {
        if (item.backedUp) {
            const std::string backup = withSuffix(item.target, kBackupSuffix);
            if (compat_remove(backup.c_str()) != 0) {
                saves_log("commit: could not remove backup %s", backup.c_str());
            }
            item.backedUp = false;
        }
    }
    for (const std::string& directory : directories) {
        fsyncDirectory(directory.c_str());
    }
    return true;
}

static void removeStagedFiles(const std::vector<CommitItem>& items)
{
    for (const CommitItem& item : items) {
        if (!item.staged.empty()) {
            compat_remove(item.staged.c_str());
        }
    }
}


static FrmImage _loadsaveFrmImages[LOAD_SAVE_FRM_COUNT];

static int quickSaveSlots = 0;
static bool autoQuickSaveSlots = false;

// 0x47B7E4
void _InitLoadSave()
{
    // A relaunch in the same process starts from clean load/save state:
    // nothing armed, counted or half-open survives from the last session.
    // The launcher's requested slot is the one exception: it is set before
    // the engine starts and must still be answered.
    _quick_done = false;
    _quickLoadSlot = LOADSAVE_SLOT_QUICK;
    _slot_cursor = 0;
    savingAutomatic = false;
    _loadSaveBusy = 0;
    _performingSave = false;
    _loadingGame = false;
    lsgDirectStarted = false;

    // A game the launcher opens is not a new one: its automatic saves are the
    // ones already on disk, and the first background save is yet to come.
    initialSavesNext = -1;
    backgroundSaved = false;

    _playTimeMs = 0;
    _playTimeBaseSeconds = 0;
    _playTimeBaseKnown = false;
    _playTimeTickStarted = false;
    _autoSaveLastCheck = 0;
    _initialSaveNextAttempt = 0;
    _previewPaletteLoaded = false;
    memset(_previewPalette, 0, sizeof(_previewPalette));

    if (_flptr != nullptr) {
        fileClose(_flptr);
        _flptr = nullptr;
    }
    if (_messageListActive) {
        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
    }
    if (_snapshot != nullptr) {
        internal_free(_snapshot);
        _snapshot = nullptr;
    }
    _thumbnail_image = nullptr;
    _snapshotBuf = nullptr;

    _patches = settings.system.master_patches_path.c_str();

    // Roll back a load that was interrupted mid-commit before its staged
    // map/proto files are erased below.
    recoverDirectory("MAPS\\");
    recoverDirectory(PROTO_DIR_NAME "\\" CRITTERS_DIR_NAME "\\");
    recoverDirectory(PROTO_DIR_NAME "\\" ITEMS_DIR_NAME "\\");

    MapDirErase("MAPS\\", "SAV");
    MapDirErase(PROTO_DIR_NAME "\\" CRITTERS_DIR_NAME "\\", PROTO_FILE_EXT);
    MapDirErase(PROTO_DIR_NAME "\\" ITEMS_DIR_NAME "\\", PROTO_FILE_EXT);

    quickSaveSlots = 0;
    autoQuickSaveSlots = false;
    configGetInt(&gSfallConfig, SFALL_CONFIG_MISC_KEY, SFALL_CONFIG_AUTO_QUICK_SAVE, &quickSaveSlots);
    if (quickSaveSlots > 0 && quickSaveSlots <= 10) {
        autoQuickSaveSlots = true;
    }
}

// 0x47B85C
void _ResetLoadSave()
{
    // Called from gameReset, including mid-load: only the working map/proto
    // files go. Session state (initial saves, quick-load, play time) is
    // reset by _InitLoadSave and by load/new-game, never here.
    if (_patches == nullptr) {
        _patches = settings.system.master_patches_path.c_str();
    }
    MapDirErase("MAPS\\", "SAV");
    MapDirErase(PROTO_DIR_NAME "\\" CRITTERS_DIR_NAME "\\", PROTO_FILE_EXT);
    MapDirErase(PROTO_DIR_NAME "\\" ITEMS_DIR_NAME "\\", PROTO_FILE_EXT);
}

// Whether a slot holds a save. The launcher can delete one of the three
// automatic saves, so the game writes a missing one again rather than leaving
// the slot empty for the next CONTINUE. A present but corrupt SAVE.DAT is
// left alone: existence, not validity, is the test, so repair never
// overwrites a save that might still be recoverable.
static bool saveInSlot(int slot)
{
    char path[COMPAT_MAX_PATH];
    if (!validSlot(slot)
        || !formatPath(path, sizeof(path), "SAVEGAME\\SLOT%.2d\\SAVE.DAT", slot + 1)) {
        return false;
    }

    int fileSize;
    return dbGetFileSize(path, &fileSize) == 0;
}

// Whether an automatic save may be taken right now: the venue has to be one
// the player could save in. Combat, dialogue and every other screen report a
// game mode; a cutscene locks the interface bar.
static bool automaticSaveReady()
{
    return !_loadingGame
        && _loadSaveBusy == 0
        && !_performingSave
        && gDude != nullptr
        && !isInCombat()
        && interfaceBarEnabled()
        && GameMode::getCurrentGameMode() == 0;
}

// One of the three automatic saves, written with no screen: the slot is the one
// the save lives in and the name is the one it carries, and the game is saved as
// it stands. `quiet` keeps a failure to itself, for a save the player did not
// ask for. Every failure is logged either way.
static int saveAutomatic(int slot, bool quiet)
{
    if (slot < LOADSAVE_SLOT_QUICK || slot > LOADSAVE_SLOT_BACKGROUND) {
        saves_log("auto: refusing non-automatic slot %d", slot);
        return -1;
    }
    if (_loadSaveBusy != 0 || _performingSave || _loadingGame) {
        saves_log("auto: slot %.2d skipped, another load/save is in progress", slot + 1);
        return -1;
    }
    // The quick slot is written on the player's own press, in whatever venue
    // the press was allowed; the timer/background/initial saves wait for a
    // venue the player could save in.
    if (slot != LOADSAVE_SLOT_QUICK && !automaticSaveReady()) {
        saves_log("auto: slot %.2d skipped, game is not in a saveable state", slot + 1);
        return -1;
    }
    if (gDude == nullptr) {
        saves_log("auto: slot %.2d skipped, no dude yet", slot + 1);
        return -1;
    }

    LoadSaveBusyGuard busy;
    ScopedGameMode gm(GameMode::kSaveGame);

    _ls_error_code = 0;
    _patches = settings.system.master_patches_path.c_str();

    // The save's own messages, which are what "Game saved." and a failure are
    // said with. The save window loads them in its own start; these saves have
    // no window, so they load them here.
    if (!messageListInit(&gLoadSaveMessageList)) {
        saves_log("auto: slot %.2d failed, no message list", slot + 1);
        return -1;
    }
    _messageListActive = true;

    char path[COMPAT_MAX_PATH];
    if (!formatPath(path, sizeof(path), "%s%s", asc_5186C8, LSGAME_MSG_NAME)
        || !messageListLoad(&gLoadSaveMessageList, path)) {
        saves_log("auto: slot %.2d failed, could not read %s", slot + 1, LSGAME_MSG_NAME);
        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
        return -1;
    }

    // The save window never writes these slots, and this is the one path that
    // does.
    const bool wasSavingAutomatic = savingAutomatic;
    const int previousCursor = _slot_cursor;
    savingAutomatic = true;
    _slot_cursor = slot;

    memset(_LSData[slot].description, 0, sizeof(_LSData[slot].description));
    const char* name = loadsave_slot_name(slot);
    if (name != nullptr) {
        strncpy(_LSData[slot].description, name, sizeof(_LSData[slot].description) - 1);
    }
    terminateHeaderStrings(&_LSData[slot]);

    _snapshot = nullptr;
    _snapshotBuf = nullptr;
    const int snapped = _QuickSnapShot();
    if (snapped != 1) {
        saves_log("auto: slot %.2d failed, no snapshot", slot + 1);
        savingAutomatic = wasSavingAutomatic;
        _slot_cursor = previousCursor;
        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
        return -1;
    }

    const int saved = lsgPerformSaveGame();

    if (_snapshot != nullptr) {
        internal_free(_snapshot);
        _snapshot = nullptr;
    }
    _snapshotBuf = nullptr;

    gameMouseSetCursor(MOUSE_CURSOR_ARROW);
    savingAutomatic = wasSavingAutomatic;
    _slot_cursor = previousCursor;

    if (saved == -1) {
        saves_log("auto: slot %.2d failed to save", slot + 1);
        if (!quiet) {
            soundPlayFile("iisxxxx1");

            MessageListItem messageListItem;
            // Error saving game!
            copyBounded(_str0, sizeof(_str0), getmsg(&gLoadSaveMessageList, &messageListItem, 132));
            // Unable to save game.
            copyBounded(_str1, sizeof(_str1), getmsg(&gLoadSaveMessageList, &messageListItem, 133));

            const char* body[] = {
                _str1,
            };
            showDialogBox(_str0, body, 1, 169, 116, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_LARGE);
        }

        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
        return -1;
    }

    // Only a quick save arms quick-load, and only for the quick slot.
    if (slot == LOADSAVE_SLOT_QUICK) {
        _quick_done = true;
        _quickLoadSlot = LOADSAVE_SLOT_QUICK;
    }
    messageListFree(&gLoadSaveMessageList);
    _messageListActive = false;
    return 1;
}

// SaveGame
// 0x47B88C
int lsgSaveGame(int mode)
{
    // QUICK SAVE writes the first slot and nothing else: it never asks which
    // slot to use and never moves on to another one. saveAutomatic carries
    // its own re-entrancy guard.
    if (mode == LOAD_SAVE_MODE_QUICK) {
        return saveAutomatic(LOADSAVE_SLOT_QUICK, false);
    }

    if (_loadSaveBusy != 0 || _performingSave || _loadingGame) {
        saves_log("save: skipped, another load/save is in progress");
        return -1;
    }
    LoadSaveBusyGuard busy;
    ScopedGameMode gm(GameMode::kSaveGame);

    MessageListItem messageListItem;

    _ls_error_code = 0;
    _patches = settings.system.master_patches_path.c_str();

    if (lsgWindowInit(LOAD_SAVE_WINDOW_TYPE_SAVE_GAME) == -1) {
        debugPrint("\nLOADSAVE: ** Error loading save game screen data! **\n");
        return -1;
    }

    // A manual save starts on the first slot of the player's own, and never on
    // one of the three automatic ones.
    _slot_cursor = loadsave_manual_slot(_slot_cursor);

    if (_GetSlotList() == -1) {
        windowRefresh(gLoadSaveWindow);

        soundPlayFile("iisxxxx1");

        // Error loading save game list!
        copyBounded(_str0, sizeof(_str0), getmsg(&gLoadSaveMessageList, &messageListItem, 106));
        // Save game directory:
        copyBounded(_str1, sizeof(_str1), getmsg(&gLoadSaveMessageList, &messageListItem, 107));

        snprintf(_str2, sizeof(_str2), "\"%s\\\"", "SAVEGAME");

        // TODO: Check.
        copyBounded(_str2, sizeof(_str2), getmsg(&gLoadSaveMessageList, &messageListItem, 108));

        const char* body[] = {
            _str1,
            _str2,
        };
        showDialogBox(_str0, body, 2, 169, 116, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_LARGE);

        lsgWindowFree(0);

        return -1;
    }

    switch (_LSstatus[_slot_cursor]) {
    case SLOT_STATE_EMPTY:
    case SLOT_STATE_ERROR:
    case SLOT_STATE_UNSUPPORTED_VERSION:
        blitBufferToBuffer(_snapshotBuf,
            LS_PREVIEW_WIDTH - 1,
            LS_PREVIEW_HEIGHT - 1,
            LS_PREVIEW_WIDTH,
            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
            LS_WINDOW_WIDTH);
        break;
    default:
        _LoadTumbSlot(_slot_cursor);
        blitBufferToBuffer(_thumbnail_image,
            LS_PREVIEW_WIDTH - 1,
            LS_PREVIEW_HEIGHT - 1,
            LS_PREVIEW_WIDTH,
            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
            LS_WINDOW_WIDTH);
        break;
    }

    _ShowSlotList(LOAD_SAVE_WINDOW_TYPE_SAVE_GAME);
    _DrawInfoBox(_slot_cursor);
    windowRefresh(gLoadSaveWindow);

    _dbleclkcntr = 24;

    int rc = -1;
    int doubleClickSlot = -1;
    while (rc == -1) {
        sharedFpsLimiter.mark();

        unsigned int tick = getTicks();
        int keyCode = inputGetInput();
        bool selectionChanged = false;
        int scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_NONE;

        convertMouseWheelToArrowKey(&keyCode);

        if (keyCode == KEY_ESCAPE || keyCode == 501 || _game_user_wants_to_quit != 0) {
            rc = 0;
        } else {
            switch (keyCode) {
            case KEY_ARROW_UP:
                _slot_cursor -= 1;
                if (_slot_cursor < 0) {
                    _slot_cursor = 0;
                }
                selectionChanged = true;
                doubleClickSlot = -1;
                break;
            case KEY_ARROW_DOWN:
                _slot_cursor += 1;
                if (_slot_cursor > 9) {
                    _slot_cursor = 9;
                }
                selectionChanged = true;
                doubleClickSlot = -1;
                break;
            case KEY_HOME:
                _slot_cursor = 0;
                selectionChanged = true;
                doubleClickSlot = -1;
                break;
            case KEY_END:
                _slot_cursor = 9;
                selectionChanged = true;
                doubleClickSlot = -1;
                break;
            case 506:
                scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_UP;
                break;
            case 504:
                scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_DOWN;
                break;
            case 502:
                if (1) {
                    int mouseX;
                    int mouseY;
                    mouseGetPositionInWindow(gLoadSaveWindow, &mouseX, &mouseY);

                    _slot_cursor = (mouseY - 79) / (3 * fontGetLineHeight() + 4);
                    if (_slot_cursor < 0) {
                        _slot_cursor = 0;
                    }
                    if (_slot_cursor > 9) {
                        _slot_cursor = 9;
                    }

                    selectionChanged = 1;

                    if (_slot_cursor == doubleClickSlot) {
                        keyCode = 500;
                        soundPlayFile("ib1p1xx1");
                    }

                    doubleClickSlot = _slot_cursor;
                    scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_NONE;
                }
                break;
            case KEY_CTRL_Q:
            case KEY_CTRL_X:
            case KEY_F10:
                showQuitConfirmationDialog();

                if (_game_user_wants_to_quit != 0) {
                    rc = 0;
                }
                break;
            case KEY_PLUS:
            case KEY_EQUAL:
                brightnessIncrease();
                break;
            case KEY_MINUS:
            case KEY_UNDERSCORE:
                brightnessDecrease();
                break;
            case KEY_RETURN:
                keyCode = 500;
                break;
            }
        }

        // A manual save never lands on one of the three automatic slots: the
        // cursor is kept on the player's own, whichever key or tap moved it.
        _slot_cursor = loadsave_manual_slot(_slot_cursor);

        if (keyCode == 500) {
            if (_LSstatus[_slot_cursor] == SLOT_STATE_OCCUPIED) {
                rc = 1;
                // Save game already exists, overwrite?
                const char* title = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 131);
                if (showDialogBox(title, nullptr, 0, 169, 131, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_YES_NO) == 0) {
                    rc = -1;
                }
            } else {
                rc = 1;
            }

            selectionChanged = true;
            scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_NONE;
        }

        if (scrollDirection) {
            unsigned int scrollVelocity = 4;
            bool isScrolling = false;
            int scrollCounter = 0;
            do {
                sharedFpsLimiter.mark();

                unsigned int start = getTicks();
                scrollCounter += 1;

                if ((!isScrolling && scrollCounter == 1) || (isScrolling && scrollCounter > 14.4)) {
                    isScrolling = true;

                    if (scrollCounter > 14.4) {
                        scrollVelocity += 1;
                        if (scrollVelocity > 24) {
                            scrollVelocity = 24;
                        }
                    }

                    if (scrollDirection == LOAD_SAVE_SCROLL_DIRECTION_UP) {
                        _slot_cursor -= 1;
                        if (_slot_cursor < 0) {
                            _slot_cursor = 0;
                        }
                    } else {
                        _slot_cursor += 1;
                        if (_slot_cursor > 9) {
                            _slot_cursor = 9;
                        }
                    }

                    // TODO: Does not check for unsupported version error like
                    // other switches do.
                    switch (_LSstatus[_slot_cursor]) {
                    case SLOT_STATE_EMPTY:
                    case SLOT_STATE_ERROR:
                        blitBufferToBuffer(_snapshotBuf,
                            LS_PREVIEW_WIDTH - 1,
                            LS_PREVIEW_HEIGHT - 1,
                            LS_PREVIEW_WIDTH,
                            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
                            LS_WINDOW_WIDTH);
                        break;
                    default:
                        _LoadTumbSlot(_slot_cursor);
                        blitBufferToBuffer(_thumbnail_image,
                            LS_PREVIEW_WIDTH - 1,
                            LS_PREVIEW_HEIGHT - 1,
                            LS_PREVIEW_WIDTH,
                            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
                            LS_WINDOW_WIDTH);
                        break;
                    }

                    _ShowSlotList(LOAD_SAVE_WINDOW_TYPE_SAVE_GAME);
                    _DrawInfoBox(_slot_cursor);
                    windowRefresh(gLoadSaveWindow);
                }

                if (scrollCounter > 14.4) {
                    delay_ms(1000 / scrollVelocity - (getTicks() - start));
                } else {
                    delay_ms(1000 / 24 - (getTicks() - start));
                }

                keyCode = inputGetInput();

                renderPresent();
                sharedFpsLimiter.throttle();
            } while (keyCode != 505 && keyCode != 503);
        } else {
            if (selectionChanged) {
                switch (_LSstatus[_slot_cursor]) {
                case SLOT_STATE_EMPTY:
                case SLOT_STATE_ERROR:
                case SLOT_STATE_UNSUPPORTED_VERSION:
                    blitBufferToBuffer(_snapshotBuf,
                        LS_PREVIEW_WIDTH - 1,
                        LS_PREVIEW_HEIGHT - 1,
                        LS_PREVIEW_WIDTH,
                        gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
                        LS_WINDOW_WIDTH);
                    break;
                default:
                    _LoadTumbSlot(_slot_cursor);
                    blitBufferToBuffer(_thumbnail_image,
                        LS_PREVIEW_WIDTH - 1,
                        LS_PREVIEW_HEIGHT - 1,
                        LS_PREVIEW_WIDTH,
                        gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
                        LS_WINDOW_WIDTH);
                    break;
                }

                _DrawInfoBox(_slot_cursor);
                _ShowSlotList(LOAD_SAVE_WINDOW_TYPE_SAVE_GAME);
            }

            windowRefresh(gLoadSaveWindow);

            _dbleclkcntr -= 1;
            if (_dbleclkcntr == 0) {
                _dbleclkcntr = 24;
                doubleClickSlot = -1;
            }

            delay_ms(1000 / 24 - (getTicks() - tick));
        }

        if (rc == 1) {
            int v50 = _GetComment(_slot_cursor);
            if (v50 == -1) {
                gameMouseSetCursor(MOUSE_CURSOR_ARROW);
                soundPlayFile("iisxxxx1");
                debugPrint("\nLOADSAVE: ** Error getting save file comment **\n");

                // Error saving game!
                copyBounded(_str0, sizeof(_str0), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 132));
                // Unable to save game.
                copyBounded(_str1, sizeof(_str1), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 133));

                const char* body[1] = {
                    _str1,
                };
                showDialogBox(_str0, body, 1, 169, 116, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_LARGE);
                rc = -1;
            } else if (v50 == 0) {
                gameMouseSetCursor(MOUSE_CURSOR_ARROW);
                rc = -1;
            } else if (v50 == 1) {
                if (lsgPerformSaveGame() == -1) {
                    gameMouseSetCursor(MOUSE_CURSOR_ARROW);
                    soundPlayFile("iisxxxx1");

                    // Error saving game!
                    copyBounded(_str0, sizeof(_str0), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 132));
                    // Unable to save game.
                    copyBounded(_str1, sizeof(_str1), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 133));

                    rc = -1;

                    const char* body[1] = {
                        _str1,
                    };
                    showDialogBox(_str0, body, 1, 169, 116, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_LARGE);

                    if (_GetSlotList() == -1) {
                        windowRefresh(gLoadSaveWindow);
                        soundPlayFile("iisxxxx1");

                        // Error loading save agme list!
                        copyBounded(_str0, sizeof(_str0), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 106));
                        // Save game directory:
                        copyBounded(_str1, sizeof(_str1), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 107));

                        snprintf(_str2, sizeof(_str2), "\"%s\\\"", "SAVEGAME");

                        char text[260];
                        // Doesn't exist or is corrupted.
                        copyBounded(text, sizeof(text), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 107));

                        const char* body[2] = {
                            _str1,
                            _str2,
                        };
                        showDialogBox(_str0, body, 2, 169, 116, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_LARGE);

                        lsgWindowFree(0);

                        return -1;
                    }

                    switch (_LSstatus[_slot_cursor]) {
                    case SLOT_STATE_EMPTY:
                    case SLOT_STATE_ERROR:
                    case SLOT_STATE_UNSUPPORTED_VERSION:
                        blitBufferToBuffer(_snapshotBuf,
                            LS_PREVIEW_WIDTH - 1,
                            LS_PREVIEW_HEIGHT - 1,
                            LS_PREVIEW_WIDTH,
                            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
                            LS_WINDOW_WIDTH);
                        break;
                    default:
                        _LoadTumbSlot(_slot_cursor);
                        blitBufferToBuffer(_thumbnail_image,
                            LS_PREVIEW_WIDTH - 1,
                            LS_PREVIEW_HEIGHT - 1,
                            LS_PREVIEW_WIDTH,
                            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
                            LS_WINDOW_WIDTH);
                        break;
                    }

                    _ShowSlotList(LOAD_SAVE_WINDOW_TYPE_SAVE_GAME);
                    _DrawInfoBox(_slot_cursor);
                    windowRefresh(gLoadSaveWindow);
                    _dbleclkcntr = 24;
                }
            }
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    gameMouseSetCursor(MOUSE_CURSOR_ARROW);

    lsgWindowFree(LOAD_SAVE_WINDOW_TYPE_SAVE_GAME);

    tileWindowRefresh();

    return rc;
}

// 0x47C5B4
static int _QuickSnapShot()
{
    _snapshot = (unsigned char*)internal_malloc(LS_PREVIEW_SIZE);
    if (_snapshot == nullptr) {
        return -1;
    }
    memset(_snapshot, 0, LS_PREVIEW_SIZE);
    _snapshotBuf = _snapshot;

    bool gameMouseWasVisible = gameMouseObjectsIsVisible();
    if (gameMouseWasVisible) {
        gameMouseObjectsHide();
    }

    mouseHideCursor();
    tileWindowRefresh();
    mouseShowCursor();

    if (gameMouseWasVisible) {
        gameMouseObjectsShow();
    }

    // For preview take 640x380 area in the center of isometric window. A
    // smaller or absent iso window leaves a blank preview rather than
    // reading before its buffer or blocking the save.
    Window* window = windowGetWindow(gIsoWindow);
    if (window == nullptr || window->buffer == nullptr
        || window->width < ORIGINAL_ISO_WINDOW_WIDTH
        || window->height < ORIGINAL_ISO_WINDOW_HEIGHT) {
        saves_log("preview: iso window too small for a snapshot");
        return 1;
    }
    unsigned char* isoWindowBuffer = window->buffer
        + window->width * (window->height - ORIGINAL_ISO_WINDOW_HEIGHT) / 2
        + (window->width - ORIGINAL_ISO_WINDOW_WIDTH) / 2;
    blitBufferToBufferStretch(isoWindowBuffer,
        ORIGINAL_ISO_WINDOW_WIDTH,
        ORIGINAL_ISO_WINDOW_HEIGHT,
        window->width,
        _snapshot,
        LS_PREVIEW_WIDTH,
        LS_PREVIEW_HEIGHT,
        LS_PREVIEW_WIDTH);

    return 1;
}

// MARK: - What the launcher needs from a save

void loadsave_request_slot(int slot)
{
    // The bridge numbers slots from one; anything outside the ten slots is
    // refused rather than indexing past the slot tables.
    if (slot < 1 || slot > LOADSAVE_SLOT_COUNT) {
        saves_log("load: refusing requested slot %d", slot);
        _requestedSlot = -1;
        return;
    }
    _requestedSlot = slot - 1;
}

int loadsave_pending_slot(void)
{
    return validSlot(_requestedSlot) ? _requestedSlot : -1;
}

int loadsave_take_pending_slot(void)
{
    const int slot = loadsave_pending_slot();
    _requestedSlot = -1;
    return slot;
}

void loadsave_play_time_tick(void)
{
    const unsigned int now = getTicks();

    // UIKit stops the loop in the background, but the clock keeps running. Only
    // the gap between two consecutive active frames is play time; after a return
    // the stale interval is dropped instead of charged to the save.
    if (_playTimeTickStarted && gProgramIsActive && getTicksSince(_playTimeLastTick) < 1000) {
        _playTimeMs += getTicksSince(_playTimeLastTick);
    }

    _playTimeLastTick = now;
    _playTimeTickStarted = true;

    if (_loadSaveBusy != 0 || _performingSave || _loadingGame) {
        return;
    }

    // A new game's three automatic saves are written once the world is up: two
    // seconds in, the map is loaded and the fade is over, so the write is not
    // taken while the game is still starting. Each is written only in a
    // saveable venue, and the sequence advances only on success, retrying a
    // failure at most every five seconds.
    if (initialSavesNext >= 0 && (int)(now - _initialSavesDue) >= 0
        && (_initialSaveNextAttempt == 0 || (int)(now - _initialSaveNextAttempt) >= 0)) {
        if (!automaticSaveReady()) {
            return;
        }
        if (saveAutomatic(initialSavesNext, true) == 1) {
            initialSavesNext++;
            if (initialSavesNext > LOADSAVE_SLOT_BACKGROUND) {
                initialSavesNext = -1;
            }
        } else {
            _initialSaveNextAttempt = now + 5000;
            saves_log("auto: initial save for slot %.2d will be retried", initialSavesNext + 1);
        }
        return;
    }

    // A game that is running writes any of the three automatic saves the
    // launcher deleted back, so the slot the next CONTINUE needs is never left
    // empty. Five seconds apart, so a save that cannot be written is not tried
    // on every pass of the loop, and only in a saveable venue.
    if (initialSavesNext < 0 && _playTimeMs >= 2000 && automaticSaveReady()) {
        if (_autoSaveLastCheck == 0 || getTicksSince(_autoSaveLastCheck) >= 5000) {
            _autoSaveLastCheck = now;
            for (int slot = LOADSAVE_SLOT_QUICK; slot <= LOADSAVE_SLOT_BACKGROUND; slot++) {
                if (!saveInSlot(slot)) {
                    saveAutomatic(slot, true);
                    break;
                }
            }
        }
    }
}

// Everything that goes wrong here lands in a note in the launcher's own folder,
// which the Files app shows: a save that will not open, a picture that is not
// written, a time that is not counted. Without it a failure is silent.
static void saves_log(const char* format, ...)
{
    char path[COMPAT_MAX_PATH];
    const char* supportPath = fallout_engine_support_file("fallout2-saves.log");
    if (supportPath == nullptr || !formatPath(path, sizeof(path), "%s", supportPath)) {
        return;
    }

    // Bounded before anything is added: this note is written on every failure.
    launcher_trim_log(path, LAUNCHER_LOG_LIMIT_BYTES, LAUNCHER_LOG_KEEP_BYTES);

    FILE* fp = fopen(path, "at");
    if (fp == nullptr) {
        return;
    }

    char stamp[32];
    const time_t now = time(nullptr);
    struct tm* local = localtime(&now);
    if (local != nullptr) {
        strftime(stamp, sizeof(stamp), "%d.%m %H:%M:%S", local);
        fprintf(fp, "%s  ", stamp);
    }

    va_list args;
    va_start(args, format);
    vfprintf(fp, format, args);
    va_end(args);

    fputc('\n', fp);
    fclose(fp);
}

static void put_long(unsigned char* dest, unsigned int value)
{
    dest[0] = (unsigned char)(value & 0xFF);
    dest[1] = (unsigned char)((value >> 8) & 0xFF);
    dest[2] = (unsigned char)((value >> 16) & 0xFF);
    dest[3] = (unsigned char)((value >> 24) & 0xFF);
}

// A PNG stores every number in it - a chunk's length, its checksum, a picture's
// width and height - most significant byte first. The save file's own numbers go
// the other way, and writing a PNG with them made one that no reader takes.
static void put_be(unsigned char* dest, unsigned int value)
{
    dest[0] = (unsigned char)((value >> 24) & 0xFF);
    dest[1] = (unsigned char)((value >> 16) & 0xFF);
    dest[2] = (unsigned char)((value >> 8) & 0xFF);
    dest[3] = (unsigned char)(value & 0xFF);
}

static bool png_write_chunk(FILE* fp, const char* type, const unsigned char* data, size_t size)
{
    unsigned char buffer[4];

    put_be(buffer, (unsigned int)size);
    if (fwrite(buffer, 1, 4, fp) != 4 || fwrite(type, 1, 4, fp) != 4) {
        return false;
    }
    if (size > 0 && fwrite(data, 1, size, fp) != size) {
        return false;
    }

    unsigned int crc = (unsigned int)crc32(crc32(0L, Z_NULL, 0), (const Bytef*)type, 4);
    if (size > 0) {
        crc = (unsigned int)crc32(crc, (const Bytef*)data, (uInt)size);
    }
    put_be(buffer, crc);
    return fwrite(buffer, 1, 4, fp) == 4;
}

// The picture the game shows on its own load screen, written as a PNG: the
// launcher shows it without the game or its palette, and PNG is the one format
// every picture reader opens. A palette-indexed BMP was written for Fallout 1
// before, and nothing that read it ever showed it. Written to a staging file
// and renamed, with every write checked, so a failure never leaves a
// truncated picture over a good one.
static bool write_png(const char* path, const unsigned char* pixels, const unsigned char* palette)
{
    if (path == nullptr || pixels == nullptr || palette == nullptr) {
        return false;
    }

    static unsigned char rows[(LS_PREVIEW_WIDTH * 3 + 1) * LS_PREVIEW_HEIGHT];
    const int stride = LS_PREVIEW_WIDTH * 3 + 1;

    for (int y = 0; y < LS_PREVIEW_HEIGHT; y++) {
        unsigned char* row = rows + y * stride;
        const unsigned char* source = pixels + y * LS_PREVIEW_WIDTH;

        row[0] = 0;
        for (int x = 0; x < LS_PREVIEW_WIDTH; x++) {
            const unsigned char* rgb = palette + source[x] * 3;
            row[1 + x * 3 + 0] = (unsigned char)(rgb[0] * 255 / 63);
            row[1 + x * 3 + 1] = (unsigned char)(rgb[1] * 255 / 63);
            row[1 + x * 3 + 2] = (unsigned char)(rgb[2] * 255 / 63);
        }
    }

    uLongf size = compressBound((uLong)sizeof(rows));
    unsigned char* compressed = (unsigned char*)malloc(size);
    if (compressed == nullptr) {
        return false;
    }

    const bool packed = compress2(compressed, &size, rows, (uLong)sizeof(rows), 6) == Z_OK;

    char stagedPath[COMPAT_MAX_PATH];
    FILE* fp = nullptr;
    if (packed && formatPath(stagedPath, sizeof(stagedPath), "%s%s", path, kStagedSuffix)) {
        fp = fopen(stagedPath, "wb");
    }
    if (fp == nullptr) {
        free(compressed);
        return false;
    }

    static const unsigned char signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    bool ok = fwrite(signature, 1, sizeof(signature), fp) == sizeof(signature);

    unsigned char header[13];
    put_be(header + 0, (unsigned int)LS_PREVIEW_WIDTH);
    put_be(header + 4, (unsigned int)LS_PREVIEW_HEIGHT);
    header[8] = 8;
    header[9] = 2;
    header[10] = 0;
    header[11] = 0;
    header[12] = 0;

    ok = ok && png_write_chunk(fp, "IHDR", header, sizeof(header));
    ok = ok && png_write_chunk(fp, "IDAT", compressed, (size_t)size);
    ok = ok && png_write_chunk(fp, "IEND", nullptr, 0);
    ok = ok && fflush(fp) == 0 && ::fsync(fileno(fp)) == 0;
    ok = fclose(fp) == 0 && ok;
    free(compressed);

    if (!ok || compat_rename(stagedPath, path) != 0) {
        compat_remove(stagedPath);
        return false;
    }
    return true;
}

// The game's own file layer joins its data folder and a file with a separator
// of its own; a plain path does not, and "DATA" and "SAVEGAME" became
// "DATASAVEGAME" - which is why the picture was never written at all.
static bool save_path(char* out, size_t size, const char* name)
{
    const char* root = _patches != nullptr ? _patches : "";
    const size_t length = strlen(root);
    const bool separated = length > 0 && (root[length - 1] == '\\' || root[length - 1] == '/');

    return formatPath(out, size, "%s%s%s", root, separated ? "" : "/", name);
}

// The slot's own folder as a path a plain file call can use: the game writes
// through its own file layer, relative to the data folder and with Windows
// separators, and `fopen` knows neither.
static bool lsgSaveSlotDirectory(int slot, char* out, size_t size)
{
    if (!validSlot(slot) || size < 2) {
        return false;
    }

    char name[32];
    if (!formatPath(name, sizeof(name), "SAVEGAME\\SLOT%.2d\\", slot + 1)
        || !save_path(out, size, name)) {
        return false;
    }
    compat_windows_path_to_native(out);

    return true;
}

static unsigned int readPlayTime(const char* path)
{
    FILE* fp = fopen(path, "rb");
    if (fp == nullptr) {
        return 0;
    }

    char text[256];
    const size_t length = fread(text, 1, sizeof(text) - 1, fp);
    const bool readOk = length > 0 || feof(fp) != 0;
    fclose(fp);
    if (!readOk) {
        return 0;
    }
    text[length] = '\0';

    const char* key = strstr(text, "\"playSeconds\"");
    if (key == nullptr) {
        return 0;
    }

    const char* colon = strchr(key, ':');
    if (colon == nullptr) {
        return 0;
    }

    char* end = nullptr;
    const unsigned long value = strtoul(colon + 1, &end, 10);
    if (end == colon + 1 || value > 0xFFFFFFFFul) {
        return 0;
    }
    return (unsigned int)value;
}

// The palette the game's own load screen draws a save's picture with, and the
// one every picture here is written with. The palette on screen is not the one
// the picture was taken with - a load screen, a fade - and a thumbnail drawn
// with the wrong palette is speckled noise. A partial read is discarded
// whole and retried, never kept half-written.
static const unsigned char* previewPalette(void)
{
    if (!_previewPaletteLoaded) {
        memset(_previewPalette, 0, sizeof(_previewPalette));
        File* color = fileOpen("color.pal", "rb");
        if (color != nullptr) {
            _previewPaletteLoaded = fileRead(_previewPalette, 1, sizeof(_previewPalette), color) == sizeof(_previewPalette);
            fileClose(color);
            if (!_previewPaletteLoaded) {
                memset(_previewPalette, 0, sizeof(_previewPalette));
            }
        }
    }

    return _previewPaletteLoaded ? _previewPalette : nullptr;
}

// Writes the staged preview (preview.png.VTM) beside the staged save; the
// commit renames it into place with the rest. Returns false when no staged
// preview exists, in which case the commit retires the old picture rather
// than leaving another save's picture on this slot.
static bool save_preview_staged(const char* directory, const unsigned char* pixels)
{
    if (pixels == nullptr) {
        saves_log("preview: no snapshot in %s", directory);
        return false;
    }

    const unsigned char* palette = previewPalette();
    if (palette == nullptr) {
        saves_log("preview: color.pal is unreadable");
        return false;
    }

    char path[COMPAT_MAX_PATH];
    if (!formatPath(path, sizeof(path), "%spreview.png%s", directory, kStagedSuffix)) {
        saves_log("preview: path too long in %s", directory);
        return false;
    }

    if (!write_png(path, pixels, palette)) {
        saves_log("preview: could not write %s", path);
        return false;
    }
    return true;
}

// Writes the staged play-time sidecar. The total is the stretch's starting
// total plus the stretch, not whatever the target slot happened to hold, so
// saving one character over another's slot does not credit the other
// character's hours. Only a first save with no known starting total (no
// load or new game seen this session) falls back to the slot's own count.
static bool save_play_time_staged(const char* directory, unsigned int* totalSeconds)
{
    char path[COMPAT_MAX_PATH];
    char stagedPath[COMPAT_MAX_PATH];
    if (!formatPath(path, sizeof(path), "%sVaultOS.json", directory)
        || !formatPath(stagedPath, sizeof(stagedPath), "%sVaultOS.json%s", directory, kStagedSuffix)) {
        saves_log("time: path too long in %s", directory);
        return false;
    }

    const unsigned int previous = _playTimeBaseKnown ? _playTimeBaseSeconds : readPlayTime(path);
    const unsigned int total = previous + _playTimeMs / 1000;

    char tmpPath[COMPAT_MAX_PATH];
    if (!formatPath(tmpPath, sizeof(tmpPath), "%s%s", stagedPath, kStagedSuffix)) {
        return false;
    }
    FILE* fp = fopen(tmpPath, "wb");
    if (fp == nullptr) {
        saves_log("time: could not write %s", tmpPath);
        return false;
    }

    bool ok = fprintf(fp, "{\n  \"playSeconds\": %u,\n  \"level\": %d,\n  \"xp\": %d\n}\n",
                  total,
                  pcGetStat(PC_STAT_LEVEL),
                  pcGetStat(PC_STAT_EXPERIENCE))
        > 0;
    ok = ok && fflush(fp) == 0 && ::fsync(fileno(fp)) == 0;
    ok = fclose(fp) == 0 && ok;
    if (!ok || compat_rename(tmpPath, stagedPath) != 0) {
        compat_remove(tmpPath);
        saves_log("time: could not write %s", stagedPath);
        return false;
    }

    *totalSeconds = total;
    return true;
}

// The picture a save is shown with is the one inside it, at the offset the game
// reads it back from, drawn with color.pal - the game's own load screen shows
// it exactly so. Only saves whose picture is missing or older than the save
// are regenerated, and only after the header signature and version check
// out, so a corrupt save never overwrites a good picture and every launch
// does not rewrite every slot.
void loadsave_preview_all(void)
{
    if (_patches == nullptr) {
        _patches = settings.system.master_patches_path.c_str();
    }

    const unsigned char* palette = previewPalette();
    if (palette == nullptr) {
        saves_log("preview: color.pal is unreadable");
        return;
    }

    char root[COMPAT_MAX_PATH];
    if (!save_path(root, sizeof(root), "SAVEGAME")) {
        saves_log("preview: install path too long");
        return;
    }
    compat_windows_path_to_native(root);

    static unsigned char thumbnail[LS_PREVIEW_SIZE];

    for (int slot = 1; slot <= LOADSAVE_SLOT_COUNT; slot++) {
        char savePath[COMPAT_MAX_PATH];
        char previewPath[COMPAT_MAX_PATH];
        if (!formatPath(savePath, sizeof(savePath), "%s/SLOT%.2d/SAVE.DAT", root, slot)
            || !formatPath(previewPath, sizeof(previewPath), "%s/SLOT%.2d/preview.png", root, slot)) {
            continue;
        }

        struct stat saveStat;
        if (stat(savePath, &saveStat) != 0) {
            continue;
        }
        struct stat previewStat;
        if (stat(previewPath, &previewStat) == 0
            && previewStat.st_mtime >= saveStat.st_mtime
            && previewStat.st_size > 0) {
            continue;
        }

        FILE* save = fopen(savePath, "rb");
        if (save == nullptr) {
            continue;
        }

        unsigned char header[131];
        bool read = fread(header, 1, sizeof(header), save) == sizeof(header)
            && memcmp(header, LOAD_SAVE_SIGNATURE, strlen(LOAD_SAVE_SIGNATURE)) == 0
            && header[24] == 0 && header[25] == 1
            && header[26] == 0 && header[27] == 2
            && header[28] == 'R'
            && fread(thumbnail, 1, sizeof(thumbnail), save) == sizeof(thumbnail);
        fclose(save);

        if (!read) {
            saves_log("preview: %s is not a readable save; picture left as it is", savePath);
            continue;
        }

        if (!write_png(previewPath, thumbnail, palette)) {
            saves_log("preview: could not write %s", previewPath);
        }
    }
}

// The state the game's own load screen has ready before it opens a slot: the
// messages it reads, the snapshot it skips over, the mouse it puts away and
// the cycle it stops while the files are copied. A load that ran without any
// of it is what left the menu on screen instead of the map.
static int lsgDirectStart(void)
{
    gLoadSaveWindowOldFont = fontGetCurrent();
    fontSetCurrent(103);

    if (!messageListInit(&gLoadSaveMessageList)) {
        saves_log("load: no message list");
        fontSetCurrent(gLoadSaveWindowOldFont);
        return -1;
    }

    _messageListActive = true;
    if (!formatPath(_str, sizeof(_str), "%s%s", asc_5186C8, LSGAME_MSG_NAME)
        || !messageListLoad(&gLoadSaveMessageList, _str)) {
        saves_log("load: could not read %s", LSGAME_MSG_NAME);
        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
        fontSetCurrent(gLoadSaveWindowOldFont);
        return -1;
    }

    _snapshot = (unsigned char*)internal_malloc(61632);
    if (_snapshot == nullptr) {
        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
        fontSetCurrent(gLoadSaveWindowOldFont);
        return -1;
    }
    memset(_snapshot, 0, 61632);

    _thumbnail_image = _snapshot;
    _snapshotBuf = _snapshot + LS_PREVIEW_SIZE;

    colorCycleDisable();
    gameMouseSetCursor(MOUSE_CURSOR_ARROW);

    lsgDirectStarted = true;
    return 0;
}

static void lsgDirectEnd(void)
{
    if (!lsgDirectStarted) {
        return;
    }

    lsgDirectStarted = false;

    colorCycleEnable();
    gameMouseSetCursor(MOUSE_CURSOR_ARROW);

    if (_snapshot != nullptr) {
        internal_free(_snapshot);
        _snapshot = nullptr;
    }

    _thumbnail_image = nullptr;
    _snapshotBuf = nullptr;

    messageListFree(&gLoadSaveMessageList);
    _messageListActive = false;
    fontSetCurrent(gLoadSaveWindowOldFont);
}

// LoadGame
// 0x47C640
int lsgLoadGame(int mode)
{
    if (_loadSaveBusy != 0 || _performingSave || _loadingGame) {
        saves_log("load: skipped, another load/save is in progress");
        return -1;
    }
    LoadSaveBusyGuard busy;
    ScopedGameMode gm(GameMode::kLoadGame);


    const char* body[] = {
        _str1,
        _str2,
    };

    _ls_error_code = 0;
    _patches = settings.system.master_patches_path.c_str();
    if (!validSlot(_slot_cursor)) {
        _slot_cursor = 0;
    }

    // A save the launcher picked opens straight away, without the game's own
    // load screen: the same slot load the quick path uses, with the state that
    // screen has ready before it. The slot was range-checked when it was
    // requested and is checked again here.
    const int requestedSlot = loadsave_take_pending_slot();
    if (requestedSlot >= 0) {
        int rc = -1;

        if (lsgDirectStart() == -1) {
            return -1;
        }

        _slot_cursor = requestedSlot;

        // The slots are read before one is opened: the header, the map and
        // everything a save restores are taken from that list.
        if (_GetSlotList() == -1) {
            saves_log("load: no slot list");
        } else if (_LSstatus[requestedSlot] != SLOT_STATE_OCCUPIED) {
            saves_log("load: slot %.2d is %d", requestedSlot + 1, _LSstatus[requestedSlot]);
        } else if (lsgLoadGameInSlot(requestedSlot) == -1) {
            saves_log("load: slot %.2d did not open", requestedSlot + 1);
        } else {
            rc = 1;
        }

        lsgDirectEnd();

        return rc;
    }

    // Quick-load goes straight to the slot a quick save (or the picker)
    // armed, but only after the slot list says it still holds a readable
    // save. An empty, deleted or corrupt slot falls back to the picker
    // instead of ending the session.
    if (mode == LOAD_SAVE_MODE_QUICK && _quick_done && validSlot(_quickLoadSlot)) {
        if (lsgDirectStart() == 0) {
            _slot_cursor = _quickLoadSlot;
            const bool readable = _GetSlotList() != -1
                && _LSstatus[_quickLoadSlot] == SLOT_STATE_OCCUPIED;
            if (readable && lsgLoadGameInSlot(_quickLoadSlot) != -1) {
                lsgDirectEnd();
                gameMouseSetCursor(MOUSE_CURSOR_ARROW);
                return 1;
            }
            saves_log("load: quick slot %.2d is not readable; showing the picker",
                _quickLoadSlot + 1);
            lsgDirectEnd();
        } else {
            saves_log("load: quick-load could not start; showing the picker");
        }
        _quick_done = false;
        soundPlayFile("iisxxxx1");
    }

    int windowType;
    switch (mode) {
    case LOAD_SAVE_MODE_FROM_MAIN_MENU:
        windowType = LOAD_SAVE_WINDOW_TYPE_LOAD_GAME_FROM_MAIN_MENU;
        break;
    case LOAD_SAVE_MODE_NORMAL:
        windowType = LOAD_SAVE_WINDOW_TYPE_LOAD_GAME;
        break;
    case LOAD_SAVE_MODE_QUICK:
        windowType = LOAD_SAVE_WINDOW_TYPE_PICK_QUICK_LOAD_SLOT;
        break;
    default:
        saves_log("load: unknown mode %d", mode);
        return -1;
    }

    if (lsgWindowInit(windowType) == -1) {
        debugPrint("\nLOADSAVE: ** Error loading save game screen data! **\n");
        return -1;
    }

    if (_GetSlotList() == -1) {
        gameMouseSetCursor(MOUSE_CURSOR_ARROW);
        windowRefresh(gLoadSaveWindow);
        renderPresent();
        soundPlayFile("iisxxxx1");
        copyBounded(_str0, sizeof(_str0), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 106));
        copyBounded(_str1, sizeof(_str1), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 107));
        snprintf(_str2, sizeof(_str2), "\"%s\\\"", "SAVEGAME");
        showDialogBox(_str0, body, 2, 169, 116, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_LARGE);
        lsgWindowFree(windowType);
        return -1;
    }

    switch (_LSstatus[_slot_cursor]) {
    case SLOT_STATE_EMPTY:
    case SLOT_STATE_ERROR:
    case SLOT_STATE_UNSUPPORTED_VERSION:
        blitBufferToBuffer(_loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getData(),
            _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getWidth(),
            _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getHeight(),
            _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getWidth(),
            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 39 + 340,
            LS_WINDOW_WIDTH);
        break;
    default:
        _LoadTumbSlot(_slot_cursor);
        blitBufferToBuffer(_thumbnail_image,
            LS_PREVIEW_WIDTH - 1,
            LS_PREVIEW_HEIGHT - 1,
            LS_PREVIEW_WIDTH,
            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
            LS_WINDOW_WIDTH);
        break;
    }

    _ShowSlotList(LOAD_SAVE_WINDOW_TYPE_LOAD_GAME);
    _DrawInfoBox(_slot_cursor);
    windowRefresh(gLoadSaveWindow);
    renderPresent();
    _dbleclkcntr = 24;

    int rc = -1;
    int doubleClickSlot = -1;
    while (rc == -1) {
        sharedFpsLimiter.mark();

        int keyCode = inputGetInput();
        bool selectionChanged = false;
        int scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_NONE;

        convertMouseWheelToArrowKey(&keyCode);

        if (keyCode == KEY_ESCAPE || keyCode == 501 || _game_user_wants_to_quit != 0) {
            rc = 0;
        } else {
            switch (keyCode) {
            case KEY_ARROW_UP:
                _slot_cursor--;
                if (_slot_cursor < 0) {
                    _slot_cursor = 0;
                }
                selectionChanged = true;
                doubleClickSlot = -1;
                break;
            case KEY_ARROW_DOWN:
                _slot_cursor++;
                if (_slot_cursor > 9) {
                    _slot_cursor = 9;
                }
                selectionChanged = true;
                doubleClickSlot = -1;
                break;
            case KEY_HOME:
                _slot_cursor = 0;
                selectionChanged = true;
                doubleClickSlot = -1;
                break;
            case KEY_END:
                _slot_cursor = 9;
                selectionChanged = true;
                doubleClickSlot = -1;
                break;
            case 506:
                scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_UP;
                break;
            case 504:
                scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_DOWN;
                break;
            case 502:
                if (1) {
                    int mouseX;
                    int mouseY;
                    mouseGetPositionInWindow(gLoadSaveWindow, &mouseX, &mouseY);

                    int clickedSlot = (mouseY - 79) / (3 * fontGetLineHeight() + 4);
                    if (clickedSlot < 0) {
                        clickedSlot = 0;
                    } else if (clickedSlot > 9) {
                        clickedSlot = 9;
                    }

                    _slot_cursor = clickedSlot;
                    if (clickedSlot == doubleClickSlot) {
                        keyCode = 500;
                        soundPlayFile("ib1p1xx1");
                    }

                    selectionChanged = true;
                    scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_NONE;
                    doubleClickSlot = _slot_cursor;
                }
                break;
            case KEY_MINUS:
            case KEY_UNDERSCORE:
                brightnessDecrease();
                break;
            case KEY_EQUAL:
            case KEY_PLUS:
                brightnessIncrease();
                break;
            case KEY_RETURN:
                keyCode = 500;
                break;
            case KEY_CTRL_Q:
            case KEY_CTRL_X:
            case KEY_F10:
                showQuitConfirmationDialog();
                if (_game_user_wants_to_quit != 0) {
                    rc = 0;
                }
                break;
            }
        }

        if (keyCode == 500) {
            if (_LSstatus[_slot_cursor] != SLOT_STATE_EMPTY) {
                rc = 1;
            } else {
                rc = -1;
            }

            selectionChanged = true;
            scrollDirection = LOAD_SAVE_SCROLL_DIRECTION_NONE;
        }

        if (scrollDirection != LOAD_SAVE_SCROLL_DIRECTION_NONE) {
            unsigned int scrollVelocity = 4;
            bool isScrolling = false;
            int scrollCounter = 0;
            do {
                sharedFpsLimiter.mark();

                unsigned int start = getTicks();
                scrollCounter += 1;

                if ((!isScrolling && scrollCounter == 1) || (isScrolling && scrollCounter > 14.4)) {
                    isScrolling = true;

                    if (scrollCounter > 14.4) {
                        scrollVelocity += 1;
                        if (scrollVelocity > 24) {
                            scrollVelocity = 24;
                        }
                    }

                    if (scrollDirection == LOAD_SAVE_SCROLL_DIRECTION_UP) {
                        _slot_cursor -= 1;
                        if (_slot_cursor < 0) {
                            _slot_cursor = 0;
                        }
                    } else {
                        _slot_cursor += 1;
                        if (_slot_cursor > 9) {
                            _slot_cursor = 9;
                        }
                    }

                    switch (_LSstatus[_slot_cursor]) {
                    case SLOT_STATE_EMPTY:
                    case SLOT_STATE_ERROR:
                    case SLOT_STATE_UNSUPPORTED_VERSION:
                        blitBufferToBuffer(_loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getData(),
                            _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getWidth(),
                            _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getHeight(),
                            _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getWidth(),
                            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 39 + 340,
                            LS_WINDOW_WIDTH);
                        break;
                    default:
                        _LoadTumbSlot(_slot_cursor);
                        blitBufferToBuffer(_loadsaveFrmImages[LOAD_SAVE_FRM_BACKGROUND].getData() + LS_WINDOW_WIDTH * 39 + 340,
                            _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getWidth(),
                            _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getHeight(),
                            LS_WINDOW_WIDTH,
                            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 39 + 340,
                            LS_WINDOW_WIDTH);
                        blitBufferToBuffer(_thumbnail_image,
                            LS_PREVIEW_WIDTH - 1,
                            LS_PREVIEW_HEIGHT - 1,
                            LS_PREVIEW_WIDTH,
                            gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
                            LS_WINDOW_WIDTH);
                        break;
                    }

                    _ShowSlotList(LOAD_SAVE_WINDOW_TYPE_LOAD_GAME);
                    _DrawInfoBox(_slot_cursor);
                    windowRefresh(gLoadSaveWindow);
                }

                if (scrollCounter > 14.4) {
                    delay_ms(1000 / scrollVelocity - (getTicks() - start));
                } else {
                    delay_ms(1000 / 24 - (getTicks() - start));
                }

                keyCode = inputGetInput();

                renderPresent();
                sharedFpsLimiter.throttle();
            } while (keyCode != 505 && keyCode != 503);
        } else {
            if (selectionChanged) {
                switch (_LSstatus[_slot_cursor]) {
                case SLOT_STATE_EMPTY:
                case SLOT_STATE_ERROR:
                case SLOT_STATE_UNSUPPORTED_VERSION:
                    blitBufferToBuffer(_loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getData(),
                        _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getWidth(),
                        _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getHeight(),
                        _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getWidth(),
                        gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 39 + 340,
                        LS_WINDOW_WIDTH);
                    break;
                default:
                    _LoadTumbSlot(_slot_cursor);
                    blitBufferToBuffer(_loadsaveFrmImages[LOAD_SAVE_FRM_BACKGROUND].getData() + LS_WINDOW_WIDTH * 39 + 340,
                        _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getWidth(),
                        _loadsaveFrmImages[LOAD_SAVE_FRM_PREVIEW_COVER].getHeight(),
                        LS_WINDOW_WIDTH,
                        gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 39 + 340,
                        LS_WINDOW_WIDTH);
                    blitBufferToBuffer(_thumbnail_image,
                        LS_PREVIEW_WIDTH - 1,
                        LS_PREVIEW_HEIGHT - 1,
                        LS_PREVIEW_WIDTH,
                        gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 58 + 366,
                        LS_WINDOW_WIDTH);
                    break;
                }

                _DrawInfoBox(_slot_cursor);
                _ShowSlotList(LOAD_SAVE_WINDOW_TYPE_LOAD_GAME);
            }

            windowRefresh(gLoadSaveWindow);

            _dbleclkcntr -= 1;
            if (_dbleclkcntr == 0) {
                _dbleclkcntr = 24;
                doubleClickSlot = -1;
            }
        }

        if (rc == 1) {
            switch (_LSstatus[_slot_cursor]) {
            case SLOT_STATE_UNSUPPORTED_VERSION:
                soundPlayFile("iisxxxx1");
                copyBounded(_str0, sizeof(_str0), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 134));
                copyBounded(_str1, sizeof(_str1), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 136));
                copyBounded(_str2, sizeof(_str2), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 135));
                showDialogBox(_str0, body, 2, 169, 116, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_LARGE);
                rc = -1;
                break;
            case SLOT_STATE_ERROR:
                soundPlayFile("iisxxxx1");
                copyBounded(_str0, sizeof(_str0), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 134));
                copyBounded(_str1, sizeof(_str1), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 136));
                showDialogBox(_str0, body, 1, 169, 116, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_LARGE);
                rc = -1;
                break;
            default:
                if (lsgLoadGameInSlot(_slot_cursor) == -1) {
                    gameMouseSetCursor(MOUSE_CURSOR_ARROW);
                    soundPlayFile("iisxxxx1");
                    copyBounded(_str0, sizeof(_str0), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 134));
                    copyBounded(_str1, sizeof(_str1), getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 135));
                    showDialogBox(_str0, body, 1, 169, 116, _colorTable[32328], nullptr, _colorTable[32328], DIALOG_BOX_LARGE);
                    saves_log("load: slot %.2d did not open", _slot_cursor + 1);
                    _GetSlotList();
                    _ShowSlotList(LOAD_SAVE_WINDOW_TYPE_LOAD_GAME);
                    _DrawInfoBox(_slot_cursor);
                    windowRefresh(gLoadSaveWindow);
                    rc = -1;
                }
                break;
            }
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    lsgWindowFree(mode == LOAD_SAVE_MODE_FROM_MAIN_MENU
            ? LOAD_SAVE_WINDOW_TYPE_LOAD_GAME_FROM_MAIN_MENU
            : LOAD_SAVE_WINDOW_TYPE_LOAD_GAME);

    if (mode == LOAD_SAVE_MODE_QUICK && rc == 1 && validSlot(_slot_cursor)) {
        _quick_done = true;
        _quickLoadSlot = _slot_cursor;
    }

    return rc;
}

// 0x47D2E4
static int lsgWindowInit(int windowType)
{
    gLoadSaveWindowOldFont = fontGetCurrent();
    fontSetCurrent(103);

    gLoadSaveWindowIsoWasEnabled = false;
    if (!messageListInit(&gLoadSaveMessageList)) {
        saves_log("window: no message list");
        fontSetCurrent(gLoadSaveWindowOldFont);
        return -1;
    }
    _messageListActive = true;

    if (!formatPath(_str, sizeof(_str), "%s%s", asc_5186C8, LSGAME_MSG_NAME)
        || !messageListLoad(&gLoadSaveMessageList, _str)) {
        saves_log("window: could not read %s", LSGAME_MSG_NAME);
        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
        fontSetCurrent(gLoadSaveWindowOldFont);
        return -1;
    }

    _snapshot = (unsigned char*)internal_malloc(61632);
    if (_snapshot == nullptr) {
        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
        fontSetCurrent(gLoadSaveWindowOldFont);
        return -1;
    }
    memset(_snapshot, 0, 61632);

    _thumbnail_image = _snapshot;
    _snapshotBuf = _snapshot + LS_PREVIEW_SIZE;

    if (windowType != LOAD_SAVE_WINDOW_TYPE_LOAD_GAME_FROM_MAIN_MENU) {
        gLoadSaveWindowIsoWasEnabled = isoDisable();
    }

    colorCycleDisable();

    gameMouseSetCursor(MOUSE_CURSOR_ARROW);

    if (windowType == LOAD_SAVE_WINDOW_TYPE_SAVE_GAME || windowType == LOAD_SAVE_WINDOW_TYPE_PICK_QUICK_SAVE_SLOT) {
        bool gameMouseWasVisible = gameMouseObjectsIsVisible();
        if (gameMouseWasVisible) {
            gameMouseObjectsHide();
        }

        mouseHideCursor();
        tileWindowRefresh();
        mouseShowCursor();

        if (gameMouseWasVisible) {
            gameMouseObjectsShow();
        }

        // For preview take 640x380 area in the center of isometric window.
        // A smaller or absent iso window leaves a blank preview rather
        // than reading before its buffer.
        Window* window = windowGetWindow(gIsoWindow);
        if (window != nullptr && window->buffer != nullptr
            && window->width >= ORIGINAL_ISO_WINDOW_WIDTH
            && window->height >= ORIGINAL_ISO_WINDOW_HEIGHT) {
            unsigned char* isoWindowBuffer = window->buffer
                + window->width * (window->height - ORIGINAL_ISO_WINDOW_HEIGHT) / 2
                + (window->width - ORIGINAL_ISO_WINDOW_WIDTH) / 2;
            blitBufferToBufferStretch(isoWindowBuffer,
                ORIGINAL_ISO_WINDOW_WIDTH,
                ORIGINAL_ISO_WINDOW_HEIGHT,
                window->width,
                _snapshotBuf,
                LS_PREVIEW_WIDTH,
                LS_PREVIEW_HEIGHT,
                LS_PREVIEW_WIDTH);
        } else {
            saves_log("window: iso window too small for a preview");
        }
    }

    for (int index = 0; index < LOAD_SAVE_FRM_COUNT; index++) {
        int fid = buildFid(OBJ_TYPE_INTERFACE, gLoadSaveFrmIds[index], 0, 0, 0);
        if (!_loadsaveFrmImages[index].lock(fid)) {
            while (--index >= 0) {
                _loadsaveFrmImages[index].unlock();
            }
            internal_free(_snapshot);
            _snapshot = nullptr;
            _thumbnail_image = nullptr;
            _snapshotBuf = nullptr;
            messageListFree(&gLoadSaveMessageList);
            _messageListActive = false;
            fontSetCurrent(gLoadSaveWindowOldFont);

            if (windowType != LOAD_SAVE_WINDOW_TYPE_LOAD_GAME_FROM_MAIN_MENU) {
                if (gLoadSaveWindowIsoWasEnabled) {
                    isoEnable();
                }
            }

            colorCycleEnable();
            gameMouseSetCursor(MOUSE_CURSOR_ARROW);
            return -1;
        }
    }

    int lsWindowX = (screenGetWidth() - LS_WINDOW_WIDTH) / 2;
    int lsWindowY = (screenGetHeight() - LS_WINDOW_HEIGHT) / 2;
    gLoadSaveWindow = windowCreate(lsWindowX,
        lsWindowY,
        LS_WINDOW_WIDTH,
        LS_WINDOW_HEIGHT,
        256,
        WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (gLoadSaveWindow == -1) {
        saves_log("window: could not create the load/save window");
        for (int index = 0; index < LOAD_SAVE_FRM_COUNT; index++) {
            _loadsaveFrmImages[index].unlock();
        }
        internal_free(_snapshot);
        _snapshot = nullptr;
        _thumbnail_image = nullptr;
        _snapshotBuf = nullptr;
        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
        fontSetCurrent(gLoadSaveWindowOldFont);

        if (windowType != LOAD_SAVE_WINDOW_TYPE_LOAD_GAME_FROM_MAIN_MENU) {
            if (gLoadSaveWindowIsoWasEnabled) {
                isoEnable();
            }
        }

        colorCycleEnable();
        gameMouseSetCursor(MOUSE_CURSOR_ARROW);
        return -1;
    }

    gLoadSaveWindowBuffer = windowGetBuffer(gLoadSaveWindow);
    if (gLoadSaveWindowBuffer == nullptr) {
        saves_log("window: no window buffer");
        lsgWindowFree(windowType);
        return -1;
    }
    {
        // Copy only what the FRM actually holds; a short FRM leaves the
        // rest of the window blank instead of reading past its data.
        const unsigned char* background = _loadsaveFrmImages[LOAD_SAVE_FRM_BACKGROUND].getData();
        const int backgroundWidth = _loadsaveFrmImages[LOAD_SAVE_FRM_BACKGROUND].getWidth();
        const int backgroundHeight = _loadsaveFrmImages[LOAD_SAVE_FRM_BACKGROUND].getHeight();
        memset(gLoadSaveWindowBuffer, 0, LS_WINDOW_WIDTH * LS_WINDOW_HEIGHT);
        if (background != nullptr && backgroundWidth > 0 && backgroundHeight > 0) {
            const int copyWidth = std::min(backgroundWidth, LS_WINDOW_WIDTH);
            const int copyHeight = std::min(backgroundHeight, LS_WINDOW_HEIGHT);
            for (int y = 0; y < copyHeight; y++) {
                memcpy(gLoadSaveWindowBuffer + y * LS_WINDOW_WIDTH,
                    background + y * backgroundWidth, copyWidth);
            }
        } else {
            saves_log("window: background FRM is empty");
        }
    }

    int messageId;
    switch (windowType) {
    case LOAD_SAVE_WINDOW_TYPE_SAVE_GAME:
        // SAVE GAME
        messageId = 102;
        break;
    case LOAD_SAVE_WINDOW_TYPE_PICK_QUICK_SAVE_SLOT:
        // PICK A QUICK SAVE SLOT
        messageId = 103;
        break;
    case LOAD_SAVE_WINDOW_TYPE_LOAD_GAME:
    case LOAD_SAVE_WINDOW_TYPE_LOAD_GAME_FROM_MAIN_MENU:
        // LOAD GAME
        messageId = 100;
        break;
    case LOAD_SAVE_WINDOW_TYPE_PICK_QUICK_LOAD_SLOT:
        // PICK A QUICK LOAD SLOT
        messageId = 101;
        break;
    default:
        assert(false && "Should be unreachable");
    }

    char* msg;

    msg = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, messageId);
    fontDrawText(gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 27 + 48, msg, LS_WINDOW_WIDTH, LS_WINDOW_WIDTH, _colorTable[18979]);

    // DONE
    msg = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 104);
    fontDrawText(gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 348 + 410, msg, LS_WINDOW_WIDTH, LS_WINDOW_WIDTH, _colorTable[18979]);

    // CANCEL
    msg = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 105);
    fontDrawText(gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 348 + 515, msg, LS_WINDOW_WIDTH, LS_WINDOW_WIDTH, _colorTable[18979]);

    int btn;

    btn = buttonCreate(gLoadSaveWindow,
        391,
        349,
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getHeight(),
        -1,
        -1,
        -1,
        500,
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_NORMAL].getData(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getData(),
        nullptr,
        BUTTON_FLAG_TRANSPARENT);
    if (btn != -1) {
        buttonSetCallbacks(btn, _gsound_red_butt_press, _gsound_red_butt_release);
    }

    btn = buttonCreate(gLoadSaveWindow,
        495,
        349,
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getHeight(),
        -1,
        -1,
        -1,
        501,
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_NORMAL].getData(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getData(),
        nullptr,
        BUTTON_FLAG_TRANSPARENT);
    if (btn != -1) {
        buttonSetCallbacks(btn, _gsound_red_butt_press, _gsound_red_butt_release);
    }

    btn = buttonCreate(gLoadSaveWindow,
        35,
        58,
        _loadsaveFrmImages[LOAD_SAVE_FRM_ARROW_UP_PRESSED].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_ARROW_UP_PRESSED].getHeight(),
        -1,
        505,
        506,
        505,
        _loadsaveFrmImages[LOAD_SAVE_FRM_ARROW_UP_NORMAL].getData(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_ARROW_UP_PRESSED].getData(),
        nullptr,
        BUTTON_FLAG_TRANSPARENT);
    if (btn != -1) {
        buttonSetCallbacks(btn, _gsound_red_butt_press, _gsound_red_butt_release);
    }

    btn = buttonCreate(gLoadSaveWindow,
        35,
        _loadsaveFrmImages[LOAD_SAVE_FRM_ARROW_UP_PRESSED].getHeight() + 58,
        _loadsaveFrmImages[LOAD_SAVE_FRM_ARROW_DOWN_PRESSED].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_ARROW_DOWN_PRESSED].getHeight(),
        -1,
        503,
        504,
        503,
        _loadsaveFrmImages[LOAD_SAVE_FRM_ARROW_DOWN_NORMAL].getData(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_ARROW_DOWN_PRESSED].getData(),
        nullptr,
        BUTTON_FLAG_TRANSPARENT);
    if (btn != -1) {
        buttonSetCallbacks(btn, _gsound_red_butt_press, _gsound_red_butt_release);
    }

    buttonCreate(gLoadSaveWindow, 55, 87, 230, 353, -1, -1, -1, 502, nullptr, nullptr, nullptr, BUTTON_FLAG_TRANSPARENT);
    fontSetCurrent(101);

    return 0;
}

// 0x47D824
static int lsgWindowFree(int windowType)
{
    if (gLoadSaveWindow != -1) {
        windowDestroy(gLoadSaveWindow);
        gLoadSaveWindow = -1;
    }
    gLoadSaveWindowBuffer = nullptr;
    fontSetCurrent(gLoadSaveWindowOldFont);
    if (_messageListActive) {
        messageListFree(&gLoadSaveMessageList);
        _messageListActive = false;
    }

    for (int index = 0; index < LOAD_SAVE_FRM_COUNT; index++) {
        _loadsaveFrmImages[index].unlock();
    }

    if (_snapshot != nullptr) {
        internal_free(_snapshot);
        _snapshot = nullptr;
    }
    _thumbnail_image = nullptr;
    _snapshotBuf = nullptr;

    if (windowType != LOAD_SAVE_WINDOW_TYPE_LOAD_GAME_FROM_MAIN_MENU) {
        if (gLoadSaveWindowIsoWasEnabled) {
            isoEnable();
        }
    }

    colorCycleEnable();
    gameMouseSetCursor(MOUSE_CURSOR_ARROW);

    return 0;
}

// 0x47D88C
static int lsgPerformSaveGame()
{
    const int slot = _slot_cursor;

    // The three automatic slots are written by their own saves, never by the save
    // window: the window's cursor cannot reach them, and this is the second lock
    // on the same door.
    if (!validSlot(slot) || (!savingAutomatic && !loadsave_slot_is_manual(slot))) {
        saves_log("save: refusing slot %d", slot);
        return -1;
    }
    if (_performingSave || _loadingGame) {
        saves_log("save: slot %.2d skipped, another load/save is in progress", slot + 1);
        return -1;
    }
    if (_patches == nullptr || _snapshotBuf == nullptr || gDude == nullptr) {
        saves_log("save: slot %.2d skipped, game is not ready", slot + 1);
        return -1;
    }

    _performingSave = true;
    _stagedSaveTargets.clear();
    _ls_error_code = 0;
    gameMouseSetCursor(MOUSE_CURSOR_WAIT_PLANET);
    backgroundSoundPause();

    // Every failure path lands here: staged files are removed, the previous
    // save (if any) is exactly as it was, and the failure is logged.
    std::vector<CommitItem> items;
    auto fail = [&](const char* what) {
        saves_log("save: slot %.2d failed (%s); previous save left untouched", slot + 1, what);
        debugPrint("\nLOADSAVE: ** Error saving game: %s **\n", what);
        removeStagedFiles(items);
        _stagedSaveTargets.clear();
        _partyMemberUnPrepSave();
        backgroundSoundResume();
        _performingSave = false;
        return -1;
    };

    char slotDir[COMPAT_MAX_PATH];
    char relativeDir[COMPAT_MAX_PATH];
    if (!slotAbsoluteDir(slot, slotDir, sizeof(slotDir))
        || !slotRelativeDir(slot, relativeDir, sizeof(relativeDir))) {
        return fail("install path too long");
    }

    char path[COMPAT_MAX_PATH];
    if (!formatPath(path, sizeof(path), "%s\\SAVEGAME", _patches) || !ensureDirectory(path)
        || !ensureDirectory(slotDir)
        || !formatPath(path, sizeof(path), "%s%s", slotDir, PROTO_DIR_NAME) || !ensureDirectory(path)
        || !formatPath(path, sizeof(path), "%s%s\\%s", slotDir, PROTO_DIR_NAME, CRITTERS_DIR_NAME) || !ensureDirectory(path)
        || !formatPath(path, sizeof(path), "%s%s\\%s", slotDir, PROTO_DIR_NAME, ITEMS_DIR_NAME) || !ensureDirectory(path)) {
        return fail("could not create the slot folders");
    }

    // Roll back an interrupted earlier commit, then clear staged files.
    // A legacy SAVE.BAK with no SAVE.DAT is the previous code's only copy
    // of the save: put it back before doing anything else.
    recoverDirectory(relativeDir);
    {
        char protoRelative[COMPAT_MAX_PATH];
        if (formatPath(protoRelative, sizeof(protoRelative), "%s%s\\%s\\", relativeDir, PROTO_DIR_NAME, CRITTERS_DIR_NAME)) {
            recoverDirectory(protoRelative);
        }
        if (formatPath(protoRelative, sizeof(protoRelative), "%s%s\\%s\\", relativeDir, PROTO_DIR_NAME, ITEMS_DIR_NAME)) {
            recoverDirectory(protoRelative);
        }
        char legacyBackup[COMPAT_MAX_PATH];
        char saveDat[COMPAT_MAX_PATH];
        if (formatPath(legacyBackup, sizeof(legacyBackup), "%sSAVE.BAK", slotDir)
            && formatPath(saveDat, sizeof(saveDat), "%sSAVE.DAT", slotDir)
            && pathExists(legacyBackup) && !pathExists(saveDat)) {
            if (compat_rename(legacyBackup, saveDat) == 0) {
                saves_log("save: restored legacy SAVE.BAK in slot %.2d", slot + 1);
            } else {
                saves_log("save: legacy SAVE.BAK in slot %.2d could not be restored; refusing to overwrite it", slot + 1);
                return fail("legacy backup could not be restored");
            }
        }
    }

    // Stage SAVE.DAT beside the slot's own; the handlers stage the map and
    // proto files the same way (see _GameMap2Slot).
    CommitItem saveDatItem;
    saveDatItem.target = std::string(slotDir) + "SAVE.DAT";
    saveDatItem.staged = withSuffix(saveDatItem.target, kStagedSuffix);
    items.push_back(saveDatItem);

    if (!formatPath(_gmpath, sizeof(_gmpath), "%sSAVE.DAT%s", relativeDir, kStagedSuffix)) {
        return fail("install path too long");
    }
    debugPrint("\nLOADSAVE: Save name: %s\n", _gmpath);

    _flptr = fileOpen(_gmpath, "wb");
    if (_flptr == nullptr) {
        return fail("could not open the staged save for writing");
    }

    long pos = fileTell(_flptr);
    if (lsgSaveHeaderInSlot(slot) == -1) {
        debugPrint("LOADSAVE: Save file header size written: %ld bytes.\n", fileTell(_flptr) - pos);
        fileClose(_flptr);
        _flptr = nullptr;
        return fail("writing the header");
    }

    for (int index = 0; index < LOAD_SAVE_HANDLER_COUNT; index++) {
        pos = fileTell(_flptr);
        SaveGameHandler* handler = _master_save_list[index];
        if (handler(_flptr) == -1) {
            fileClose(_flptr);
            _flptr = nullptr;
            char what[64];
            snprintf(what, sizeof(what), "writing save function #%d", index);
            return fail(what);
        }
        debugPrint("LOADSAVE: Save function #%d data size written: %ld bytes.\n", index, fileTell(_flptr) - pos);
    }

    debugPrint("LOADSAVE: Total save data written: %ld bytes.\n", fileTell(_flptr));
    if (fileClose(_flptr) != 0) {
        _flptr = nullptr;
        return fail("closing the staged save");
    }
    _flptr = nullptr;
    if (!fsyncPath(saveDatItem.staged.c_str())) {
        return fail("fsyncing the staged save");
    }

    // SFALL: sfallgv.sav is part of the save, staged and committed with it;
    // its failure is a save failure, not a silent mismatch.
    CommitItem sfallItem;
    sfallItem.target = std::string(slotDir) + "sfallgv.sav";
    sfallItem.staged = withSuffix(sfallItem.target, kStagedSuffix);
    items.push_back(sfallItem);

    if (!formatPath(_gmpath, sizeof(_gmpath), "%ssfallgv.sav%s", relativeDir, kStagedSuffix)) {
        return fail("install path too long");
    }
    _flptr = fileOpen(_gmpath, "wb");
    if (_flptr == nullptr) {
        return fail("could not open the staged sfall globals");
    }
    bool sfallOk = sfall_gl_vars_save(_flptr);
    // Fill the remaining sections with zeros so sfall can read our global
    // vars and skip the rest.
    const int zero = 0;
    for (int section = 0; sfallOk && section < 7; section++) {
        sfallOk = fileWrite(&zero, sizeof(zero), 1, _flptr) == 1;
    }
    if (fileClose(_flptr) != 0) {
        sfallOk = false;
    }
    _flptr = nullptr;
    if (!sfallOk || !fsyncPath(sfallItem.staged.c_str())) {
        return fail("writing the sfall globals");
    }

    // Sidecars are staged after the save itself is known good and committed
    // with it. A sidecar failure is logged and does not fail the save, but
    // play time is only reset when its sidecar actually lands.
    char nativeDir[COMPAT_MAX_PATH];
    unsigned int playTimeTotal = 0;
    bool playTimeStaged = false;
    if (lsgSaveSlotDirectory(slot, nativeDir, sizeof(nativeDir))) {
        CommitItem previewItem;
        previewItem.target = std::string(slotDir) + "preview.png";
        if (save_preview_staged(nativeDir, _snapshotBuf)) {
            previewItem.staged = withSuffix(previewItem.target, kStagedSuffix);
        }
        // With no staged preview the old picture is retired by the commit.
        items.push_back(previewItem);

        if (save_play_time_staged(nativeDir, &playTimeTotal)) {
            CommitItem timeItem;
            timeItem.target = std::string(slotDir) + "VaultOS.json";
            timeItem.staged = withSuffix(timeItem.target, kStagedSuffix);
            items.push_back(timeItem);
            playTimeStaged = true;
        }
    } else {
        saves_log("save: no sidecar folder for slot %.2d", slot + 1);
    }

    // Everything else staged by the handlers: map files in the slot folder,
    // party protos under proto/. Stale maps/protos the new save does not
    // reference are retired by the same commit (backed up first).
    {
        for (const std::string& target : _stagedSaveTargets) {
            bool known = false;
            for (const CommitItem& item : items) {
                if (compat_stricmp(item.target.c_str(), target.c_str()) == 0) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                CommitItem item;
                item.target = target;
                item.staged = withSuffix(target, kStagedSuffix);
                items.push_back(item);
            }
        }

        std::vector<std::string> stagedNames;
        char pattern[COMPAT_MAX_PATH];
        if (!formatPath(pattern, sizeof(pattern), "%s*%s", relativeDir, kStagedSuffix)
            || !listFileNames(pattern, &stagedNames)) {
            return fail("listing the staged files");
        }
        for (const std::string& name : stagedNames) {
            std::string targetName = name.substr(0, name.size() - strlen(kStagedSuffix));
            if (!validSimpleFileName(targetName.c_str())) {
                continue;
            }
            const std::string target = std::string(slotDir) + targetName;
            bool known = false;
            for (const CommitItem& item : items) {
                if (compat_stricmp(item.target.c_str(), target.c_str()) == 0) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                CommitItem item;
                item.target = target;
                item.staged = std::string(slotDir) + name;
                items.push_back(item);
            }
        }

        const char* protoDirs[2] = { CRITTERS_DIR_NAME, ITEMS_DIR_NAME };
        for (const char* protoDir : protoDirs) {
            char protoRelative[COMPAT_MAX_PATH];
            char protoAbsolute[COMPAT_MAX_PATH];
            if (!formatPath(protoRelative, sizeof(protoRelative), "%s%s\\%s\\", relativeDir, PROTO_DIR_NAME, protoDir)
                || !formatPath(protoAbsolute, sizeof(protoAbsolute), "%s%s\\%s\\", slotDir, PROTO_DIR_NAME, protoDir)) {
                return fail("install path too long");
            }
            std::vector<std::string> protoStaged;
            if (!formatPath(pattern, sizeof(pattern), "%s*%s", protoRelative, kStagedSuffix)
                || !listFileNames(pattern, &protoStaged)) {
                return fail("listing the staged protos");
            }
            for (const std::string& name : protoStaged) {
                std::string targetName = name.substr(0, name.size() - strlen(kStagedSuffix));
                if (!validSimpleFileName(targetName.c_str())) {
                    continue;
                }
                CommitItem item;
                item.target = std::string(protoAbsolute) + targetName;
                item.staged = std::string(protoAbsolute) + name;
                items.push_back(item);
            }
            // Retire protos the new save no longer references.
            std::vector<std::string> existing;
            if (formatPath(pattern, sizeof(pattern), "%s*.%s", protoRelative, PROTO_FILE_EXT)
                && listFileNames(pattern, &existing)) {
                for (const std::string& name : existing) {
                    const std::string target = std::string(protoAbsolute) + name;
                    bool referenced = false;
                    for (const CommitItem& item : items) {
                        if (compat_stricmp(item.target.c_str(), target.c_str()) == 0) {
                            referenced = true;
                            break;
                        }
                    }
                    if (!referenced) {
                        CommitItem item;
                        item.target = target;
                        items.push_back(item);
                    }
                }
            }
        }

        // Retire map files the new save does not reference. sfallgv.sav is
        // already a commit target and is never retired.
        std::vector<std::string> existingMaps;
        if (formatPath(pattern, sizeof(pattern), "%s*.SAV", relativeDir)
            && listFileNames(pattern, &existingMaps)) {
            for (const std::string& name : existingMaps) {
                if (compat_stricmp(name.c_str(), "sfallgv.sav") == 0) {
                    continue;
                }
                const std::string target = std::string(slotDir) + name;
                bool referenced = false;
                for (const CommitItem& item : items) {
                    if (compat_stricmp(item.target.c_str(), target.c_str()) == 0) {
                        referenced = true;
                        break;
                    }
                }
                if (!referenced) {
                    CommitItem item;
                    item.target = target;
                    items.push_back(item);
                }
            }
        }
    }

    std::vector<std::string> directories;
    directories.push_back(slotDir);
    {
        char protoAbsolute[COMPAT_MAX_PATH];
        if (formatPath(protoAbsolute, sizeof(protoAbsolute), "%s%s\\%s\\", slotDir, PROTO_DIR_NAME, CRITTERS_DIR_NAME)) {
            directories.push_back(protoAbsolute);
        }
        if (formatPath(protoAbsolute, sizeof(protoAbsolute), "%s%s\\%s\\", slotDir, PROTO_DIR_NAME, ITEMS_DIR_NAME)) {
            directories.push_back(protoAbsolute);
        }
    }

    if (!commitStagedFiles(&items, directories)) {
        return fail("committing the staged save");
    }

    _stagedSaveTargets.clear();
    if (playTimeStaged) {
        _playTimeBaseSeconds = playTimeTotal;
        _playTimeBaseKnown = true;
        _playTimeMs = 0;
    }

    saves_log("save: slot %.2d written", slot + 1);

    gLoadSaveMessageListItem.num = 140;
    if (messageListGetItem(&gLoadSaveMessageList, &gLoadSaveMessageListItem)) {
        displayMonitorAddMessage(gLoadSaveMessageListItem.text);
    } else {
        debugPrint("\nError: Couldn't find LoadSave Message!");
    }

    backgroundSoundResume();
    _performingSave = false;
    return 0;
}

// 0x47DC60
bool _isLoadingGame()
{
    return _loadingGame;
}

// 0x47DC68
static int lsgLoadGameInSlot(int slot)
{
    if (!validSlot(slot)) {
        saves_log("load: refusing slot %d", slot);
        return -1;
    }
    if (_loadingGame || _performingSave) {
        saves_log("load: slot %.2d skipped, another load/save is in progress", slot + 1);
        return -1;
    }
    if (_patches == nullptr) {
        _patches = settings.system.master_patches_path.c_str();
    }

    _loadingGame = true;

    // The slot asked for is the one the whole load works on: its header, the
    // files it reads and the data it fills are all found by the slot the
    // window would have selected, which was still the first one.
    _slot_cursor = slot;

    if (isInCombat()) {
        interfaceBarEndButtonsHide(false);
        _combat_over_from_load();
        gameMouseSetCursor(MOUSE_CURSOR_WAIT_PLANET);
    }

    char relativeDir[COMPAT_MAX_PATH];
    if (!slotRelativeDir(slot, relativeDir, sizeof(relativeDir))
        || !formatPath(_gmpath, sizeof(_gmpath), "%sSAVE.DAT", relativeDir)) {
        _loadingGame = false;
        return -1;
    }

    LoadSaveSlotData* ptr = &(_LSData[slot]);
    terminateHeaderStrings(ptr);
    debugPrint("\nLOADSAVE: Load name: %s\n", ptr->description);

    _flptr = fileOpen(_gmpath, "rb");
    if (_flptr == nullptr) {
        debugPrint("\nLOADSAVE: ** Error opening load game file for reading! **\n");
        saves_log("load: slot %.2d SAVE.DAT could not be opened", slot + 1);
        _loadingGame = false;
        return -1;
    }

    // The header is validated before any handler runs, so a corrupt save is
    // refused before the running game is reset.
    long pos = fileTell(_flptr);
    if (lsgLoadHeaderInSlot(slot) == -1) {
        debugPrint("\nLOADSAVE: ** Error reading save  game header! **\n");
        saves_log("load: slot %.2d header is not a readable save", slot + 1);
        fileClose(_flptr);
        _flptr = nullptr;
        _loadingGame = false;
        return -1;
    }

    debugPrint("LOADSAVE: Load file header size read: %ld bytes.\n", fileTell(_flptr) - pos);

    for (int index = 0; index < LOAD_SAVE_HANDLER_COUNT; index += 1) {
        pos = fileTell(_flptr);
        LoadGameHandler* handler = _master_load_list[index];
        if (handler(_flptr) == -1) {
            debugPrint("\nLOADSAVE: ** Error reading load function #%d data! **\n", index);
            debugPrint("LOADSAVE: Load function #%d data size read: %ld bytes.\n", index, fileTell(_flptr) - pos);
            saves_log("load: slot %.2d failed in load handler #%d", slot + 1, index);
            fileClose(_flptr);
            _flptr = nullptr;
            gameReset();
            _loadingGame = false;
            return -1;
        }

        debugPrint("LOADSAVE: Load function #%d data size read: %ld bytes.\n", index, fileTell(_flptr) - pos);
    }

    debugPrint("LOADSAVE: Total load data read: %ld bytes.\n", fileTell(_flptr));
    fileClose(_flptr);
    _flptr = nullptr;

    // SFALL: Load sfallgv.sav. A present but unreadable file is logged; the
    // save itself has loaded, so the session continues without its globals
    // rather than discarding a good load.
    if (formatPath(_gmpath, sizeof(_gmpath), "%ssfallgv.sav", relativeDir)) {
        _flptr = fileOpen(_gmpath, "rb");
        if (_flptr != nullptr) {
            if (!sfall_gl_vars_load(_flptr)) {
                debugPrint("LOADSAVE (SFALL): ** Error loading global vars **\n");
                saves_log("load: slot %.2d sfall globals could not be read", slot + 1);
            }
            fileClose(_flptr);
            _flptr = nullptr;
        }
    }

    if (MapDirErase("MAPS\\", "BAK") == -1) {
        saves_log("load: could not clear legacy map backups");
    }
    _proto_dude_update_gender();

    // Game Loaded.
    gLoadSaveMessageListItem.num = 141;
    if (messageListGetItem(&gLoadSaveMessageList, &gLoadSaveMessageListItem) == 1) {
        displayMonitorAddMessage(gLoadSaveMessageListItem.text);
    } else {
        debugPrint("\nError: Couldn't find LoadSave Message!");
    }

    _loadingGame = false;

    // The loaded game is not a new one: its automatic saves are the ones on
    // disk, the next background save is yet to come, and play time starts
    // from this save's own total. Quick-load stays armed only for the slot
    // it was armed for.
    initialSavesNext = -1;
    _initialSaveNextAttempt = 0;
    backgroundSaved = false;
    if (slot != _quickLoadSlot) {
        _quick_done = false;
    }
    _playTimeMs = 0;
    _playTimeTickStarted = false;
    _playTimeBaseSeconds = 0;
    _playTimeBaseKnown = true;
    {
        char nativeDir[COMPAT_MAX_PATH];
        char sidecarPath[COMPAT_MAX_PATH];
        if (lsgSaveSlotDirectory(slot, nativeDir, sizeof(nativeDir))
            && formatPath(sidecarPath, sizeof(sidecarPath), "%sVaultOS.json", nativeDir)) {
            _playTimeBaseSeconds = readPlayTime(sidecarPath);
        }
    }

    // SFALL: Start global scripts.
    sfall_gl_scr_exec_start_proc();

    return 0;
}

// 0x47DF10
static int lsgSaveHeaderInSlot(int slot)
{
    _ls_error_code = 4;

    if (!validSlot(slot) || _flptr == nullptr || gDude == nullptr || _snapshotBuf == nullptr) {
        return -1;
    }

    LoadSaveSlotData* ptr = &(_LSData[slot]);
    memset(ptr->signature, 0, sizeof(ptr->signature));
    memcpy(ptr->signature, LOAD_SAVE_SIGNATURE, strlen(LOAD_SAVE_SIGNATURE));

    if (fileWrite(ptr->signature, 1, 24, _flptr) != 24) {
        return -1;
    }

    // The field names are swapped relative to the bytes (versionMinor holds
    // the major version); the byte order is the save format and stays.
    short temp[3];
    temp[0] = VERSION_MAJOR;
    temp[1] = VERSION_MINOR;

    ptr->versionMinor = temp[0];
    ptr->versionMajor = temp[1];

    if (fileWriteInt16List(_flptr, temp, 2) == -1) {
        return -1;
    }

    ptr->versionRelease = VERSION_RELEASE;
    if (fileWriteUInt8(_flptr, VERSION_RELEASE) == -1) {
        return -1;
    }

    const char* characterName = critterGetName(gDude);
    memset(ptr->characterName, 0, sizeof(ptr->characterName));
    if (characterName != nullptr) {
        strncpy(ptr->characterName, characterName, sizeof(ptr->characterName) - 1);
    }

    if (fileWrite(ptr->characterName, 32, 1, _flptr) != 1) {
        return -1;
    }

    terminateHeaderStrings(ptr);
    if (fileWrite(ptr->description, 30, 1, _flptr) != 1) {
        return -1;
    }

    // Written day, month, year (the inherited byte order); the loader reads
    // it back in that order. A failed localtime writes a zero date rather
    // than dereferencing null.
    const time_t now = time(nullptr);
    struct tm* local = localtime(&now);
    if (local != nullptr) {
        temp[0] = (short)local->tm_mday;
        temp[1] = (short)(local->tm_mon + 1);
        temp[2] = (short)(local->tm_year + 1900);
        ptr->fileTime = local->tm_hour * 100 + local->tm_min;
    } else {
        saves_log("save: localtime failed; writing a zero file date");
        temp[0] = 0;
        temp[1] = 0;
        temp[2] = 0;
        ptr->fileTime = 0;
    }
    ptr->fileDay = temp[0];
    ptr->fileMonth = temp[1];
    ptr->fileYear = temp[2];

    if (fileWriteInt16List(_flptr, temp, 3) == -1) {
        return -1;
    }

    if (_db_fwriteLong(_flptr, ptr->fileTime) == -1) {
        return -1;
    }

    int month;
    int day;
    int year;
    gameTimeGetDate(&month, &day, &year);
    month = std::min(12, std::max(1, month));
    day = std::min(31, std::max(1, day));

    temp[0] = (short)month;
    temp[1] = (short)day;
    temp[2] = (short)year;
    ptr->gameMonth = temp[0];
    ptr->gameDay = temp[1];
    ptr->gameYear = temp[2];
    ptr->gameTime = gameTimeGetTime();

    if (fileWriteInt16List(_flptr, temp, 3) == -1) {
        return -1;
    }

    if (fileWriteUInt32(_flptr, ptr->gameTime) == -1) {
        return -1;
    }

    ptr->elevation = (short)std::min(2, std::max(0, gElevation));
    if (fileWriteInt16(_flptr, ptr->elevation) == -1) {
        return -1;
    }

    ptr->map = (short)std::max(0, mapGetCurrentMap());
    if (fileWriteInt16(_flptr, ptr->map) == -1) {
        return -1;
    }

    char mapName[128];
    memset(mapName, 0, sizeof(mapName));
    memcpy(mapName, gMapHeader.name, sizeof(gMapHeader.name));
    mapName[sizeof(gMapHeader.name) - 1] = '\0';

    // NOTE: Uppercased from "sav".
    char* v1 = _strmfe(_str, mapName, "SAV");
    memset(ptr->fileName, 0, sizeof(ptr->fileName));
    if (v1 != nullptr) {
        strncpy(ptr->fileName, v1, sizeof(ptr->fileName) - 1);
    }
    if (!validSaveMapName(ptr->fileName)) {
        saves_log("save: current map name %s is not a saveable file name", mapName);
        return -1;
    }
    if (fileWrite(ptr->fileName, 16, 1, _flptr) != 1) {
        return -1;
    }

    if (fileWrite(_snapshotBuf, LS_PREVIEW_SIZE, 1, _flptr) != 1) {
        return -1;
    }

    memset(mapName, 0, sizeof(mapName));
    if (fileWrite(mapName, 1, 128, _flptr) != 128) {
        return -1;
    }

    // Sidecars are staged by lsgPerformSaveGame after the whole save is
    // known good, never during header writing.
    _ls_error_code = 0;

    return 0;
}

// 0x47E2E4
static int lsgLoadHeaderInSlot(int slot)
{
    _ls_error_code = 3;

    if (!validSlot(slot) || _flptr == nullptr) {
        return -1;
    }

    LoadSaveSlotData* ptr = &(_LSData[slot]);
    memset(ptr, 0, sizeof(*ptr));

    if (fileRead(ptr->signature, 1, 24, _flptr) != 24) {
        return -1;
    }
    ptr->signature[sizeof(ptr->signature) - 1] = '\0';

    if (strncmp(ptr->signature, LOAD_SAVE_SIGNATURE, strlen(LOAD_SAVE_SIGNATURE)) != 0) {
        debugPrint("\nLOADSAVE: ** Invalid save file on load! **\n");
        _ls_error_code = 2;
        return -1;
    }

    short v8[3];
    if (fileReadInt16List(_flptr, v8, 2) == -1) {
        return -1;
    }

    ptr->versionMinor = v8[0];
    ptr->versionMajor = v8[1];

    if (fileReadUInt8(_flptr, &(ptr->versionRelease)) == -1) {
        return -1;
    }

    if (ptr->versionMinor != 1 || ptr->versionMajor != 2 || ptr->versionRelease != 'R') {
        debugPrint("\nLOADSAVE: Load slot #%d Version: %d.%d%c\n", slot, ptr->versionMinor, ptr->versionMajor, ptr->versionRelease);
        _ls_error_code = 1;
        return -1;
    }

    if (fileRead(ptr->characterName, 32, 1, _flptr) != 1) {
        return -1;
    }

    if (fileRead(ptr->description, 30, 1, _flptr) != 1) {
        return -1;
    }

    if (fileReadInt16List(_flptr, v8, 3) == -1) {
        return -1;
    }

    // Day, month, year: the order the writer has always used.
    ptr->fileDay = v8[0];
    ptr->fileMonth = v8[1];
    ptr->fileYear = v8[2];

    if (_db_freadInt(_flptr, &(ptr->fileTime)) == -1) {
        return -1;
    }

    if (fileReadInt16List(_flptr, v8, 3) == -1) {
        return -1;
    }

    ptr->gameMonth = v8[0];
    ptr->gameDay = v8[1];
    ptr->gameYear = v8[2];

    if (fileReadUInt32(_flptr, &(ptr->gameTime)) == -1) {
        return -1;
    }

    if (fileReadInt16(_flptr, &(ptr->elevation)) == -1) {
        return -1;
    }

    if (fileReadInt16(_flptr, &(ptr->map)) == -1) {
        return -1;
    }

    if (fileRead(ptr->fileName, 1, 16, _flptr) != 16) {
        return -1;
    }

    terminateHeaderStrings(ptr);

    // Everything the UI and the loader index or open by is range-checked
    // here, before the slot is shown as occupied or any handler runs.
    if (ptr->gameMonth < 1 || ptr->gameMonth > 12
        || ptr->gameDay < 1 || ptr->gameDay > 31
        || ptr->elevation < 0 || ptr->elevation > 2
        || ptr->map < 0 || ptr->map > 1023
        || !validSaveMapName(ptr->fileName)) {
        debugPrint("\nLOADSAVE: ** Save header fields out of range on load! **\n");
        saves_log("load: slot %.2d header fields out of range (month %d, day %d, elevation %d, map %d, file %s)",
            slot + 1, ptr->gameMonth, ptr->gameDay, ptr->elevation, ptr->map, ptr->fileName);
        _ls_error_code = 2;
        return -1;
    }

    if (fileSeek(_flptr, LS_PREVIEW_SIZE, SEEK_CUR) != 0) {
        return -1;
    }

    if (fileSeek(_flptr, 128, SEEK_CUR) != 0) {
        return -1;
    }

    _ls_error_code = 0;

    return 0;
}

// 0x47E5D0
static int _GetSlotList()
{
    for (int index = 0; index < LOADSAVE_SLOT_COUNT; index += 1) {
        char path[COMPAT_MAX_PATH];
        if (!formatPath(path, sizeof(path), "SAVEGAME\\SLOT%.2d\\SAVE.DAT", index + 1)) {
            _LSstatus[index] = SLOT_STATE_ERROR;
            continue;
        }

        int fileSize;
        if (dbGetFileSize(path, &fileSize) != 0) {
            _LSstatus[index] = SLOT_STATE_EMPTY;
            continue;
        }

        _flptr = fileOpen(path, "rb");
        if (_flptr == nullptr) {
            debugPrint("\nLOADSAVE: ** Error opening save game for reading! **\n");
            saves_log("load: slot %.2d SAVE.DAT could not be opened", index + 1);
            _LSstatus[index] = SLOT_STATE_ERROR;
            continue;
        }

        if (lsgLoadHeaderInSlot(index) == -1) {
            if (_ls_error_code == 1) {
                debugPrint("LOADSAVE: ** save file #%d is an older version! **\n", index);
                _LSstatus[index] = SLOT_STATE_UNSUPPORTED_VERSION;
            } else {
                debugPrint("LOADSAVE: ** Save file #%d corrupt! **", index);
                _LSstatus[index] = SLOT_STATE_ERROR;
            }
        } else {
            _LSstatus[index] = SLOT_STATE_OCCUPIED;
        }

        fileClose(_flptr);
        _flptr = nullptr;
    }
    return LOADSAVE_SLOT_COUNT;
}

// 0x47E6D8
static void _ShowSlotList(int windowType)
{
    bufferFill(gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 87 + 55, 230, 353, LS_WINDOW_WIDTH, gLoadSaveWindowBuffer[LS_WINDOW_WIDTH * 86 + 55] & 0xFF);

    int y = 87;
    for (int index = 0; index < 10; index += 1) {

        int color = index == _slot_cursor ? _colorTable[32747] : _colorTable[992];
        const char* text = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, windowType != 0 ? 110 : 109);
        snprintf(_str, sizeof(_str), "[   %s %.2d:   ]", text, index + 1);
        fontDrawText(gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * y + 55, _str, LS_WINDOW_WIDTH, LS_WINDOW_WIDTH, color);

        y += fontGetLineHeight();
        switch (_LSstatus[index]) {
        case SLOT_STATE_OCCUPIED:
            terminateHeaderStrings(&_LSData[index]);
            copyBounded(_str, sizeof(_str), _LSData[index].description);
            break;
        case SLOT_STATE_EMPTY:
            // - EMPTY -
            text = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 111);
            snprintf(_str, sizeof(_str), "       %s", text);
            break;
        case SLOT_STATE_ERROR:
            // - CORRUPT SAVE FILE -
            text = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 112);
            snprintf(_str, sizeof(_str), "%s", text);
            color = _colorTable[32328];
            break;
        case SLOT_STATE_UNSUPPORTED_VERSION:
            // - OLD VERSION -
            text = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 113);
            snprintf(_str, sizeof(_str), " %s", text);
            color = _colorTable[32328];
            break;
        default:
            _str[0] = '\0';
            break;
        }

        fontDrawText(gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * y + 55, _str, LS_WINDOW_WIDTH, LS_WINDOW_WIDTH, color);
        y += 2 * fontGetLineHeight() + 4;
    }
}

// 0x47E8E0
static void _DrawInfoBox(int slot)
{
    if (!validSlot(slot) || gLoadSaveWindowBuffer == nullptr) {
        return;
    }
    blitBufferToBuffer(_loadsaveFrmImages[LOAD_SAVE_FRM_BACKGROUND].getData() + LS_WINDOW_WIDTH * 254 + 396, 164, 60, LS_WINDOW_WIDTH, gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 254 + 396, 640);

    unsigned char* dest;
    const char* text;
    int color = _colorTable[992];

    switch (_LSstatus[slot]) {
    case SLOT_STATE_OCCUPIED:
        if (1) {
            LoadSaveSlotData* ptr = &(_LSData[slot]);
            terminateHeaderStrings(ptr);
            fontDrawText(gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 254 + 396, ptr->characterName, LS_WINDOW_WIDTH, LS_WINDOW_WIDTH, color);

            const int month = std::min(12, std::max(1, (int)ptr->gameMonth));
            snprintf(_str,
                sizeof(_str),
                "%.2d %s %.4d   %.4d",
                ptr->gameDay,
                getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 116 + month),
                ptr->gameYear,
                100 * ((ptr->gameTime / 600) / 60 % 24) + (ptr->gameTime / 600) % 60);

            int v2 = fontGetLineHeight();
            fontDrawText(gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * (256 + v2) + 397, _str, LS_WINDOW_WIDTH, LS_WINDOW_WIDTH, color);

            if (ptr->map >= 0 && ptr->map <= 1023 && ptr->elevation >= 0 && ptr->elevation <= 2) {
                snprintf(_str,
                    sizeof(_str),
                    "%s %s",
                    mapGetCityName(ptr->map),
                    mapGetName(ptr->map, ptr->elevation));
            } else {
                _str[0] = '\0';
            }

            int y = v2 + 3 + v2 + 256;
            short beginnings[WORD_WRAP_MAX_COUNT];
            short count;
            if (wordWrap(_str, 164, beginnings, &count) == 0) {
                const int length = (int)strlen(_str);
                for (int index = 0; index + 1 < count && index + 1 < WORD_WRAP_MAX_COUNT; index += 1) {
                    if (beginnings[index] < 0 || beginnings[index] > length
                        || beginnings[index + 1] < beginnings[index]
                        || beginnings[index + 1] > length) {
                        break;
                    }
                    char* beginning = _str + beginnings[index];
                    char* ending = _str + beginnings[index + 1];
                    char c = *ending;
                    *ending = '\0';
                    fontDrawText(gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * y + 399, beginning, 164, LS_WINDOW_WIDTH, color);
                    *ending = c;
                    y += v2 + 2;
                }
            }
        }
        return;
    case SLOT_STATE_EMPTY:
        // Empty.
        text = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 114);
        dest = gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 262 + 404;
        break;
    case SLOT_STATE_ERROR:
        // Error!
        text = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 115);
        dest = gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 262 + 404;
        color = _colorTable[32328];
        break;
    case SLOT_STATE_UNSUPPORTED_VERSION:
        // Old version.
        text = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 116);
        dest = gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 262 + 400;
        color = _colorTable[32328];
        break;
    default:
        text = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 115);
        dest = gLoadSaveWindowBuffer + LS_WINDOW_WIDTH * 262 + 404;
        color = _colorTable[32328];
        break;
    }

    fontDrawText(dest, text, LS_WINDOW_WIDTH, LS_WINDOW_WIDTH, color);
}

// 0x47EC48
static int _LoadTumbSlot(int slot)
{
    if (!validSlot(slot) || _thumbnail_image == nullptr) {
        return -1;
    }
    if (_LSstatus[slot] == SLOT_STATE_OCCUPIED) {
        if (!formatPath(_str, sizeof(_str), "SAVEGAME\\SLOT%.2d\\SAVE.DAT", slot + 1)) {
            return -1;
        }
        debugPrint(" Filename %s\n", _str);

        File* stream = fileOpen(_str, "rb");
        if (stream == nullptr) {
            debugPrint("\nLOADSAVE: ** (A) Error reading thumbnail #%d! **\n", slot);
            return -1;
        }

        if (fileSeek(stream, 131, SEEK_SET) != 0) {
            debugPrint("\nLOADSAVE: ** (B) Error reading thumbnail #%d! **\n", slot);
            fileClose(stream);
            return -1;
        }

        if (fileRead(_thumbnail_image, LS_PREVIEW_SIZE, 1, stream) != 1) {
            debugPrint("\nLOADSAVE: ** (C) Error reading thumbnail #%d! **\n", slot);
            fileClose(stream);
            return -1;
        }

        fileClose(stream);
    }

    return 0;
}

// 0x47ED5C
static int _GetComment(int slot)
{
    if (!validSlot(slot)) {
        return -1;
    }
    const int boxWidth = _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth();
    const int boxHeight = _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getHeight();
    if (_loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getData() == nullptr
        || boxWidth < 260 || boxHeight < 90) {
        saves_log("save: comment box FRM is too small");
        return -1;
    }
    // Maintain original position in original resolution, otherwise center it.
    int commentWindowX = screenGetWidth() != 640
        ? (screenGetWidth() - _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth()) / 2
        : LS_COMMENT_WINDOW_X;
    int commentWindowY = screenGetHeight() != 480
        ? (screenGetHeight() - _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getHeight()) / 2
        : LS_COMMENT_WINDOW_Y;
    int window = windowCreate(commentWindowX,
        commentWindowY,
        _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getHeight(),
        256,
        WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (window == -1) {
        return -1;
    }

    unsigned char* windowBuffer = windowGetBuffer(window);
    if (windowBuffer == nullptr) {
        windowDestroy(window);
        return -1;
    }
    memcpy(windowBuffer,
        _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getData(),
        (size_t)boxHeight * (size_t)boxWidth);

    fontSetCurrent(103);

    const char* msg;

    // DONE
    msg = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 104);
    fontDrawText(windowBuffer + _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth() * 57 + 56,
        msg,
        _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth(),
        _colorTable[18979]);

    // CANCEL
    msg = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 105);
    fontDrawText(windowBuffer + _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth() * 57 + 181,
        msg,
        _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth(),
        _colorTable[18979]);

    // DESCRIPTION
    msg = getmsg(&gLoadSaveMessageList, &gLoadSaveMessageListItem, 130);

    char title[260];
    copyBounded(title, sizeof(title), msg);

    int width = fontGetStringWidth(title);
    fontDrawText(windowBuffer + _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth() * 7 + (_loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth() - width) / 2,
        title,
        _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth(),
        _colorTable[18979]);

    fontSetCurrent(101);

    int btn;

    // DONE
    btn = buttonCreate(window,
        34,
        58,
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getHeight(),
        -1,
        -1,
        -1,
        507,
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_NORMAL].getData(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getData(),
        nullptr,
        BUTTON_FLAG_TRANSPARENT);
    if (btn != -1) {
        buttonSetCallbacks(btn, _gsound_red_butt_press, _gsound_red_butt_release);
    }

    // CANCEL
    btn = buttonCreate(window,
        160,
        58,
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getWidth(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getHeight(),
        -1,
        -1,
        -1,
        508,
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_NORMAL].getData(),
        _loadsaveFrmImages[LOAD_SAVE_FRM_RED_BUTTON_PRESSED].getData(),
        nullptr,
        BUTTON_FLAG_TRANSPARENT);
    if (btn != -1) {
        buttonSetCallbacks(btn, _gsound_red_butt_press, _gsound_red_butt_release);
    }

    windowRefresh(window);

    char description[LOAD_SAVE_DESCRIPTION_LENGTH];
    memset(description, 0, sizeof(description));
    if (_LSstatus[slot] == SLOT_STATE_OCCUPIED) {
        terminateHeaderStrings(&_LSData[slot]);
        strncpy(description, _LSData[slot].description, sizeof(description) - 1);
    }

    int rc;

    int backgroundColor = *(_loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getData() + _loadsaveFrmImages[LOAD_SAVE_FRM_BOX].getWidth() * 35 + 24);
    if (_get_input_str2(window, 507, 508, description, LOAD_SAVE_DESCRIPTION_LENGTH - 1, 24, 35, _colorTable[992], backgroundColor, 0) == 0) {
        memset(_LSData[slot].description, 0, sizeof(_LSData[slot].description));
        strncpy(_LSData[slot].description, description, sizeof(_LSData[slot].description) - 1);
        terminateHeaderStrings(&_LSData[slot]);
        rc = 1;
    } else {
        rc = 0;
    }

    windowDestroy(window);

    return rc;
}

// 0x47F084
static int _get_input_str2(int win, int doneKeyCode, int cancelKeyCode, char* description, int maxLength, int x, int y, int textColor, int backgroundColor, int flags)
{
    if (description == nullptr || maxLength < 0) {
        return -1;
    }
    // Room for the trailing cursor space and the terminator.
    maxLength = std::min(maxLength, 253);

    int cursorWidth = std::max(0, fontGetStringWidth("_") - 4);
    int windowWidth = windowGetWidth(win);
    int windowHeight = windowGetHeight(win);
    int lineHeight = fontGetLineHeight();
    unsigned char* windowBuffer = windowGetBuffer(win);
    if (windowBuffer == nullptr || windowWidth <= 0 || windowHeight <= 0
        || x < 0 || y < 0 || x >= windowWidth || y >= windowHeight || lineHeight <= 0) {
        return -1;
    }

    char text[256];
    memset(text, 0, sizeof(text));
    strncpy(text, description, (size_t)maxLength);
    text[maxLength] = '\0';

    size_t textLength = strlen(text);
    text[textLength] = ' ';
    text[textLength + 1] = '\0';

    int nameWidth = std::min(fontGetStringWidth(text), windowWidth - x);

    bufferFill(windowBuffer + windowWidth * y + x, nameWidth, std::min(lineHeight, windowHeight - y), windowWidth, backgroundColor);
    fontDrawText(windowBuffer + windowWidth * y + x, text, windowWidth - x, windowWidth, textColor);

    windowRefresh(win);
    renderPresent();

    beginTextInput();

    int blinkCounter = 3;
    bool blink = false;

    int rc = 1;
    while (rc == 1) {
        sharedFpsLimiter.mark();

        int tick = getTicks();

        int keyCode = inputGetInput();

        if (keyCode == doneKeyCode || keyCode == KEY_RETURN) {
            rc = 0;
        } else if (keyCode == cancelKeyCode || keyCode == KEY_ESCAPE) {
            rc = -1;
        } else if ((keyCode == KEY_DELETE || keyCode == KEY_BACKSPACE) && textLength > 0) {
            bufferFill(windowBuffer + windowWidth * y + x,
                std::min(fontGetStringWidth(text), windowWidth - x),
                std::min(lineHeight, windowHeight - y), windowWidth, backgroundColor);

            textLength -= 1;
            text[textLength] = ' ';
            text[textLength + 1] = '\0';
            fontDrawText(windowBuffer + windowWidth * y + x, text, windowWidth - x, windowWidth, textColor);
            windowRefresh(win);
        } else if ((keyCode >= KEY_FIRST_INPUT_CHARACTER && keyCode <= KEY_LAST_INPUT_CHARACTER)
            && textLength < (size_t)maxLength) {
            if ((flags & 0x01) == 0 || _isdoschar(keyCode)) {
                bufferFill(windowBuffer + windowWidth * y + x,
                    std::min(fontGetStringWidth(text), windowWidth - x),
                    std::min(lineHeight, windowHeight - y), windowWidth, backgroundColor);

                text[textLength] = (char)(keyCode & 0xFF);
                text[textLength + 1] = ' ';
                text[textLength + 2] = '\0';
                fontDrawText(windowBuffer + windowWidth * y + x, text, windowWidth - x, windowWidth, textColor);
                textLength += 1;

                windowRefresh(win);
            }
        }

        blinkCounter -= 1;
        if (blinkCounter == 0) {
            blinkCounter = 3;
            blink = !blink;

            const int textWidth = fontGetStringWidth(text);
            const int cursorX = x + textWidth - cursorWidth;
            if (cursorWidth > 0 && cursorX >= x && cursorX + cursorWidth <= windowWidth
                && y + lineHeight - 2 <= windowHeight) {
                int color = blink ? backgroundColor : textColor;
                bufferFill(windowBuffer + windowWidth * y + cursorX, cursorWidth, lineHeight - 2, windowWidth, color);
                windowRefresh(win);
            }
        }

        delay_ms(1000 / 24 - (getTicks() - tick));

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    endTextInput();

    if (rc == 0) {
        text[textLength] = '\0';
        // The caller's buffer holds maxLength characters plus a terminator.
        memcpy(description, text, textLength + 1);
    }

    return rc;
}

// 0x47F48C
static int _DummyFunc(File* stream)
{
    return 0;
}

// 0x47F490
static int _PrepLoad(File* stream)
{
    if (!validSlot(_slot_cursor)) {
        return -1;
    }
    gameReset();
    gameMouseSetCursor(MOUSE_CURSOR_WAIT_PLANET);
    gMapHeader.name[0] = '\0';
    gameTimeSetTime(_LSData[_slot_cursor].gameTime);
    return 0;
}

// 0x47F4C8
static int _EndLoad(File* stream)
{
    if (!validSlot(_slot_cursor)) {
        return -1;
    }
    terminateHeaderStrings(&_LSData[_slot_cursor]);
    wmMapMusicStart();
    dudeSetName(_LSData[_slot_cursor].characterName);
    interfaceBarRefresh();
    indicatorBarRefresh();
    tileWindowRefresh();
    if (isInCombat()) {
        scriptsRequestCombat(nullptr);
    }
    return 0;
}

// 0x47F510
static int _GameMap2Slot(File* stream)
{
    if (!validSlot(_slot_cursor) || _patches == nullptr || stream == nullptr) {
        return -1;
    }
    const int slot = _slot_cursor;

    if (_partyMemberPrepSave() == -1) {
        return -1;
    }

    if (_map_save_in_game(false) == -1) {
        return -1;
    }

    char slotDir[COMPAT_MAX_PATH];
    if (!slotAbsoluteDir(slot, slotDir, sizeof(slotDir))) {
        return -1;
    }

    // Party protos are staged beside the slot's own; the commit in
    // lsgPerformSaveGame renames them into place with everything else.
    for (int index = 1; index < gPartyMemberDescriptionsLength; index += 1) {
        int pid = gPartyMemberPids[index];
        if (pid == -2) {
            continue;
        }

        char path[COMPAT_MAX_PATH];
        if (_proto_list_str(pid, path) != 0) {
            continue;
        }
        path[sizeof(path) - 1] = '\0';
        if (!validSimpleFileName(path)) {
            saves_log("save: party proto name %s is not a plain file name", path);
            return -1;
        }

        const char* critterItemPath = (pid >> 24) == OBJ_TYPE_CRITTER
            ? PROTO_DIR_NAME "\\" CRITTERS_DIR_NAME
            : PROTO_DIR_NAME "\\" ITEMS_DIR_NAME;
        if (!formatPath(_str0, sizeof(_str0), "%s\\%s\\%s", _patches, critterItemPath, path)
            || !formatPath(_str1, sizeof(_str1), "%s%s\\%s%s", slotDir, critterItemPath, path, kStagedSuffix)) {
            return -1;
        }
        if (fileCopyCompressed(_str0, _str1) == -1) {
            saves_log("save: could not stage party proto %s", path);
            return -1;
        }
        {
            char target[COMPAT_MAX_PATH];
            if (formatPath(target, sizeof(target), "%s%s\\%s", slotDir, critterItemPath, path)) {
                _stagedSaveTargets.push_back(target);
            }
        }
    }

    char** fileNameList = nullptr;
    char mapPattern[COMPAT_MAX_PATH];
    copyBounded(mapPattern, sizeof(mapPattern), "MAPS\\*.SAV");
    int fileNameListLength = fileNameListInit(mapPattern, &fileNameList, 0, 0);
    if (fileNameListLength < 0) {
        return -1;
    }
    if (fileNameListLength == 0 || fileNameListLength > 1024) {
        saves_log("save: implausible map file count %d", fileNameListLength);
        fileNameListFree(&fileNameList, 0);
        return -1;
    }

    // Validate every name before writing any of them to the stream.
    for (int index = 0; index < fileNameListLength; index += 1) {
        if (fileNameList[index] == nullptr || !validSaveMapName(fileNameList[index])) {
            saves_log("save: map file name is not a plain .SAV name");
            fileNameListFree(&fileNameList, 0);
            return -1;
        }
        for (int other = 0; other < index; other++) {
            if (compat_stricmp(fileNameList[index], fileNameList[other]) == 0) {
                fileNameListFree(&fileNameList, 0);
                return -1;
            }
        }
    }

    // The automap is part of the save; check it before the stream is
    // committed to a map list.
    char automapSource[COMPAT_MAX_PATH];
    if (!formatPath(automapSource, sizeof(automapSource), "%s\\MAPS\\AUTOMAP.DB", _patches)
        || !pathExists(automapSource)) {
        saves_log("save: MAPS\\AUTOMAP.DB is missing");
        fileNameListFree(&fileNameList, 0);
        return -1;
    }

    if (fileWriteInt32(stream, fileNameListLength) == -1) {
        fileNameListFree(&fileNameList, 0);
        return -1;
    }

    for (int index = 0; index < fileNameListLength; index += 1) {
        char* string = fileNameList[index];
        if (fileWrite(string, strlen(string) + 1, 1, stream) != 1) {
            fileNameListFree(&fileNameList, 0);
            return -1;
        }

        if (!formatPath(_str0, sizeof(_str0), "%s\\MAPS\\%s", _patches, string)
            || !formatPath(_str1, sizeof(_str1), "%s%s%s", slotDir, string, kStagedSuffix)) {
            fileNameListFree(&fileNameList, 0);
            return -1;
        }
        if (fileCopyCompressed(_str0, _str1) == -1) {
            saves_log("save: could not stage map file %s", string);
            fileNameListFree(&fileNameList, 0);
            return -1;
        }
        _stagedSaveTargets.push_back(std::string(slotDir) + string);
    }

    fileNameListFree(&fileNameList, 0);

    if (!formatPath(_str1, sizeof(_str1), "%sAUTOMAP.SAV%s", slotDir, kStagedSuffix)) {
        return -1;
    }
    if (fileCopyCompressed(automapSource, _str1) == -1) {
        saves_log("save: could not stage the automap");
        return -1;
    }
    _stagedSaveTargets.push_back(std::string(slotDir) + "AUTOMAP.SAV");

    File* inStream = fileOpen("MAPS\\AUTOMAP.DB", "rb");
    if (inStream == nullptr) {
        return -1;
    }

    int fileSize = fileGetSize(inStream);
    fileClose(inStream);
    if (fileSize < 0) {
        return -1;
    }

    if (fileWriteInt32(stream, fileSize) == -1) {
        return -1;
    }

    if (_partyMemberUnPrepSave() == -1) {
        return -1;
    }

    return 0;
}

// SlotMap2Game
// 0x47F990
static int _SlotMap2Game(File* stream)
{
    debugPrint("LOADSAVE: in SlotMap2Game\n");

    if (!validSlot(_slot_cursor) || _patches == nullptr || stream == nullptr) {
        return -1;
    }
    const int slot = _slot_cursor;

    int fileNameListLength;
    if (fileReadInt32(stream, &fileNameListLength) == -1) {
        return -1;
    }

    // A corrupt count is refused before anything is erased or replaced.
    if (fileNameListLength <= 0 || fileNameListLength > 1024) {
        saves_log("load: slot %.2d has an implausible map file count %d", slot + 1, fileNameListLength);
        return -1;
    }

    // Read and validate the whole file list first. A truncated list, a name
    // with separators or a duplicate fails the load with the running game's
    // map/proto files still in place.
    std::vector<std::string> mapNames;
    for (int index = 0; index < fileNameListLength; index += 1) {
        char fileName[COMPAT_MAX_PATH];
        if (_mygets(fileName, stream) == -1) {
            saves_log("load: slot %.2d map file list ends early at %d of %d",
                slot + 1, index, fileNameListLength);
            return -1;
        }
        if (!validSaveMapName(fileName)) {
            saves_log("load: slot %.2d map file name is not a plain .SAV name", slot + 1);
            return -1;
        }
        for (const std::string& seen : mapNames) {
            if (compat_stricmp(seen.c_str(), fileName) == 0) {
                saves_log("load: slot %.2d lists map file %s twice", slot + 1, fileName);
                return -1;
            }
        }
        mapNames.push_back(fileName);
    }

    int automapSize;
    if (fileReadInt32(stream, &automapSize) == -1 || automapSize < 0 || automapSize > 64 * 1024 * 1024) {
        saves_log("load: slot %.2d has an implausible automap size", slot + 1);
        return -1;
    }

    // The header's map must be one of the files being restored.
    terminateHeaderStrings(&_LSData[slot]);
    bool headerMapListed = false;
    for (const std::string& name : mapNames) {
        if (compat_stricmp(name.c_str(), _LSData[slot].fileName) == 0) {
            headerMapListed = true;
            break;
        }
    }
    if (!headerMapListed) {
        saves_log("load: slot %.2d does not contain its header map %s", slot + 1, _LSData[slot].fileName);
        return -1;
    }

    char slotDir[COMPAT_MAX_PATH];
    char mapsDir[COMPAT_MAX_PATH];
    if (!slotAbsoluteDir(slot, slotDir, sizeof(slotDir))
        || !formatPath(mapsDir, sizeof(mapsDir), "%s\\MAPS\\", _patches)) {
        return -1;
    }

    // Build the full job list and pre-flight every source file before any
    // decompression or erasure.
    struct LoadJob {
        std::string source;
        std::string target;
        bool automap = false;
    };
    std::vector<LoadJob> jobs;

    for (int index = 1; index < gPartyMemberDescriptionsLength; index += 1) {
        int pid = gPartyMemberPids[index];
        if (pid == -2) {
            continue;
        }
        char protoPath[COMPAT_MAX_PATH];
        if (_proto_list_str(pid, protoPath) != 0) {
            continue;
        }
        protoPath[sizeof(protoPath) - 1] = '\0';
        if (!validSimpleFileName(protoPath)) {
            saves_log("load: party proto name %s is not a plain file name", protoPath);
            return -1;
        }
        const char* basePath = PID_TYPE(pid) == OBJ_TYPE_CRITTER
            ? PROTO_DIR_NAME "\\" CRITTERS_DIR_NAME
            : PROTO_DIR_NAME "\\" ITEMS_DIR_NAME;
        LoadJob job;
        char buffer[COMPAT_MAX_PATH];
        if (!formatPath(buffer, sizeof(buffer), "%s%s\\%s", slotDir, basePath, protoPath)) {
            return -1;
        }
        job.source = buffer;
        if (!formatPath(buffer, sizeof(buffer), "%s\\%s\\%s", _patches, basePath, protoPath)) {
            return -1;
        }
        job.target = buffer;
        jobs.push_back(job);
    }

    for (const std::string& name : mapNames) {
        LoadJob job;
        job.source = std::string(slotDir) + name;
        job.target = std::string(mapsDir) + name;
        jobs.push_back(job);
    }

    {
        LoadJob job;
        job.source = std::string(slotDir) + "AUTOMAP.SAV";
        job.target = std::string(mapsDir) + "AUTOMAP.DB";
        job.automap = true;
        jobs.push_back(job);
    }

    for (const LoadJob& job : jobs) {
        if (!pathExists(job.source.c_str())) {
            saves_log("load: slot %.2d is missing %s; nothing replaced", slot + 1, job.source.c_str());
            return -1;
        }
    }

    // Roll back an interrupted earlier load commit, then decompress every
    // file to its staging name. Only when all of them succeed are the
    // running game's files replaced, by the same backed-up commit a save
    // uses.
    recoverDirectory("MAPS\\");
    recoverDirectory(PROTO_DIR_NAME "\\" CRITTERS_DIR_NAME "\\");
    recoverDirectory(PROTO_DIR_NAME "\\" ITEMS_DIR_NAME "\\");

    if (!ensureDirectory(mapsDir)) {
        return -1;
    }
    {
        char protoDir[COMPAT_MAX_PATH];
        if (!formatPath(protoDir, sizeof(protoDir), "%s\\%s\\%s", _patches, PROTO_DIR_NAME, CRITTERS_DIR_NAME)
            || !ensureDirectory(protoDir)
            || !formatPath(protoDir, sizeof(protoDir), "%s\\%s\\%s", _patches, PROTO_DIR_NAME, ITEMS_DIR_NAME)
            || !ensureDirectory(protoDir)) {
            return -1;
        }
    }

    std::vector<CommitItem> items;
    for (const LoadJob& job : jobs) {
        CommitItem item;
        item.target = job.target;
        item.staged = withSuffix(job.target, kStagedSuffix);
        char sourcePath[COMPAT_MAX_PATH];
        char stagedPath[COMPAT_MAX_PATH];
        if (job.source.size() >= sizeof(sourcePath) || item.staged.size() >= sizeof(stagedPath)) {
            items.push_back(item);
            removeStagedFiles(items);
            return -1;
        }
        copyBounded(sourcePath, sizeof(sourcePath), job.source.c_str());
        copyBounded(stagedPath, sizeof(stagedPath), item.staged.c_str());
        const int decompressed = job.automap
            ? fileCopyDecompressed(sourcePath, stagedPath)
            : _gzdecompress_file(sourcePath, stagedPath);
        if (decompressed == -1) {
            saves_log("load: slot %.2d could not decompress %s; nothing replaced",
                slot + 1, job.source.c_str());
            items.push_back(item);
            removeStagedFiles(items);
            return -1;
        }
        items.push_back(item);
    }

    // Retire working map/proto files the loaded save does not reference.
    const struct {
        const char* relativeDir;
        const char* extension;
        const char* absoluteDir;
    } retireDirs[] = {
        { "MAPS\\", "SAV", nullptr },
        { PROTO_DIR_NAME "\\" CRITTERS_DIR_NAME "\\", PROTO_FILE_EXT, nullptr },
        { PROTO_DIR_NAME "\\" ITEMS_DIR_NAME "\\", PROTO_FILE_EXT, nullptr },
    };
    for (const auto& retire : retireDirs) {
        char pattern[COMPAT_MAX_PATH];
        char absoluteDir[COMPAT_MAX_PATH];
        std::vector<std::string> existing;
        if (!formatPath(pattern, sizeof(pattern), "%s*.%s", retire.relativeDir, retire.extension)
            || !formatPath(absoluteDir, sizeof(absoluteDir), "%s\\%s", _patches, retire.relativeDir)
            || !listFileNames(pattern, &existing)) {
            continue;
        }
        for (const std::string& name : existing) {
            const std::string target = std::string(absoluteDir) + name;
            bool referenced = false;
            for (const CommitItem& item : items) {
                if (compat_stricmp(item.target.c_str(), target.c_str()) == 0) {
                    referenced = true;
                    break;
                }
            }
            if (!referenced) {
                CommitItem item;
                item.target = target;
                items.push_back(item);
            }
        }
    }

    std::vector<std::string> directories;
    directories.push_back(mapsDir);
    {
        char protoDir[COMPAT_MAX_PATH];
        if (formatPath(protoDir, sizeof(protoDir), "%s\\%s\\%s\\", _patches, PROTO_DIR_NAME, CRITTERS_DIR_NAME)) {
            directories.push_back(protoDir);
        }
        if (formatPath(protoDir, sizeof(protoDir), "%s\\%s\\%s\\", _patches, PROTO_DIR_NAME, ITEMS_DIR_NAME)) {
            directories.push_back(protoDir);
        }
    }

    if (!commitStagedFiles(&items, directories)) {
        saves_log("load: slot %.2d could not replace the working map files", slot + 1);
        removeStagedFiles(items);
        return -1;
    }

    if (mapLoadSaved(_LSData[slot].fileName) == -1) {
        saves_log("load: slot %.2d map %s would not load", slot + 1, _LSData[slot].fileName);
        return -1;
    }

    return 0;
}

// 0x47FE14
// Reads one NUL-terminated map file name: at most 14 characters plus the
// terminator, as the save format has always held. Anything longer, or a
// stream that ends first, is a failure the caller must not continue past.
static int _mygets(char* dest, File* stream)
{
    if (dest == nullptr || stream == nullptr) {
        return -1;
    }
    for (int index = 0; index < 15; index++) {
        const int c = fileReadChar(stream);
        if (c == -1) {
            dest[0] = '\0';
            return -1;
        }
        dest[index] = (char)(c & 0xFF);
        if (c == '\0') {
            return index > 0 ? 0 : -1;
        }
    }
    dest[0] = '\0';
    return -1;
}

// 0x47FE58
// Plain binary copy through the compat layer, so absolute slot paths and
// sidecar files copy exactly as the save files do.
static int _copy_file(const char* existingFileName, const char* newFileName)
{
    if (existingFileName == nullptr || newFileName == nullptr
        || strlen(existingFileName) >= COMPAT_MAX_PATH
        || strlen(newFileName) >= COMPAT_MAX_PATH) {
        return -1;
    }

    FILE* stream1 = compat_fopen(existingFileName, "rb");
    if (stream1 == nullptr) {
        return -1;
    }

    FILE* stream2 = compat_fopen(newFileName, "wb");
    if (stream2 == nullptr) {
        fclose(stream1);
        return -1;
    }

    unsigned char buffer[0xFFFF];
    bool ok = true;
    while (true) {
        const size_t read = fread(buffer, 1, sizeof(buffer), stream1);
        if (read > 0 && fwrite(buffer, 1, read, stream2) != read) {
            ok = false;
            break;
        }
        if (read < sizeof(buffer)) {
            ok = feof(stream1) != 0;
            break;
        }
    }

    ok = ok && fflush(stream2) == 0 && ::fsync(fileno(stream2)) == 0;
    fclose(stream1);
    ok = fclose(stream2) == 0 && ok;
    return ok ? 0 : -1;
}

// InitLoadSave
// 0x48000C
void lsgInit()
{
    if (_patches == nullptr) {
        _patches = settings.system.master_patches_path.c_str();
    }
    if (MapDirErase("MAPS\\", "SAV") == -1) {
        saves_log("init: could not clear the working map files");
    }
}

// Erases every file with |extension| in a patches-relative directory.
// Returns -1 when the directory cannot be listed or a file cannot be
// removed, so callers are not told an erase succeeded when it did not.
int MapDirErase(const char* relativePath, const char* extension)
{
    if (_patches == nullptr || relativePath == nullptr || extension == nullptr) {
        return -1;
    }

    char pattern[COMPAT_MAX_PATH];
    if (!formatPath(pattern, sizeof(pattern), "%s*.%s", relativePath, extension)) {
        return -1;
    }

    std::vector<std::string> names;
    if (!listFileNames(pattern, &names)) {
        return -1;
    }

    int rc = 0;
    for (const std::string& name : names) {
        char path[COMPAT_MAX_PATH];
        if (!formatPath(path, sizeof(path), "%s\\%s%s", _patches, relativePath, name.c_str())
            || compat_remove(path) != 0) {
            saves_log("erase: could not remove %s%s", relativePath, name.c_str());
            rc = -1;
        }
    }
    return rc;
}

// 0x4800C8
int _MapDirEraseFile_(const char* a1, const char* a2)
{
    if (_patches == nullptr || a1 == nullptr || !validSimpleFileName(a2)) {
        return -1;
    }
    char path[COMPAT_MAX_PATH];
    if (!formatPath(path, sizeof(path), "%s\\%s%s", _patches, a1, a2)) {
        return -1;
    }
    return compat_remove(path) == 0 ? 0 : -1;
}

// 0x480710
static int _LoadObjDudeCid(File* stream)
{
    int value;

    if (gDude == nullptr || fileReadInt32(stream, &value) == -1) {
        return -1;
    }

    gDude->cid = value;

    return 0;
}

// 0x480734
static int _SaveObjDudeCid(File* stream)
{
    if (gDude == nullptr) {
        return -1;
    }
    return fileWriteInt32(stream, gDude->cid);
}

// QUICK SAVE: the quick slot, written with no screen. The slot is the same on
// every press, so a second save replaces the first rather than landing beside it.
int iosQuickSaveAuto()
{
    return saveAutomatic(LOADSAVE_SLOT_QUICK, false);
}

// AUTO SAVE: the auto slot, written by the launcher's timer. A failure is the
// launcher's to report, so no dialog interrupts the game.
int iosAutoSave()
{
    return saveAutomatic(LOADSAVE_SLOT_AUTO, true);
}

// The recovery save: the background slot, written when the app leaves the
// foreground. One save is written per background session, so the notifications
// iOS sends one after another do not write the same game again and again.
int loadsave_save_background(void)
{
    if (backgroundSaved) {
        return 0;
    }

    // Nothing to save before the world exists, during a load/save, or in a
    // venue the player could not save in. Returning 0 leaves the session
    // unmarked, so a later notification can still write it.
    if (!automaticSaveReady()) {
        return 0;
    }

    const int saved = saveAutomatic(LOADSAVE_SLOT_BACKGROUND, true);
    if (saved == 1) {
        backgroundSaved = true;
    }

    return saved;
}

void loadsave_background_return(void)
{
    backgroundSaved = false;
}

void loadsave_new_game_started(void)
{
    // Only a new game: a game opened from a save keeps the saves it has, so the
    // three automatic saves are not written over it. Per-game state starts
    // clean: no play time, no quick-load and no background save carries over
    // from the previous game.
    initialSavesNext = LOADSAVE_SLOT_QUICK;
    _initialSaveNextAttempt = 0;
    _initialSavesDue = getTicks() + 2000;
    _quick_done = false;
    _quickLoadSlot = LOADSAVE_SLOT_QUICK;
    backgroundSaved = false;
    _playTimeMs = 0;
    _playTimeBaseSeconds = 0;
    _playTimeBaseKnown = true;
    _playTimeTickStarted = false;
}

} // namespace fallout

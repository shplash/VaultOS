#include "engine_glue.h"

#include <SDL.h>

#include <cstdio>
#include <cstring>
#include <strings.h>
#include <sys/stat.h>

namespace {

const FalloutEngineHost* g_host = nullptr;
char g_install_dir[4096] = { 0 };
char g_support_file_path[4096] = { 0 };
int g_mode_requests = 0;
Uint32 g_last_refresh = 0;
bool g_has_refreshed = false;

bool support_file_name_valid(const char* name)
{
    if (name == nullptr || name[0] == '\0') {
        return false;
    }
    if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) {
        return false;
    }
    return std::strchr(name, '/') == nullptr && std::strchr(name, '\\') == nullptr;
}

} // namespace

int fallout_engine_set_install_dir(const char* path)
{
    if (path == nullptr || path[0] == '\0') {
        g_install_dir[0] = '\0';
        return 0;
    }

    size_t length = std::strlen(path);
    bool needs_slash = path[length - 1] != '/';

    int written = std::snprintf(g_install_dir, sizeof(g_install_dir), "%s%s", path, needs_slash ? "/" : "");
    if (written < 0 || static_cast<size_t>(written) >= sizeof(g_install_dir)) {
        // Never keep a truncated directory: it would point the engine at a
        // different installation. Clearing it makes run() fail loudly.
        g_install_dir[0] = '\0';
        return -1;
    }
    return 0;
}

const char* fallout_engine_install_dir()
{
    return g_install_dir;
}

int fallout_engine_support_file_into(const char* name, char* buffer, size_t capacity)
{
    if (buffer == nullptr || capacity == 0) {
        return -1;
    }
    buffer[0] = '\0';

    if (!support_file_name_valid(name)) {
        return -1;
    }

    // No installation selected yet: leave the file in the working directory,
    // which is the app's own Documents, rather than in a folder that is not
    // there. The crash handler calls this before any engine has run.
    if (g_install_dir[0] == '\0') {
        int written = std::snprintf(buffer, capacity, "%s", name);
        if (written < 0 || static_cast<size_t>(written) >= capacity) {
            buffer[0] = '\0';
            return -1;
        }
        return 0;
    }

    // The folder sits beside the installations: one level above a game's own
    // folder, and inside the app's Documents for Fallout 1 itself.
    char directory[4096];
    int written = std::snprintf(directory, sizeof(directory), "%s", g_install_dir);
    if (written < 0 || static_cast<size_t>(written) >= sizeof(directory)) {
        return -1;
    }
    size_t length = std::strlen(directory);
    while (length > 1 && directory[length - 1] == '/') {
        directory[--length] = '\0';
    }

    char* separator = std::strrchr(directory, '/');
    if (separator != nullptr && strcasecmp(separator + 1, "Documents") != 0) {
        *separator = '\0';
    }

    char supportDirectory[4096];
    written = std::snprintf(supportDirectory, sizeof(supportDirectory), "%s/VaultOS", directory);
    if (written < 0 || static_cast<size_t>(written) >= sizeof(supportDirectory)) {
        return -1;
    }
    mkdir(supportDirectory, 0755);

    written = std::snprintf(buffer, capacity, "%s/%s", supportDirectory, name);
    if (written < 0 || static_cast<size_t>(written) >= capacity) {
        buffer[0] = '\0';
        return -1;
    }
    return 0;
}

const char* fallout_engine_support_file(const char* name)
{
    if (fallout_engine_support_file_into(name, g_support_file_path, sizeof(g_support_file_path)) != 0) {
        g_support_file_path[0] = '\0';
    }
    return g_support_file_path;
}

int fallout_engine_set_host(const FalloutEngineHost* host)
{
    if (host != nullptr && host->abi_version != FALLOUT_ENGINE_ABI_VERSION) {
        return -1;
    }
    g_host = host;
    return 0;
}

const FalloutEngineHost* fallout_engine_host()
{
    return g_host;
}

void fallout_engine_reset_state(void)
{
    g_mode_requests = 0;
    g_last_refresh = 0;
    g_has_refreshed = false;
    g_support_file_path[0] = '\0';
}

void fallout_engine_install_controls()
{
    if (g_host != nullptr && g_host->install_controls != nullptr) {
        g_host->install_controls();
    }
}

void fallout_engine_menu_music_start()
{
    if (g_host != nullptr && g_host->menu_music_start != nullptr) {
        g_host->menu_music_start();
    }
}

void fallout_engine_menu_music_stop()
{
    if (g_host != nullptr && g_host->menu_music_stop != nullptr) {
        g_host->menu_music_stop();
    }
}

void fallout_engine_refresh_controls(void)
{
    if (g_host == nullptr || g_host->refresh_controls == nullptr) {
        return;
    }

    // Rate limit: the input loop runs many times a frame on some screens, and
    // each refresh is UIKit work. 50 ms still notices a menu opening at once.
    Uint32 now = SDL_GetTicks();
    if (g_has_refreshed && now - g_last_refresh < 50) {
        return;
    }

    g_last_refresh = now;
    g_has_refreshed = true;
    g_host->refresh_controls();
}

void fallout_engine_refresh_controls_now(void)
{
    if (g_host == nullptr || g_host->refresh_controls == nullptr) {
        return;
    }

    g_last_refresh = SDL_GetTicks();
    g_has_refreshed = true;
    g_host->refresh_controls();
}

void fallout_engine_hide_keyboard(void)
{
    if (g_host == nullptr || g_host->hide_keyboard == nullptr) {
        return;
    }

    g_host->hide_keyboard();
}

int fallout_engine_auto_save_minutes(void)
{
    if (g_host == nullptr || g_host->auto_save_minutes == nullptr) {
        return 0;
    }

    const int minutes = g_host->auto_save_minutes();
    return minutes < 0 ? 0 : minutes;
}

int fallout_engine_glow_distance(void)
{
    if (g_host == nullptr || g_host->glow_distance == nullptr) {
        return 4;
    }

    const int distance = g_host->glow_distance();
    if (distance < 0) {
        return 0;
    }
    return distance > 6 ? 6 : distance;
}

void fallout_engine_note_mode_request(void)
{
    if (g_mode_requests < 2147483647) {
        g_mode_requests++;
    }
}

int fallout_engine_mode_requests(void)
{
    return g_mode_requests;
}

void fallout_engine_auto_save_failed(void)
{
    if (g_host == nullptr || g_host->auto_save_failed == nullptr) {
        return;
    }

    g_host->auto_save_failed();
}

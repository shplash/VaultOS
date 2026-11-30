#include "engine_glue.h"

#include <SDL.h>

#include <cstdio>
#include <cstring>
#include <strings.h>
#include <sys/stat.h>

namespace {

const FalloutEngineHost* g_host = nullptr;
char g_install_dir[4096] = { 0 };
int g_mode_requests = 0;

} // namespace

void fallout_engine_set_install_dir(const char* path)
{
    if (path == nullptr || path[0] == '\0') {
        g_install_dir[0] = '\0';
        return;
    }

    size_t length = std::strlen(path);
    bool needs_slash = path[length - 1] != '/';

    std::snprintf(g_install_dir, sizeof(g_install_dir), "%s%s", path, needs_slash ? "/" : "");
}

const char* fallout_engine_install_dir()
{
    return g_install_dir;
}

const char* fallout_engine_support_file(const char* name)
{
    static char path[4096];
    char directory[4096];

    // No installation selected yet: leave the file in the working directory,
    // which is the app's own Documents, rather than in a folder that is not
    // there. The crash handler calls this before any engine has run.
    if (g_install_dir[0] == '\0') {
        std::snprintf(path, sizeof(path), "%s", name);
        return path;
    }

    // The folder sits beside the installations: one level above a game's own
    // folder, and inside the app's Documents for Fallout 1 itself.
    std::snprintf(directory, sizeof(directory), "%s", g_install_dir);
    size_t length = std::strlen(directory);
    while (length > 1 && directory[length - 1] == '/') {
        directory[--length] = '\0';
    }

    char* separator = std::strrchr(directory, '/');
    if (separator != nullptr && strcasecmp(separator + 1, "Documents") != 0) {
        *separator = '\0';
    }

    std::snprintf(path, sizeof(path), "%s/VaultOS", directory);
    mkdir(path, 0755);
    std::snprintf(directory, sizeof(directory), "%s", path);
    std::snprintf(path, sizeof(path), "%s/%s", directory, name);
    return path;
}

void fallout_engine_set_host(const FalloutEngineHost* host)
{
    g_host = host;
}

const FalloutEngineHost* fallout_engine_host()
{
    return g_host;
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
    static Uint32 lastRefresh = 0;
    Uint32 now = SDL_GetTicks();
    if (lastRefresh != 0 && now - lastRefresh < 50) {
        return;
    }

    lastRefresh = now;
    g_host->refresh_controls();
}

void fallout_engine_refresh_controls_now(void)
{
    if (g_host == nullptr || g_host->refresh_controls == nullptr) {
        return;
    }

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
    g_mode_requests++;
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

#include "plib/gnw/debug.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "platform_compat.h"
#include "plib/gnw/intrface.h"
#include "plib/gnw/memory.h"

namespace fallout {

static int debug_mono(char* string);
static int debug_log(char* string);
static int debug_screen(char* string);
static void debug_exit(void);

// 0x539D5C
static FILE* fd = NULL;

// 0x539D60
static int curx = 0;

// 0x539D64
static int cury = 0;

// 0x539D68
static DebugFunc* debug_func = NULL;

// 0x4B2D90
void GNW_debug_init()
{
    static bool registered = false;
    if (!registered) {
        registered = true;
        atexit(debug_exit);
    }
}

// 0x4B2D9C
void debug_register_mono()
{
    if (debug_func != debug_mono) {
        if (fd != NULL) {
            fclose(fd);
            fd = NULL;
        }

        debug_func = debug_mono;
        debug_clear();
    }
}


// 0x4B2DD8
void debug_register_log(const char* fileName, const char* mode)
{
    if (fileName == NULL || mode == NULL) return;
    // "wa" appends to an existing log, "wt" starts a new one.
    bool validMode = (mode[0] == 'w' && (mode[1] == 'a' || mode[1] == 't') && mode[2] == '\0');
    if (!validMode) return;
    if (fd != NULL) {
        fclose(fd);
        fd = NULL;
    }
    fd = compat_fopen(fileName, mode);
    debug_func = fd != NULL ? debug_log : NULL;
}

void debug_register_screen()
{
    if (debug_func != debug_screen) {
        if (fd != NULL) {
            fclose(fd);
            fd = NULL;
        }

        debug_func = debug_screen;
    }
}

// 0x4B2E50
void debug_register_env()
{
    const char* type = getenv("DEBUGACTIVE");
    if (type == NULL) {
        return;
    }

    char* copy = (char*)mem_malloc(strlen(type) + 1);
    if (copy == NULL) {
        return;
    }

    strcpy(copy, type);
    compat_strlwr(copy);

    if (strcmp(copy, "mono") == 0) {
        // NOTE: Uninline.
        debug_register_mono();
    } else if (strcmp(copy, "log") == 0) {
        debug_register_log("debug.log", "wt");
    } else if (strcmp(copy, "screen") == 0) {
        // NOTE: Uninline.
        debug_register_screen();
    } else if (strcmp(copy, "gnw") == 0) {
        if (debug_func != win_debug) {
            if (fd != NULL) {
                fclose(fd);
                fd = NULL;
            }

            debug_func = win_debug;
        }
    }

    mem_free(copy);
}

// 0x4B2FD8
void debug_register_func(DebugFunc* proc)
{
    if (debug_func != proc) {
        if (fd != NULL) {
            fclose(fd);
            fd = NULL;
        }

        debug_func = proc;
    }
}

// 0x4B3008
int debug_printf(const char* format, ...)
{
    va_list args;
    va_start(args, format);

    int rc;

    if (format == NULL) {
        va_end(args);
        return -1;
    }
    if (debug_func != NULL) {
        char string[260];
        vsnprintf(string, sizeof(string), format, args);

        rc = debug_func(string);
    } else {
#ifdef _DEBUG
        SDL_LogMessageV(SDL_LOG_CATEGORY_APPLICATION, SDL_LOG_PRIORITY_INFO, format, args);
#endif
        rc = -1;
    }

    va_end(args);

    return rc;
}

// 0x4B3054
int debug_puts(char* string)
{
    if (string == NULL) return -1;
    if (debug_func != NULL) {
        return debug_func(string);
    }

    return -1;
}

// 0x4B306C
void debug_clear()
{
    // The DOS mono/screen text buffers (0xB0000/0xB8000) do not exist on
    // any supported platform; those backends now print to stdout.
    curx = 0;
    cury = 0;
}

// 0x4B30C4
static int debug_mono(char* string)
{
    if (string == NULL) return -1;
    printf("%s", string);
    return 0;
}

// 0x4B30E8
static int debug_log(char* string)
{
    if (string == NULL || fd == NULL) return -1;
    if (fprintf(fd, "%s", string) < 0) return -1;
    if (fflush(fd) == EOF) return -1;
    return 0;
}

// 0x4B3128
static int debug_screen(char* string)
{
    if (string == NULL) return -1;
    printf("%s", string);
    return 0;
}

// 0x4B32A8
static void debug_exit(void)
{
    if (fd != NULL) {
        fclose(fd);
        fd = NULL;
    }
    debug_func = NULL;
}

} // namespace fallout

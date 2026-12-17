#include "int/mousemgr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "int/datafile.h"
#include "int/memdbg.h"
#include "platform_compat.h"
#include "plib/db/db.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/input.h"

namespace fallout {

#define MOUSE_MGR_CACHE_CAPACITY 32

typedef enum MouseManagerMouseType {
    MOUSE_MANAGER_MOUSE_TYPE_NONE,
    MOUSE_MANAGER_MOUSE_TYPE_STATIC,
    MOUSE_MANAGER_MOUSE_TYPE_ANIMATED,
} MouseManagerMouseType;

typedef struct MouseManagerStaticData {
    unsigned char* data;
    int field_4;
    int field_8;
    int width;
    int height;
} MouseManagerStaticData;

typedef struct MouseManagerAnimatedData {
    unsigned char** field_0;
    unsigned char** field_4;
    int* field_8;
    int* field_C;
    int width;
    int height;
    float field_18;
    int field_1C;
    int field_20;
    signed char field_24;
    signed char frameCount;
    signed char field_26;
} MouseManagerAnimatedData;

typedef struct MouseManagerCacheEntry {
    union {
        void* data;
        MouseManagerStaticData* staticData;
        MouseManagerAnimatedData* animatedData;
    };
    int type;
    unsigned char palette[256 * 3];
    int ref;
    char fileName[32];
    char field_32C[32];
} MouseManagerCacheEntry;

static char* defaultNameMangler(char* a1);
static int defaultRateCallback();
static int defaultTimeCallback();
static void setShape(unsigned char* buf, int width, int length, int full, int hotx, int hoty, char trans);
static void freeCacheEntry(MouseManagerCacheEntry* entry);
static int cacheInsert(void** data, int type, unsigned char* palette, const char* fileName);
static void cacheFlush();
static MouseManagerCacheEntry* cacheFind(const char* fileName, unsigned char** palettePtr, int* a3, int* a4, int* widthPtr, int* heightPtr, int* typePtr);

// 0x505B20
static MouseManagerNameMangler* mouseNameMangler = defaultNameMangler;

// 0x505B24
static MouseManagerRateProvider* rateCallback = defaultRateCallback;

// 0x505B28
static MouseManagerTimeProvider* currentTimeCallback = defaultTimeCallback;

// 0x505B2C
static int curref = 1;

// 0x6309D0
static MouseManagerCacheEntry Cache[MOUSE_MGR_CACHE_CAPACITY];

// 0x637358
static bool animating;

// 0x637350
static unsigned char* curPal;

// 0x637354
static MouseManagerAnimatedData* curAnim;

// 0x63735C
static unsigned char* curMouseBuf;

// 0x637360
static int lastMouseIndex = -1;

// 0x477060
static char* defaultNameMangler(char* a1)
{
    return a1 != NULL ? a1 : (char*)"";
}

static bool validMouseDims(int width, int height)
{
    return width > 0 && height > 0 && width <= 4096 && height <= 4096
        && (long long)width * height <= 16LL * 1024 * 1024;
}

// 0x477064
static int defaultRateCallback()
{
    return 1000;
}

// 0x47706C
static int defaultTimeCallback()
{
    return get_time();
}

// 0x477074
static void setShape(unsigned char* buf, int width, int length, int full, int hotx, int hoty, char trans)
{
    if (buf == NULL) {
        mouse_set_shape(NULL, 0, 0, 0, 0, 0, trans);
        return;
    }
    if (!validMouseDims(width, length)) {
        return;
    }
    if (full < width) {
        full = width;
    }
    if (hotx < 0) hotx = 0;
    if (hotx >= width) hotx = width - 1;
    if (hoty < 0) hoty = 0;
    if (hoty >= length) hoty = length - 1;
    mouse_set_shape(buf, width, length, full, hotx, hoty, trans);
}

// 0x477098
void mousemgrSetNameMangler(MouseManagerNameMangler* func)
{
    mouseNameMangler = func != NULL ? func : defaultNameMangler;
}

// 0x4770A0
void mousemgrSetTimeCallback(MouseManagerRateProvider* rateFunc, MouseManagerTimeProvider* currentTimeFunc)
{
    if (rateFunc != NULL) {
        rateCallback = rateFunc;
    } else {
        rateCallback = defaultRateCallback;
    }

    if (currentTimeFunc != NULL) {
        currentTimeCallback = currentTimeFunc;
    } else {
        currentTimeCallback = defaultTimeCallback;
    }
}

// 0x4770C8
static void freeCacheEntry(MouseManagerCacheEntry* entry)
{
    if (entry == NULL) {
        return;
    }
    if (entry->type == MOUSE_MANAGER_MOUSE_TYPE_ANIMATED
        && curAnim != NULL && entry->animatedData == curAnim) {
        curAnim = NULL;
        curPal = NULL;
        animating = false;
    }
    if (curPal == entry->palette) {
        curPal = NULL;
    }
    switch (entry->type) {
    case MOUSE_MANAGER_MOUSE_TYPE_STATIC:
        if (entry->staticData != NULL) {
            if (entry->staticData->data != NULL) {
                myfree(entry->staticData->data, __FILE__, __LINE__); // "..\\int\\MOUSEMGR.C", 120
                entry->staticData->data = NULL;
            }
            myfree(entry->staticData, __FILE__, __LINE__); // "..\\int\\MOUSEMGR.C", 123
            entry->staticData = NULL;
        }
        break;
    case MOUSE_MANAGER_MOUSE_TYPE_ANIMATED:
        if (entry->animatedData != NULL) {
            int frameCount = entry->animatedData->frameCount;
            if (frameCount < 0) frameCount = 0;
            if (frameCount > 127) frameCount = 127;
            for (int index = 0; index < frameCount; index++) {
                if (entry->animatedData->field_0 != NULL) {
                    myfree(entry->animatedData->field_0[index], __FILE__, __LINE__);
                }
                if (entry->animatedData->field_4 != NULL) {
                    myfree(entry->animatedData->field_4[index], __FILE__, __LINE__);
                }
            }
            myfree(entry->animatedData->field_0, __FILE__, __LINE__);
            myfree(entry->animatedData->field_4, __FILE__, __LINE__);
            myfree(entry->animatedData->field_8, __FILE__, __LINE__);
            myfree(entry->animatedData->field_C, __FILE__, __LINE__);
            myfree(entry->animatedData, __FILE__, __LINE__); // "..\\int\\MOUSEMGR.C", 143
            entry->animatedData = NULL;
        }
        break;
    }

    entry->type = 0;
    entry->data = NULL;
    entry->ref = 0;
    entry->fileName[0] = '\0';
    entry->field_32C[0] = '\0';
}

// 0x477208
static int cacheInsert(void** data, int type, unsigned char* palette, const char* fileName)
{
    if (data == NULL || *data == NULL || palette == NULL || fileName == NULL
        || (type != MOUSE_MANAGER_MOUSE_TYPE_STATIC
            && type != MOUSE_MANAGER_MOUSE_TYPE_ANIMATED)) {
        return -1;
    }
    int foundIndex = -1;
    int index;
    for (index = 0; index < MOUSE_MGR_CACHE_CAPACITY; index++) {
        MouseManagerCacheEntry* cacheEntry = &(Cache[index]);
        if (cacheEntry->type == MOUSE_MANAGER_MOUSE_TYPE_NONE && foundIndex == -1) {
            foundIndex = index;
        }

        if (compat_stricmp(fileName, cacheEntry->fileName) == 0) {
            freeCacheEntry(cacheEntry);
            foundIndex = index;
            break;
        }
    }

    if (foundIndex != -1) {
        index = foundIndex;
    }

    if (index == MOUSE_MGR_CACHE_CAPACITY) {
        int v2 = -1;
        int v1 = curref;
        for (int index = 0; index < MOUSE_MGR_CACHE_CAPACITY; index++) {
            MouseManagerCacheEntry* cacheEntry = &(Cache[index]);
            // Never evict the currently displayed animation.
            if (cacheEntry->type == MOUSE_MANAGER_MOUSE_TYPE_ANIMATED
                && cacheEntry->animatedData == curAnim) {
                continue;
            }
            if (v1 > cacheEntry->ref) {
                v1 = cacheEntry->ref;
                v2 = index;
            }
        }

        if (v2 == -1) {
            debug_printf("Mouse cache overflow!!!!\n");
            return -1;
        }

        index = v2;
        freeCacheEntry(&(Cache[index]));
    }

    MouseManagerCacheEntry* cacheEntry = &(Cache[index]);
    cacheEntry->type = type;
    memcpy(cacheEntry->palette, palette, sizeof(cacheEntry->palette));
    cacheEntry->ref = curref++;
    strncpy(cacheEntry->fileName, fileName, sizeof(cacheEntry->fileName) - 1);
    cacheEntry->fileName[sizeof(cacheEntry->fileName) - 1] = '\0';
    cacheEntry->field_32C[0] = '\0';
    cacheEntry->data = *data;

    return index;
}

// 0x4771E4
static void cacheFlush()
{
    for (int index = 0; index < MOUSE_MGR_CACHE_CAPACITY; index++) {
        freeCacheEntry(&(Cache[index]));
    }
}

// 0x47735C
static MouseManagerCacheEntry* cacheFind(const char* fileName, unsigned char** palettePtr, int* a3, int* a4, int* widthPtr, int* heightPtr, int* typePtr)
{
    if (fileName == NULL || palettePtr == NULL || a3 == NULL || a4 == NULL
        || widthPtr == NULL || heightPtr == NULL || typePtr == NULL) {
        return NULL;
    }
    *palettePtr = NULL;
    *a3 = 0;
    *a4 = 0;
    *widthPtr = 0;
    *heightPtr = 0;
    *typePtr = MOUSE_MANAGER_MOUSE_TYPE_NONE;
    for (int index = 0; index < MOUSE_MGR_CACHE_CAPACITY; index++) {
        MouseManagerCacheEntry* cacheEntry = &(Cache[index]);
        if (cacheEntry->type == MOUSE_MANAGER_MOUSE_TYPE_NONE || cacheEntry->data == NULL) {
            continue;
        }
        if (compat_strnicmp(cacheEntry->fileName, fileName, 31) == 0 || compat_strnicmp(cacheEntry->field_32C, fileName, 31) == 0) {
            *palettePtr = cacheEntry->palette;
            *typePtr = cacheEntry->type;

            lastMouseIndex = index;

            switch (cacheEntry->type) {
            case MOUSE_MANAGER_MOUSE_TYPE_STATIC:
                *a3 = cacheEntry->staticData->field_4;
                *a4 = cacheEntry->staticData->field_8;
                *widthPtr = cacheEntry->staticData->width;
                *heightPtr = cacheEntry->staticData->height;
                break;
            case MOUSE_MANAGER_MOUSE_TYPE_ANIMATED: {
                MouseManagerAnimatedData* anim = cacheEntry->animatedData;
                if (anim->frameCount < 1 || anim->field_8 == NULL || anim->field_C == NULL) {
                    return NULL;
                }
                if (anim->field_26 < 0 || anim->field_26 >= anim->frameCount) {
                    anim->field_26 = 0;
                }
                *widthPtr = anim->width;
                *heightPtr = anim->height;
                *a3 = anim->field_8[anim->field_26];
                *a4 = anim->field_C[anim->field_26];
                break;
            }
            }

            return cacheEntry;
        }
    }

    return NULL;
}

// 0x47749C
void initMousemgr()
{
    mouse_set_sensitivity(1.0);
}

// 0x4774AC
void mousemgrClose()
{
    setShape(NULL, 0, 0, 0, 0, 0, 0);

    if (curMouseBuf != NULL) {
        myfree(curMouseBuf, __FILE__, __LINE__); // "..\\int\\MOUSEMGR.C", 243
        curMouseBuf = NULL;
    }

    // NOTE: Uninline.
    cacheFlush();

    curPal = NULL;
    curAnim = NULL;
    animating = false;
    lastMouseIndex = -1;
}

// 0x477514
void mousemgrUpdate()
{
    if (!animating) {
        return;
    }

    if (curAnim == NULL || curPal == NULL || curAnim->frameCount < 1
        || curAnim->field_0 == NULL || curAnim->field_4 == NULL
        || curAnim->field_8 == NULL || curAnim->field_C == NULL
        || !validMouseDims(curAnim->width, curAnim->height)) {
        animating = false;
        curAnim = NULL;
        return;
    }
    if (curAnim->field_26 < 0 || curAnim->field_26 >= curAnim->frameCount) {
        curAnim->field_26 = 0;
    }
    if (curAnim->field_20 != -1 && curAnim->field_20 != 1) {
        curAnim->field_20 = 1;
    }

    if (currentTimeCallback() >= curAnim->field_1C) {
        curAnim->field_1C = (int)(curAnim->field_18 / curAnim->frameCount * rateCallback() + currentTimeCallback());
        if (curAnim->field_24 != curAnim->field_26) {
            int v1 = curAnim->field_26 + curAnim->field_20;
            if (v1 < 0) {
                v1 = curAnim->frameCount - 1;
            } else if (v1 >= curAnim->frameCount) {
                v1 = 0;
            }

            curAnim->field_26 = v1;
            if (curAnim->field_0[v1] == NULL || curAnim->field_4[v1] == NULL) {
                animating = false;
                return;
            }
            memcpy(curAnim->field_0[curAnim->field_26],
                curAnim->field_4[curAnim->field_26],
                (size_t)curAnim->width * curAnim->height);

            datafileConvertData(curAnim->field_0[curAnim->field_26],
                curPal,
                curAnim->width,
                curAnim->height);

            setShape(curAnim->field_0[v1],
                curAnim->width,
                curAnim->height,
                curAnim->width,
                curAnim->field_8[v1],
                curAnim->field_C[v1],
                0);
        }
    }
}

int mouseSetFrame(char* fileName, int a2)
{
    if (fileName == NULL || mouseNameMangler == NULL) {
        return false;
    }
    char* mangledFileName = mouseNameMangler(fileName);
    if (mangledFileName == NULL) {
        return false;
    }

    unsigned char* palette;
    int temp;
    int type;
    MouseManagerCacheEntry* cacheEntry = cacheFind(fileName, &palette, &temp, &temp, &temp, &temp, &type);
    if (cacheEntry != NULL) {
        if (type == MOUSE_MANAGER_MOUSE_TYPE_ANIMATED) {
            MouseManagerAnimatedData* anim = cacheEntry->animatedData;
            if (anim->frameCount < 1 || anim->field_0 == NULL || anim->field_4 == NULL
                || anim->field_8 == NULL || anim->field_C == NULL
                || !validMouseDims(anim->width, anim->height)) {
                return false;
            }
            if (a2 < 0) a2 = 0;
            if (a2 >= anim->frameCount) a2 = anim->frameCount - 1;
            if (anim->field_26 < 0 || anim->field_26 >= anim->frameCount) {
                anim->field_26 = 0;
            }
            anim->field_24 = a2;
            if (anim->field_24 >= anim->field_26) {
                int v1 = anim->field_24 - anim->field_26;
                int v2 = anim->frameCount + anim->field_26 - anim->field_24;
                anim->field_20 = v1 >= v2 ? -1 : 1;
            } else {
                int v1 = anim->field_26 - anim->field_24;
                int v2 = anim->frameCount + anim->field_24 - anim->field_26;
                anim->field_20 = v1 < v2 ? -1 : 1;
            }

            if (!animating || curAnim != anim) {
                int frame = anim->field_26;
                if (anim->field_0[frame] == NULL || anim->field_4[frame] == NULL) {
                    return false;
                }
                memcpy(anim->field_0[frame], anim->field_4[frame],
                    (size_t)anim->width * anim->height);
                setShape(anim->field_0[frame], anim->width, anim->height,
                    anim->width, anim->field_8[frame], anim->field_C[frame], 0);
                animating = true;
            }

            curAnim = anim;
            curPal = palette;
            curAnim->field_1C = currentTimeCallback();
            return true;
        }

        mouseSetMousePointer(fileName);
        return true;
    }

    if (animating) {
        curPal = NULL;
        animating = false;
        curAnim = NULL;
    } else if (curMouseBuf != NULL) {
        myfree(curMouseBuf, __FILE__, __LINE__);
        curMouseBuf = NULL;
    }

    DB_FILE* stream = db_fopen(mangledFileName, "r");
    if (stream == NULL) {
        debug_printf("mouseSetFrame: couldn't find %s\n", mangledFileName);
        return false;
    }

    char string[80];
    string[0] = '\0';
    db_fgets(string, sizeof(string), stream);
    if (compat_strnicmp(string, "anim", 4) != 0) {
        db_fclose(stream);
        mouseSetMousePointer(fileName);
        return true;
    }

    char* sep = strchr(string, ' ');
    if (sep == NULL) {
        db_fclose(stream);
        return false;
    }

    int frameCount = 0;
    float rate = 0.0f;
    if (sscanf(sep + 1, "%d %f", &frameCount, &rate) < 1
        || frameCount < 1 || frameCount > 127) {
        db_fclose(stream);
        return false;
    }
    if (!(rate >= 0.0f) || rate > 100000.0f) {
        rate = 0.0f;
    }

    MouseManagerAnimatedData* animatedData = (MouseManagerAnimatedData*)mymalloc(sizeof(*animatedData), __FILE__, __LINE__);
    memset(animatedData, 0, sizeof(*animatedData));
    animatedData->field_0 = (unsigned char**)mycalloc(frameCount, sizeof(*animatedData->field_0), __FILE__, __LINE__);
    animatedData->field_4 = (unsigned char**)mycalloc(frameCount, sizeof(*animatedData->field_4), __FILE__, __LINE__);
    animatedData->field_8 = (int*)mycalloc(frameCount, sizeof(*animatedData->field_8), __FILE__, __LINE__);
    animatedData->field_C = (int*)mycalloc(frameCount, sizeof(*animatedData->field_C), __FILE__, __LINE__);
    animatedData->field_18 = rate;
    animatedData->field_1C = currentTimeCallback();
    animatedData->field_26 = 0;
    animatedData->frameCount = (signed char)frameCount;
    if (a2 < 0) a2 = 0;
    if (a2 >= frameCount) a2 = frameCount - 1;
    animatedData->field_24 = (signed char)a2;
    animatedData->field_20 = animatedData->frameCount / 2 <= a2 ? -1 : 1;

    auto fail = [&]() {
        for (int index = 0; index < frameCount; index++) {
            myfree(animatedData->field_0[index], __FILE__, __LINE__);
            myfree(animatedData->field_4[index], __FILE__, __LINE__);
        }
        myfree(animatedData->field_0, __FILE__, __LINE__);
        myfree(animatedData->field_4, __FILE__, __LINE__);
        myfree(animatedData->field_8, __FILE__, __LINE__);
        myfree(animatedData->field_C, __FILE__, __LINE__);
        myfree(animatedData, __FILE__, __LINE__);
        db_fclose(stream);
        return false;
    };

    int width = 0;
    int height = 0;
    for (int index = 0; index < frameCount; index++) {
        string[0] = '\0';
        db_fgets(string, sizeof(string), stream);
        if (string[0] == '\0') {
            debug_printf("Not enough frames in %s, got %d, needed %d", mangledFileName, index, frameCount);
            return fail();
        }
        char* frameSep = strchr(string, ' ');
        if (frameSep == NULL) {
            debug_printf("Bad line %s in %s\n", string, fileName);
            return fail();
        }
        *frameSep = '\0';
        int hotX = 0;
        int hotY = 0;
        sscanf(frameSep + 1, "%d %d", &hotX, &hotY);

        int frameWidth = 0;
        int frameHeight = 0;
        char* frameName = mouseNameMangler(string);
        unsigned char* frameData = frameName != NULL
            ? loadRawDataFile(frameName, &frameWidth, &frameHeight) : NULL;
        if (frameData == NULL || !validMouseDims(frameWidth, frameHeight)) {
            myfree(frameData, __FILE__, __LINE__);
            return fail();
        }
        if (index == 0) {
            width = frameWidth;
            height = frameHeight;
        } else if (frameWidth != width || frameHeight != height) {
            myfree(frameData, __FILE__, __LINE__);
            return fail();
        }
        animatedData->field_4[index] = frameData;
        animatedData->field_0[index] = (unsigned char*)mymalloc((size_t)width * height, __FILE__, __LINE__);
        memcpy(animatedData->field_0[index], frameData, (size_t)width * height);
        datafileConvertData(animatedData->field_0[index], datafileGetPalette(), width, height);
        animatedData->field_8[index] = hotX;
        animatedData->field_C[index] = hotY;
    }

    db_fclose(stream);
    animatedData->width = width;
    animatedData->height = height;

    lastMouseIndex = cacheInsert(reinterpret_cast<void**>(&animatedData),
        MOUSE_MANAGER_MOUSE_TYPE_ANIMATED, datafileGetPalette(), fileName);
    if (lastMouseIndex < 0) {
        // Cache full of in-use entries; keep the animation uncached
        // would leak, so free it via a temporary entry shape.
        for (int index = 0; index < frameCount; index++) {
            myfree(animatedData->field_0[index], __FILE__, __LINE__);
            myfree(animatedData->field_4[index], __FILE__, __LINE__);
        }
        myfree(animatedData->field_0, __FILE__, __LINE__);
        myfree(animatedData->field_4, __FILE__, __LINE__);
        myfree(animatedData->field_8, __FILE__, __LINE__);
        myfree(animatedData->field_C, __FILE__, __LINE__);
        myfree(animatedData, __FILE__, __LINE__);
        return false;
    }
    strncpy(Cache[lastMouseIndex].field_32C, fileName, 31);
    Cache[lastMouseIndex].field_32C[31] = '\0';

    curAnim = animatedData;
    curPal = Cache[lastMouseIndex].palette;
    animating = true;

    setShape(animatedData->field_0[0], width, height, width,
        animatedData->field_8[0], animatedData->field_C[0], 0);

    return true;
}

// 0x477C68
bool mouseSetMouseShape(char* fileName, int a2, int a3)
{
    if (fileName == NULL || mouseNameMangler == NULL) {
        return false;
    }
    unsigned char* palette;
    int temp;
    int width;
    int height;
    int type;
    MouseManagerCacheEntry* cacheEntry = cacheFind(fileName, &palette, &temp, &temp, &width, &height, &type);
    char* mangledFileName = mouseNameMangler(fileName);

    if (cacheEntry == NULL) {
        if (mangledFileName == NULL) {
            return false;
        }
        MouseManagerStaticData* staticData;
        staticData = (MouseManagerStaticData*)mymalloc(sizeof(*staticData), __FILE__, __LINE__);
        memset(staticData, 0, sizeof(*staticData));
        width = 0;
        height = 0;
        staticData->data = loadRawDataFile(mangledFileName, &width, &height);
        if (staticData->data == NULL || !validMouseDims(width, height)) {
            myfree(staticData->data, __FILE__, __LINE__);
            myfree(staticData, __FILE__, __LINE__);
            return false;
        }
        staticData->field_4 = a2;
        staticData->field_8 = a3;
        staticData->width = width;
        staticData->height = height;
        lastMouseIndex = cacheInsert(reinterpret_cast<void**>(&staticData), MOUSE_MANAGER_MOUSE_TYPE_STATIC, datafileGetPalette(), fileName);
        if (lastMouseIndex < 0) {
            myfree(staticData->data, __FILE__, __LINE__);
            myfree(staticData, __FILE__, __LINE__);
            return false;
        }

        // NOTE: Original code is slightly different. It obtains address of
        // `staticData` and sets it's it into `cacheEntry`, which is a bit
        // awkward. Maybe there is more level on indirection was used. Any way
        // in order to make code path below unaltered take entire cache entry.
        cacheEntry = &(Cache[lastMouseIndex]);

        type = MOUSE_MANAGER_MOUSE_TYPE_STATIC;
        palette = Cache[lastMouseIndex].palette;
    }

    switch (type) {
    case MOUSE_MANAGER_MOUSE_TYPE_STATIC:
        if (cacheEntry->staticData == NULL || cacheEntry->staticData->data == NULL
            || !validMouseDims(width, height) || palette == NULL) {
            return false;
        }
        if (curMouseBuf != NULL) {
            myfree(curMouseBuf, __FILE__, __LINE__);
            curMouseBuf = NULL;
        }

        curMouseBuf = (unsigned char*)mymalloc((size_t)width * height, __FILE__, __LINE__);
        memcpy(curMouseBuf, cacheEntry->staticData->data, (size_t)width * height);
        datafileConvertData(curMouseBuf, palette, width, height);
        setShape(curMouseBuf, width, height, width, a2, a3, 0);
        animating = false;
        break;
    case MOUSE_MANAGER_MOUSE_TYPE_ANIMATED:
        curAnim = cacheEntry->animatedData;
        animating = true;
        curPal = palette;
        break;
    default:
        return false;
    }

    return true;
}

// 0x477E20
bool mouseSetMousePointer(char* fileName)
{
    if (fileName == NULL || mouseNameMangler == NULL) {
        return false;
    }
    unsigned char* palette;
    int v1;
    int v2;
    int width;
    int height;
    int type;
    MouseManagerCacheEntry* cacheEntry = cacheFind(fileName, &palette, &v1, &v2, &width, &height, &type);
    if (cacheEntry != NULL) {
        if (curMouseBuf != NULL) {
            myfree(curMouseBuf, __FILE__, __LINE__); // "..\\int\\MOUSEMGR.C", 482
            curMouseBuf = NULL;
        }

        curPal = NULL;
        animating = false;
        curAnim = 0;

        switch (type) {
        case MOUSE_MANAGER_MOUSE_TYPE_STATIC:
            if (cacheEntry->staticData == NULL || cacheEntry->staticData->data == NULL
                || !validMouseDims(width, height) || palette == NULL) {
                return false;
            }
            curMouseBuf = (unsigned char*)mymalloc((size_t)width * height, __FILE__, __LINE__);
            memcpy(curMouseBuf, cacheEntry->staticData->data, (size_t)width * height);
            datafileConvertData(curMouseBuf, palette, width, height);
            setShape(curMouseBuf, width, height, width, v1, v2, 0);
            animating = false;
            break;
        case MOUSE_MANAGER_MOUSE_TYPE_ANIMATED:
            curAnim = cacheEntry->animatedData;
            if (curAnim->frameCount < 1 || curAnim->field_0 == NULL
                || curAnim->field_0[0] == NULL || curAnim->field_8 == NULL
                || curAnim->field_C == NULL
                || !validMouseDims(curAnim->width, curAnim->height)) {
                curAnim = NULL;
                return false;
            }
            curPal = palette;
            curAnim->field_26 = 0;
            curAnim->field_24 = 0;
            setShape(curAnim->field_0[0],
                curAnim->width,
                curAnim->height,
                curAnim->width,
                curAnim->field_8[0],
                curAnim->field_C[0],
                0);
            animating = true;
            break;
        }
        return true;
    }

    char* dot = strrchr(fileName, '.');
    if (dot != NULL && compat_stricmp(dot + 1, "mou") == 0) {
        return mouseSetMouseShape(fileName, 0, 0);
    }

    char* mangledFileName = mouseNameMangler(fileName);
    DB_FILE* stream = db_fopen(mangledFileName, "r");
    if (stream == NULL) {
        debug_printf("Can't find %s\n", mangledFileName);
        return false;
    }

    char string[80];
    string[0] = '\0';
    db_fgets(string, sizeof(string) - 1, stream);
    if (string[0] == '\0') {
        db_fclose(stream);
        return false;
    }

    bool rc;
    if (compat_strnicmp(string, "anim", 4) == 0) {
        db_fclose(stream);
        rc = mouseSetFrame(fileName, 0);
    } else {
        char* sep = strchr(string, ' ');
        if (sep == NULL) {
            db_fclose(stream);
            return false;
        }

        *sep = '\0';

        int v3 = 0;
        int v4 = 0;
        sscanf(sep + 1, "%d %d", &v3, &v4);

        db_fclose(stream);

        rc = mouseSetMouseShape(string, v3, v4);
    }

    if (rc && lastMouseIndex >= 0 && lastMouseIndex < MOUSE_MGR_CACHE_CAPACITY) {
        strncpy(Cache[lastMouseIndex].field_32C, fileName, 31);
        Cache[lastMouseIndex].field_32C[31] = '\0';
    }

    return rc;
}

// 0x4780BC
void mousemgrResetMouse()
{
    if (lastMouseIndex < 0 || lastMouseIndex >= MOUSE_MGR_CACHE_CAPACITY) {
        return;
    }
    MouseManagerCacheEntry* entry = &(Cache[lastMouseIndex]);
    if (entry->data == NULL) {
        return;
    }

    int imageWidth = 0;
    int imageHeight = 0;
    switch (entry->type) {
    case MOUSE_MANAGER_MOUSE_TYPE_STATIC:
        imageWidth = entry->staticData->width;
        imageHeight = entry->staticData->height;
        break;
    case MOUSE_MANAGER_MOUSE_TYPE_ANIMATED:
        imageWidth = entry->animatedData->width;
        imageHeight = entry->animatedData->height;
        break;
    }

    if (!validMouseDims(imageWidth, imageHeight)) {
        return;
    }
    switch (entry->type) {
    case MOUSE_MANAGER_MOUSE_TYPE_STATIC:
        if (curMouseBuf != NULL && entry->staticData->data != NULL) {
            myfree(curMouseBuf, __FILE__, __LINE__);
            curMouseBuf = (unsigned char*)mymalloc((size_t)imageWidth * imageHeight, __FILE__, __LINE__);
            memcpy(curMouseBuf, entry->staticData->data, (size_t)imageWidth * imageHeight);
            datafileConvertData(curMouseBuf, entry->palette, imageWidth, imageHeight);

            setShape(curMouseBuf,
                imageWidth,
                imageHeight,
                imageWidth,
                entry->staticData->field_4,
                entry->staticData->field_8,
                0);
        } else {
            debug_printf("Hm, current mouse type is M_STATIC, but no current mouse pointer\n");
        }
        break;
    case MOUSE_MANAGER_MOUSE_TYPE_ANIMATED:
        if (curAnim != NULL && curAnim->frameCount >= 1
            && curAnim->field_0 != NULL && curAnim->field_4 != NULL
            && curAnim->field_8 != NULL && curAnim->field_C != NULL) {
            if (curAnim->field_26 < 0 || curAnim->field_26 >= curAnim->frameCount) {
                curAnim->field_26 = 0;
            }
            for (int index = 0; index < curAnim->frameCount; index++) {
                if (curAnim->field_0[index] == NULL || curAnim->field_4[index] == NULL) {
                    continue;
                }
                memcpy(curAnim->field_0[index], curAnim->field_4[index], (size_t)imageWidth * imageHeight);
                datafileConvertData(curAnim->field_0[index], entry->palette, imageWidth, imageHeight);
            }

            setShape(curAnim->field_0[curAnim->field_26],
                imageWidth,
                imageHeight,
                imageWidth,
                curAnim->field_8[curAnim->field_26],
                curAnim->field_C[curAnim->field_26],
                0);
        } else {
            debug_printf("Hm, current mouse type is M_ANIMATED, but no current mouse pointer\n");
        }
    }
}

// 0x4783D4
void mouseHide()
{
    mouse_hide();
}

// 0x4783DC
void mouseShow()
{
    mouse_show();
}

} // namespace fallout

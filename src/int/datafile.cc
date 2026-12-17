#include "int/datafile.h"

#include <string.h>

#include "int/memdbg.h"
#include "int/pcx.h"
#include "platform_compat.h"
#include "plib/color/color.h"
#include "plib/db/db.h"

namespace fallout {

static char* defaultMangleName(char* path);

// 0x504EAC
static DatafileLoader* loadFunc = NULL;

// 0x504EB0
static DatafileNameMangler* mangleName = defaultMangleName;

// 0x56BF70
static unsigned char pal[768];

// 0x429450
static char* defaultMangleName(char* path)
{
    return path;
}

// 0x429454
void datafileSetFilenameFunc(DatafileNameMangler* mangler)
{
    if (mangler != NULL) {
        mangleName = mangler;
    }
}

// 0x42945C
void setBitmapLoadFunc(DatafileLoader* loader)
{
    loadFunc = loader;
}

// 0x429464
void datafileConvertData(unsigned char* data, unsigned char* palette, int width, int height)
{
    if (data == NULL || palette == NULL || width <= 0 || height <= 0
        || (long long)width * height > 256LL * 1024 * 1024) {
        return;
    }
    unsigned char indexedPalette[256];

    indexedPalette[0] = 0;
    for (int index = 1; index < 256; index++) {
        // TODO: Check.
        int r = palette[index * 3 + 2] >> 3;
        int g = palette[index * 3 + 1] >> 3;
        int b = palette[index * 3] >> 3;
        int colorTableIndex = (r << 10) | (g << 5) | b;
        indexedPalette[index] = colorTable[colorTableIndex];
    }

    size_t size = (size_t)width * height;
    for (size_t index = 0; index < size; index++) {
        data[index] = indexedPalette[data[index]];
    }
}

// 0x4294D8
void datafileConvertDataVGA(unsigned char* data, unsigned char* palette, int width, int height)
{
    if (data == NULL || palette == NULL || width <= 0 || height <= 0
        || (long long)width * height > 256LL * 1024 * 1024) {
        return;
    }
    unsigned char indexedPalette[256];

    indexedPalette[0] = 0;
    for (int index = 1; index < 256; index++) {
        // TODO: Check.
        int r = (palette[index * 3 + 2] >> 1) & 31;
        int g = (palette[index * 3 + 1] >> 1) & 31;
        int b = (palette[index * 3] >> 1) & 31;
        int colorTableIndex = (r << 10) | (g << 5) | b;
        indexedPalette[index] = colorTable[colorTableIndex];
    }

    size_t size = (size_t)width * height;
    for (size_t index = 0; index < size; index++) {
        data[index] = indexedPalette[data[index]];
    }
}

// 0x429540
unsigned char* loadRawDataFile(char* path, int* widthPtr, int* heightPtr)
{
    if (widthPtr != NULL) {
        *widthPtr = 0;
    }
    if (heightPtr != NULL) {
        *heightPtr = 0;
    }
    if (path == NULL || widthPtr == NULL || heightPtr == NULL) {
        return NULL;
    }
    char* mangledPath = mangleName(path);
    if (mangledPath == NULL) {
        return NULL;
    }
    unsigned char* data = NULL;
    char* dot = strrchr(mangledPath, '.');
    if (dot != NULL && compat_stricmp(dot + 1, "pcx") == 0) {
        data = loadPCX(mangledPath, widthPtr, heightPtr, pal);
    } else if (loadFunc != NULL) {
        data = loadFunc(mangledPath, pal, widthPtr, heightPtr);
    }

    if (data != NULL && (*widthPtr <= 0 || *heightPtr <= 0
            || (long long)*widthPtr * *heightPtr > 256LL * 1024 * 1024)) {
        myfree(data, __FILE__, __LINE__);
        *widthPtr = 0;
        *heightPtr = 0;
        return NULL;
    }
    if (data == NULL) {
        *widthPtr = 0;
        *heightPtr = 0;
    }
    return data;
}

// 0x4295AC
unsigned char* loadDataFile(char* path, int* widthPtr, int* heightPtr)
{
    unsigned char* v1 = loadRawDataFile(path, widthPtr, heightPtr);
    if (v1 != NULL) {
        datafileConvertData(v1, pal, *widthPtr, *heightPtr);
    }
    return v1;
}

// 0x4295D4
unsigned char* load256Palette(char* path)
{
    int width;
    int height;
    unsigned char* v3 = loadRawDataFile(path, &width, &height);
    if (v3 != NULL) {
        myfree(v3, __FILE__, __LINE__); // "..\\int\\DATAFILE.C", 148
        return pal;
    }

    return NULL;
}

// 0x429604
void trimBuffer(unsigned char* data, int* widthPtr, int* heightPtr)
{
    if (data == NULL || widthPtr == NULL || heightPtr == NULL) {
        return;
    }
    int width = *widthPtr;
    int height = *heightPtr;
    if (width <= 0 || height <= 0
        || (long long)width * height > 256LL * 1024 * 1024) {
        return;
    }

    // Trim at the first all-zero row start and the first zero column
    // present in every kept row. (The original advanced `temp` while
    // copying, then memcpy'd from the advanced pointer and freed an
    // interior pointer; P1.)
    int newHeight = height;
    for (int y = 0; y < height; y++) {
        if (data[(size_t)y * width] == 0) {
            newHeight = y;
            break;
        }
    }
    int newWidth = width;
    for (int y = 0; y < newHeight; y++) {
        for (int x = 0; x < newWidth; x++) {
            if (data[(size_t)y * width + x] == 0) {
                newWidth = x;
                break;
            }
        }
    }
    if (newWidth == width && newHeight == height) {
        return;
    }
    if (newWidth > 0 && newHeight > 0) {
        unsigned char* temp = (unsigned char*)mymalloc((size_t)newWidth * newHeight, __FILE__, __LINE__);
        for (int y = 0; y < newHeight; y++) {
            memcpy(temp + (size_t)y * newWidth, data + (size_t)y * width, newWidth);
        }
        memcpy(data, temp, (size_t)newWidth * newHeight);
        myfree(temp, __FILE__, __LINE__);
    }
    *widthPtr = newWidth;
    *heightPtr = newHeight;
}

// 0x4296C4
unsigned char* datafileGetPalette()
{
    return pal;
}

// 0x4296CC
unsigned char* datafileLoadBlock(char* path, int* sizePtr)
{
    if (sizePtr != NULL) {
        *sizePtr = 0;
    }
    if (path == NULL || sizePtr == NULL) {
        return NULL;
    }
    const char* mangledPath = mangleName(path);
    if (mangledPath == NULL) {
        return NULL;
    }
    DB_FILE* stream = db_fopen(mangledPath, "rb");
    if (stream == NULL) {
        return NULL;
    }

    int size = db_filelength(stream);
    if (size <= 0 || size > 256 * 1024 * 1024) {
        db_fclose(stream);
        return NULL;
    }
    unsigned char* data = (unsigned char*)mymalloc(size, __FILE__, __LINE__);
    int bytesRead = db_fread(data, 1, size, stream);
    db_fclose(stream);
    if (bytesRead != size) {
        myfree(data, __FILE__, __LINE__);
        return NULL;
    }
    *sizePtr = size;
    return data;
}

} // namespace fallout
